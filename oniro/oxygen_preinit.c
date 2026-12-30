/*
 * Minimal static PID-1 pre-init wrapper for Oniro v7.0.7 / OpenHarmony 7.0
 * on Xiaomi Mi Max 2 (oxygen / MSM8953).
 *
 * On real oxygen hardware, mmcblk0 (p1..p66) finishes enumerating ~20ms AFTER
 * init_early's one-shot ueventd coldboot exits, causing /dev/block/mmcblk0p65
 * (/usr) and /dev/block/mmcblk0p64 (/vendor) lookups to fail and panic PID 1.
 *
 * Waiting in sysfs before execve("/bin/init_early") with argv[0] = "/init"
 * guarantees all eMMC partitions exist when ueventd runs coldboot, without
 * leaving any shell/fd side effects behind.
 */

#include <fcntl.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static void klog(const char *msg)
{
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t n = write(fd, msg, strlen(msg));
        (void)n;
        close(fd);
    }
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

    /* Give remaining partitions (e.g. mmcblk0p43/p66) a moment to register. */
    usleep(250000);

    if (mounted_sys) {
        (void)umount("/sys");
    }

    char *new_argv[] = { "/init", NULL };
    execve("/bin/init_early", new_argv, envp);
    klog("<3>[oxygen_preinit] execve(/bin/init_early) failed\n");
    return 1;
}
