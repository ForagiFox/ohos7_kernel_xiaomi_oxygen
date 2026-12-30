/*
 * Minimal static PID-1 pre-init wrapper for Oniro v7.0.7 / OpenHarmony 7.0
 * on Xiaomi Mi Max 2 (oxygen / MSM8953).
 *
 * 1. Waits in sysfs for mmcblk0p65 (/usr) & mmcblk0p64 (/vendor) before
 *    execve("/bin/init_early") so init_early's one-shot ueventd coldboot
 *    never misses eMMC partitions (~20ms race observed on real hardware).
 * 2. Spawns a lightweight background /dev/kmsg logger to ohos_boot.log
 *    (microSD mmcblk1p1 vfat/ext4 first, fallback cache mmcblk0p63 ext4/f2fs).
 * 3. Spawns a post-switch_root helper that mounts binderfs at /dev/binderfs
 *    and creates /dev/{binder,hwbinder,vndbinder} symlinks (required because
 *    CONFIG_ANDROID_BINDERFS=y doesn't auto-create /dev/binder, which caused
 *    samgr "JoinWorkThread error" -> critical crash -> StopAllServices -> sysrq).
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define MAX_LOG_BYTES (4 * 1024 * 1024)
#define LOG_MNT       "/.oxygen_log"
#define LOG_NODE      "/.oxygen_log_dev"
#define KMSG_NODE     "/.oxygen_kmsg"

static int open_kmsg(int flags)
{
    int fd = open("/dev/kmsg", flags);
    if (fd >= 0) {
        return fd;
    }
    /* Inside initramfs before devtmpfs/ueventd, /dev/kmsg (char 1:11) may not exist yet. */
    (void)unlink(KMSG_NODE);
    if (mknod(KMSG_NODE, S_IFCHR | 0600, makedev(1, 11)) == 0) {
        fd = open(KMSG_NODE, flags);
        (void)unlink(KMSG_NODE);
    }
    return fd;
}

static void klog(const char *msg)
{
    int fd = open_kmsg(O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = write(fd, msg, strlen(msg));
        (void)n;
        close(fd);
    }
}

static int parse_sysfs_dev(const char *part, dev_t *out)
{
    char path[128];
    char buf[64];
    int n = snprintf(path, sizeof(path), "/sys/class/block/%s/dev", part);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return -1;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    ssize_t r = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (r <= 0) {
        return -1;
    }
    buf[r] = '\0';
    unsigned int maj = 0, min = 0;
    if (sscanf(buf, "%u:%u", &maj, &min) != 2) {
        return -1;
    }
    *out = makedev(maj, min);
    return 0;
}

static int try_open_log_on_part(const char *part, const char *const *fstypes,
                                const char *rel_name, const char **used_fs)
{
    dev_t dev;
    char msg[192];

    if (parse_sysfs_dev(part, &dev) != 0) {
        snprintf(msg, sizeof(msg),
                 "<4>[oxygen_preinit] log: %s missing in /sys/class/block (errno=%d)\n",
                 part, errno);
        klog(msg);
        return -1;
    }
    (void)unlink(LOG_NODE);
    if (mknod(LOG_NODE, S_IFBLK | 0600, dev) != 0) {
        snprintf(msg, sizeof(msg),
                 "<4>[oxygen_preinit] log: mknod(%s) failed errno=%d\n", part, errno);
        klog(msg);
        return -1;
    }
    (void)mkdir(LOG_MNT, 0755);

    int mounted = 0;
    for (int i = 0; fstypes[i] != NULL; i++) {
        const char *opts = (strcmp(fstypes[i], "vfat") == 0)
                           ? "codepage=437,iocharset=iso8859-1" : NULL;
        if (mount(LOG_NODE, LOG_MNT, fstypes[i], MS_NOATIME, opts) == 0) {
            mounted = 1;
            if (used_fs) {
                *used_fs = fstypes[i];
            }
            break;
        }
        snprintf(msg, sizeof(msg),
                 "<4>[oxygen_preinit] log: mount %s as %s failed errno=%d\n",
                 part, fstypes[i], errno);
        klog(msg);
    }
    (void)unlink(LOG_NODE);
    if (!mounted) {
        return -1;
    }

    char log_path[128];
    int n = snprintf(log_path, sizeof(log_path), "%s/%s", LOG_MNT, rel_name);
    if (n <= 0 || (size_t)n >= sizeof(log_path)) {
        (void)umount2(LOG_MNT, MNT_DETACH);
        return -1;
    }

    char prev_path[128];
    if (snprintf(prev_path, sizeof(prev_path), "%s/%s.prev", LOG_MNT, rel_name) < (int)sizeof(prev_path)) {
        (void)rename(log_path, prev_path);
    }

    int log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (log_fd >= 0) {
        const char *hdr = "=== ohos7-oxygen persistent boot log ===\n";
        ssize_t w = write(log_fd, hdr, strlen(hdr));
        (void)w;
        (void)fsync(log_fd);
    } else {
        snprintf(msg, sizeof(msg),
                 "<4>[oxygen_preinit] log: open %s failed errno=%d\n", log_path, errno);
        klog(msg);
    }

    /* Detach mountpoint so init_early's switch_root stays clean; inode stays writable. */
    (void)umount2(LOG_MNT, MNT_DETACH);
    (void)rmdir(LOG_MNT);
    return log_fd;
}

static void start_kmsg_logger(void)
{
    static const char *const sd_fs[]    = { "vfat", "ext4", NULL };
    static const char *const cache_fs[] = { "ext4", "f2fs", NULL };
    const char *used_fs = NULL;
    const char *used_part = NULL;

    /* Give microSD (mmcblk1p1) a short extra moment if it hasn't registered yet. */
    for (int i = 0; i < 8; i++) {
        struct stat st;
        if (stat("/sys/class/block/mmcblk1p1", &st) == 0) {
            break;
        }
        usleep(250000);
    }

    int log_fd = -1;
    /* Primary: microSD (mmcblk1p1, verified vfat -> /sdcard1/ohos_boot.log in TWRP). */
    log_fd = try_open_log_on_part("mmcblk1p1", sd_fs, "ohos_boot.log", &used_fs);
    if (log_fd >= 0) {
        used_part = "mmcblk1p1";
    } else {
        /* Fallback: cache (mmcblk0p63, ext4/f2fs). */
        log_fd = try_open_log_on_part("mmcblk0p63", cache_fs, "ohos_boot.log", &used_fs);
        if (log_fd >= 0) {
            used_part = "mmcblk0p63";
        }
    }

    if (log_fd < 0) {
        klog("<4>[oxygen_preinit] persistent log unavailable (sd/cache mount failed)\n");
        return;
    }

    int kmsg_fd = open_kmsg(O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (kmsg_fd < 0) {
        close(log_fd);
        klog("<4>[oxygen_preinit] failed to open /dev/kmsg (1:11) for logging\n");
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(kmsg_fd);
        close(log_fd);
        klog("<4>[oxygen_preinit] fork logger failed\n");
        return;
    }

    if (pid > 0) {
        close(kmsg_fd);
        close(log_fd);
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "<6>[oxygen_preinit] logging /dev/kmsg -> %s (%s):ohos_boot.log (pid=%d)\n",
                 used_part, used_fs ? used_fs : "?", (int)pid);
        klog(msg);
        return;
    }

    (void)setsid();
    if (chdir("/") != 0) {
        /* ignore */
    }
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        (void)dup2(devnull, 0);
        (void)dup2(devnull, 1);
        (void)dup2(devnull, 2);
        if (devnull > 2) {
            close(devnull);
        }
    }

    size_t total = 0;
    int dirty = 0;
    char buf[8192];
    struct pollfd pfd = { .fd = kmsg_fd, .events = POLLIN, .revents = 0 };

    while (total < MAX_LOG_BYTES) {
        int r = poll(&pfd, 1, 500);
        if (r > 0 && (pfd.revents & POLLIN)) {
            for (;;) {
                ssize_t n = read(kmsg_fd, buf, sizeof(buf));
                if (n < 0) {
                    if (errno == EPIPE || errno == EINTR) {
                        continue;
                    }
                    break;
                }
                if (n == 0) {
                    break;
                }
                ssize_t off = 0;
                while (off < n) {
                    ssize_t w = write(log_fd, buf + off, (size_t)(n - off));
                    if (w <= 0) {
                        goto out;
                    }
                    off += w;
                }
                total += (size_t)n;
                dirty = 1;
                if (total >= MAX_LOG_BYTES) {
                    break;
                }
            }
            if (dirty) {
                (void)fsync(log_fd);
                dirty = 0;
            }
        } else if (dirty) {
            (void)fsync(log_fd);
            dirty = 0;
        }
    }

out:
    (void)fsync(log_fd);
    close(kmsg_fd);
    close(log_fd);
    _exit(0);
}

static int path_is_mounted(const char *target)
{
    FILE *f = fopen("/proc/mounts", "re");
    if (!f) {
        return 0;
    }
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        char dev[128], mnt[128];
        if (sscanf(line, "%127s %127s", dev, mnt) == 2 && strcmp(mnt, target) == 0) {
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

static void try_mount_data(void)
{
    if (path_is_mounted("/data")) {
        return;
    }
    dev_t dev;
    const char *part = NULL;
    if (parse_sysfs_dev("mmcblk0p66", &dev) == 0) {
        part = "mmcblk0p66";
    } else if (parse_sysfs_dev("vdc", &dev) == 0) {
        part = "vdc";
    } else {
        return;
    }
    const char *node = "/dev/block/oxygen_data_dev";
    (void)mkdir("/dev/block", 0755);
    (void)unlink(node);
    if (mknod(node, S_IFBLK | 0600, dev) != 0) {
        return;
    }
    (void)mkdir("/data", 0771);
    const char *fstypes[] = { "ext4", "f2fs", NULL };
    for (int i = 0; fstypes[i] != NULL; i++) {
        const char *opts = (strcmp(fstypes[i], "ext4") == 0)
                           ? "discard,noatime,nosuid,nodev" : "noatime,nosuid,nodev";
        if (mount(node, "/data", fstypes[i], 0, opts) == 0) {
            char msg[160];
            snprintf(msg, sizeof(msg),
                     "<6>[oxygen_preinit] mounted /dev/block/%s -> /data (%s, no quota)\n",
                     part, fstypes[i]);
            klog(msg);
            break;
        }
    }
    (void)unlink(node);
}

static void start_binderfs_helper(void)
{
    pid_t pid = fork();
    if (pid != 0) {
        return;
    }

    (void)setsid();
    if (chdir("/") != 0) {
        /* ignore */
    }

    int did_data = 0;
    /* Wait until init_early mounts /dev tmpfs & creates /dev/pts (after switch_root). */
    for (int i = 0; i < 120; i++) {
        struct stat st;
        if (stat("/dev/pts", &st) == 0) {
            if (stat("/dev/binder", &st) != 0) {
                (void)mkdir("/dev/binderfs", 0755);
                if (mount("binder", "/dev/binderfs", "binder", 0, NULL) == 0) {
                    if (symlink("/dev/binderfs/binder", "/dev/binder") != 0) { /* ignore */ }
                    if (symlink("/dev/binderfs/hwbinder", "/dev/hwbinder") != 0) { /* ignore */ }
                    if (symlink("/dev/binderfs/vndbinder", "/dev/vndbinder") != 0) { /* ignore */ }
                    (void)chmod("/dev/binderfs/binder", 0666);
                    (void)chmod("/dev/binderfs/hwbinder", 0666);
                    (void)chmod("/dev/binderfs/vndbinder", 0666);
                    klog("<6>[oxygen_preinit] mounted binderfs & linked /dev/{binder,hwbinder,vndbinder}\n");
                }
            }
            if (!did_data) {
                try_mount_data();
                if (path_is_mounted("/data")) {
                    did_data = 1;
                }
            }
            if (stat("/dev/graphics/fb0", &st) != 0 && stat("/dev/fb0", &st) == 0) {
                (void)mkdir("/dev/graphics", 0755);
                if (symlink("/dev/fb0", "/dev/graphics/fb0") != 0) { /* ignore */ }
            }
            if (stat("/dev/access_token_id", &st) == 0) {
                (void)chmod("/dev/access_token_id", 0666);
            }
            if (stat("/dev/ashmem", &st) == 0) {
                (void)chmod("/dev/ashmem", 0666);
            }
            if (stat("/dev/binder", &st) == 0 && did_data) {
                break;
            }
        }
        usleep(100000);
    }
    _exit(0);
}

int main(int argc, char **argv, char **envp)
{
    (void)argc;
    (void)argv;

    int mounted_sys = (mount("sysfs", "/sys", "sysfs", 0, NULL) == 0);
    int found = 0;

    for (int i = 0; i < 40; i++) {
        struct stat a, b;
        if (stat("/sys/class/block/mmcblk0p65", &a) == 0 &&
            stat("/sys/class/block/mmcblk0p64", &b) == 0) {
            klog("<6>[oxygen_preinit] mmcblk0p65 & mmcblk0p64 ready\n");
            found = 1;
            break;
        }
        if (stat("/sys/class/block/vda", &a) == 0 &&
            stat("/sys/class/block/vdb", &b) == 0) {
            klog("<6>[oxygen_preinit] vda & vdb ready\n");
            found = 1;
            break;
        }
        usleep(250000);
    }

    if (!found) {
        klog("<4>[oxygen_preinit] timeout waiting for block devices, continuing\n");
    }

    /* Give remaining partitions (mmcblk0p43/p63/p66, mmcblk1p1) a moment to register. */
    usleep(250000);

    start_kmsg_logger();

    if (mounted_sys) {
        (void)umount("/sys");
    }

    start_binderfs_helper();

    char *new_argv[] = { "/init", NULL };
    execve("/bin/init_early", new_argv, envp);
    klog("<3>[oxygen_preinit] execve(/bin/init_early) failed\n");
    return 1;
}
