/*
 * Minimal static PID-1 pre-init wrapper for Oniro v7.0.7 / OpenHarmony 7.0
 * on Xiaomi Mi Max 2 (oxygen / MSM8953).
 *
 * 1. Waits in sysfs for mmcblk0p65 (/usr) & mmcblk0p64 (/vendor) before
 *    execve("/bin/init_early") so init_early's one-shot ueventd coldboot
 *    never misses eMMC partitions (~20ms race observed on real hardware).
 * 2. Spawns a tiny background /dev/kmsg logger that writes boot + OpenHarmony
 *    init logs to ohos_boot.log on cache (mmcblk0p63, ext4/f2fs) with a
 *    fallback to microSD (mmcblk1p1, vfat/ext4), so logs survive hangs and
 *    panics without relying on TWRP's different kernel/ramoops.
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
    if (parse_sysfs_dev(part, &dev) != 0) {
        return -1;
    }
    (void)unlink(LOG_NODE);
    if (mknod(LOG_NODE, S_IFBLK | 0600, dev) != 0) {
        return -1;
    }
    (void)mkdir(LOG_MNT, 0755);

    int mounted = 0;
    for (int i = 0; fstypes[i] != NULL; i++) {
        if (mount(LOG_NODE, LOG_MNT, fstypes[i], MS_NOATIME, NULL) == 0) {
            mounted = 1;
            if (used_fs) {
                *used_fs = fstypes[i];
            }
            break;
        }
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

    /* Rotate previous log to .prev so the last failed boot stays readable. */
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
    }

    /* Detach mountpoint so init_early's switch_root stays completely clean;
     * the kernel keeps the inode writable while the logger holds log_fd. */
    (void)umount2(LOG_MNT, MNT_DETACH);
    (void)rmdir(LOG_MNT);
    return log_fd;
}

static void start_kmsg_logger(void)
{
    static const char *const cache_fs[] = { "ext4", "f2fs", NULL };
    static const char *const sd_fs[]    = { "vfat", "ext4", NULL };
    const char *used_fs = NULL;
    const char *used_part = NULL;

    int log_fd = -1;
    /* Primary: cache (mmcblk0p63, 256 MiB) — easy `adb pull /cache/ohos_boot.log` in TWRP. */
    log_fd = try_open_log_on_part("mmcblk0p63", cache_fs, "ohos_boot.log", &used_fs);
    if (log_fd >= 0) {
        used_part = "mmcblk0p63";
    } else {
        /* Fallback: microSD (mmcblk1p1). */
        log_fd = try_open_log_on_part("mmcblk1p1", sd_fs, "ohos_boot.log", &used_fs);
        if (log_fd >= 0) {
            used_part = "mmcblk1p1";
        }
    }

    if (log_fd < 0) {
        klog("<4>[oxygen_preinit] persistent log unavailable (cache/sd mount failed)\n");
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
        /* Parent (PID 1) closes its copies and immediately proceeds to init_early. */
        close(kmsg_fd);
        close(log_fd);
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "<6>[oxygen_preinit] logging /dev/kmsg -> %s (%s):ohos_boot.log (pid=%d)\n",
                 used_part, used_fs ? used_fs : "?", (int)pid);
        klog(msg);
        return;
    }

    /* Child logger daemon */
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

    /* Start persistent /dev/kmsg logger before unmounting /sys and exec'ing init_early. */
    start_kmsg_logger();

    if (mounted_sys) {
        (void)umount("/sys");
    }

    char *new_argv[] = { "/init", NULL };
    execve("/bin/init_early", new_argv, envp);
    klog("<3>[oxygen_preinit] execve(/bin/init_early) failed\n");
    return 1;
}
