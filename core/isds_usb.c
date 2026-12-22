/*
 * isds_usb.c - libusb-1.0 transport for the isds core (macOS / Linux).
 *
 * The control endpoint (0x81) is read continuously by a background thread,
 * because the device sends unsolicited notifications there; messages are
 * queued and handed out by read_ctrl(). The data endpoint is read with a queue
 * of transfers that is kept full for the whole record (see read_data below).
 */
#include "isds.h"

#include <libusb.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>

#define QCAP 64
#define MSGMAX 1024

/* Sample data. The ISDS205 sends a record while it is recording it, and when no
 * IN transfer is waiting on the data endpoint it drops samples instead of
 * holding them back. Reading in a loop of synchronous transfers leaves the
 * endpoint idle between them and loses 3-20 KB each time at 16 MSa/s. So the
 * whole record is read through DQ_N transfers that are queued all the time;
 * their data is handed out in order. */
#define DQ_N 16
#define DQ_SIZE (64 * 1024)

struct usbt;
typedef struct {
    struct usbt *u;
    struct libusb_transfer *xf;
    uint8_t *buf;
    int len;                    /* bytes asked for */
    int off;                    /* bytes already handed out */
    int state;                  /* 0 free, 1 queued, 2 done (atomic) */
} dslot_t;

typedef struct usbt {
    libusb_context *ctx;
    libusb_device_handle *h;
    uint8_t ep_out, ep_ctrl, ep_data;
    int iface;
    pthread_t thr;
    volatile int stop;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int qhead, qcount;
    int qlen[QCAP];
    uint8_t q[QCAP][MSGMAX];
    volatile int dead;
    /* data stream (only the thread that calls read_data touches these, apart
     * from each slot's state and ds_event, which the transfer callback sets) */
    dslot_t ds[DQ_N];
    int ds_active;
    uint8_t *ds_dst;            /* where the next bytes go: the caller's next buf */
    size_t ds_want;             /* bytes still expected for this record */
    size_t ds_unq;              /* bytes not yet covered by a queued transfer */
    int ds_head, ds_tail, ds_used;
    int ds_err;
    int ds_event;
} usbt_t;

static int map_err(int r)
{
    if (r == LIBUSB_ERROR_TIMEOUT) return ISDS_ERR_TIMEOUT;
    if (r == LIBUSB_ERROR_NO_DEVICE) return ISDS_ERR_NODEV;
    return ISDS_ERR_IO;
}

/* The firmware sends control messages in 64-byte packets. On a high-speed
 * link each 64-byte packet is a "short" packet and ends the USB transfer, so a
 * message longer than 63 bytes (the 300-byte descriptor block) arrives as
 * several transfers: 64, 64, ..., then one shorter than 64. Join them back
 * into one message, like the vendor's reader does (it allows up to 16). */
#define CHUNK 64
#define CHUNK_WAIT_MS 250

static void *ctrl_thread(void *arg)
{
    usbt_t *u = arg;
    uint8_t buf[MSGMAX];
    while (!u->stop) {
        int got = 0;
        int r = libusb_bulk_transfer(u->h, u->ep_ctrl, buf, sizeof buf, &got, 200);
        while (got > 0 && got % CHUNK == 0 && got < MSGMAX && !u->stop) {
            int more = 0;
            int r2 = libusb_bulk_transfer(u->h, u->ep_ctrl, buf + got, MSGMAX - got, &more, CHUNK_WAIT_MS);
            got += more;
            if (r2 == LIBUSB_ERROR_NO_DEVICE) r = r2;
            if (r2 < 0 || more % CHUNK != 0 || more == 0) break;
        }
        if (got > 0) {
            pthread_mutex_lock(&u->mu);
            if (u->qcount == QCAP) {               /* drop oldest */
                u->qhead = (u->qhead + 1) % QCAP;
                u->qcount--;
            }
            int slot = (u->qhead + u->qcount) % QCAP;
            memcpy(u->q[slot], buf, (size_t)got);
            u->qlen[slot] = got;
            u->qcount++;
            pthread_cond_signal(&u->cv);
            pthread_mutex_unlock(&u->mu);
        }
        if (r == LIBUSB_ERROR_NO_DEVICE || r == LIBUSB_ERROR_IO) {
            if (r == LIBUSB_ERROR_NO_DEVICE) { u->dead = 1; break; }
            struct timespec ts = {0, 20 * 1000000};
            nanosleep(&ts, NULL);
        }
    }
    pthread_mutex_lock(&u->mu);
    pthread_cond_broadcast(&u->cv);
    pthread_mutex_unlock(&u->mu);
    return NULL;
}

static int t_write(void *ctx, const uint8_t *buf, int len, int timeout_ms)
{
    usbt_t *u = ctx;
    int done = 0;
    int r = libusb_bulk_transfer(u->h, u->ep_out, (unsigned char *)buf, len, &done, (unsigned)timeout_ms);
    if (r < 0) return map_err(r);
    return done;
}

static int t_read_ctrl(void *ctx, uint8_t *buf, int maxlen, int timeout_ms)
{
    usbt_t *u = ctx;
    pthread_mutex_lock(&u->mu);
    if (u->qcount == 0 && timeout_ms > 0 && !u->dead) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += timeout_ms / 1000;
        ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        while (u->qcount == 0 && !u->dead) {
            if (pthread_cond_timedwait(&u->cv, &u->mu, &ts) == ETIMEDOUT) break;
        }
    }
    int n;
    if (u->qcount == 0) {
        n = u->dead ? ISDS_ERR_NODEV : ISDS_ERR_TIMEOUT;
    } else {
        int slot = u->qhead;
        n = u->qlen[slot] < maxlen ? u->qlen[slot] : maxlen;
        memcpy(buf, u->q[slot], (size_t)n);
        u->qhead = (u->qhead + 1) % QCAP;
        u->qcount--;
    }
    pthread_mutex_unlock(&u->mu);
    return n;
}

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void LIBUSB_CALL ds_done(struct libusb_transfer *t)
{
    dslot_t *s = t->user_data;
    __atomic_store_n(&s->state, 2, __ATOMIC_RELEASE);
    __atomic_store_n(&s->u->ds_event, 1, __ATOMIC_RELEASE);
}

/* run libusb's event handling for up to ms (another thread may be doing it) */
static void ds_wait(usbt_t *u, int ms)
{
    struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
    libusb_handle_events_timeout_completed(u->ctx, &tv, &u->ds_event);
}

/* keep DQ_N transfers queued while part of the record is not yet covered */
static void ds_fill(usbt_t *u)
{
    while (u->ds_used < DQ_N && u->ds_unq > 0 && !u->ds_err) {
        dslot_t *s = &u->ds[u->ds_tail];
        int len = u->ds_unq < DQ_SIZE ? (int)u->ds_unq : DQ_SIZE;
        libusb_fill_bulk_transfer(s->xf, u->h, u->ep_data, s->buf, len, ds_done, s, 0);
        s->len = len;
        s->off = 0;
        __atomic_store_n(&s->state, 1, __ATOMIC_RELEASE);
        int r = libusb_submit_transfer(s->xf);
        if (r < 0) {
            __atomic_store_n(&s->state, 0, __ATOMIC_RELEASE);
            if (r == LIBUSB_ERROR_NO_DEVICE) u->dead = 1;
            u->ds_err = map_err(r);
            break;
        }
        u->ds_unq -= (size_t)len;
        u->ds_tail = (u->ds_tail + 1) % DQ_N;
        u->ds_used++;
    }
}

/* hand out finished transfers in queue order: up to maxlen bytes at ds_dst */
static int ds_take(usbt_t *u, int maxlen)
{
    int out = 0;
    while (u->ds_used > 0 && out < maxlen && !u->ds_err) {
        dslot_t *s = &u->ds[u->ds_head];
        if (__atomic_load_n(&s->state, __ATOMIC_ACQUIRE) != 2) break;
        struct libusb_transfer *t = s->xf;
        if (t->status != LIBUSB_TRANSFER_COMPLETED) {
            if (t->status == LIBUSB_TRANSFER_NO_DEVICE) u->dead = 1;
            u->ds_err = u->dead ? ISDS_ERR_NODEV : ISDS_ERR_IO;
            break;
        }
        int avail = t->actual_length - s->off;
        if ((size_t)avail > u->ds_want) avail = (int)u->ds_want;
        int n = avail < maxlen - out ? avail : maxlen - out;
        memcpy(u->ds_dst, s->buf + s->off, (size_t)n);
        u->ds_dst += n;
        u->ds_want -= (size_t)n;
        s->off += n;
        out += n;
        if (s->off < t->actual_length && u->ds_want > 0) break;     /* caller wants no more now */
        /* a short transfer leaves part of the record uncovered: queue it again */
        if (t->actual_length < s->len) u->ds_unq += (size_t)(s->len - t->actual_length);
        if (u->ds_unq > u->ds_want) u->ds_unq = u->ds_want;
        __atomic_store_n(&s->state, 0, __ATOMIC_RELEASE);
        u->ds_head = (u->ds_head + 1) % DQ_N;
        u->ds_used--;
    }
    return out;
}

/* drop the record in progress: cancel what is queued and wait for it */
static void ds_stop(usbt_t *u)
{
    int queued = 0;
    for (int i = 0; i < DQ_N; i++)
        if (__atomic_load_n(&u->ds[i].state, __ATOMIC_ACQUIRE) == 1) { libusb_cancel_transfer(u->ds[i].xf); queued = 1; }
    uint64_t end = mono_ms() + 2000;
    while (queued && mono_ms() < end) {
        queued = 0;
        for (int i = 0; i < DQ_N; i++)
            if (__atomic_load_n(&u->ds[i].state, __ATOMIC_ACQUIRE) == 1) queued = 1;
        if (queued) { __atomic_store_n(&u->ds_event, 0, __ATOMIC_RELEASE); ds_wait(u, 50); }
    }
    if (queued) u->dead = 1;              /* a transfer that will not finish: give up on the device */
    else for (int i = 0; i < DQ_N; i++) u->ds[i].state = 0;
    u->ds_head = u->ds_tail = u->ds_used = 0;
    u->ds_active = 0;
    u->ds_dst = NULL;
    u->ds_want = u->ds_unq = 0;
    u->ds_err = 0;
}

static int t_read_data(void *ctx, uint8_t *buf, int maxlen, int timeout_ms)
{
    usbt_t *u = ctx;
    if (u->dead) return ISDS_ERR_NODEV;
    if (maxlen <= 0 || !buf) { if (u->ds_active) ds_stop(u); return 0; }
    if (!u->ds_active || buf != u->ds_dst) {
        /* a new record (or the caller gave up on the last one) */
        if (u->ds_active) ds_stop(u);
        if (u->dead) return ISDS_ERR_NODEV;
        u->ds_active = 1;
        u->ds_dst = buf;
        u->ds_want = u->ds_unq = (size_t)maxlen;
    } else if ((size_t)maxlen > u->ds_want) {
        u->ds_unq += (size_t)maxlen - u->ds_want;
        u->ds_want = (size_t)maxlen;
    }
    ds_fill(u);
    uint64_t end = mono_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);
    for (;;) {
        __atomic_store_n(&u->ds_event, 0, __ATOMIC_RELEASE);
        int n = ds_take(u, maxlen);
        if (u->ds_err) {
            int e = u->ds_err;
            ds_stop(u);
            if (n > 0) return n;
            return e;
        }
        ds_fill(u);
        if (u->ds_want == 0 && u->ds_used == 0) u->ds_active = 0;   /* record complete */
        if (n > 0) return n;
        if (!u->ds_used) return 0;
        uint64_t t = mono_ms();
        if (t >= end) return 0;
        uint64_t left = end - t;
        ds_wait(u, left > 100 ? 100 : (int)left);
        if (u->dead) { ds_stop(u); return ISDS_ERR_NODEV; }
    }
}

static void t_close(void *ctx)
{
    usbt_t *u = ctx;
    if (!u) return;
    if (u->ds_active) ds_stop(u);
    u->stop = 1;
    pthread_join(u->thr, NULL);
    libusb_release_interface(u->h, u->iface);
    libusb_close(u->h);
    for (int i = 0; i < DQ_N; i++) {
        if (u->ds[i].xf && !__atomic_load_n(&u->ds[i].state, __ATOMIC_ACQUIRE)) libusb_free_transfer(u->ds[i].xf);
        free(u->ds[i].buf);
    }
    libusb_exit(u->ctx);
    pthread_mutex_destroy(&u->mu);
    pthread_cond_destroy(&u->cv);
    free(u);
}

static int find_endpoints(libusb_device *dev, usbt_t *u)
{
    struct libusb_config_descriptor *cfg = NULL;
    if (libusb_get_active_config_descriptor(dev, &cfg) != 0 &&
        libusb_get_config_descriptor(dev, 0, &cfg) != 0) return 0;
    int ok = 0;
    for (int i = 0; i < cfg->bNumInterfaces && !ok; i++) {
        const struct libusb_interface *itf = &cfg->interface[i];
        for (int a = 0; a < itf->num_altsetting && !ok; a++) {
            const struct libusb_interface_descriptor *d = &itf->altsetting[a];
            uint8_t out = 0, in1 = 0, in2 = 0;
            for (int e = 0; e < d->bNumEndpoints; e++) {
                const struct libusb_endpoint_descriptor *ep = &d->endpoint[e];
                if ((ep->bmAttributes & 3) != LIBUSB_TRANSFER_TYPE_BULK) continue;
                if (ep->bEndpointAddress & 0x80) {
                    if (ep->bEndpointAddress == 0x81) in1 = 0x81;
                    else if (!in2) in2 = ep->bEndpointAddress;
                } else if (!out) out = ep->bEndpointAddress;
            }
            if (out && in1 && in2) {
                u->ep_out = out; u->ep_ctrl = in1; u->ep_data = in2;
                u->iface = d->bInterfaceNumber;
                ok = 1;
            }
        }
    }
    libusb_free_config_descriptor(cfg);
    return ok;
}

int isds_usb_open(isds_transport_t *tr, char *errbuf, int errlen)
{
    usbt_t *u = calloc(1, sizeof *u);
    if (!u) return ISDS_ERR_NOMEM;
    if (libusb_init(&u->ctx) != 0) { free(u); snprintf(errbuf, errlen, "libusb_init failed"); return ISDS_ERR_IO; }

    libusb_device **list = NULL;
    ssize_t cnt = libusb_get_device_list(u->ctx, &list);
    libusb_device *found = NULL;
    for (ssize_t i = 0; i < cnt; i++) {
        struct libusb_device_descriptor dd;
        if (libusb_get_device_descriptor(list[i], &dd) != 0) continue;
        if (dd.idVendor == ISDS_VID && (dd.idProduct == ISDS_PID_ISDS || dd.idProduct == ISDS_PID_MSO2021)) {
            found = list[i];
            break;
        }
    }
    int rc = ISDS_ERR_NODEV;
    if (!found) {
        snprintf(errbuf, errlen, "no device with USB ID d4a2:5661 or d4a2:5662 is connected");
        goto fail;
    }
    if (!find_endpoints(found, u)) {
        snprintf(errbuf, errlen, "device has an unexpected endpoint layout");
        rc = ISDS_ERR_PROTO;
        goto fail;
    }
    int r = libusb_open(found, &u->h);
    if (r != 0) {
        snprintf(errbuf, errlen, "cannot open the USB device: %s", libusb_strerror(r));
        rc = ISDS_ERR_IO;
        goto fail;
    }
    libusb_set_auto_detach_kernel_driver(u->h, 1);
    r = libusb_claim_interface(u->h, u->iface);
    if (r != 0) {
        snprintf(errbuf, errlen, "cannot claim the USB interface (is another program using the scope?): %s",
                 libusb_strerror(r));
        libusb_close(u->h);
        rc = ISDS_ERR_IO;
        goto fail;
    }
    libusb_free_device_list(list, 1);
    list = NULL;

    for (int i = 0; i < DQ_N; i++) {
        u->ds[i].u = u;
        u->ds[i].xf = libusb_alloc_transfer(0);
        u->ds[i].buf = malloc(DQ_SIZE);
        if (!u->ds[i].xf || !u->ds[i].buf) {
            for (int k = 0; k <= i; k++) { if (u->ds[k].xf) libusb_free_transfer(u->ds[k].xf); free(u->ds[k].buf); }
            libusb_release_interface(u->h, u->iface);
            libusb_close(u->h);
            libusb_exit(u->ctx);
            free(u);
            snprintf(errbuf, errlen, "out of memory");
            return ISDS_ERR_NOMEM;
        }
    }

    pthread_mutex_init(&u->mu, NULL);
    pthread_cond_init(&u->cv, NULL);
    if (pthread_create(&u->thr, NULL, ctrl_thread, u) != 0) {
        for (int i = 0; i < DQ_N; i++) { libusb_free_transfer(u->ds[i].xf); free(u->ds[i].buf); }
        libusb_release_interface(u->h, u->iface);
        libusb_close(u->h);
        libusb_exit(u->ctx);
        free(u);
        snprintf(errbuf, errlen, "cannot start USB reader thread");
        return ISDS_ERR_IO;
    }
    tr->ctx = u;
    tr->write = t_write;
    tr->read_ctrl = t_read_ctrl;
    tr->read_data = t_read_data;
    tr->close = t_close;
    return ISDS_OK;

fail:
    if (list) libusb_free_device_list(list, 1);
    libusb_exit(u->ctx);
    free(u);
    return rc;
}

int isds_usb_present(void)
{
    libusb_context *ctx = NULL;
    if (libusb_init(&ctx) != 0) return 0;
    libusb_device **list = NULL;
    ssize_t cnt = libusb_get_device_list(ctx, &list);
    int found = 0;
    for (ssize_t i = 0; i < cnt && !found; i++) {
        struct libusb_device_descriptor dd;
        if (libusb_get_device_descriptor(list[i], &dd) == 0 && dd.idVendor == ISDS_VID &&
            (dd.idProduct == ISDS_PID_ISDS || dd.idProduct == ISDS_PID_MSO2021)) found = 1;
    }
    if (list) libusb_free_device_list(list, 1);
    libusb_exit(ctx);
    return found;
}
