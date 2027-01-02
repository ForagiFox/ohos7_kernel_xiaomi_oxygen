/*
 * Minimal zero-dependency framebuffer boot animation player for Oniro / OpenHarmony 7.0
 * on Xiaomi Mi Max 2 (oxygen / MSM8953).
 *
 * Plays an OHBA (OpenHarmony Boot Animation RLE) file centered on /dev/graphics/fb0
 * at the configured frame rate until OpenHarmony signals lockscreen/boot ready.
 *
 * Cross-compile (static, zero external libs):
 *   aarch64-linux-gnu-gcc -static -O2 -Wall -o oxygen_bootanim oxygen_bootanim.c
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_ANIM_PATH "/vendor/etc/bootanim/ohos_bootanim.ohba"

static volatile sig_atomic_t g_running = 1;

static void on_sig(int sig)
{
	(void)sig;
	g_running = 0;
}

static uint16_t get_le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int open_fb(void)
{
	for (int i = 0; i < 40 && g_running; i++) {
		int fd = open("/dev/graphics/fb0", O_RDWR | O_CLOEXEC);
		if (fd < 0)
			fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
		if (fd >= 0)
			return fd;
		usleep(250000);
	}
	return -1;
}

static int param_is_true(const char *name)
{
	char cmd[128], buf[64];
	snprintf(cmd, sizeof(cmd), "param get %s 2>/dev/null", name);
	FILE *fp = popen(cmd, "r");
	if (!fp)
		return 0;
	buf[0] = '\0';
	if (!fgets(buf, sizeof(buf), fp))
		buf[0] = '\0';
	pclose(fp);
	return strncmp(buf, "true", 4) == 0;
}

static int boot_finished(void)
{
	return param_is_true("bootevent.lockscreen.ready") ||
	       param_is_true("bootevent.boot.completed");
}

static uint8_t *load_file(const char *path, size_t *out_sz)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	struct stat st;
	if (fstat(fd, &st) < 0 || st.st_size < 16) {
		close(fd);
		return NULL;
	}
	uint8_t *buf = malloc((size_t)st.st_size);
	if (!buf) {
		close(fd);
		return NULL;
	}
	size_t off = 0, total = (size_t)st.st_size;
	while (off < total) {
		ssize_t r = read(fd, buf + off, total - off);
		if (r <= 0)
			break;
		off += (size_t)r;
	}
	close(fd);
	if (off != total) {
		free(buf);
		return NULL;
	}
	*out_sz = total;
	return buf;
}

static void decode_frame(const uint8_t *src, uint32_t src_len,
			 uint32_t *dst_fb, uint32_t stride_px,
			 uint32_t ox, uint32_t oy,
			 uint32_t w, uint32_t h)
{
	size_t pos = 0;
	uint32_t total = w * h;
	uint32_t px_idx = 0;

	while (pos < src_len && px_idx < total) {
		uint8_t op = src[pos++];
		if ((op & 0x80) == 0) {
			uint32_t cnt = (uint32_t)op + 1;
			if (pos + 4 > src_len)
				break;
			uint32_t val = get_le32(src + pos);
			pos += 4;
			for (uint32_t i = 0; i < cnt && px_idx < total; i++, px_idx++) {
				uint32_t y = px_idx / w;
				uint32_t x = px_idx % w;
				dst_fb[(oy + y) * stride_px + (ox + x)] = val;
			}
		} else {
			uint32_t cnt = (uint32_t)(op & 0x7f) + 1;
			for (uint32_t i = 0; i < cnt && px_idx < total; i++, px_idx++) {
				if (pos + 4 > src_len)
					return;
				uint32_t val = get_le32(src + pos);
				pos += 4;
				uint32_t y = px_idx / w;
				uint32_t x = px_idx % w;
				dst_fb[(oy + y) * stride_px + (ox + x)] = val;
			}
		}
	}
}

int main(int argc, char **argv)
{
	const char *path = (argc > 1) ? argv[1] : DEFAULT_ANIM_PATH;
	int once = (argc > 2 && strcmp(argv[2], "--once") == 0);

	signal(SIGINT, on_sig);
	signal(SIGTERM, on_sig);

	size_t fsz = 0;
	uint8_t *data = load_file(path, &fsz);
	if (!data || memcmp(data, "OHBA", 4) != 0) {
		free(data);
		return 0;
	}

	uint16_t w = get_le16(data + 4);
	uint16_t h = get_le16(data + 6);
	uint16_t nframes = get_le16(data + 8);
	uint16_t fps = get_le16(data + 10);
	uint32_t bg = get_le32(data + 12);
	if (w == 0 || h == 0 || nframes == 0 || fps == 0) {
		free(data);
		return 0;
	}

	/* Build frame offset table */
	const uint8_t **fptrs = calloc(nframes, sizeof(const uint8_t *));
	uint32_t *flens = calloc(nframes, sizeof(uint32_t));
	if (!fptrs || !flens) {
		free(fptrs);
		free(flens);
		free(data);
		return 0;
	}

	size_t off = 16;
	uint16_t valid_frames = 0;
	for (uint16_t i = 0; i < nframes && off + 4 <= fsz; i++) {
		uint32_t flen = get_le32(data + off);
		off += 4;
		if (off + flen > fsz)
			break;
		fptrs[i] = data + off;
		flens[i] = flen;
		off += flen;
		valid_frames++;
	}
	if (valid_frames == 0) {
		free(fptrs);
		free(flens);
		free(data);
		return 0;
	}

	int fb_fd = open_fb();
	if (fb_fd < 0) {
		free(fptrs);
		free(flens);
		free(data);
		return 0;
	}

	struct fb_var_screeninfo vinfo;
	struct fb_fix_screeninfo finfo;
	if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &vinfo) < 0 ||
	    ioctl(fb_fd, FBIOGET_FSCREENINFO, &finfo) < 0 ||
	    vinfo.bits_per_pixel != 32 ||
	    vinfo.xres < w || vinfo.yres < h) {
		close(fb_fd);
		free(fptrs);
		free(flens);
		free(data);
		return 0;
	}

	size_t fb_sz = (size_t)finfo.line_length * (size_t)vinfo.yres;
	uint32_t *fb = mmap(NULL, fb_sz, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
	if (fb == MAP_FAILED) {
		close(fb_fd);
		free(fptrs);
		free(flens);
		free(data);
		return 0;
	}

	uint32_t stride_px = finfo.line_length / 4;
	uint32_t ox = (vinfo.xres - w) / 2;
	uint32_t oy = (vinfo.yres - h) / 2;

	/* Ensure msmdrmfb is active and visible on plane-0 during early boot */
	vinfo.xoffset = 0;
	vinfo.yoffset = 0;
	vinfo.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	ioctl(fb_fd, FBIOPUT_VSCREENINFO, &vinfo);
	ioctl(fb_fd, FBIOBLANK, FB_BLANK_UNBLANK);

	/* Clear screen to background color */
	for (uint32_t y = 0; y < vinfo.yres; y++) {
		uint32_t *row = fb + y * stride_px;
		for (uint32_t x = 0; x < vinfo.xres; x++)
			row[x] = bg;
	}
	ioctl(fb_fd, FBIOPAN_DISPLAY, &vinfo);

	FILE *kmsg = fopen("/dev/kmsg", "w");
	if (kmsg) {
		fprintf(kmsg, "<6>[oxygen_bootanim] start %ux%u (%u frames @ %ufps) on %ux%u stride=%u\n",
			w, h, valid_frames, fps, vinfo.xres, vinfo.yres, finfo.line_length);
		fflush(kmsg);
	}

	uint64_t frame_ns = 1000000000ULL / fps;
	uint64_t start_ns = now_ns();
	uint64_t max_ns = 45ULL * 1000000000ULL;
	uint32_t loop_idx = (valid_frames > 35) ? 28 : 0;
	uint32_t shown = 0;

	while (g_running) {
		uint64_t t0 = now_ns();
		if (!once && (t0 - start_ns) > max_ns)
			break;

		decode_frame(fptrs[loop_idx], flens[loop_idx], fb, stride_px, ox, oy, w, h);
		shown++;

		/* Pan/flush frame while booting before render_service takes over */
		if (shown == 1 || (shown % 2 == 0))
			ioctl(fb_fd, FBIOPAN_DISPLAY, &vinfo);

		if (!once && (shown % 15 == 0) && boot_finished())
			break;

		loop_idx++;
		if (loop_idx >= valid_frames) {
			if (once)
				break;
			/* Loop bright final logo frames */
			loop_idx = (valid_frames > 45) ? (valid_frames - 45) : 0;
		}

		uint64_t elapsed = now_ns() - t0;
		if (elapsed < frame_ns)
			usleep((useconds_t)((frame_ns - elapsed) / 1000ULL));
	}

	if (kmsg) {
		fprintf(kmsg, "<6>[oxygen_bootanim] exit after %u frames\n", shown);
		fclose(kmsg);
	}

	munmap(fb, fb_sz);
	close(fb_fd);
	free(fptrs);
	free(flens);
	free(data);
	return 0;
}
