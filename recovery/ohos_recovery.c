/*
 * Minimal OpenHarmony 7.0-compatible Recovery / Updater (ohos_recovery)
 * Target: Xiaomi Mi Max 2 (oxygen / MSM8953) & QEMU ARM64 verification
 *
 * Misc partition layout matches OpenHarmony-7.0-Release:
 *   base/update/updater/interfaces/kits/include/misc_info/misc_info.h
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/reboot.h>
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
#include <unistd.h>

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

static char g_misc_path[256] = { 0 };
static int g_autotest = 0;

/* ---- Minimal helpers ---- */
static void safe_str_print(const char *label, const char *s, size_t max_len)
{
	char tmp[MAX_UPDATE_SIZE + 1];
	size_t n = 0;

	if (max_len > MAX_UPDATE_SIZE)
		max_len = MAX_UPDATE_SIZE;
	while (n < max_len && s[n] != '\0') {
		unsigned char c = (unsigned char)s[n];
		tmp[n] = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
		n++;
	}
	tmp[n] = '\0';
	printf("  %-18s: %s\n", label, n ? tmp : "<empty>");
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
		if (strncmp(tok, "ohos.misc=", 10) == 0) {
			snprintf(g_misc_path, sizeof(g_misc_path), "%s", tok + 10);
		} else if (strcmp(tok, "ohos.recovery.autotest=1") == 0) {
			g_autotest = 1;
		}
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

static void fb_draw_banner(void)
{
	struct fb_var_screeninfo vinfo;
	struct fb_fix_screeninfo finfo;
	int fd = open("/dev/fb0", O_RDWR);
	size_t sz;
	uint8_t *fb;

	if (fd < 0)
		return;
	if (ioctl(fd, FBIOGET_FSCREENINFO, &finfo) == 0 &&
	    ioctl(fd, FBIOGET_VSCREENINFO, &vinfo) == 0 &&
	    finfo.smem_len > 0) {
		sz = finfo.smem_len;
		fb = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (fb != MAP_FAILED) {
			/* Dark blue recovery background with bright top accent bar */
			uint32_t bpp = vinfo.bits_per_pixel / 8;
			uint32_t bar_h = vinfo.yres / 16;
			if (bpp == 4 || bpp == 3) {
				for (uint32_t y = 0; y < vinfo.yres; y++) {
					uint8_t r = (y < bar_h) ? 0x0a : 0x10;
					uint8_t g = (y < bar_h) ? 0x59 : 0x16;
					uint8_t b = (y < bar_h) ? 0xf7 : 0x24;
					uint8_t *row = fb + (size_t)y * finfo.line_length;
					for (uint32_t x = 0; x < vinfo.xres; x++) {
						row[x * bpp + 0] = b;
						row[x * bpp + 1] = g;
						row[x * bpp + 2] = r;
						if (bpp == 4)
							row[x * bpp + 3] = 0xff;
					}
				}
			} else {
				memset(fb, 0x12, sz);
			}
			munmap(fb, sz);
		}
	}
	close(fd);
}

static const char *find_misc_device(void)
{
	static const char *const candidates[] = {
		"/dev/block/by-name/misc",
		"/dev/disk/by-partlabel/misc",
		"/dev/vda",
		"/dev/mmcblk0p20", /* common fallback; prefer by-name */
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
	/* UpdaterPara lives at 1 MiB offset; optional if smaller file */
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

static void show_misc_status(void)
{
	const char *path = find_misc_device();
	struct ohos_update_message msg;
	struct ohos_updater_para para;
	int rc;

	printf("\n--- OpenHarmony 7.0 misc Partition ---\n");
	if (!path) {
		printf("[WARN] No misc partition/device found (pass ohos.misc=/dev/...)\n");
		return;
	}
	printf("  %-18s: %s\n", "Device", path);
	rc = read_misc(path, &msg, &para);
	if (rc < 0) {
		printf("[ERR]  Failed to read %s: %s\n", path, strerror(-rc));
		return;
	}
	safe_str_print("command", msg.command, sizeof(msg.command));
	safe_str_print("status", msg.status, sizeof(msg.status));
	safe_str_print("update", msg.update, sizeof(msg.update));
	safe_str_print("stage", msg.stage, sizeof(msg.stage));
	safe_str_print("faultinfo", msg.faultinfo, sizeof(msg.faultinfo));
	safe_str_print("para.language", para.language, sizeof(para.language));
	safe_str_print("para.osVerSuffix", para.os_version_suffix,
		       sizeof(para.os_version_suffix));
}

static int clear_misc_command(void)
{
	const char *path = find_misc_device();
	struct ohos_update_message empty;
	int rc;

	if (!path) {
		printf("[ERR]  No misc device available.\n");
		return -ENOENT;
	}
	memset(&empty, 0, sizeof(empty));
	rc = write_misc_msg(path, &empty);
	if (rc < 0) {
		printf("[ERR]  Clear misc failed: %s\n", strerror(-rc));
		return rc;
	}
	printf("[OK]   Cleared UpdateMessage (%zu bytes) on %s\n",
	       sizeof(empty), path);
	return 0;
}

static int write_test_misc_command(void)
{
	const char *path = find_misc_device();
	struct ohos_update_message msg;
	int rc;

	if (!path) {
		printf("[ERR]  No misc device available.\n");
		return -ENOENT;
	}
	memset(&msg, 0, sizeof(msg));
	snprintf(msg.command, sizeof(msg.command), "boot_updater");
	snprintf(msg.status, sizeof(msg.status), "recovery_menu");
	snprintf(msg.update, sizeof(msg.update), "--sdcard_update");
	snprintf(msg.stage, sizeof(msg.stage), "0/1");
	rc = write_misc_msg(path, &msg);
	if (rc < 0) {
		printf("[ERR]  Write misc failed: %s\n", strerror(-rc));
		return rc;
	}
	printf("[OK]   Wrote boot_updater message to %s\n", path);
	return 0;
}

static void check_dev(const char *path)
{
	struct stat st;
	if (stat(path, &st) == 0)
		printf("  [OK]   %-28s (rdev=%u:%u)\n", path,
		       (unsigned)((st.st_rdev >> 8) & 0xff),
		       (unsigned)(st.st_rdev & 0xff));
	else
		printf("  [MISS] %-28s (%s)\n", path, strerror(errno));
}

static int show_abi_status(void)
{
	struct utsname uts;
	char buf[4096];
	int fd, ok = 1;

	printf("\n--- OpenHarmony 7.0 Kernel & ABI Status ---\n");
	if (uname(&uts) == 0)
		printf("  Kernel: %s %s %s\n", uts.sysname, uts.release, uts.machine);

	if (read_file_str("/proc/self/tokenid", buf, sizeof(buf)) > 0)
		printf("  [OK]   /proc/self/tokenid           = %s\n", buf);
	else {
		printf("  [MISS] /proc/self/tokenid\n");
		ok = 0;
	}

	if (read_file_str("/proc/devices", buf, sizeof(buf)) > 0) {
		if (strstr(buf, " hilog"))
			printf("  [OK]   chrdev 'hilog' registered\n");
		else {
			printf("  [MISS] chrdev 'hilog'\n");
			ok = 0;
		}
		if (strstr(buf, " bbox"))
			printf("  [OK]   chrdev 'bbox' (hievent) registered\n");
		else {
			printf("  [MISS] chrdev 'bbox'\n");
			ok = 0;
		}
	}

	check_dev("/dev/access_token_id");
	check_dev("/dev/bbox");
	check_dev("/dev/binderfs/binder");
	check_dev("/dev/binderfs/hwbinder");
	check_dev("/dev/binderfs/vndbinder");
	check_dev("/sys/kernel/hungtask/enable");

	fd = open("/dev/binderfs/binder", O_RDWR | O_CLOEXEC);
	if (fd >= 0) {
		struct binder_feature_set fs = { 0 };
		if (ioctl(fd, BINDER_FEATURE_SET, &fs) == 0)
			printf("  [OK]   BINDER_FEATURE_SET           = 0x%llx "
			       "(ACCESS_TOKENID=%d, SENDER_INFO=%d)\n",
			       (unsigned long long)fs.feature_set,
			       (int)(fs.feature_set & 1),
			       (int)((fs.feature_set >> 2) & 1));
		else {
			printf("  [MISS] BINDER_FEATURE_SET: %s\n", strerror(errno));
			ok = 0;
		}
		close(fd);
	} else {
		printf("  [MISS] open /dev/binderfs/binder: %s\n", strerror(errno));
		ok = 0;
	}
	return ok ? 0 : -1;
}

static void dump_file(const char *path)
{
	char buf[1024];
	int fd = open(path, O_RDONLY);
	ssize_t n;

	if (fd < 0) {
		printf("[ERR]  %s: %s\n", path, strerror(errno));
		return;
	}
	while ((n = read(fd, buf, sizeof(buf))) > 0)
		fwrite(buf, 1, (size_t)n, stdout);
	close(fd);
}

static void show_dmesg(int max_lines)
{
	int sz = klogctl(10 /* SYSLOG_ACTION_SIZE_BUFFER */, NULL, 0);
	char *buf;
	int n, lines = 0;

	if (sz <= 0 || sz > 262144)
		sz = 65536;
	buf = malloc((size_t)sz + 1);
	if (!buf) {
		printf("[ERR]  Out of memory reading klog\n");
		return;
	}
	n = klogctl(3 /* SYSLOG_ACTION_READ_ALL */, buf, sz);
	if (n < 0) {
		printf("[ERR]  klogctl: %s\n", strerror(errno));
		free(buf);
		return;
	}
	buf[n] = '\0';

	printf("\n--- Kernel dmesg (last %d lines) ---\n", max_lines);
	char *start = buf + n;
	while (start > buf && lines <= max_lines) {
		start--;
		if (*start == '\n')
			lines++;
	}
	if (*start == '\n')
		start++;
	fputs(start, stdout);
	if (n > 0 && buf[n - 1] != '\n')
		putchar('\n');
	free(buf);
}

static void list_dir(const char *path)
{
	DIR *d = opendir(path);
	struct dirent *de;

	if (!d) {
		printf("[ERR]  %s: %s\n", path, strerror(errno));
		return;
	}
	while ((de = readdir(d)) != NULL)
		printf("%s  ", de->d_name);
	putchar('\n');
	closedir(d);
}

static void run_shell(void)
{
	char line[256];

	printf("\nEntering built-in recovery shell. Type 'help' or 'exit'.\n");
	for (;;) {
		printf("ohos-recovery # ");
		fflush(stdout);
		if (!fgets(line, sizeof(line), stdin))
			break;
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] == '\0')
			continue;

		if (strcmp(line, "exit") == 0 || strcmp(line, "quit") == 0) {
			break;
		} else if (strcmp(line, "help") == 0) {
			printf("Commands: help, status, uname, ls [dir], cat <file>, "
			       "misc, clear-misc, parts, mounts, dmesg, df [path], "
			       "tokenid, mount <src> <dst> <fs>, umount <dst>, "
			       "reboot, poweroff, exit\n");
		} else if (strcmp(line, "status") == 0) {
			show_abi_status();
		} else if (strcmp(line, "uname") == 0) {
			struct utsname u;
			if (uname(&u) == 0)
				printf("%s %s %s %s\n", u.sysname, u.release,
				       u.version, u.machine);
		} else if (strcmp(line, "ls") == 0) {
			list_dir("/");
		} else if (strncmp(line, "ls ", 3) == 0) {
			list_dir(line + 3);
		} else if (strncmp(line, "cat ", 4) == 0) {
			dump_file(line + 4);
		} else if (strcmp(line, "misc") == 0) {
			show_misc_status();
		} else if (strcmp(line, "clear-misc") == 0) {
			clear_misc_command();
		} else if (strcmp(line, "parts") == 0) {
			dump_file("/proc/partitions");
		} else if (strcmp(line, "mounts") == 0) {
			dump_file("/proc/mounts");
		} else if (strcmp(line, "dmesg") == 0) {
			show_dmesg(30);
		} else if (strcmp(line, "tokenid") == 0) {
			dump_file("/proc/self/tokenid");
		} else if (strncmp(line, "df", 2) == 0) {
			const char *p = (line[2] == ' ' && line[3]) ? line + 3 : "/";
			struct statvfs s;
			if (statvfs(p, &s) == 0) {
				unsigned long long tot = (unsigned long long)s.f_blocks * s.f_frsize;
				unsigned long long avail = (unsigned long long)s.f_bavail * s.f_frsize;
				printf("%s: total=%llu KB avail=%llu KB\n",
				       p, tot / 1024, avail / 1024);
			} else {
				printf("[ERR]  df %s: %s\n", p, strerror(errno));
			}
		} else if (strncmp(line, "mount ", 6) == 0) {
			char src[128], dst[128], fs[64];
			if (sscanf(line + 6, "%127s %127s %63s", src, dst, fs) == 3) {
				mkdir(dst, 0755);
				if (mount(src, dst, fs, 0, NULL) == 0)
					printf("[OK]   mounted %s -> %s (%s)\n", src, dst, fs);
				else
					printf("[ERR]  mount: %s\n", strerror(errno));
			} else {
				printf("Usage: mount <src> <dst> <fstype>\n");
			}
		} else if (strncmp(line, "umount ", 7) == 0) {
			if (umount(line + 7) == 0)
				printf("[OK]   unmounted %s\n", line + 7);
			else
				printf("[ERR]  umount: %s\n", strerror(errno));
		} else if (strcmp(line, "reboot") == 0) {
			sync();
			reboot(RB_AUTOBOOT);
		} else if (strcmp(line, "poweroff") == 0) {
			sync();
			reboot(RB_POWER_OFF);
		} else {
			printf("Unknown command: %s (type 'help')\n", line);
		}
	}
}

static void print_header(void)
{
	printf("\n");
	printf("========================================================\n");
	printf("  OpenHarmony 7.0 Mini Recovery (ohos_recovery)\n");
	printf("  Device : Xiaomi Mi Max 2 (oxygen / MSM8953)\n");
	printf("  Layout : OHOS 7.0 update_updater misc_info.h (1120 B)\n");
	printf("========================================================\n");
}

static int run_autotest(void)
{
	const char *misc = find_misc_device();
	struct ohos_update_message msg;
	struct ohos_updater_para para;
	int rc = 0;

	printf("\n[AUTOTEST] Starting OpenHarmony 7.0 recovery verification\n");
	if (show_abi_status() != 0)
		rc = 1;

	show_misc_status();
	if (misc) {
		if (read_misc(misc, &msg, &para) == 0 &&
		    strcmp(msg.command, "boot_updater") == 0) {
			printf("[OK]   Detected OpenHarmony command 'boot_updater'!\n");
		} else {
			printf("[ERR]  Expected 'boot_updater' command in %s\n", misc);
			rc = 1;
		}
		if (clear_misc_command() == 0 &&
		    read_misc(misc, &msg, &para) == 0 &&
		    msg.command[0] == '\0') {
			printf("[OK]   Verified misc command cleared on %s!\n", misc);
		} else {
			printf("[ERR]  Failed to verify cleared misc on %s\n", misc);
			rc = 1;
		}
	} else {
		printf("[WARN] No misc device attached in autotest\n");
	}

	show_dmesg(8);
	printf("\n[AUTOTEST] Result: %s\n", rc == 0 ? "PASS" : "FAIL");
	fflush(stdout);
	sync();
	reboot(RB_POWER_OFF);
	for (;;)
		pause();
	return rc;
}

int main(void)
{
	char choice[32];

	mount_early_fs();
	parse_cmdline();
	fb_draw_banner();
	print_header();

	if (g_autotest)
		return run_autotest();

	show_abi_status();
	show_misc_status();

	for (;;) {
		printf("\n--- Recovery Menu ---\n");
		printf("  1) OpenHarmony 7.0 Kernel & ABI Status\n");
		printf("  2) Read misc Partition (UpdateMessage)\n");
		printf("  3) Clear misc Boot Command (Normal Boot)\n");
		printf("  4) Write Test 'boot_updater' to misc\n");
		printf("  5) Show Partitions & Mounts\n");
		printf("  6) View Kernel dmesg (last 30 lines)\n");
		printf("  7) Built-in Recovery Shell\n");
		printf("  8) Reboot System\n");
		printf("  9) Power Off\n");
		printf("Select [1-9]: ");
		fflush(stdout);

		if (!fgets(choice, sizeof(choice), stdin))
			break;

		switch (choice[0]) {
		case '1': show_abi_status(); break;
		case '2': show_misc_status(); break;
		case '3': clear_misc_command(); break;
		case '4': write_test_misc_command(); break;
		case '5':
			printf("\n--- /proc/partitions ---\n");
			dump_file("/proc/partitions");
			printf("\n--- /proc/mounts ---\n");
			dump_file("/proc/mounts");
			break;
		case '6': show_dmesg(30); break;
		case '7': run_shell(); break;
		case '8':
			printf("Rebooting...\n");
			fflush(stdout);
			sync();
			reboot(RB_AUTOBOOT);
			break;
		case '9':
			printf("Powering off...\n");
			fflush(stdout);
			sync();
			reboot(RB_POWER_OFF);
			for (;;)
				pause();
		default:
			printf("Invalid selection.\n");
			break;
		}
	}
	return 0;
}
