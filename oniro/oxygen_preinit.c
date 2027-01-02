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

static int g_kmsg_fd = -1;

static void klog(const char *msg)
{
    if (g_kmsg_fd < 0) {
        g_kmsg_fd = open_kmsg(O_WRONLY | O_CLOEXEC);
    }
    if (g_kmsg_fd >= 0) {
        ssize_t n = write(g_kmsg_fd, msg, strlen(msg));
        if (n < 0 && errno != EAGAIN) {
            close(g_kmsg_fd);
            g_kmsg_fd = -1;
        }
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

static void ensure_binderfs_and_devs(const char *dev_root)
{
    char pts_path[128], binder_path[128], binderfs_path[128];
    char hwbinder_path[128], vndbinder_path[128];
    char b_node[128], hb_node[128], vb_node[128];
    char fb0_path[128], gfx_dir[128], gfx_fb0[128];
    char atid_path[128], ashmem_path[128];
    struct stat st;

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

    if (stat(pts_path, &st) != 0) {
        return;
    }
    if (stat(binder_path, &st) != 0) {
        (void)mkdir(binderfs_path, 0755);
        int mr = mount("binder", binderfs_path, "binder", 0, NULL);
        if (mr == 0 || errno == EBUSY) {
            (void)unlink(binder_path);
            (void)unlink(hwbinder_path);
            (void)unlink(vndbinder_path);
            if (symlink("/dev/binderfs/binder", binder_path) != 0) { /* ignore */ }
            if (symlink("/dev/binderfs/hwbinder", hwbinder_path) != 0) { /* ignore */ }
            if (symlink("/dev/binderfs/vndbinder", vndbinder_path) != 0) { /* ignore */ }
            (void)chmod(b_node, 0666);
            (void)chmod(hb_node, 0666);
            (void)chmod(vb_node, 0666);
            if (mr == 0) {
                klog("<5>[oxygen_preinit] mounted binderfs & linked /dev/{binder,hwbinder,vndbinder}\n");
            }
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
}

static void setup_usb_hdc_gadget(void)
{
    char udc_name[128], msg[320];
    const char *g1 = "/config/usb_gadget/g1";
    const char *ffs_parent = "/dev/usb-ffs";
    const char *ffs_hdc = "/dev/usb-ffs/hdc";
    const char *ffs_ep1 = "/dev/usb-ffs/hdc/ep1";

    if (mount("configfs", "/config", "configfs", 0, NULL) != 0 && errno != EBUSY) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] mount configfs failed errno=%d\n", errno);
        klog(msg);
        return;
    }

    if (mkdir(g1, 0770) != 0 && errno != EEXIST) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] mkdir %s failed errno=%d\n", g1, errno);
        klog(msg);
        return;
    }

    (void)write_sys_str("/config/usb_gadget/g1/idVendor", "0x12d1\n");
    (void)write_sys_str("/config/usb_gadget/g1/idProduct", "0x5000\n");
    (void)write_sys_str("/config/usb_gadget/g1/bcdDevice", "0x0223\n");
    (void)write_sys_str("/config/usb_gadget/g1/bcdUSB", "0x0200\n");
    (void)write_sys_str("/config/usb_gadget/g1/bDeviceClass", "0x00\n");
    (void)write_sys_str("/config/usb_gadget/g1/bDeviceSubClass", "0x00\n");
    (void)write_sys_str("/config/usb_gadget/g1/bDeviceProtocol", "0x00\n");

    (void)mkdir("/config/usb_gadget/g1/strings", 0770);
    (void)mkdir("/config/usb_gadget/g1/strings/0x409", 0770);
    (void)write_sys_str("/config/usb_gadget/g1/strings/0x409/serialnumber", "oxygen-ohos7\n");
    (void)write_sys_str("/config/usb_gadget/g1/strings/0x409/manufacturer", "Xiaomi\n");
    (void)write_sys_str("/config/usb_gadget/g1/strings/0x409/product", "Mi Max 2\n");

    (void)mkdir("/config/usb_gadget/g1/configs", 0770);
    if (mkdir("/config/usb_gadget/g1/configs/b.1", 0770) != 0 && errno != EEXIST) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] mkdir configs/b.1 failed errno=%d\n", errno);
        klog(msg);
        return;
    }
    (void)mkdir("/config/usb_gadget/g1/configs/b.1/strings", 0770);
    (void)mkdir("/config/usb_gadget/g1/configs/b.1/strings/0x409", 0770);
    (void)write_sys_str("/config/usb_gadget/g1/configs/b.1/strings/0x409/configuration", "hdc\n");
    (void)write_sys_str("/config/usb_gadget/g1/configs/b.1/MaxPower", "500\n");

    (void)mkdir("/config/usb_gadget/g1/functions", 0770);
    if (mkdir("/config/usb_gadget/g1/functions/ffs.hdc", 0770) != 0 && errno != EEXIST) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] mkdir ffs.hdc failed errno=%d\n", errno);
        klog(msg);
        return;
    }

    (void)unlink("/config/usb_gadget/g1/configs/b.1/f1");
    if (symlink("/config/usb_gadget/g1/functions/ffs.hdc", "/config/usb_gadget/g1/configs/b.1/f1") != 0 && errno != EEXIST) {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] symlink f1->ffs.hdc failed errno=%d\n", errno);
        klog(msg);
        return;
    }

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

    udc_name[0] = '\0';
    for (int i = 0; i < 80; i++) {
        if (find_first_udc("/sys/class/udc", udc_name, sizeof(udc_name)) == 0) {
            break;
        }
        usleep(250000);
    }
    if (udc_name[0] == '\0') {
        klog("<4>[oxygen_usb] no UDC found in /sys/class/udc (timeout)\n");
        return;
    }
    snprintf(msg, sizeof(msg), "<5>[oxygen_usb] found UDC: %s\n", udc_name);
    klog(msg);

    /*
     * Wait for hdcd to open /dev/usb-ffs/hdc/ep0 and write USB descriptors (creates ep1).
     * If hdcd has been running for ~4s without creating ep1, restart it once.
     */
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
            pid_t hp = find_hdcd_pid("/proc");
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

    char udc_line[132];
    snprintf(udc_line, sizeof(udc_line), "%s\n", udc_name);
    if (write_sys_str("/config/usb_gadget/g1/UDC", udc_line) == 0) {
        snprintf(msg, sizeof(msg), "<5>[oxygen_usb] bound UDC %s (12d1:5000 ffs.hdc)\n", udc_name);
        klog(msg);
    } else {
        snprintf(msg, sizeof(msg), "<4>[oxygen_usb] bind UDC %s failed errno=%d\n", udc_name, errno);
        klog(msg);
    }
}

static void start_remoteproc_by_name(const char *target_name, const char *fw_file, const char *label)
{
    char path[128], name[64], state[32], msg[160];

    for (int i = 0; i < 20; i++) {
        struct stat st_fw;
        int fw_ok = (stat(fw_file, &st_fw) == 0);
        if (fw_ok) {
            for (int r = 0; r < 8; r++) {
                snprintf(path, sizeof(path), "/sys/class/remoteproc/remoteproc%d/name", r);
                int nfd = open(path, O_RDONLY | O_CLOEXEC);
                if (nfd < 0)
                    continue;
                ssize_t n = read(nfd, name, sizeof(name) - 1);
                close(nfd);
                if (n <= 0)
                    continue;
                name[n] = '\0';
                while (n > 0 && (name[n - 1] == '\n' || name[n - 1] == ' '))
                    name[--n] = '\0';
                if (strcmp(name, target_name) != 0)
                    continue;

                snprintf(path, sizeof(path), "/sys/class/remoteproc/remoteproc%d/state", r);
                int sfd = open(path, O_RDONLY | O_CLOEXEC);
                if (sfd >= 0) {
                    ssize_t sn = read(sfd, state, sizeof(state) - 1);
                    close(sfd);
                    if (sn > 0 && strncmp(state, "running", 7) == 0) {
                        snprintf(msg, sizeof(msg), "<5>[oxygen_rproc] %s (%s) already running\n", label, target_name);
                        klog(msg);
                        return;
                    }
                }
                if (write_sys_str(path, "start\n") == 0) {
                    snprintf(msg, sizeof(msg), "<5>[oxygen_rproc] started %s (remoteproc%d %s)\n", label, r, target_name);
                } else {
                    snprintf(msg, sizeof(msg), "<4>[oxygen_rproc] start %s failed errno=%d\n", label, errno);
                }
                klog(msg);
                return;
            }
        }
        usleep(250000);
    }
    snprintf(msg, sizeof(msg), "<4>[oxygen_rproc] %s (%s) or %s not ready\n", label, target_name, fw_file);
    klog(msg);
}

static void start_hexagonrpcd(void)
{
    struct stat st;
    int ready = 0;

    if (stat("/vendor/bin/hexagonrpcd", &st) != 0)
        return;

    for (int i = 0; i < 40; i++) {
        if (stat("/dev/fastrpc-adsp", &st) == 0) {
            ready = 1;
            break;
        }
        usleep(100000);
    }
    if (!ready) {
        klog("<4>[oxygen_fastrpc] /dev/fastrpc-adsp not ready\n");
        return;
    }

    pid_t pid = fork();
    if (pid == 0) {
        int lfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        if (lfd >= 0) {
            dup2(lfd, 1);
            dup2(lfd, 2);
            close(lfd);
        }
        char *const argv[] = {
            "/vendor/bin/hexagonrpcd",
            "-f", "/dev/fastrpc-adsp",
            "-d", "adsp",
            "-R", "/vendor/firmware",
            NULL
        };
        execv(argv[0], argv);
        _exit(127);
    } else if (pid > 0) {
        klog("<5>[oxygen_fastrpc] started hexagonrpcd for ADSP\n");
    }
}

static void start_rmtfs(void)
{
    struct stat st;
    if (stat("/vendor/bin/rmtfs", &st) != 0)
        return;

    int ready = 0;
    for (int i = 0; i < 40; i++) {
        if (stat("/dev/qcom_rmtfs_mem1", &st) == 0 &&
            stat("/dev/block/by-name/modemst1", &st) == 0 &&
            stat("/dev/block/by-name/modemst2", &st) == 0 &&
            stat("/dev/block/by-name/fsg", &st) == 0 &&
            stat("/dev/block/by-name/fsc", &st) == 0) {
            ready = 1;
            break;
        }
        usleep(250000);
    }
    if (!ready) {
        klog("<4>[oxygen_rmtfs] /dev/qcom_rmtfs_mem1 or by-name EFS not ready\n");
        return;
    }

    pid_t pid = fork();
    if (pid == 0) {
        int lfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        if (lfd >= 0) {
            dup2(lfd, 1);
            dup2(lfd, 2);
            close(lfd);
        }
        char *const argv[] = {
            "/vendor/bin/rmtfs",
            "-P",
            "-o", "/dev/block/by-name",
            "-s",
            NULL
        };
        execv(argv[0], argv);
        _exit(127);
    } else if (pid > 0) {
        klog("<5>[oxygen_rmtfs] started rmtfs for Modem EFS\n");
        usleep(500000);
    }
}

static void start_qmi_at_bridge(void)
{
    struct stat st;
    if (stat("/vendor/bin/qmi_at_bridge", &st) != 0)
        return;

    pid_t pid = fork();
    if (pid == 0) {
        int lfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        if (lfd >= 0) {
            dup2(lfd, 1);
            dup2(lfd, 2);
            close(lfd);
        }
        char *const argv[] = { "/vendor/bin/qmi_at_bridge", NULL };
        execv(argv[0], argv);
        _exit(127);
    } else if (pid > 0) {
        klog("<5>[oxygen_qmi_at] started qmi_at_bridge -> /dev/ttyUSB0\n");
    }
}

static void start_wcnss_remoteproc(void)
{
    (void)write_sys_str("/sys/module/firmware_class/parameters/path", "/vendor/firmware");

    /* Start WCNSS (Wi-Fi/BT), ADSP (Audio), rmtfs, Modem, and QMI-AT bridge by name. */
    start_remoteproc_by_name("a204000.remoteproc", "/vendor/firmware/wcnss.mdt", "WCNSS");
    start_remoteproc_by_name("c200000.remoteproc", "/vendor/firmware/adsp.mdt", "ADSP");
    start_rmtfs();
    start_remoteproc_by_name("4080000.remoteproc", "/vendor/firmware/modem.mdt", "MODEM");
    start_qmi_at_bridge();
    start_hexagonrpcd();

    /* Bind Venus HW video decoder now that /vendor/firmware/venus.mdt is accessible. */
    struct stat st_v;
    if (stat("/vendor/firmware/venus.mdt", &st_v) == 0 &&
        stat("/sys/bus/platform/drivers/qcom-venus/1d00000.venus", &st_v) != 0) {
        if (write_sys_str("/sys/bus/platform/drivers/qcom-venus/bind", "1d00000.venus") == 0)
            klog("<5>[oxygen_venus] bound 1d00000.venus (/dev/video*)\n");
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
     * Mount a private procfs and pin both an open fd and cwd to it before
     * execve(init_early). OHOS switch_root removes /.oxygen_bproc from the
     * old rootfs namespace, so path-based lookups fail after switch_root,
     * while the pinned pfd stays valid and lets us fchdir+chroot into PID 1's
     * live root filesystem.
     */
    const char *bproc = "/.oxygen_bproc";
    int pfd = -1;
    (void)mkdir(bproc, 0755);
    if (mount("proc", bproc, "proc", 0, NULL) == 0) {
        pfd = open(bproc, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (chdir(bproc) != 0) {
            /* ignore */
        }
    }

    int entered_root = 0;
    for (int i = 0; i < 600; i++) {
        struct stat st;
        if (pfd >= 0) {
            if (fstatat(pfd, "1/root/dev/pts", &st, 0) == 0) {
                ensure_binderfs_and_devs("1/root/dev");
            }
            if (fstatat(pfd, "1/root/system/bin/hdcd", &st, 0) == 0) {
                int rfd = openat(pfd, "1/root", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
                if (rfd >= 0 && fchdir(rfd) == 0 && chroot(".") == 0) {
                    close(rfd);
                    close(pfd);
                    pfd = -1;
                    entered_root = 1;
                    klog("<5>[oxygen_usb] entered PID 1 root\n");
                    break;
                }
                if (rfd >= 0) {
                    close(rfd);
                }
            }
        } else {
            ensure_binderfs_and_devs("/dev");
            if (stat("/system/bin/hdcd", &st) == 0) {
                entered_root = 1;
                break;
            }
        }
        usleep(50000);
    }

    if (pfd >= 0) {
        close(pfd);
    }

    if (!entered_root) {
        klog("<4>[oxygen_usb] failed to enter PID 1 root\n");
        _exit(0);
    }

    /* Ensure binderfs/dev symlinks are present in real live /dev post-switch_root. */
    ensure_binderfs_and_devs("/dev");
    usleep(500000);
    start_wcnss_remoteproc();
    setup_usb_hdc_gadget();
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
