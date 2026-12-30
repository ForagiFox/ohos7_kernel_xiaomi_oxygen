/*
 * Pure-C Linux evdev shim replacing OpenHarmony's KHDF libhdi_input.z.so
 * for standalone Oniro v7.0.7 / OpenHarmony 7.0 updater.img on kernels
 * without KHDF (e.g. mainline Linux 6.6 on Xiaomi Mi Max 2 / oxygen).
 *
 * Exports only the two symbols imported by libinput_interfaces_service_1.0.z.so:
 *   - GetInputInterface(IInputInterface **interface)
 *   - ReleaseInputInterface(IInputInterface **inputInterface)
 *
 * Built with -ffreestanding -nostdlib and linked strictly against updater.img's
 * musl libc.so (ld-musl-aarch64.so.1) so there are zero glibc ABI mismatches.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <linux/input.h>

/* ---- Minimal Linux AArch64 ABI definitions (identical in musl & glibc) ---- */
#define O_RDONLY    0
#define O_WRONLY    1
#define O_CREAT     0100
#define O_APPEND    02000
#define O_NONBLOCK  04000
#define O_CLOEXEC   02000000

#define POLLIN      0x0001
#define POLLERR     0x0008
#define POLLHUP     0x0010
#define POLLNVAL    0x0020

struct shim_pollfd {
    int fd;
    short events;
    short revents;
};

typedef void *shim_pthread_t;

/* Imported from updater.img's musl libc.so */
extern int open(const char *path, int flags, ...);
extern long read(int fd, void *buf, size_t count);
extern long write(int fd, const void *buf, size_t count);
extern int close(int fd);
extern int ioctl(int fd, unsigned long request, ...);
extern int poll(struct shim_pollfd *fds, unsigned long nfds, int timeout);
extern void *calloc(size_t nmemb, size_t size);
extern void free(void *ptr);
extern void *memset(void *s, int c, size_t n);
extern void *memcpy(void *dest, const void *src, size_t n);
extern char *strncpy(char *dest, const char *src, size_t n);
extern int pthread_create(shim_pthread_t *thread, const void *attr,
                          void *(*start_routine)(void *), void *arg);
extern int pthread_detach(shim_pthread_t thread);

/* ---- Exact OpenHarmony HDI Input v1.0 C ABI (from drivers_peripheral) ---- */
#define MAX_INPUT_DEV_NUM     32
#define CHIP_INFO_LEN         10
#define CHIP_NAME_LEN         10
#define VENDOR_NAME_LEN       10
#define DEV_NAME_LEN          64
#define HDF_FF_CNT            (0x7f + 1)

#define OHOS_DIV_ROUND_UP(nr, d) (((nr) + (d) - 1) / (d))
#define OHOS_BITS_TO_U64(cnt)    OHOS_DIV_ROUND_UP((cnt), 64)

#define OHOS_EV_CNT      (EV_MAX + 1)
#define OHOS_ABS_CNT     (ABS_MAX + 1)
#define OHOS_REL_CNT     (REL_MAX + 1)
#define OHOS_KEY_CNT     (KEY_MAX + 1)
#define OHOS_LED_CNT     (LED_MAX + 1)
#define OHOS_MSC_CNT     (MSC_MAX + 1)
#define OHOS_SND_CNT     (SND_MAX + 1)
#define OHOS_SW_CNT      (SW_MAX + 1)
#define OHOS_PROP_CNT    (INPUT_PROP_MAX + 1)

enum RetStatus {
    INPUT_SUCCESS       = 0,
    INPUT_FAILURE       = -1,
    INPUT_INVALID_PARAM = -2,
    INPUT_NOMEM         = -3,
    INPUT_NULL_PTR      = -4,
    INPUT_TIMEOUT       = -5,
    INPUT_UNSUPPORTED   = -6,
};

enum InputDevType {
    INDEV_TYPE_TOUCH   = 0,
    INDEV_TYPE_KEY     = 1,
    INDEV_TYPE_UNKNOWN = 40,
};

enum PowerStatus {
    INPUT_RESUME = 0,
};

typedef struct {
    uint32_t type;
    uint32_t code;
    int32_t value;
    uint64_t timestamp;
} InputEventPackage;

typedef struct {
    uint32_t devIndex;
    uint32_t devType;
    uint32_t status;
} InputHotPlugEvent;

typedef struct {
    uint32_t devIndex;
    uint32_t devType;
} InputDevDesc;

typedef struct {
    void (*EventPkgCallback)(const InputEventPackage **pkgs, uint32_t count, uint32_t devIndex);
} InputEventCb;

typedef struct {
    void (*HotPlugCallback)(const InputHotPlugEvent *event);
} InputHostCb;

typedef struct {
    uint64_t devProp[OHOS_BITS_TO_U64(OHOS_PROP_CNT)];
    uint64_t eventType[OHOS_BITS_TO_U64(OHOS_EV_CNT)];
    uint64_t absCode[OHOS_BITS_TO_U64(OHOS_ABS_CNT)];
    uint64_t relCode[OHOS_BITS_TO_U64(OHOS_REL_CNT)];
    uint64_t keyCode[OHOS_BITS_TO_U64(OHOS_KEY_CNT)];
    uint64_t ledCode[OHOS_BITS_TO_U64(OHOS_LED_CNT)];
    uint64_t miscCode[OHOS_BITS_TO_U64(OHOS_MSC_CNT)];
    uint64_t soundCode[OHOS_BITS_TO_U64(OHOS_SND_CNT)];
    uint64_t forceCode[OHOS_BITS_TO_U64(HDF_FF_CNT)];
    uint64_t switchCode[OHOS_BITS_TO_U64(OHOS_SW_CNT)];
    uint64_t keyType[OHOS_BITS_TO_U64(OHOS_KEY_CNT)];
    uint64_t ledType[OHOS_BITS_TO_U64(OHOS_LED_CNT)];
    uint64_t soundType[OHOS_BITS_TO_U64(OHOS_SND_CNT)];
    uint64_t switchType[OHOS_BITS_TO_U64(OHOS_SW_CNT)];
} InputDevAbility;

typedef struct {
    int32_t axis;
    int32_t min;
    int32_t max;
    int32_t fuzz;
    int32_t flat;
    int32_t range;
} InputDimensionInfo;

typedef struct {
    uint16_t busType;
    uint16_t vendor;
    uint16_t product;
    uint16_t version;
} InputDevIdentify;

typedef struct {
    char devName[DEV_NAME_LEN];
    InputDevIdentify id;
    InputDimensionInfo axisInfo[OHOS_ABS_CNT];
} InputDevAttr;

typedef struct {
    uint32_t devIndex;
    uint32_t devType;
    char chipInfo[CHIP_INFO_LEN];
    char vendorName[VENDOR_NAME_LEN];
    char chipName[CHIP_NAME_LEN];
    InputDevAttr attrSet;
    InputDevAbility abilitySet;
} InputDeviceInfo;

typedef struct {
    const char *cmdCode;
    const char *cmdValue;
} InputExtraCmd;

typedef struct {
    int32_t (*ScanInputDevice)(InputDevDesc *staArr, uint32_t arrLen);
    int32_t (*OpenInputDevice)(uint32_t devIndex);
    int32_t (*CloseInputDevice)(uint32_t devIndex);
    int32_t (*GetInputDevice)(uint32_t devIndex, InputDeviceInfo **devInfo);
    int32_t (*GetInputDeviceList)(uint32_t *devNum, InputDeviceInfo **devList, uint32_t size);
} InputManager;

typedef struct {
    int32_t (*SetPowerStatus)(uint32_t devIndex, uint32_t status);
    int32_t (*GetPowerStatus)(uint32_t devIndex, uint32_t *status);
    int32_t (*GetDeviceType)(uint32_t devIndex, uint32_t *deviceType);
    int32_t (*GetChipInfo)(uint32_t devIndex, char *chipInfo, uint32_t length);
    int32_t (*GetVendorName)(uint32_t devIndex, char *vendorName, uint32_t length);
    int32_t (*GetChipName)(uint32_t devIndex, char *chipName, uint32_t length);
    int32_t (*SetGestureMode)(uint32_t devIndex, uint32_t gestureMode);
    int32_t (*RunCapacitanceTest)(uint32_t devIndex, uint32_t testType, char *result, uint32_t length);
    int32_t (*RunExtraCommand)(uint32_t devIndex, InputExtraCmd *cmd);
} InputController;

typedef struct {
    int32_t (*RegisterReportCallback)(uint32_t devIndex, InputEventCb *callback);
    int32_t (*UnregisterReportCallback)(uint32_t devIndex);
    int32_t (*RegisterHotPlugCallback)(InputHostCb *callback);
    int32_t (*UnregisterHotPlugCallback)(void);
} InputReporter;

typedef struct {
    InputManager *iInputManager;
    InputController *iInputController;
    InputReporter *iInputReporter;
} IInputInterface;

/* ---- Internal state ---- */
#define MAX_BATCH 64
#define MAX_EVDEV 32

typedef struct {
    bool present;
    int fd;
    uint32_t devIndex;
    uint32_t devType;
    char path[32];
    InputDeviceInfo info;
    InputEventPackage batch[MAX_BATCH];
    uint32_t batchCount;
} EvdevSlot;

static EvdevSlot g_devs[MAX_INPUT_DEV_NUM];
static InputEventCb *g_reportCb = NULL;
static InputHostCb *g_hotplugCb = NULL;
static int g_threadStarted = 0;
static int g_threadStop = 0;

/* Tiny helper: no printf/snprintf dependency */
static size_t shim_strlen(const char *s)
{
    size_t n = 0;
    while (s && s[n]) {
        n++;
    }
    return n;
}

static char *append_str(char *p, const char *end, const char *s)
{
    while (*s && p + 1 < end) {
        *p++ = *s++;
    }
    *p = '\0';
    return p;
}

static char *append_uint(char *p, const char *end, uint32_t v)
{
    char tmp[16];
    int i = 0;
    if (v == 0) {
        tmp[i++] = '0';
    } else {
        while (v > 0 && i < 15) {
            tmp[i++] = (char)('0' + (v % 10));
            v /= 10;
        }
    }
    while (i > 0 && p + 1 < end) {
        *p++ = tmp[--i];
    }
    *p = '\0';
    return p;
}

static void shim_log(const char *msg, uint32_t val, int with_val)
{
    char buf[192];
    char *p = buf;
    char *end = buf + sizeof(buf);
    p = append_str(p, end, "[hdi_evdev] ");
    p = append_str(p, end, msg);
    if (with_val) {
        p = append_uint(p, end, val);
    }
    p = append_str(p, end, "\n");
    int fd = open("/tmp/hdi_input_evdev.log", O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd >= 0) {
        (void)write(fd, buf, shim_strlen(buf));
        (void)close(fd);
    }
}

static void make_event_path(char *out, uint32_t num)
{
    char *p = out;
    char *end = out + 32;
    p = append_str(p, end, "/dev/input/event");
    (void)append_uint(p, end, num);
}

static bool test_bit(unsigned long bit, const uint8_t *arr, size_t bytes)
{
    size_t idx = bit / 8;
    if (idx >= bytes) {
        return false;
    }
    return ((arr[idx] >> (bit % 8)) & 1u) != 0;
}

static int32_t classify_evdev(int fd, uint32_t *outType)
{
    uint8_t evBits[(EV_MAX / 8) + 1];
    uint8_t absBits[(ABS_MAX / 8) + 1];
    uint8_t keyBits[(KEY_MAX / 8) + 1];

    memset(evBits, 0, sizeof(evBits));
    if (ioctl(fd, EVIOCGBIT(0, sizeof(evBits)), evBits) < 0) {
        return -1;
    }

    if (test_bit(EV_ABS, evBits, sizeof(evBits))) {
        memset(absBits, 0, sizeof(absBits));
        if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absBits)), absBits) >= 0) {
            bool hasMt = test_bit(ABS_MT_POSITION_X, absBits, sizeof(absBits)) &&
                         test_bit(ABS_MT_POSITION_Y, absBits, sizeof(absBits));
            bool hasSt = test_bit(ABS_X, absBits, sizeof(absBits)) &&
                         test_bit(ABS_Y, absBits, sizeof(absBits));
            if (hasMt || hasSt) {
                *outType = INDEV_TYPE_TOUCH;
                return 0;
            }
        }
    }

    if (test_bit(EV_KEY, evBits, sizeof(evBits))) {
        memset(keyBits, 0, sizeof(keyBits));
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keyBits)), keyBits) >= 0) {
            if (test_bit(KEY_VOLUMEUP, keyBits, sizeof(keyBits)) ||
                test_bit(KEY_VOLUMEDOWN, keyBits, sizeof(keyBits)) ||
                test_bit(KEY_POWER, keyBits, sizeof(keyBits)) ||
                test_bit(KEY_UP, keyBits, sizeof(keyBits)) ||
                test_bit(KEY_DOWN, keyBits, sizeof(keyBits)) ||
                test_bit(KEY_ENTER, keyBits, sizeof(keyBits)) ||
                test_bit(KEY_SPACE, keyBits, sizeof(keyBits)) ||
                test_bit(KEY_ESC, keyBits, sizeof(keyBits))) {
                *outType = INDEV_TYPE_KEY;
                return 0;
            }
        }
    }

    return -1;
}

static void fill_device_info(int fd, EvdevSlot *slot)
{
    struct input_id id;
    struct input_absinfo absinfo;
    char name[DEV_NAME_LEN];

    memset(&slot->info, 0, sizeof(slot->info));
    slot->info.devIndex = slot->devIndex;
    slot->info.devType = slot->devType;
    strncpy(slot->info.chipInfo, "evdev", CHIP_INFO_LEN - 1);
    strncpy(slot->info.vendorName, "oxygen", VENDOR_NAME_LEN - 1);
    strncpy(slot->info.chipName, (slot->devType == INDEV_TYPE_TOUCH) ? "ft5406" : "keys",
            CHIP_NAME_LEN - 1);

    memset(name, 0, sizeof(name));
    if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0) {
        strncpy(slot->info.attrSet.devName, name, DEV_NAME_LEN - 1);
    }

    memset(&id, 0, sizeof(id));
    if (ioctl(fd, EVIOCGID, &id) >= 0) {
        slot->info.attrSet.id.busType = id.bustype;
        slot->info.attrSet.id.vendor = id.vendor;
        slot->info.attrSet.id.product = id.product;
        slot->info.attrSet.id.version = id.version;
    }

    (void)ioctl(fd, EVIOCGBIT(0, sizeof(slot->info.abilitySet.eventType)),
                slot->info.abilitySet.eventType);
    (void)ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(slot->info.abilitySet.absCode)),
                slot->info.abilitySet.absCode);
    (void)ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(slot->info.abilitySet.keyCode)),
                slot->info.abilitySet.keyCode);
    (void)ioctl(fd, EVIOCGBIT(EV_REL, sizeof(slot->info.abilitySet.relCode)),
                slot->info.abilitySet.relCode);

    if (slot->devType == INDEV_TYPE_TOUCH) {
        static const uint32_t axes[] = {
            ABS_X, ABS_Y, ABS_MT_POSITION_X, ABS_MT_POSITION_Y,
            ABS_MT_TRACKING_ID, ABS_MT_PRESSURE, ABS_MT_TOUCH_MAJOR
        };
        for (size_t i = 0; i < sizeof(axes) / sizeof(axes[0]); i++) {
            uint32_t a = axes[i];
            memset(&absinfo, 0, sizeof(absinfo));
            if (ioctl(fd, EVIOCGABS(a), &absinfo) >= 0) {
                slot->info.attrSet.axisInfo[a].axis = (int32_t)a;
                slot->info.attrSet.axisInfo[a].min = absinfo.minimum;
                slot->info.attrSet.axisInfo[a].max = absinfo.maximum;
                slot->info.attrSet.axisInfo[a].fuzz = absinfo.fuzz;
                slot->info.attrSet.axisInfo[a].flat = absinfo.flat;
                slot->info.attrSet.axisInfo[a].range = absinfo.maximum - absinfo.minimum;
            }
        }
    }
}

static void reset_devices(void)
{
    for (int i = 0; i < MAX_INPUT_DEV_NUM; i++) {
        if (g_devs[i].fd > 0) {
            (void)close(g_devs[i].fd);
        }
        memset(&g_devs[i], 0, sizeof(g_devs[i]));
        g_devs[i].fd = -1;
    }
}

static int32_t EvdevScanInputDevice(InputDevDesc *staArr, uint32_t arrLen)
{
    if (staArr == NULL || arrLen == 0) {
        return INPUT_INVALID_PARAM;
    }

    reset_devices();
    memset(staArr, 0, arrLen * sizeof(InputDevDesc));

    /*
     * CRITICAL: OpenHarmony updater's InputEvent::HdfInit() skips devIndex == 0
     * and calls RegisterReportCallback(1, cb). So we start devIndex at 1,
     * placing touchscreens first, then key devices.
     */
    struct Candidate {
        char path[32];
        uint32_t devType;
    };
    struct Candidate cands[MAX_EVDEV];
    uint32_t nCand = 0;

    for (uint32_t i = 0; i < MAX_EVDEV && nCand < MAX_EVDEV; i++) {
        char path[32];
        make_event_path(path, i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        uint32_t devType = INDEV_TYPE_UNKNOWN;
        if (classify_evdev(fd, &devType) == 0) {
            strncpy(cands[nCand].path, path, sizeof(cands[nCand].path) - 1);
            cands[nCand].path[sizeof(cands[nCand].path) - 1] = '\0';
            cands[nCand].devType = devType;
            nCand++;
        }
        (void)close(fd);
    }

    uint32_t nextIdx = 1;
    for (int pass = 0; pass < 2; pass++) {
        uint32_t wantType = (pass == 0) ? INDEV_TYPE_TOUCH : INDEV_TYPE_KEY;
        for (uint32_t i = 0; i < nCand && nextIdx < MAX_INPUT_DEV_NUM && nextIdx < arrLen; i++) {
            if (cands[i].devType != wantType) {
                continue;
            }
            int fd = open(cands[i].path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) {
                continue;
            }
            EvdevSlot *slot = &g_devs[nextIdx];
            slot->present = true;
            slot->fd = -1;
            slot->devIndex = nextIdx;
            slot->devType = wantType;
            strncpy(slot->path, cands[i].path, sizeof(slot->path) - 1);
            fill_device_info(fd, slot);
            (void)close(fd);

            staArr[nextIdx - 1].devIndex = nextIdx;
            staArr[nextIdx - 1].devType = wantType;

            shim_log((wantType == INDEV_TYPE_TOUCH) ? "found TOUCH devIndex=" : "found KEY devIndex=",
                     nextIdx, 1);
            shim_log(slot->info.attrSet.devName, 0, 0);
            nextIdx++;
        }
    }

    shim_log("ScanInputDevice total=", nextIdx - 1, 1);
    return INPUT_SUCCESS;
}

static int32_t EvdevOpenInputDevice(uint32_t devIndex)
{
    if (devIndex == 0 || devIndex >= MAX_INPUT_DEV_NUM || !g_devs[devIndex].present) {
        return INPUT_INVALID_PARAM;
    }
    EvdevSlot *slot = &g_devs[devIndex];
    if (slot->fd >= 0) {
        return INPUT_SUCCESS;
    }
    int fd = open(slot->path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        shim_log("OpenInputDevice failed devIndex=", devIndex, 1);
        return INPUT_FAILURE;
    }
    fill_device_info(fd, slot);
    slot->fd = fd;
    slot->batchCount = 0;
    shim_log("OpenInputDevice ok devIndex=", devIndex, 1);
    return INPUT_SUCCESS;
}

static int32_t EvdevCloseInputDevice(uint32_t devIndex)
{
    if (devIndex == 0 || devIndex >= MAX_INPUT_DEV_NUM || !g_devs[devIndex].present) {
        return INPUT_INVALID_PARAM;
    }
    EvdevSlot *slot = &g_devs[devIndex];
    if (slot->fd >= 0) {
        (void)close(slot->fd);
        slot->fd = -1;
    }
    return INPUT_SUCCESS;
}

static int32_t EvdevGetInputDevice(uint32_t devIndex, InputDeviceInfo **devInfo)
{
    if (devIndex == 0 || devIndex >= MAX_INPUT_DEV_NUM || devInfo == NULL ||
        !g_devs[devIndex].present) {
        return INPUT_INVALID_PARAM;
    }
    *devInfo = &g_devs[devIndex].info;
    return INPUT_SUCCESS;
}

static int32_t EvdevGetInputDeviceList(uint32_t *devNum, InputDeviceInfo **devList, uint32_t size)
{
    if (devNum == NULL || devList == NULL || size == 0) {
        return INPUT_INVALID_PARAM;
    }
    uint32_t count = 0;
    for (uint32_t i = 1; i < MAX_INPUT_DEV_NUM && count < size; i++) {
        if (g_devs[i].present) {
            devList[count++] = &g_devs[i].info;
        }
    }
    *devNum = count;
    return INPUT_SUCCESS;
}

/* ---- InputController ---- */
static int32_t EvdevSetPowerStatus(uint32_t devIndex, uint32_t status)
{
    (void)devIndex;
    (void)status;
    return INPUT_SUCCESS;
}

static int32_t EvdevGetPowerStatus(uint32_t devIndex, uint32_t *status)
{
    (void)devIndex;
    if (status == NULL) {
        return INPUT_NULL_PTR;
    }
    *status = INPUT_RESUME;
    return INPUT_SUCCESS;
}

static int32_t EvdevGetDeviceType(uint32_t devIndex, uint32_t *deviceType)
{
    if (devIndex == 0 || devIndex >= MAX_INPUT_DEV_NUM || deviceType == NULL ||
        !g_devs[devIndex].present) {
        return INPUT_INVALID_PARAM;
    }
    *deviceType = g_devs[devIndex].devType;
    return INPUT_SUCCESS;
}

static int32_t EvdevCopyInfo(char *dst, uint32_t len, const char *src)
{
    if (dst == NULL || len == 0) {
        return INPUT_INVALID_PARAM;
    }
    strncpy(dst, src, len - 1);
    dst[len - 1] = '\0';
    return INPUT_SUCCESS;
}

static int32_t EvdevGetChipInfo(uint32_t devIndex, char *chipInfo, uint32_t length)
{
    (void)devIndex;
    return EvdevCopyInfo(chipInfo, length, "evdev");
}

static int32_t EvdevGetVendorName(uint32_t devIndex, char *vendorName, uint32_t length)
{
    (void)devIndex;
    return EvdevCopyInfo(vendorName, length, "oxygen");
}

static int32_t EvdevGetChipName(uint32_t devIndex, char *chipName, uint32_t length)
{
    if (devIndex > 0 && devIndex < MAX_INPUT_DEV_NUM && g_devs[devIndex].present) {
        return EvdevCopyInfo(chipName, length, g_devs[devIndex].info.chipName);
    }
    return EvdevCopyInfo(chipName, length, "evdev");
}

static int32_t EvdevSetGestureMode(uint32_t devIndex, uint32_t gestureMode)
{
    (void)devIndex;
    (void)gestureMode;
    return INPUT_SUCCESS;
}

static int32_t EvdevRunCapacitanceTest(uint32_t devIndex, uint32_t testType, char *result, uint32_t length)
{
    (void)devIndex;
    (void)testType;
    return EvdevCopyInfo(result, length, "SUCC");
}

static int32_t EvdevRunExtraCommand(uint32_t devIndex, InputExtraCmd *cmd)
{
    (void)devIndex;
    (void)cmd;
    return INPUT_SUCCESS;
}

/* ---- InputReporter & event polling thread ---- */
static void flush_slot_batch(EvdevSlot *slot)
{
    if (slot->batchCount == 0) {
        return;
    }
    InputEventCb *cb = __atomic_load_n(&g_reportCb, __ATOMIC_ACQUIRE);
    if (cb != NULL && cb->EventPkgCallback != NULL) {
        const InputEventPackage *ptrs[MAX_BATCH];
        for (uint32_t i = 0; i < slot->batchCount; i++) {
            ptrs[i] = &slot->batch[i];
        }
        cb->EventPkgCallback(ptrs, slot->batchCount, slot->devIndex);
    }
    slot->batchCount = 0;
}

static void *evdev_poll_thread(void *arg)
{
    (void)arg;
    shim_log("evdev poll thread started", 0, 0);

    while (!__atomic_load_n(&g_threadStop, __ATOMIC_ACQUIRE)) {
        struct shim_pollfd pfds[MAX_INPUT_DEV_NUM];
        uint32_t mapIdx[MAX_INPUT_DEV_NUM];
        unsigned long nfds = 0;

        for (uint32_t i = 1; i < MAX_INPUT_DEV_NUM; i++) {
            if (g_devs[i].present && g_devs[i].fd >= 0) {
                pfds[nfds].fd = g_devs[i].fd;
                pfds[nfds].events = POLLIN;
                pfds[nfds].revents = 0;
                mapIdx[nfds] = i;
                nfds++;
            }
        }

        if (nfds == 0) {
            (void)poll(NULL, 0, 100);
            continue;
        }

        int r = poll(pfds, nfds, 100);
        if (r <= 0) {
            continue;
        }

        for (unsigned long p = 0; p < nfds; p++) {
            if (!(pfds[p].revents & POLLIN)) {
                continue;
            }
            EvdevSlot *slot = &g_devs[mapIdx[p]];
            struct input_event evs[16];
            for (;;) {
                long n = read(pfds[p].fd, evs, sizeof(evs));
                if (n < (long)sizeof(struct input_event)) {
                    break;
                }
                int count = (int)(n / (long)sizeof(struct input_event));
                for (int k = 0; k < count; k++) {
                    InputEventPackage *pkg = &slot->batch[slot->batchCount++];
                    pkg->type = evs[k].type;
                    pkg->code = evs[k].code;
                    pkg->value = evs[k].value;
                    pkg->timestamp = (uint64_t)evs[k].input_event_sec * 1000000ULL +
                                     (uint64_t)evs[k].input_event_usec;
                    if ((evs[k].type == EV_SYN && evs[k].code == SYN_REPORT) ||
                        slot->batchCount >= MAX_BATCH) {
                        flush_slot_batch(slot);
                    }
                }
            }
            if (slot->batchCount > 0) {
                flush_slot_batch(slot);
            }
        }
    }

    return NULL;
}

static int32_t EvdevRegisterReportCallback(uint32_t devIndex, InputEventCb *callback)
{
    if (callback == NULL || callback->EventPkgCallback == NULL) {
        return INPUT_NULL_PTR;
    }
    shim_log("RegisterReportCallback devIndex=", devIndex, 1);
    __atomic_store_n(&g_reportCb, callback, __ATOMIC_RELEASE);
    __atomic_store_n(&g_threadStop, 0, __ATOMIC_RELEASE);

    int expected = 0;
    if (__atomic_compare_exchange_n(&g_threadStarted, &expected, 1, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        shim_pthread_t tid = NULL;
        int rc = pthread_create(&tid, NULL, evdev_poll_thread, NULL);
        if (rc != 0) {
            __atomic_store_n(&g_threadStarted, 0, __ATOMIC_RELEASE);
            shim_log("pthread_create failed rc=", (uint32_t)rc, 1);
            return INPUT_FAILURE;
        }
        (void)pthread_detach(tid);
    }
    return INPUT_SUCCESS;
}

static int32_t EvdevUnregisterReportCallback(uint32_t devIndex)
{
    (void)devIndex;
    __atomic_store_n(&g_reportCb, NULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_threadStop, 1, __ATOMIC_RELEASE);
    return INPUT_SUCCESS;
}

static int32_t EvdevRegisterHotPlugCallback(InputHostCb *callback)
{
    g_hotplugCb = callback;
    return INPUT_SUCCESS;
}

static int32_t EvdevUnregisterHotPlugCallback(void)
{
    g_hotplugCb = NULL;
    return INPUT_SUCCESS;
}

/* ---- Exported entry points ---- */
__attribute__((visibility("default")))
int32_t GetInputInterface(IInputInterface **interface)
{
    if (interface == NULL) {
        return INPUT_NULL_PTR;
    }

    IInputInterface *ifc = (IInputInterface *)calloc(1, sizeof(IInputInterface));
    InputManager *mgr = (InputManager *)calloc(1, sizeof(InputManager));
    InputController *ctrl = (InputController *)calloc(1, sizeof(InputController));
    InputReporter *rep = (InputReporter *)calloc(1, sizeof(InputReporter));

    if (!ifc || !mgr || !ctrl || !rep) {
        free(ifc);
        free(mgr);
        free(ctrl);
        free(rep);
        return INPUT_NOMEM;
    }

    mgr->ScanInputDevice = EvdevScanInputDevice;
    mgr->OpenInputDevice = EvdevOpenInputDevice;
    mgr->CloseInputDevice = EvdevCloseInputDevice;
    mgr->GetInputDevice = EvdevGetInputDevice;
    mgr->GetInputDeviceList = EvdevGetInputDeviceList;

    ctrl->SetPowerStatus = EvdevSetPowerStatus;
    ctrl->GetPowerStatus = EvdevGetPowerStatus;
    ctrl->GetDeviceType = EvdevGetDeviceType;
    ctrl->GetChipInfo = EvdevGetChipInfo;
    ctrl->GetVendorName = EvdevGetVendorName;
    ctrl->GetChipName = EvdevGetChipName;
    ctrl->SetGestureMode = EvdevSetGestureMode;
    ctrl->RunCapacitanceTest = EvdevRunCapacitanceTest;
    ctrl->RunExtraCommand = EvdevRunExtraCommand;

    rep->RegisterReportCallback = EvdevRegisterReportCallback;
    rep->UnregisterReportCallback = EvdevUnregisterReportCallback;
    rep->RegisterHotPlugCallback = EvdevRegisterHotPlugCallback;
    rep->UnregisterHotPlugCallback = EvdevUnregisterHotPlugCallback;

    ifc->iInputManager = mgr;
    ifc->iInputController = ctrl;
    ifc->iInputReporter = rep;

    *interface = ifc;
    shim_log("GetInputInterface ok", 0, 0);
    return INPUT_SUCCESS;
}

__attribute__((visibility("default")))
void ReleaseInputInterface(IInputInterface **inputInterface)
{
    if (inputInterface == NULL || *inputInterface == NULL) {
        return;
    }
    IInputInterface *ifc = *inputInterface;
    __atomic_store_n(&g_threadStop, 1, __ATOMIC_RELEASE);
    reset_devices();
    free(ifc->iInputManager);
    free(ifc->iInputController);
    free(ifc->iInputReporter);
    free(ifc);
    *inputInterface = NULL;
}
