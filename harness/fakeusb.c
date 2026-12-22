// Fake libusb-1.0 used to run the vendor's libvdso.so against a simulated
// Instrustar device. Every bulk transfer is forwarded to a Python simulator
// (devsim.py) over a UNIX socket, one connection per call so that blocking IN
// reads on one thread never stall OUT writes on another.
#define _GNU_SOURCE
#include <libusb-1.0/libusb.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <time.h>

struct libusb_device { int dummy; };
struct libusb_device_handle { int dummy; };
struct libusb_context { int dummy; };

static struct libusb_device g_dev;
static struct libusb_device_handle g_handle;
static struct libusb_context g_ctx;

static const char *sock_path(void) {
    const char *p = getenv("DEVSIM_SOCK");
    return p ? p : "/tmp/devsim.sock";
}

static int sim_connect(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a; memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, sock_path(), sizeof a.sun_path - 1);
    for (int i = 0; i < 50; i++) {
        if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0) return fd;
        usleep(100000);
    }
    fprintf(stderr, "[fakeusb] cannot connect to simulator\n");
    exit(2);
}

static int read_full(int fd, void *buf, int n) {
    int got = 0;
    while (got < n) {
        int r = (int)read(fd, (char *)buf + got, n - got);
        if (r <= 0) return -1;
        got += r;
    }
    return got;
}

static int write_full(int fd, const void *buf, int n) {
    int put = 0;
    while (put < n) {
        int r = (int)write(fd, (const char *)buf + put, n - put);
        if (r <= 0) return -1;
        put += r;
    }
    return put;
}

int LIBUSB_CALL libusb_init(libusb_context **ctx) { if (ctx) *ctx = &g_ctx; return 0; }
void LIBUSB_CALL libusb_exit(libusb_context *ctx) { (void)ctx; }
int LIBUSB_CALL libusb_has_capability(uint32_t cap) { (void)cap; return 0; }
const char *LIBUSB_CALL libusb_error_name(int code) {
    static char b[32]; snprintf(b, sizeof b, "LIBUSB_ERR(%d)", code); return b;
}

ssize_t LIBUSB_CALL libusb_get_device_list(libusb_context *ctx, libusb_device ***list) {
    (void)ctx;
    static libusb_device *l[2];
    l[0] = &g_dev; l[1] = NULL;
    *list = l;
    return 1;
}
void LIBUSB_CALL libusb_free_device_list(libusb_device **list, int unref) { (void)list; (void)unref; }

int LIBUSB_CALL libusb_get_device_descriptor(libusb_device *dev, struct libusb_device_descriptor *d) {
    (void)dev;
    memset(d, 0, sizeof *d);
    d->bLength = 18; d->bDescriptorType = 1; d->bcdUSB = 0x0200;
    d->bMaxPacketSize0 = 64; d->idVendor = 0xD4A2;
    const char *pid = getenv("FAKE_PID");
    d->idProduct = pid ? (uint16_t)strtol(pid, NULL, 16) : 0x5661;
    d->bcdDevice = 0x0100; d->bNumConfigurations = 1;
    return 0;
}

static struct libusb_endpoint_descriptor g_eps[3];
static struct libusb_interface_descriptor g_alt;
static struct libusb_interface g_if;
static struct libusb_config_descriptor g_cfg;

int LIBUSB_CALL libusb_get_config_descriptor(libusb_device *dev, uint8_t idx, struct libusb_config_descriptor **config) {
    (void)dev; (void)idx;
    uint8_t addrs[3] = {0x01, 0x81, 0x82};
    for (int i = 0; i < 3; i++) {
        memset(&g_eps[i], 0, sizeof g_eps[i]);
        g_eps[i].bLength = 7; g_eps[i].bDescriptorType = 5;
        g_eps[i].bEndpointAddress = addrs[i]; g_eps[i].bmAttributes = 2;
        g_eps[i].wMaxPacketSize = 512;
    }
    memset(&g_alt, 0, sizeof g_alt);
    g_alt.bLength = 9; g_alt.bDescriptorType = 4; g_alt.bNumEndpoints = 3;
    g_alt.bInterfaceClass = 0xFF; g_alt.endpoint = g_eps;
    g_if.altsetting = &g_alt; g_if.num_altsetting = 1;
    memset(&g_cfg, 0, sizeof g_cfg);
    g_cfg.bLength = 9; g_cfg.bDescriptorType = 2; g_cfg.wTotalLength = 9 + 9 + 21;
    g_cfg.bNumInterfaces = 1; g_cfg.bConfigurationValue = 1; g_cfg.interface = &g_if;
    *config = &g_cfg;
    return 0;
}
void LIBUSB_CALL libusb_free_config_descriptor(struct libusb_config_descriptor *c) { (void)c; }
int LIBUSB_CALL libusb_get_ss_endpoint_companion_descriptor(libusb_context *ctx,
        const struct libusb_endpoint_descriptor *ep, struct libusb_ss_endpoint_companion_descriptor **out) {
    (void)ctx; (void)ep; (void)out; return LIBUSB_ERROR_NOT_FOUND;
}
void LIBUSB_CALL libusb_free_ss_endpoint_companion_descriptor(struct libusb_ss_endpoint_companion_descriptor *d) { (void)d; }
uint8_t LIBUSB_CALL libusb_get_bus_number(libusb_device *dev) { (void)dev; return 1; }
uint8_t LIBUSB_CALL libusb_get_device_address(libusb_device *dev) { (void)dev; return 7; }
int LIBUSB_CALL libusb_get_device_speed(libusb_device *dev) { (void)dev; return LIBUSB_SPEED_HIGH; }
int LIBUSB_CALL libusb_open(libusb_device *dev, libusb_device_handle **h) { (void)dev; *h = &g_handle; return 0; }
void LIBUSB_CALL libusb_close(libusb_device_handle *h) { (void)h; }
int LIBUSB_CALL libusb_claim_interface(libusb_device_handle *h, int n) { (void)h; (void)n; return 0; }
int LIBUSB_CALL libusb_release_interface(libusb_device_handle *h, int n) { (void)h; (void)n; return 0; }
int LIBUSB_CALL libusb_hotplug_register_callback(libusb_context *ctx, libusb_hotplug_event events, libusb_hotplug_flag flags, int vid, int pid,
        int cls, libusb_hotplug_callback_fn cb, void *ud, libusb_hotplug_callback_handle *h) {
    (void)ctx; (void)events; (void)flags; (void)vid; (void)pid; (void)cls; (void)cb; (void)ud;
    if (h) *h = 1; return 0;
}
void LIBUSB_CALL libusb_hotplug_deregister_callback(libusb_context *ctx, libusb_hotplug_callback_handle h) { (void)ctx; (void)h; }
int LIBUSB_CALL libusb_handle_events_timeout(libusb_context *ctx, struct timeval *tv) {
    (void)ctx; usleep(tv ? (useconds_t)(tv->tv_sec * 1000000 + tv->tv_usec) : 100000); return 0;
}

// Wire format to simulator: 'O'|'I', ep(1), len(4 LE), timeout(4 LE), payload(len for 'O')
// Reply for 'I': status(4 LE signed), n(4 LE), data(n)
int LIBUSB_CALL libusb_bulk_transfer(libusb_device_handle *h, unsigned char ep, unsigned char *data,
        int length, int *transferred, unsigned int timeout) {
    (void)h;
    int fd = sim_connect();
    unsigned char hdr[10];
    hdr[0] = (ep & 0x80) ? 'I' : 'O';
    hdr[1] = ep;
    memcpy(hdr + 2, &length, 4);
    memcpy(hdr + 6, &timeout, 4);
    write_full(fd, hdr, 10);
    int status = 0, n = 0;
    if (!(ep & 0x80)) {
        write_full(fd, data, length);
        if (read_full(fd, &status, 4) < 0) status = LIBUSB_ERROR_IO;
        n = length;
    } else {
        if (read_full(fd, &status, 4) < 0 || read_full(fd, &n, 4) < 0) { status = LIBUSB_ERROR_IO; n = 0; }
        if (n > length) n = length;
        if (n > 0) read_full(fd, data, n);
    }
    close(fd);
    if (transferred) *transferred = n;
    return status;
}
