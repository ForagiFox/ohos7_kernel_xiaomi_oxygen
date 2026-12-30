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

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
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

static int write_sys_str(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    size_t len = strlen(val);
    ssize_t w = write(fd, val, len);
    int saved = errno;
    close(fd);
    if (w != (ssize_t)len) {
        errno = saved;
        return -1;
    }
    return 0;
}

static int find_first_udc(const char *udc_dir, char *out, size_t out_sz)
{
    DIR *d = opendir(udc_dir);
    if (!d) {
        return -1;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') {
            continue;
        }
        size_t len = strlen(de->d_name);
        if (len > 0 && len < out_sz) {
            memcpy(out, de->d_name, len + 1);
            closedir(d);
            return 0;
        }
    }
    closedir(d);
    return -1;
}

static pid_t find_hdcd_pid(const char *proc_base)
{
    DIR *d = opendir(proc_base);
    if (!d) {
        return -1;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') {
            continue;
        }
        char comm_path[256];
        int n = snprintf(comm_path, sizeof(comm_path), "%s/%s/comm", proc_base, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(comm_path)) {
            continue;
        }
        int fd = open(comm_path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        char comm[32];
        ssize_t r = read(fd, comm, sizeof(comm) - 1);
        close(fd);
        if (r > 0) {
            comm[r] = '\0';
            if (strcmp(comm, "hdcd\n") == 0 || strcmp(comm, "hdcd") == 0) {
                pid_t p = (pid_t)atoi(de->d_name);
                closedir(d);
                return p;
            }
        }
    }
    closedir(d);
    return -1;
}

static void setup_usb_hdc_gadget(const char *root_base, const char *proc_base)
{
    char udc_dir[160], udc_name[128], msg[320];
    char cfg_root[160], g1[192], path[320];
    char ffs_parent[192], ffs_hdc[224], ffs_ep1[256];

    char hdcd_bin[192];
    snprintf(hdcd_bin, sizeof(hdcd_bin), "%s/system/bin/hdcd", root_base);
    int post_switch = 0;
    for (int i = 0; i < 120; i++) {
        struct stat st;
        if (stat(hdcd_bin, &st) == 0) {
            post_switch = 1;
            break;
        }
        usleep(250000);
    }
    if (!post_switch) {
        klog("<4>[oxygen_usb] timeout waiting for post-switch_root /system/bin/hdcd\n");
        return;
    }
    /* Let switch_root finish moving /dev and mounting /vendor before touching configfs/dev */
    usleep(1000000);

    snprintf(udc_dir, sizeof(udc_dir), "%s/sys/class/udc", root_base);
    udc_name[0] = '\0';
    for (int i = 0; i < 80; i++) {
        if (find_first_udc(udc_dir, udc_name, sizeof(udc_name)) == 0) {
            break;
        }
        usleep(250000);
    }
    if (udc_name[0] == '\0') {
        klog("<4>[oxygen_usb] no UDC found in /sys/class/udc (timeout)\n");
        return;
    }
    snprintf(msg, sizeof(msg), "<5>[oxygen_usb] found UDC: %s (post-switch_root)\n", udc_name);
    klog(msg);

    snprintf(cfg_root, sizeof(cfg_root), "%s/config", root_base);
    (void)mkdir(cfg_root, 0755);
    if (mount("configfs", cfg_root, "configfs", 0, NULL) != 0 && errno != EBUSY) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] mount configfs failed errno=%d\n", errno);
        klog(msg);
        return;
    }

    snprintf(g1, sizeof(g1), "%s/usb_gadget/g1", cfg_root);
    if (mkdir(g1, 0770) != 0 && errno != EEXIST) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] mkdir g1 failed errno=%d\n", errno);
        klog(msg);
        return;
    }

    snprintf(path, sizeof(path), "%s/idVendor", g1);
    (void)write_sys_str(path, "0x12d1\n");
    snprintf(path, sizeof(path), "%s/idProduct", g1);
    (void)write_sys_str(path, "0x5000\n");
    snprintf(path, sizeof(path), "%s/bcdDevice", g1);
    (void)write_sys_str(path, "0x0223\n");
    snprintf(path, sizeof(path), "%s/bcdUSB", g1);
    (void)write_sys_str(path, "0x0200\n");
    snprintf(path, sizeof(path), "%s/bDeviceClass", g1);
    (void)write_sys_str(path, "0x00\n");
    snprintf(path, sizeof(path), "%s/bDeviceSubClass", g1);
    (void)write_sys_str(path, "0x00\n");
    snprintf(path, sizeof(path), "%s/bDeviceProtocol", g1);
    (void)write_sys_str(path, "0x00\n");

    snprintf(path, sizeof(path), "%s/strings", g1);
    (void)mkdir(path, 0770);
    snprintf(path, sizeof(path), "%s/strings/0x409", g1);
    (void)mkdir(path, 0770);
    snprintf(path, sizeof(path), "%s/strings/0x409/serialnumber", g1);
    (void)write_sys_str(path, "oxygen-ohos7\n");
    snprintf(path, sizeof(path), "%s/strings/0x409/manufacturer", g1);
    (void)write_sys_str(path, "Xiaomi\n");
    snprintf(path, sizeof(path), "%s/strings/0x409/product", g1);
    (void)write_sys_str(path, "Mi Max 2\n");

    snprintf(path, sizeof(path), "%s/configs", g1);
    (void)mkdir(path, 0770);
    snprintf(path, sizeof(path), "%s/configs/b.1", g1);
    if (mkdir(path, 0770) != 0 && errno != EEXIST) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] mkdir configs/b.1 failed errno=%d\n", errno);
        klog(msg);
        return;
    }
    snprintf(path, sizeof(path), "%s/configs/b.1/strings", g1);
    (void)mkdir(path, 0770);
    snprintf(path, sizeof(path), "%s/configs/b.1/strings/0x409", g1);
    (void)mkdir(path, 0770);
    snprintf(path, sizeof(path), "%s/configs/b.1/strings/0x409/configuration", g1);
    (void)write_sys_str(path, "hdc\n");
    snprintf(path, sizeof(path), "%s/configs/b.1/MaxPower", g1);
    (void)write_sys_str(path, "500\n");

    snprintf(path, sizeof(path), "%s/functions", g1);
    (void)mkdir(path, 0770);
    snprintf(path, sizeof(path), "%s/functions/ffs.hdc", g1);
    if (mkdir(path, 0770) != 0 && errno != EEXIST) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] mkdir ffs.hdc failed errno=%d\n", errno);
        klog(msg);
        return;
    }

    snprintf(path, sizeof(path), "%s/configs/b.1/f1", g1);
    (void)unlink(path);
    if (symlink("../../functions/ffs.hdc", path) != 0 && errno != EEXIST) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] symlink f1->ffs.hdc failed errno=%d\n", errno);
        klog(msg);
        return;
    }

    snprintf(ffs_parent, sizeof(ffs_parent), "%s/dev/usb-ffs", root_base);
    snprintf(ffs_hdc, sizeof(ffs_hdc), "%s/hdc", ffs_parent);
    if (mkdir(ffs_parent, 0770) != 0 && errno != EEXIST) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] mkdir /dev/usb-ffs failed errno=%d\n", errno);
        klog(msg);
        return;
    }
    if (mkdir(ffs_hdc, 0770) != 0 && errno != EEXIST) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] mkdir /dev/usb-ffs/hdc failed errno=%d\n", errno);
        klog(msg);
        return;
    }
    if (mount("hdc", ffs_hdc, "functionfs", 0, "uid=2000,gid=2000") != 0 && errno != EBUSY) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] mount functionfs failed errno=%d\n", errno);
        klog(msg);
        return;
    }
    klog("<5>[oxygen_usb] configfs g1 (12d1:5000) & /dev/usb-ffs/hdc ready\n");

    /*
     * Wait for hdcd to open /dev/usb-ffs/hdc/ep0 and write USB descriptors (creates ep1).
     * If hdcd has been running for ~4s without creating ep1, restart it once.
     */
    snprintf(ffs_ep1, sizeof(ffs_ep1), "%s/ep1", ffs_hdc);
    int ep1_ready = 0;
    int hdcd_seen_ticks = 0;
    int nudged_hdcd = 0;
    for (int i = 0; i < 720; i++) {
        struct stat st;
        if (stat(ffs_ep1, &st) == 0) {
            ep1_ready = 1;
            break;
        }
        if (!nudged_hdcd) {
            pid_t hp = find_hdcd_pid(proc_base);
            if (hp > 0) {
                hdcd_seen_ticks++;
                if (hdcd_seen_ticks >= 16) {
                    snprintf(msg, sizeof(msg), "<5>[oxygen_usb] restarting hdcd (pid=%d) for ffs.hdc\n", (int)hp);
                    klog(msg);
                    (void)kill(hp, SIGTERM);
                    nudged_hdcd = 1;
                }
            }
        }
        usleep(250000);
    }

    if (!ep1_ready) {
        klog("<4>[oxygen_usb] timeout waiting for /dev/usb-ffs/hdc/ep1 (enable USB debugging or persist.hdc.mode.usb=enable)\n");
        return;
    }

    snprintf(path, sizeof(path), "%s/UDC", g1);
    char udc_line[132];
    snprintf(udc_line, sizeof(udc_line), "%s\n", udc_name);
    if (write_sys_str(path, udc_line) == 0) {
        snprintf(msg, sizeof(msg), "<5>[oxygen_usb] bound UDC %s (12d1:5000 ffs.hdc)\n", udc_name);
        klog(msg);
    } else {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] bind UDC %s failed errno=%d\n", udc_name, errno);
        klog(msg);
    }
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

    const char *root_base = have_bproc ? "/.oxygen_bproc/1/root" : "";
    const char *proc_base = have_bproc ? "/.oxygen_bproc" : "/proc";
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

    setup_usb_hdc_gadget(root_base, proc_base);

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
