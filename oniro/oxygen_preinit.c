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
                 "<5>[oxygen_preinit] logging /dev/kmsg -> %s (%s):ohos_boot.log (pid=%d)\n",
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

    /*
     * Mount a private procfs before execve(init_early) so /.oxygen_bproc/1/root/dev
     * always resolves to PID 1's live /dev both before and after switch_root().
     * Polling only /dev breaks when fast boot (loglevel=3) finishes switch_root()
     * before our first poll iteration, leaving this child inspecting the old rootfs.
     */
    const char *bproc = "/.oxygen_bproc";
    int have_bproc = 0;
    (void)mkdir(bproc, 0755);
    if (mount("proc", bproc, "proc", 0, NULL) == 0) {
        have_bproc = 1;
    }

    const char *dev_root = have_bproc ? "/.oxygen_bproc/1/root/dev" : "/dev";
    char pts_path[128], binder_path[128], binderfs_path[128];
    char hwbinder_path[128], vndbinder_path[128];
    char b_node[128], hb_node[128], vb_node[128];
    char fb0_path[128], gfx_dir[128], gfx_fb0[128];
    char atid_path[128], ashmem_path[128];

    snprintf(pts_path, sizeof(pts_path), "%s/pts", dev_root);
    snprintf(binder_path, sizeof(binder_path), "%s/binder", dev_root);
    snprintf(binderfs_path, sizeof(binderfs_path), "%s/binderfs", dev_root);
    snprintf(hwbinder_path, sizeof(hwbinder_path), "%s/hwbinder", dev_root);
    snprintf(vndbinder_path, sizeof(vndbinder_path), "%s/vndbinder", dev_root);
    snprintf(b_node, sizeof(b_node), "%s/binderfs/binder", dev_root);
    snprintf(hb_node, sizeof(hb_node), "%s/binderfs/hwbinder", dev_root);
    snprintf(vb_node, sizeof(vb_node), "%s/binderfs/vndbinder", dev_root);
    snprintf(fb0_path, sizeof(fb0_path), "%s/fb0", dev_root);
    snprintf(gfx_dir, sizeof(gfx_dir), "%s/graphics", dev_root);
    snprintf(gfx_fb0, sizeof(gfx_fb0), "%s/graphics/fb0", dev_root);
    snprintf(atid_path, sizeof(atid_path), "%s/access_token_id", dev_root);
    snprintf(ashmem_path, sizeof(ashmem_path), "%s/ashmem", dev_root);

    int mounted_once = 0;
    for (int i = 0; i < 600; i++) {
        struct stat st;
        if (stat(pts_path, &st) == 0) {
            if (stat(binder_path, &st) != 0) {
                (void)mkdir(binderfs_path, 0755);
                if (mount("binder", binderfs_path, "binder", 0, NULL) == 0) {
                    (void)unlink(binder_path);
                    (void)unlink(hwbinder_path);
                    (void)unlink(vndbinder_path);
                    if (symlink("/dev/binderfs/binder", binder_path) != 0) { /* ignore */ }
                    if (symlink("/dev/binderfs/hwbinder", hwbinder_path) != 0) { /* ignore */ }
                    if (symlink("/dev/binderfs/vndbinder", vndbinder_path) != 0) { /* ignore */ }
                    (void)chmod(b_node, 0666);
                    (void)chmod(hb_node, 0666);
                    (void)chmod(vb_node, 0666);
                    klog("<5>[oxygen_preinit] mounted binderfs & linked /dev/{binder,hwbinder,vndbinder}\n");
                    mounted_once = 1;
                } else if (errno == EBUSY) {
                    /* Already mounted — ensure symlinks exist in live /dev */
                    if (symlink("/dev/binderfs/binder", binder_path) != 0) { /* ignore */ }
                    if (symlink("/dev/binderfs/hwbinder", hwbinder_path) != 0) { /* ignore */ }
                    if (symlink("/dev/binderfs/vndbinder", vndbinder_path) != 0) { /* ignore */ }
                    (void)chmod(b_node, 0666);
                    (void)chmod(hb_node, 0666);
                    (void)chmod(vb_node, 0666);
                    mounted_once = 1;
                }
            }
            if (stat(gfx_fb0, &st) != 0 && stat(fb0_path, &st) == 0) {
                (void)mkdir(gfx_dir, 0755);
                if (symlink("/dev/fb0", gfx_fb0) != 0) { /* ignore */ }
            }
            if (stat(atid_path, &st) == 0) {
                (void)chmod(atid_path, 0666);
            }
            if (stat(ashmem_path, &st) == 0) {
                (void)chmod(ashmem_path, 0666);
            }
            if (mounted_once && stat(binder_path, &st) == 0) {
                /* Wait briefly after mount in case switch_root replaces /dev without moving it */
                if (i > 150) {
                    break;
                }
            }
        }
        usleep(10000);
    }

    if (have_bproc) {
        (void)umount2(bproc, MNT_DETACH);
        (void)rmdir(bproc);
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
            klog("<5>[oxygen_preinit] mmcblk0p65 & mmcblk0p64 ready\n");
            found = 1;
            break;
        }
        if (stat("/sys/class/block/vda", &a) == 0 &&
            stat("/sys/class/block/vdb", &b) == 0) {
            klog("<5>[oxygen_preinit] vda & vdb ready\n");
            found = 1;
            break;
        }
        usleep(250000);
    }

    if (!found) {
        klog("<4>[oxygen_preinit] timeout waiting for block devices, continuing\n");
    }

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
