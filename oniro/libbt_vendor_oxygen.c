/* OpenHarmony libbt_vendor.z.so shim for Xiaomi Mi Max 2 (oxygen)
 * Bridges OHOS blue_host (VendorInterface / H4Protocol) directly to the
 * mainline Linux kernel btqcomsmd HCI controller (hci0) via HCI_CHANNEL_USER.
 *
 * Uses a Unix socketpair + H4 packet reassembly thread because OHOS's
 * H4Protocol::SendPacket writes the 1-byte H4 packet indicator in a separate
 * write() syscall, whereas Linux BTPROTO_HCI SOCK_RAW requires one complete
 * H4 packet per write().
 */
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#ifndef BTPROTO_HCI
#define BTPROTO_HCI 1
#endif
#ifndef HCI_CHANNEL_USER
#define HCI_CHANNEL_USER 1
#endif
#ifndef HCIDEVDOWN
#define HCIDEVDOWN _IOW('H', 202, int)
#endif

struct sockaddr_hci {
    sa_family_t hci_family;
    unsigned short hci_dev;
    unsigned short hci_channel;
};

typedef enum {
    BT_OP_RESULT_SUCCESS = 0,
    BT_OP_RESULT_FAIL = 1,
} bt_op_result_t;

typedef enum {
    BT_OP_POWER_ON = 0,
    BT_OP_POWER_OFF = 1,
    BT_OP_HCI_CHANNEL_OPEN = 2,
    BT_OP_HCI_CHANNEL_CLOSE = 3,
    BT_OP_INIT = 4,
    BT_OP_GET_LPM_TIMER = 5,
    BT_OP_LPM_ENABLE = 6,
    BT_OP_LPM_DISABLE = 7,
    BT_OP_WAKEUP_LOCK = 8,
    BT_OP_WAKEUP_UNLOCK = 9,
    BT_OP_EVENT_CALLBACK = 10,
} bt_opcode_t;

typedef void (*init_cb_t)(bt_op_result_t result);
typedef void *(*malloc_cb_t)(int size);
typedef void (*free_cb_t)(void *p_buf);
typedef uint8_t (*cmd_xmit_cb_t)(uint16_t opcode, void *p_buf);

typedef struct {
    size_t size;
    init_cb_t init_cb;
    malloc_cb_t malloc_cb;
    free_cb_t free_cb;
    cmd_xmit_cb_t cmd_xmit_cb;
} bt_vendor_callbacks_t;

typedef struct {
    size_t size;
    int (*init)(const bt_vendor_callbacks_t *callbacks, unsigned char *local_bdaddr);
    int (*op)(bt_opcode_t opcode, void *param);
    void (*cleanup)(void);
} bt_vendor_interface_t;

static const bt_vendor_callbacks_t *g_cbs;
static int g_hci_fd = -1;
static int g_sock_app = -1;
static int g_sock_pump = -1;
static volatile int g_stop;
static pthread_t g_pump_thread;
static int g_pump_started;

static ssize_t read_full(int fd, uint8_t *buf, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, buf + got, n - got);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0)
            return 0;
        got += (size_t)r;
    }
    return (ssize_t)got;
}

static int write_full(int fd, const uint8_t *buf, size_t n)
{
    size_t sent = 0;
    while (sent < n) {
        ssize_t w = write(fd, buf + sent, n - sent);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (w == 0)
            return -1;
        sent += (size_t)w;
    }
    return 0;
}

static void *hci_pump_main(void *arg)
{
    (void)arg;
    uint8_t pkt[4096];

    while (!g_stop && g_hci_fd >= 0 && g_sock_pump >= 0) {
        struct pollfd pfds[2] = {
            { .fd = g_sock_pump, .events = POLLIN },
            { .fd = g_hci_fd,    .events = POLLIN },
        };
        int pr = poll(pfds, 2, 200);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0)
            continue;

        if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL))
            break;
        if (pfds[1].revents & (POLLERR | POLLHUP | POLLNVAL))
            break;

        /* App stream -> HCI raw socket: reassemble complete H4 packet */
        if (pfds[0].revents & POLLIN) {
            ssize_t r = read_full(g_sock_pump, pkt, 1);
            if (r <= 0)
                break;

            size_t hdr_len = 0;
            uint8_t ptype = pkt[0];
            if (ptype == 0x01)      /* H4 CMD */
                hdr_len = 3;
            else if (ptype == 0x02) /* H4 ACL */
                hdr_len = 4;
            else if (ptype == 0x03) /* H4 SCO */
                hdr_len = 3;
            else if (ptype == 0x04) /* H4 EVT */
                hdr_len = 2;
            else
                continue;

            if (read_full(g_sock_pump, pkt + 1, hdr_len) <= 0)
                break;

            size_t pay_len = 0;
            if (ptype == 0x01)
                pay_len = pkt[3];
            else if (ptype == 0x02)
                pay_len = (size_t)pkt[3] | ((size_t)pkt[4] << 8);
            else if (ptype == 0x03)
                pay_len = pkt[3];
            else if (ptype == 0x04)
                pay_len = pkt[2];

            size_t total = 1 + hdr_len + pay_len;
            if (total > sizeof(pkt))
                break;

            if (pay_len > 0 && read_full(g_sock_pump, pkt + 1 + hdr_len, pay_len) <= 0)
                break;

            if (write(g_hci_fd, pkt, total) < 0)
                break;
        }

        /* HCI raw socket -> App stream */
        if (pfds[1].revents & POLLIN) {
            ssize_t r = read(g_hci_fd, pkt, sizeof(pkt));
            if (r < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (r == 0)
                break;
            if (write_full(g_sock_pump, pkt, (size_t)r) < 0)
                break;
        }
    }

    return NULL;
}

static void close_channel(void)
{
    g_stop = 1;
    if (g_pump_started) {
        pthread_join(g_pump_thread, NULL);
        g_pump_started = 0;
    }
    if (g_sock_pump >= 0) {
        close(g_sock_pump);
        g_sock_pump = -1;
    }
    if (g_hci_fd >= 0) {
        close(g_hci_fd);
        g_hci_fd = -1;
    }
    /* g_sock_app is owned/closed by OHOS H4Protocol after close returns,
     * so just drop our reference here. */
    g_sock_app = -1;
}

static int open_hci_user_channel(int dev_id)
{
    int ctrl = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (ctrl >= 0) {
        (void)ioctl(ctrl, HCIDEVDOWN, dev_id);
        close(ctrl);
    }

    int fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (fd < 0)
        return -errno;

    struct sockaddr_hci addr;
    memset(&addr, 0, sizeof(addr));
    addr.hci_family = AF_BLUETOOTH;
    addr.hci_dev = (unsigned short)dev_id;
    addr.hci_channel = HCI_CHANNEL_USER;

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        int err = -errno;
        close(fd);
        return err;
    }
    return fd;
}

static int bt_vnd_init(const bt_vendor_callbacks_t *callbacks, unsigned char *local_bdaddr)
{
    (void)local_bdaddr;
    g_cbs = callbacks;
    return 0;
}

static void *delayed_init_cb_main(void *arg)
{
    (void)arg;
    usleep(100000);
    if (!g_stop && g_cbs && g_cbs->init_cb)
        g_cbs->init_cb(BT_OP_RESULT_SUCCESS);
    return NULL;
}

static int bt_vnd_op(bt_opcode_t opcode, void *param)
{
    switch (opcode) {
    case BT_OP_POWER_ON:
    case BT_OP_POWER_OFF:
        return 0;
    case BT_OP_HCI_CHANNEL_OPEN: {
        if (!param)
            return -1;
        int *fds = (int *)param;
        close_channel();

        int hci_fd = open_hci_user_channel(0);
        if (hci_fd < 0)
            return hci_fd;

        int sv[2] = { -1, -1 };
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) {
            int err = -errno;
            close(hci_fd);
            return err;
        }

        g_hci_fd = hci_fd;
        g_sock_app = sv[0];
        g_sock_pump = sv[1];
        g_stop = 0;

        if (pthread_create(&g_pump_thread, NULL, hci_pump_main, NULL) != 0) {
            int err = -errno;
            close(sv[0]);
            close(sv[1]);
            close(hci_fd);
            g_hci_fd = g_sock_app = g_sock_pump = -1;
            return err;
        }
        g_pump_started = 1;
        fds[0] = g_sock_app;
        return 1;
    }
    case BT_OP_HCI_CHANNEL_CLOSE:
        close_channel();
        return 0;
    case BT_OP_INIT: {
        /* libbtstack's HCI_Initialize() calls blue_host->Init() before creating
         * its 5s HciOnHDIInitedTimerTimeout watchdog alarm (which sends SIGTERM
         * to bluetooth_service). Fire init_cb asynchronously after 100ms so the
         * alarm is created first and then cleanly cancelled by HciOnHDIInited.
         */
        pthread_t tid;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&tid, &attr, delayed_init_cb_main, NULL) != 0) {
            if (g_cbs && g_cbs->init_cb)
                g_cbs->init_cb(BT_OP_RESULT_SUCCESS);
        }
        pthread_attr_destroy(&attr);
        return 0;
    }
    case BT_OP_GET_LPM_TIMER:
        if (param)
            *(uint32_t *)param = 3000;
        return 0;
    case BT_OP_LPM_ENABLE:
    case BT_OP_LPM_DISABLE:
    case BT_OP_WAKEUP_LOCK:
    case BT_OP_WAKEUP_UNLOCK:
    case BT_OP_EVENT_CALLBACK:
        return 0;
    default:
        return 0;
    }
}

static void bt_vnd_cleanup(void)
{
    close_channel();
    g_cbs = NULL;
}

const bt_vendor_interface_t BLUETOOTH_VENDOR_LIB_INTERFACE = {
    .size = sizeof(bt_vendor_interface_t),
    .init = bt_vnd_init,
    .op = bt_vnd_op,
    .cleanup = bt_vnd_cleanup,
};
