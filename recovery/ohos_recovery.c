/*
 * OpenHarmony 7.0 Mini Recovery (ohos_recovery)
 * Target: Xiaomi Mi Max 2 (oxygen / MSM8953) & QEMU ARM64
 *
 * UI layout inspired by HarmonyOS/DroidMony recovery:
 *   - Clean off-white background (#f7f8fa)
 *   - Centered wordmark with blue underline bar (#0a59f7) under 'O'
 *   - "Volume up/down to navigate..." hint
 *   - 4 rounded pill buttons: Update mode, Factory reset, Restart, Power off
 *
 * Misc partition layout matches OpenHarmony-7.0-Release:
 *   base/update/updater/interfaces/kits/include/misc_info/misc_info.h
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/reboot.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <termios.h>
#include <unistd.h>

#include "ui_font.h"

/* ---- OpenHarmony 7.0 Binder ioctl ABI ---- */
struct binder_feature_set {
	uint64_t feature_set;
};
#define BINDER_FEATURE_SET _IOWR('b', 30, struct binder_feature_set)

/* ---- OpenHarmony 7.0 misc partition layout ---- */
#define MAX_COMMAND_SIZE        32
#define MAX_STATUS_SIZE         32
#define MAX_UPDATE_SIZE         768
#define MAX_STAGE_SIZE          32
#define MAX_FAULTINFO_SIZE      32
#define MAX_RESERVED_SIZE       224

#define MAX_PARA_SIZE           32
#define MAX_RESERVED_SIZE_PARA  192

#define MISC_UPDATE_MESSAGE_OFFSET  0
#define MISC_UPDATER_PARA_OFFSET    (1024 * 1024)

struct ohos_update_message {
	char command[MAX_COMMAND_SIZE];
	char status[MAX_STATUS_SIZE];
	char update[MAX_UPDATE_SIZE];
	char stage[MAX_STAGE_SIZE];
	char faultinfo[MAX_FAULTINFO_SIZE];
	char reserved[MAX_RESERVED_SIZE];
};

struct ohos_updater_para {
	char language[MAX_PARA_SIZE];
	char os_version_suffix[MAX_PARA_SIZE];
	char reserved[MAX_RESERVED_SIZE_PARA];
};

_Static_assert(sizeof(struct ohos_update_message) == 1120,
	       "UpdateMessage size must match OpenHarmony 7.0 misc_info.h");
_Static_assert(sizeof(struct ohos_updater_para) == 256,
	       "UpdaterPara size must match OpenHarmony 7.0 misc_info.h");

/* ---- Palette (HarmonyOS light recovery) ---- */
#define COL_BG          0xF7F8FAU
#define COL_CARD        0xFFFFFFU
#define COL_BLUE        0x0A59F7U
#define COL_BLUE_DARK   0x0746C7U
#define COL_PILL_BG     0xECEEF2U
#define COL_TEXT_DARK   0x1F1818U
#define COL_TEXT_MUTED  0x8A8F99U
#define COL_TEXT_FOOTER 0xA8AEB8U
#define COL_WHITE       0xFFFFFFU
#define COL_OK          0x168A4AU
#define COL_WARN        0xC05621U
#define COL_BORDER      0xE2E6ECU

/* ---- Runtime state ---- */
static char g_misc_path[256] = { 0 };
static int g_autotest = 0;
static int g_start_screen = 0; /* 0=main, 1=update, 2=factory */
static int g_no_tty_kbd = 0;

struct fb_ctx {
	int fd;
	int tty_fd;
	int width;
	int height;
	int stride;
	int bpp;
	int r_off, g_off, b_off;
	uint8_t *map;
	size_t map_size;
	uint32_t *back; /* 0x00RRGGBB */
	float scale;
};

static struct fb_ctx g_fb = { .fd = -1, .tty_fd = -1 };

struct abi_summary {
	char release[128];
	char tokenid[64];
	int hilog_ok;
	int bbox_ok;
	int token_dev_ok;
	int binder_ok;
	int hungtask_ok;
	uint64_t binder_features;
};

/* ---- Helpers ---- */
static void safe_str_copy(char *dst, size_t dst_sz, const char *src, size_t max_len)
{
	size_t n = 0;
	if (max_len >= dst_sz)
		max_len = dst_sz - 1;
	while (n < max_len && src[n] != '\0') {
		unsigned char c = (unsigned char)src[n];
		dst[n] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
		n++;
	}
	dst[n] = '\0';
}

static int read_file_str(const char *path, char *buf, size_t cap)
{
	int fd = open(path, O_RDONLY);
	ssize_t n;

	if (fd < 0)
		return -errno;
	n = read(fd, buf, cap - 1);
	close(fd);
	if (n < 0)
		return -errno;
	buf[n] = '\0';
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
		buf[--n] = '\0';
	return (int)n;
}

static void parse_cmdline(void)
{
	char cmdline[2048];
	char *tok, *save = NULL;

	if (read_file_str("/proc/cmdline", cmdline, sizeof(cmdline)) <= 0)
		return;
	for (tok = strtok_r(cmdline, " \t\n", &save); tok;
	     tok = strtok_r(NULL, " \t\n", &save)) {
		if (strncmp(tok, "ohos.misc=", 10) == 0)
			snprintf(g_misc_path, sizeof(g_misc_path), "%s", tok + 10);
		else if (strcmp(tok, "ohos.recovery.autotest=1") == 0)
			g_autotest = 1;
		else if (strcmp(tok, "ohos.recovery.screen=update") == 0)
			g_start_screen = 1;
		else if (strcmp(tok, "ohos.recovery.screen=factory") == 0)
			g_start_screen = 2;
	}
}

static void mount_early_fs(void)
{
	mkdir("/proc", 0555);
	mkdir("/sys", 0555);
	mkdir("/dev", 0755);
	mkdir("/tmp", 01777);
	mkdir("/mnt", 0755);

	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	mount("tmpfs", "/tmp", "tmpfs", 0, "size=32m");

	mkdir("/dev/pts", 0755);
	mount("devpts", "/dev/pts", "devpts", 0, NULL);

	mkdir("/dev/binderfs", 0755);
	mount("binder", "/dev/binderfs", "binder", 0, NULL);
}

/* ---- misc partition I/O ---- */
static const char *find_misc_device(void)
{
	static const char *const candidates[] = {
		"/dev/block/by-name/misc",
		"/dev/disk/by-partlabel/misc",
		"/dev/vda",
		"/dev/mmcblk0p20",
		NULL
	};
	struct stat st;

	if (g_misc_path[0] != '\0' && stat(g_misc_path, &st) == 0)
		return g_misc_path;
	for (int i = 0; candidates[i]; i++) {
		if (stat(candidates[i], &st) == 0)
			return candidates[i];
	}
	return NULL;
}

static int read_misc(const char *path, struct ohos_update_message *msg,
		     struct ohos_updater_para *para)
{
	int fd = open(path, O_RDONLY);
	ssize_t n;

	if (fd < 0)
		return -errno;
	memset(msg, 0, sizeof(*msg));
	memset(para, 0, sizeof(*para));

	n = pread(fd, msg, sizeof(*msg), MISC_UPDATE_MESSAGE_OFFSET);
	if (n != (ssize_t)sizeof(*msg)) {
		int err = (n < 0) ? -errno : -EIO;
		close(fd);
		return err;
	}
	if (pread(fd, para, sizeof(*para), MISC_UPDATER_PARA_OFFSET) !=
	    (ssize_t)sizeof(*para))
		memset(para, 0, sizeof(*para));
	close(fd);
	return 0;
}

static int write_misc_msg(const char *path, const struct ohos_update_message *msg)
{
	int fd = open(path, O_RDWR);
	ssize_t n;

	if (fd < 0)
		return -errno;
	n = pwrite(fd, msg, sizeof(*msg), MISC_UPDATE_MESSAGE_OFFSET);
	if (n != (ssize_t)sizeof(*msg)) {
		int err = (n < 0) ? -errno : -EIO;
		close(fd);
		return err;
	}
	fsync(fd);
	close(fd);
	return 0;
}

static int clear_misc_command(void)
{
	const char *path = find_misc_device();
	struct ohos_update_message empty;
	int rc;

	if (!path)
		return -ENOENT;
	memset(&empty, 0, sizeof(empty));
	rc = write_misc_msg(path, &empty);
	if (rc == 0)
		printf("[OK]   Cleared UpdateMessage (1120 bytes) on %s\n", path);
	else
		printf("[ERR]  Clear misc failed: %s\n", strerror(-rc));
	return rc;
}

static int write_test_misc_command(void)
{
	const char *path = find_misc_device();
	struct ohos_update_message msg;
	int rc;

	if (!path)
		return -ENOENT;
	memset(&msg, 0, sizeof(msg));
	snprintf(msg.command, sizeof(msg.command), "boot_updater");
	snprintf(msg.status, sizeof(msg.status), "ready");
	snprintf(msg.update, sizeof(msg.update),
		 "--update_package=/data/updater/update.zip");
	snprintf(msg.stage, sizeof(msg.stage), "0/1");
	rc = write_misc_msg(path, &msg);
	if (rc == 0)
		printf("[OK]   Wrote boot_updater command to %s\n", path);
	else
		printf("[ERR]  Write misc failed: %s\n", strerror(-rc));
	return rc;
}

/* ---- OpenHarmony 7.0 kernel ABI checks ---- */
static void collect_abi_summary(struct abi_summary *out)
{
	struct utsname uts;
	struct stat st;
	char buf[4096];
	int fd;

	memset(out, 0, sizeof(*out));
	if (uname(&uts) == 0)
		snprintf(out->release, sizeof(out->release), "%s", uts.release);
	if (read_file_str("/proc/self/tokenid", out->tokenid, sizeof(out->tokenid)) <= 0)
		out->tokenid[0] = '\0';
	if (read_file_str("/proc/devices", buf, sizeof(buf)) > 0) {
		out->hilog_ok = (strstr(buf, " hilog") != NULL);
		out->bbox_ok = (strstr(buf, " bbox") != NULL);
	}
	out->token_dev_ok = (stat("/dev/access_token_id", &st) == 0);
	out->hungtask_ok = (stat("/sys/kernel/hungtask/enable", &st) == 0);

	fd = open("/dev/binderfs/binder", O_RDWR | O_CLOEXEC);
	if (fd >= 0) {
		struct binder_feature_set fs = { 0 };
		if (ioctl(fd, BINDER_FEATURE_SET, &fs) == 0) {
			out->binder_ok = 1;
			out->binder_features = fs.feature_set;
		}
		close(fd);
	}
}

static int print_abi_status(void)
{
	struct abi_summary s;

	collect_abi_summary(&s);
	printf("\n--- OpenHarmony 7.0 Kernel & ABI Status ---\n");
	printf("  Kernel: Linux %s\n", s.release);
	printf("  [%s] /proc/self/tokenid          = %s\n",
	       s.tokenid[0] ? "OK  " : "MISS", s.tokenid[0] ? s.tokenid : "none");
	printf("  [%s] chrdev 'hilog'\n", s.hilog_ok ? "OK  " : "MISS");
	printf("  [%s] chrdev 'bbox' (hievent)\n", s.bbox_ok ? "OK  " : "MISS");
	printf("  [%s] /dev/access_token_id\n", s.token_dev_ok ? "OK  " : "MISS");
	printf("  [%s] /sys/kernel/hungtask/enable\n", s.hungtask_ok ? "OK  " : "MISS");
	printf("  [%s] BINDER_FEATURE_SET          = 0x%llx (TOKENID=%d, SENDER=%d)\n",
	       s.binder_ok ? "OK  " : "MISS",
	       (unsigned long long)s.binder_features,
	       (int)(s.binder_features & 1),
	       (int)((s.binder_features >> 2) & 1));
	return (s.tokenid[0] && s.hilog_ok && s.bbox_ok &&
		s.token_dev_ok && s.binder_ok && s.hungtask_ok) ? 0 : -1;
}

static void print_misc_status(void)
{
	const char *path = find_misc_device();
	struct ohos_update_message msg;
	struct ohos_updater_para para;
	char tmp[MAX_UPDATE_SIZE + 1];

	printf("\n--- OpenHarmony 7.0 misc Partition ---\n");
	if (!path) {
		printf("  [WARN] No misc device found\n");
		return;
	}
	printf("  Device           : %s\n", path);
	if (read_misc(path, &msg, &para) < 0) {
		printf("  [ERR]  Cannot read %s\n", path);
		return;
	}
	safe_str_copy(tmp, sizeof(tmp), msg.command, sizeof(msg.command));
	printf("  command          : %s\n", tmp[0] ? tmp : "<empty>");
	safe_str_copy(tmp, sizeof(tmp), msg.status, sizeof(msg.status));
	printf("  status           : %s\n", tmp[0] ? tmp : "<empty>");
	safe_str_copy(tmp, sizeof(tmp), msg.update, sizeof(msg.update));
	printf("  update           : %s\n", tmp[0] ? tmp : "<empty>");
	safe_str_copy(tmp, sizeof(tmp), msg.stage, sizeof(msg.stage));
	printf("  stage            : %s\n", tmp[0] ? tmp : "<empty>");
	safe_str_copy(tmp, sizeof(tmp), para.language, sizeof(para.language));
	printf("  para.language    : %s\n", tmp[0] ? tmp : "<empty>");
	safe_str_copy(tmp, sizeof(tmp), para.os_version_suffix,
		      sizeof(para.os_version_suffix));
	printf("  para.osVerSuffix : %s\n", tmp[0] ? tmp : "<empty>");
}

/* ---- Framebuffer Anti-Aliased Renderer ---- */
static inline uint32_t blend_rgb(uint32_t dst, uint32_t src, uint8_t alpha)
{
	if (alpha == 0)
		return dst;
	if (alpha == 255)
		return src;
	uint32_t dr = (dst >> 16) & 0xff, dg = (dst >> 8) & 0xff, db = dst & 0xff;
	uint32_t sr = (src >> 16) & 0xff, sg = (src >> 8) & 0xff, sb = src & 0xff;
	uint32_t inv = 255 - alpha;
	uint32_t r = (sr * alpha + dr * inv + 127) / 255;
	uint32_t g = (sg * alpha + dg * inv + 127) / 255;
	uint32_t b = (sb * alpha + db * inv + 127) / 255;
	return (r << 16) | (g << 8) | b;
}

static inline void put_px_alpha(int x, int y, uint32_t col, uint8_t alpha)
{
	if (x < 0 || y < 0 || x >= g_fb.width || y >= g_fb.height)
		return;
	uint32_t *p = &g_fb.back[(size_t)y * g_fb.width + x];
	*p = blend_rgb(*p, col, alpha);
}

static void fb_clear(uint32_t col)
{
	size_t total = (size_t)g_fb.width * g_fb.height;
	for (size_t i = 0; i < total; i++)
		g_fb.back[i] = col;
}

/* Smooth SDF anti-aliased rounded rectangle */
static void fb_round_rect(float x, float y, float w, float h, float r, uint32_t col)
{
	int ix0 = (int)floorf(x - 1.0f);
	int iy0 = (int)floorf(y - 1.0f);
	int ix1 = (int)ceilf(x + w + 1.0f);
	int iy1 = (int)ceilf(y + h + 1.0f);
	float cx = x + w * 0.5f;
	float cy = y + h * 0.5f;
	float hw = w * 0.5f - r;
	float hh = h * 0.5f - r;

	if (ix0 < 0) ix0 = 0;
	if (iy0 < 0) iy0 = 0;
	if (ix1 >= g_fb.width) ix1 = g_fb.width - 1;
	if (iy1 >= g_fb.height) iy1 = g_fb.height - 1;

	for (int py = iy0; py <= iy1; py++) {
		float dy = fabsf((float)py + 0.5f - cy) - hh;
		if (dy < 0.0f) dy = 0.0f;
		for (int px = ix0; px <= ix1; px++) {
			float dx = fabsf((float)px + 0.5f - cx) - hw;
			if (dx < 0.0f) dx = 0.0f;
			float dist = sqrtf(dx * dx + dy * dy) - r;
			if (dist <= -0.5f) {
				g_fb.back[(size_t)py * g_fb.width + px] = col;
			} else if (dist < 0.5f) {
				uint8_t a = (uint8_t)((0.5f - dist) * 255.0f);
				put_px_alpha(px, py, col, a);
			}
		}
	}
}

static void fb_round_rect_border(float x, float y, float w, float h, float r,
				 float thick, uint32_t col)
{
	fb_round_rect(x, y, w, h, r, col);
	fb_round_rect(x + thick, y + thick, w - thick * 2.0f,
		      h - thick * 2.0f, r > thick ? r - thick : 0.0f, COL_CARD);
}

static uint8_t sample_bilinear(const uint8_t *src, int sw, int sh, float fx, float fy)
{
	int x0 = (int)floorf(fx);
	int y0 = (int)floorf(fy);
	float tx = fx - x0;
	float ty = fy - y0;
	int x1 = x0 + 1;
	int y1 = y0 + 1;

	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 >= sw) x1 = sw - 1;
	if (y1 >= sh) y1 = sh - 1;

	float v00 = src[y0 * sw + x0];
	float v10 = src[y0 * sw + x1];
	float v01 = src[y1 * sw + x0];
	float v11 = src[y1 * sw + x1];
	float top = v00 + (v10 - v00) * tx;
	float bot = v01 + (v11 - v01) * tx;
	float val = top + (bot - top) * ty;
	if (val < 0.0f) return 0;
	if (val > 255.0f) return 255;
	return (uint8_t)(val + 0.5f);
}

static void fb_blit_alpha_scaled(const uint8_t *src, int sw, int sh,
				 int dx, int dy, float scale, uint32_t col)
{
	int dw = (int)ceilf(sw * scale);
	int dh = (int)ceilf(sh * scale);
	float inv = 1.0f / scale;

	for (int y = 0; y < dh; y++) {
		float sy = (y + 0.5f) * inv - 0.5f;
		for (int x = 0; x < dw; x++) {
			float sx = (x + 0.5f) * inv - 0.5f;
			uint8_t a = sample_bilinear(src, sw, sh, sx, sy);
			if (a > 0)
				put_px_alpha(dx + x, dy + y, col, a);
		}
	}
}

static int font_measure(const struct ui_font *font, const char *text, float scale)
{
	float w = 0.0f;
	for (const char *p = text; *p; p++) {
		int c = (unsigned char)*p;
		if (c < font->first_char || c > font->last_char)
			c = '?';
		w += font->glyphs[c - font->first_char].advance * scale;
	}
	return (int)ceilf(w);
}

static void fb_draw_text(const struct ui_font *font, const char *text,
			 int x, int y, float scale, uint32_t col)
{
	float cx = (float)x;
	for (const char *p = text; *p; p++) {
		int c = (unsigned char)*p;
		if (c < font->first_char || c > font->last_char)
			c = '?';
		const struct ui_glyph *g = &font->glyphs[c - font->first_char];
		if (g->w > 0 && g->h > 0) {
			int gx = (int)roundf(cx + g->xoff * scale);
			int gy = (int)roundf(y + g->yoff * scale);
			fb_blit_alpha_scaled(font->bitmap + g->offset,
					     g->w, g->h, gx, gy, scale, col);
		}
		cx += g->advance * scale;
	}
}

static void fb_draw_text_centered(const struct ui_font *font, const char *text,
				  int cx, int cy, float scale, uint32_t col)
{
	int tw = font_measure(font, text, scale);
	int th = (int)roundf(font->line_height * scale);
	fb_draw_text(font, text, cx - tw / 2, cy - th / 2, scale, col);
}

static void fb_draw_pill_button(int cx, int cy, int w, int h,
				const char *label, int selected, float scale)
{
	float r = (float)h * 0.5f;
	uint32_t bg = selected ? COL_BLUE : COL_PILL_BG;
	uint32_t fg = selected ? COL_WHITE : COL_BLUE;

	fb_round_rect((float)(cx - w / 2), (float)(cy - h / 2),
		      (float)w, (float)h, r, bg);
	fb_draw_text_centered(&font_btn, label, cx, cy, scale, fg);
}

static void fb_present(void)
{
	if (!g_fb.map || !g_fb.back)
		return;
	for (int y = 0; y < g_fb.height; y++) {
		uint8_t *row = g_fb.map + (size_t)y * g_fb.stride;
		const uint32_t *src = g_fb.back + (size_t)y * g_fb.width;
		if (g_fb.bpp == 4) {
			int ro = g_fb.r_off / 8;
			int go = g_fb.g_off / 8;
			int bo = g_fb.b_off / 8;
			for (int x = 0; x < g_fb.width; x++) {
				uint32_t p = src[x];
				uint8_t *d = row + x * 4;
				d[ro] = (p >> 16) & 0xff;
				d[go] = (p >> 8) & 0xff;
				d[bo] = p & 0xff;
			}
		} else if (g_fb.bpp == 3) {
			int ro = g_fb.r_off / 8;
			int go = g_fb.g_off / 8;
			int bo = g_fb.b_off / 8;
			for (int x = 0; x < g_fb.width; x++) {
				uint32_t p = src[x];
				uint8_t *d = row + x * 3;
				d[ro] = (p >> 16) & 0xff;
				d[go] = (p >> 8) & 0xff;
				d[bo] = p & 0xff;
			}
		}
	}
}

static int fb_init(void)
{
	struct fb_var_screeninfo vinfo;
	struct fb_fix_screeninfo finfo;

	g_fb.fd = open("/dev/fb0", O_RDWR);
	if (g_fb.fd < 0)
		return -1;
	if (ioctl(g_fb.fd, FBIOGET_FSCREENINFO, &finfo) != 0 ||
	    ioctl(g_fb.fd, FBIOGET_VSCREENINFO, &vinfo) != 0 ||
	    (vinfo.bits_per_pixel != 24 && vinfo.bits_per_pixel != 32)) {
		close(g_fb.fd);
		g_fb.fd = -1;
		return -1;
	}

	g_fb.width = (int)vinfo.xres;
	g_fb.height = (int)vinfo.yres;
	g_fb.stride = (int)finfo.line_length;
	g_fb.bpp = (int)vinfo.bits_per_pixel / 8;
	g_fb.r_off = (int)vinfo.red.offset;
	g_fb.g_off = (int)vinfo.green.offset;
	g_fb.b_off = (int)vinfo.blue.offset;
	g_fb.map_size = (size_t)finfo.smem_len;

	g_fb.map = mmap(NULL, g_fb.map_size, PROT_READ | PROT_WRITE,
			MAP_SHARED, g_fb.fd, 0);
	if (g_fb.map == MAP_FAILED) {
		g_fb.map = NULL;
		close(g_fb.fd);
		g_fb.fd = -1;
		return -1;
	}

	g_fb.back = calloc((size_t)g_fb.width * g_fb.height, sizeof(uint32_t));
	if (!g_fb.back) {
		munmap(g_fb.map, g_fb.map_size);
		g_fb.map = NULL;
		close(g_fb.fd);
		g_fb.fd = -1;
		return -1;
	}

	/* Scale UI proportionally for both 1080x1920 phone and 800x600 QEMU */
	int min_dim = g_fb.width < g_fb.height ? g_fb.width : g_fb.height;
	g_fb.scale = (float)min_dim / 600.0f;
	if (g_fb.scale < 0.75f) g_fb.scale = 0.75f;
	if (g_fb.scale > 2.2f) g_fb.scale = 2.2f;

	/* Silence fbcon text cursor & background boxes while GUI is active */
	g_fb.tty_fd = open("/dev/tty0", O_RDWR);
	if (g_fb.tty_fd >= 0)
		ioctl(g_fb.tty_fd, KDSETMODE, KD_GRAPHICS);

	return 0;
}

static void fb_cleanup(void)
{
	if (g_fb.tty_fd >= 0) {
		ioctl(g_fb.tty_fd, KDSETMODE, KD_TEXT);
		close(g_fb.tty_fd);
		g_fb.tty_fd = -1;
	}
	if (g_fb.map) {
		munmap(g_fb.map, g_fb.map_size);
		g_fb.map = NULL;
	}
	free(g_fb.back);
	g_fb.back = NULL;
	if (g_fb.fd >= 0) {
		close(g_fb.fd);
		g_fb.fd = -1;
	}
}

/* ---- Screens ---- */
static void render_wordmark(int cx, int cy, float logo_scale)
{
	int lw = (int)ceilf(LOGO_OHOS_W * logo_scale);
	int lh = (int)ceilf(LOGO_OHOS_H * logo_scale);
	int lx = cx - lw / 2;
	int ly = cy - lh / 2;

	fb_blit_alpha_scaled(logo_ohos_bitmap, LOGO_OHOS_W, LOGO_OHOS_H,
			     lx, ly, logo_scale, COL_TEXT_DARK);

	/* Iconic rounded blue bar beneath the 'O' */
	float bar_w = (float)LOGO_OHOS_BAR_W * logo_scale * 0.78f;
	float bar_h = 6.0f * logo_scale;
	if (bar_h < 4.0f) bar_h = 4.0f;
	float o_center = (float)lx + ((float)LOGO_OHOS_BAR_X +
			 (float)LOGO_OHOS_BAR_W * 0.5f) * logo_scale;
	float bar_y = (float)(ly + lh) + 7.0f * logo_scale;
	fb_round_rect(o_center - bar_w * 0.5f, bar_y, bar_w, bar_h,
		      bar_h * 0.5f, COL_BLUE);
}

static void render_main_screen(int sel)
{
	static const char *const items[4] = {
		"Update mode",
		"Factory reset",
		"Restart",
		"Power off",
	};
	int cx = g_fb.width / 2;
	int portrait = (g_fb.height >= g_fb.width);
	float s = g_fb.scale;
	float logo_s = portrait ? s * 0.92f : s * 0.95f;
	int btn_w = (int)((portrait ? 0.72f : 0.56f) * g_fb.width);
	int btn_h = (int)(52.0f * s);
	int gap = (int)(16.0f * s);
	int logo_y = (int)((portrait ? 0.30f : 0.24f) * g_fb.height);
	int hint_y = (int)((portrait ? 0.44f : 0.41f) * g_fb.height);
	int menu_y0 = (int)((portrait ? 0.55f : 0.52f) * g_fb.height);

	fb_clear(COL_BG);
	render_wordmark(cx, logo_y, logo_s);
	fb_draw_text_centered(&font_sub, "Volume up/down to navigate...",
			      cx, hint_y, s * 0.95f, COL_TEXT_MUTED);

	for (int i = 0; i < 4; i++) {
		int by = menu_y0 + i * (btn_h + gap);
		fb_draw_pill_button(cx, by, btn_w, btn_h, items[i], (i == sel), s * 0.90f);
	}

	fb_draw_text_centered(&font_sub,
			      "OpenHarmony 7.0  |  Mi Max 2 (oxygen)  |  Power to select",
			      cx, g_fb.height - (int)(26.0f * s),
			      s * 0.76f, COL_TEXT_FOOTER);
	fb_present();
}

static void render_update_screen(int sel, const char *toast)
{
	struct abi_summary abi;
	const char *misc = find_misc_device();
	struct ohos_update_message msg;
	struct ohos_updater_para para;
	char line[192], tmp[128];
	int cx = g_fb.width / 2;
	float s = g_fb.scale;
	int pad = (int)(24.0f * s);
	int card_w = (int)(g_fb.width * 0.86f);
	int card_x = cx - card_w / 2;
	int card_y = (int)(g_fb.height * 0.16f);
	int card_h = (int)(g_fb.height * 0.47f);
	int lh = (int)(24.0f * s);

	collect_abi_summary(&abi);
	fb_clear(COL_BG);
	fb_draw_text_centered(&font_btn, "Update mode", cx,
			      (int)(g_fb.height * 0.085f), s * 1.15f, COL_TEXT_DARK);
	fb_round_rect_border((float)card_x, (float)card_y,
			     (float)card_w, (float)card_h, 20.0f * s, 1.5f, COL_BORDER);

	int tx = card_x + pad;
	int ty = card_y + (int)(20.0f * s);
	snprintf(line, sizeof(line), "Kernel: Linux %s", abi.release);
	fb_draw_text(&font_sub, line, tx, ty, s * 0.88f, COL_TEXT_DARK); ty += lh;

	snprintf(line, sizeof(line), "TokenID: %s   Binder: %s (0x%llx)",
		 abi.tokenid[0] ? abi.tokenid : "none",
		 abi.binder_ok ? "OK" : "MISS",
		 (unsigned long long)abi.binder_features);
	fb_draw_text(&font_sub, line, tx, ty, s * 0.84f,
		     (abi.tokenid[0] && abi.binder_ok) ? COL_OK : COL_WARN);
	ty += lh;

	snprintf(line, sizeof(line), "hilog: %s   bbox: %s   hungtask: %s",
		 abi.hilog_ok ? "OK" : "MISS",
		 abi.bbox_ok ? "OK" : "MISS",
		 abi.hungtask_ok ? "OK" : "MISS");
	fb_draw_text(&font_sub, line, tx, ty, s * 0.84f, COL_OK);
	ty += (int)(lh * 1.3f);

	if (misc && read_misc(misc, &msg, &para) == 0) {
		snprintf(line, sizeof(line), "misc: %s", misc);
		fb_draw_text(&font_sub, line, tx, ty, s * 0.86f, COL_TEXT_DARK); ty += lh;

		safe_str_copy(tmp, sizeof(tmp), msg.command, sizeof(msg.command));
		snprintf(line, sizeof(line), "command: %s   stage: %s",
			 tmp[0] ? tmp : "<empty>",
			 msg.stage[0] ? msg.stage : "-");
		fb_draw_text(&font_sub, line, tx, ty, s * 0.84f, COL_BLUE); ty += lh;

		safe_str_copy(tmp, sizeof(tmp), msg.update, sizeof(msg.update));
		snprintf(line, sizeof(line), "update: %s", tmp[0] ? tmp : "<empty>");
		fb_draw_text(&font_sub, line, tx, ty, s * 0.80f, COL_TEXT_MUTED); ty += lh;

		safe_str_copy(tmp, sizeof(tmp), para.language, sizeof(para.language));
		snprintf(line, sizeof(line), "lang: %s   suffix: %s",
			 tmp[0] ? tmp : "-",
			 para.os_version_suffix[0] ? para.os_version_suffix : "-");
		fb_draw_text(&font_sub, line, tx, ty, s * 0.82f, COL_TEXT_MUTED);
	} else {
		fb_draw_text(&font_sub, "misc partition not found",
			     tx, ty, s * 0.86f, COL_WARN);
	}

	if (toast && toast[0]) {
		fb_draw_text_centered(&font_sub, toast, cx,
				      card_y + card_h - (int)(22.0f * s),
				      s * 0.84f, COL_OK);
	}

	static const char *const opts[3] = {
		"Clear misc command",
		"Write test boot_updater",
		"Back",
	};
	int btn_w = (int)(g_fb.width * 0.62f);
	int btn_h = (int)(46.0f * s);
	int gap = (int)(13.0f * s);
	int y0 = (int)(g_fb.height * 0.71f);
	for (int i = 0; i < 3; i++)
		fb_draw_pill_button(cx, y0 + i * (btn_h + gap),
				    btn_w, btn_h, opts[i], (i == sel), s * 0.86f);
	fb_present();
}

static void render_factory_screen(int sel)
{
	int cx = g_fb.width / 2;
	float s = g_fb.scale;
	int btn_w = (int)(g_fb.width * 0.58f);
	int btn_h = (int)(52.0f * s);
	int gap = (int)(16.0f * s);

	fb_clear(COL_BG);
	render_wordmark(cx, (int)(g_fb.height * 0.25f), s * 0.82f);
	fb_draw_text_centered(&font_btn, "Factory reset", cx,
			      (int)(g_fb.height * 0.42f), s * 1.05f, COL_TEXT_DARK);
	fb_draw_text_centered(&font_sub, "Clear OpenHarmony misc UpdateMessage?",
			      cx, (int)(g_fb.height * 0.49f), s * 0.90f, COL_TEXT_MUTED);
	fb_draw_pill_button(cx, (int)(g_fb.height * 0.62f),
			    btn_w, btn_h, "Cancel", (sel == 0), s * 0.90f);
	fb_draw_pill_button(cx, (int)(g_fb.height * 0.62f) + btn_h + gap,
			    btn_w, btn_h, "Confirm reset", (sel == 1), s * 0.90f);
	fb_present();
}

static void render_power_screen(const char *msg)
{
	int cx = g_fb.width / 2;
	fb_clear(COL_BG);
	render_wordmark(cx, g_fb.height / 2 - (int)(26.0f * g_fb.scale),
			g_fb.scale * 0.90f);
	fb_draw_text_centered(&font_sub, msg, cx,
			      g_fb.height / 2 + (int)(44.0f * g_fb.scale),
			      g_fb.scale * 0.95f, COL_TEXT_MUTED);
	fb_present();
}

/* ---- Input handling (evdev + serial keyboard) ---- */
enum ui_key {
	UI_KEY_NONE = 0,
	UI_KEY_UP,
	UI_KEY_DOWN,
	UI_KEY_SELECT,
	UI_KEY_NUM_1,
	UI_KEY_NUM_2,
	UI_KEY_NUM_3,
	UI_KEY_NUM_4,
	UI_KEY_SHELL,
};

static int open_input_devs(int *fds, int max_fds)
{
	DIR *d = opendir("/dev/input");
	struct dirent *de;
	int n = 0;

	if (!d)
		return 0;
	while ((de = readdir(d)) != NULL && n < max_fds) {
		if (strncmp(de->d_name, "event", 5) != 0)
			continue;
		char path[300];
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		int fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd >= 0)
			fds[n++] = fd;
	}
	closedir(d);
	return n;
}

static enum ui_key poll_key(int *in_fds, int in_count)
{
	struct pollfd pfds[18];
	int total = 0;

	if (!g_no_tty_kbd) {
		pfds[total].fd = STDIN_FILENO;
		pfds[total].events = POLLIN;
		total++;
	}
	for (int i = 0; i < in_count && total < 18; i++) {
		pfds[total].fd = in_fds[i];
		pfds[total].events = POLLIN;
		total++;
	}

	if (poll(pfds, (nfds_t)total, 500) <= 0)
		return UI_KEY_NONE;

	int idx = 0;
	if (!g_no_tty_kbd) {
		if (pfds[idx].revents & POLLIN) {
			unsigned char b;
			if (read(STDIN_FILENO, &b, 1) == 1) {
				if (b == 0x1b) {
					unsigned char seq[2];
					if (read(STDIN_FILENO, seq, 2) == 2 && seq[0] == '[') {
						if (seq[1] == 'A') return UI_KEY_UP;
						if (seq[1] == 'B') return UI_KEY_DOWN;
					}
				} else if (b == 'w' || b == 'W' || b == 'k') return UI_KEY_UP;
				else if (b == 's' || b == 'S' || b == 'j') return UI_KEY_DOWN;
				else if (b == '\r' || b == '\n' || b == ' ') return UI_KEY_SELECT;
				else if (b == '1') return UI_KEY_NUM_1;
				else if (b == '2') return UI_KEY_NUM_2;
				else if (b == '3') return UI_KEY_NUM_3;
				else if (b == '4') return UI_KEY_NUM_4;
				else if (b == 't' || b == 'T') return UI_KEY_SHELL;
			}
		}
		idx++;
	}

	for (; idx < total; idx++) {
		if (!(pfds[idx].revents & POLLIN))
			continue;
		struct input_event ev;
		while (read(pfds[idx].fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
			if (ev.type == EV_KEY && ev.value == 1) {
				if (ev.code == KEY_VOLUMEUP || ev.code == KEY_UP)
					return UI_KEY_UP;
				if (ev.code == KEY_VOLUMEDOWN || ev.code == KEY_DOWN)
					return UI_KEY_DOWN;
				if (ev.code == KEY_POWER || ev.code == KEY_ENTER)
					return UI_KEY_SELECT;
			}
		}
	}
	return UI_KEY_NONE;
}

/* ---- Built-in serial recovery shell ---- */
static void dump_file(const char *path)
{
	char buf[1024];
	int fd = open(path, O_RDONLY);
	ssize_t n;
	if (fd < 0) {
		printf("[ERR] %s: %s\n", path, strerror(errno));
		return;
	}
	while ((n = read(fd, buf, sizeof(buf))) > 0)
		fwrite(buf, 1, (size_t)n, stdout);
	close(fd);
}

static void show_dmesg(int max_lines)
{
	int sz = klogctl(10, NULL, 0);
	char *buf;
	int n, lines = 0;

	if (sz <= 0 || sz > 262144) sz = 65536;
	buf = malloc((size_t)sz + 1);
	if (!buf) return;
	n = klogctl(3, buf, sz);
	if (n < 0) { free(buf); return; }
	buf[n] = '\0';

	printf("\n--- Kernel dmesg (last %d lines) ---\n", max_lines);
	char *start = buf + n;
	while (start > buf && lines <= max_lines) {
		start--;
		if (*start == '\n') lines++;
	}
	if (*start == '\n') start++;
	fputs(start, stdout);
	if (n > 0 && buf[n - 1] != '\n') putchar('\n');
	free(buf);
}

static void list_dir(const char *path)
{
	DIR *d = opendir(path);
	struct dirent *de;
	if (!d) { printf("[ERR] %s: %s\n", path, strerror(errno)); return; }
	while ((de = readdir(d)) != NULL)
		printf("%s  ", de->d_name);
	putchar('\n');
	closedir(d);
}

static void run_shell(void)
{
	char line[256];
	printf("\nOpenHarmony 7.0 Recovery Shell (type 'help' or 'exit')\n");
	for (;;) {
		printf("ohos-recovery # ");
		fflush(stdout);
		if (!fgets(line, sizeof(line), stdin)) break;
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] == '\0') continue;
		if (strcmp(line, "exit") == 0 || strcmp(line, "quit") == 0) break;
		else if (strcmp(line, "help") == 0)
			printf("Commands: help, status, uname, ls [dir], cat <file>, "
			       "misc, clear-misc, parts, mounts, dmesg, tokenid, "
			       "reboot, poweroff, exit\n");
		else if (strcmp(line, "status") == 0) print_abi_status();
		else if (strcmp(line, "uname") == 0) {
			struct utsname u;
			if (uname(&u) == 0)
				printf("%s %s %s\n", u.sysname, u.release, u.machine);
		} else if (strcmp(line, "ls") == 0) list_dir("/");
		else if (strncmp(line, "ls ", 3) == 0) list_dir(line + 3);
		else if (strncmp(line, "cat ", 4) == 0) dump_file(line + 4);
		else if (strcmp(line, "misc") == 0) print_misc_status();
		else if (strcmp(line, "clear-misc") == 0) clear_misc_command();
		else if (strcmp(line, "parts") == 0) dump_file("/proc/partitions");
		else if (strcmp(line, "mounts") == 0) dump_file("/proc/mounts");
		else if (strcmp(line, "dmesg") == 0) show_dmesg(30);
		else if (strcmp(line, "tokenid") == 0) dump_file("/proc/self/tokenid");
		else if (strcmp(line, "reboot") == 0) { sync(); reboot(RB_AUTOBOOT); }
		else if (strcmp(line, "poweroff") == 0) { sync(); reboot(RB_POWER_OFF); }
		else printf("Unknown command: %s\n", line);
	}
}

static int run_autotest(void)
{
	const char *misc = find_misc_device();
	struct ohos_update_message msg;
	struct ohos_updater_para para;
	int rc = 0;

	printf("\n[AUTOTEST] OpenHarmony 7.0 Recovery UI & ABI verification\n");
	if (g_fb.map) {
		render_main_screen(0);
		printf("[OK]   Rendered Harmony-style pill UI on /dev/fb0 (%dx%d)\n",
		       g_fb.width, g_fb.height);
	}
	if (print_abi_status() != 0) rc = 1;
	print_misc_status();
	if (misc) {
		if (read_misc(misc, &msg, &para) == 0 &&
		    strcmp(msg.command, "boot_updater") == 0)
			printf("[OK]   Detected OpenHarmony command 'boot_updater'!\n");
		else {
			printf("[ERR]  Expected 'boot_updater' in %s\n", misc);
			rc = 1;
		}
		if (clear_misc_command() == 0 &&
		    read_misc(misc, &msg, &para) == 0 &&
		    msg.command[0] == '\0')
			printf("[OK]   Verified misc command cleared on %s!\n", misc);
		else {
			printf("[ERR]  Failed to verify cleared misc on %s\n", misc);
			rc = 1;
		}
	}
	printf("[AUTOTEST] Result: %s\n", rc == 0 ? "PASS" : "FAIL");
	fflush(stdout);
	fb_cleanup();
	sync();
	reboot(RB_POWER_OFF);
	for (;;) pause();
	return rc;
}

static void run_gui_loop(void)
{
	int in_fds[16];
	int in_count = open_input_devs(in_fds, 16);
	int screen = g_start_screen; /* 0=main, 1=update, 2=factory */
	int sel = 0;
	char toast[96] = { 0 };
	struct termios old_t, raw_t;
	int has_tty = (tcgetattr(STDIN_FILENO, &old_t) == 0);

	if (has_tty) {
		raw_t = old_t;
		raw_t.c_lflag &= ~(ICANON | ECHO);
		tcsetattr(STDIN_FILENO, TCSANOW, &raw_t);
	}

	print_abi_status();
	print_misc_status();

	for (;;) {
		if (screen == 0)
			render_main_screen(sel);
		else if (screen == 1)
			render_update_screen(sel, toast);
		else if (screen == 2)
			render_factory_screen(sel);

		enum ui_key k = poll_key(in_fds, in_count);
		if (k == UI_KEY_NONE)
			continue;

		if (k == UI_KEY_SHELL) {
			if (has_tty) tcsetattr(STDIN_FILENO, TCSANOW, &old_t);
			fb_cleanup();
			run_shell();
			fb_init();
			if (has_tty) tcsetattr(STDIN_FILENO, TCSANOW, &raw_t);
			continue;
		}

		if (screen == 0) {
			if (k == UI_KEY_UP) sel = (sel + 3) % 4;
			else if (k == UI_KEY_DOWN) sel = (sel + 1) % 4;
			else if (k == UI_KEY_NUM_1) { sel = 0; k = UI_KEY_SELECT; }
			else if (k == UI_KEY_NUM_2) { sel = 1; k = UI_KEY_SELECT; }
			else if (k == UI_KEY_NUM_3) { sel = 2; k = UI_KEY_SELECT; }
			else if (k == UI_KEY_NUM_4) { sel = 3; k = UI_KEY_SELECT; }

			if (k == UI_KEY_SELECT) {
				if (sel == 0) { screen = 1; sel = 0; toast[0] = '\0'; }
				else if (sel == 1) { screen = 2; sel = 0; }
				else if (sel == 2) {
					render_power_screen("Restarting...");
					sleep(1);
					fb_cleanup();
					sync();
					reboot(RB_AUTOBOOT);
				} else if (sel == 3) {
					render_power_screen("Powering off...");
					sleep(1);
					fb_cleanup();
					sync();
					reboot(RB_POWER_OFF);
					for (;;) pause();
				}
			}
		} else if (screen == 1) {
			if (k == UI_KEY_UP) sel = (sel + 2) % 3;
			else if (k == UI_KEY_DOWN) sel = (sel + 1) % 3;
			else if (k == UI_KEY_SELECT) {
				if (sel == 0) {
					if (clear_misc_command() == 0)
						snprintf(toast, sizeof(toast),
							 "misc command cleared");
					else
						snprintf(toast, sizeof(toast),
							 "Failed to clear misc");
				} else if (sel == 1) {
					if (write_test_misc_command() == 0)
						snprintf(toast, sizeof(toast),
							 "Wrote boot_updater to misc");
					else
						snprintf(toast, sizeof(toast),
							 "Failed to write misc");
				} else {
					screen = 0; sel = 0;
				}
			}
		} else if (screen == 2) {
			if (k == UI_KEY_UP || k == UI_KEY_DOWN) sel = !sel;
			else if (k == UI_KEY_SELECT) {
				if (sel == 1)
					clear_misc_command();
				screen = 0; sel = 1;
			}
		}
	}
}

static void run_cli_loop(void)
{
	char choice[32];
	print_abi_status();
	print_misc_status();
	for (;;) {
		printf("\n--- OpenHarmony 7.0 Recovery ---\n");
		printf("  1) Update mode (misc & ABI status)\n");
		printf("  2) Factory reset (clear misc)\n");
		printf("  3) Restart\n");
		printf("  4) Power off\n");
		printf("  5) Built-in Recovery Shell\n");
		printf("Select [1-5]: ");
		fflush(stdout);
		if (!fgets(choice, sizeof(choice), stdin)) break;
		switch (choice[0]) {
		case '1': print_abi_status(); print_misc_status(); break;
		case '2': clear_misc_command(); break;
		case '3': sync(); reboot(RB_AUTOBOOT); break;
		case '4': sync(); reboot(RB_POWER_OFF); for (;;) pause();
		case '5': run_shell(); break;
		default: printf("Invalid selection.\n"); break;
		}
	}
}

int main(void)
{
	mount_early_fs();
	parse_cmdline();
	fb_init();

	printf("\n====================================================\n");
	printf("  OpenHarmony 7.0 Recovery (Mi Max 2 / oxygen)\n");
	printf("====================================================\n");

	if (g_autotest)
		return run_autotest();
	if (g_fb.map)
		run_gui_loop();
	else
		run_cli_loop();
	fb_cleanup();
	return 0;
}
