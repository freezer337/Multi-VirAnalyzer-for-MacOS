/*
 * isds.c - protocol core for Instrustar ISDS USB oscilloscopes.
 * See PROTOCOL.md for the wire format this implements.
 */
#include "isds.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FID_SYS   0x00
#define FID_OSC   0x02

/* oscilloscope command codes */
#define C_START       0x01
#define C_SAMPLE      0x02
#define C_READ        0x03
#define C_ZOOM        0x04
#define C_INZOOM      0x06
#define C_SAMPLECTRL  0x08
#define C_STOP        0x10
#define C_TRIGMODE    0x11
#define C_RESET       0x12
#define C_TRIGLEVEL   0x13
#define C_TRIGSRC     0x14
#define C_TRIGSTYLE   0x18
#define C_ACDC        0x19
#define C_TRIGSENSE   0x24
#define C_FORCE       0x25
#define C_NOTIFY      0xFF

static const uint8_t RESET_SEQ[10] = {0xff,0xff,0xff,0xff,0xff,0x11,0x22,0x33,0x44,0x55};

struct isds_dev {
    isds_transport_t tr;
    isds_info_t info;
    isds_family_t fam;
    int mdso;
    isds_log_fn log;
    void *log_user;
    volatile int cancel;
    size_t xfer_got;                /* bytes of the current record received so far */
    uint64_t unsupported_logged;    /* commands already reported as unsupported */

    int rate_idx;
    int atten_idx[2], gain_idx[2];
    int range_min_mv[2], range_max_mv[2];
    int probe[2];
    int acdc[2];
    int trig_mode;
    uint32_t trig_style;
    int trig_src;          /* 0 = CH1, 1 = CH2 */
    double trig_level_v;
    double sense_div, sense_v;
    int pretrig;
    int primed;

    /* last trigger information received from the device */
    int have_trig;
    uint32_t trig_pos;
    uint8_t trig_mode_rx;
    int trig_ad[2];

    uint8_t *buf;
    size_t bufcap;
};

/* ------------------------------------------------------------------ util */

static void logf_(isds_dev_t *d, const char *fmt, ...)
{
    if (!d || !d->log) return;
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    d->log(d->log_user, tmp);
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

static uint32_t rd_be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint16_t rd_be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

const char *isds_strerror(int err)
{
    switch (err) {
    case ISDS_OK: return "ok";
    case ISDS_ERR_IO: return "USB I/O error";
    case ISDS_ERR_TIMEOUT: return "timeout";
    case ISDS_ERR_PROTO: return "unexpected reply from device";
    case ISDS_ERR_ARG: return "invalid argument";
    case ISDS_ERR_NOMEM: return "out of memory";
    case ISDS_ERR_NODEV: return "no Instrustar scope found";
    case ISDS_ERR_CANCEL: return "cancelled";
    default: return "error";
    }
}

/* ------------------------------------------------------------ info parse */

isds_family_t isds_family_from_model(const char *m)
{
    if (!strncmp(m, "ISDS2062", 8)) return ISDS_FAMILY_2062;
    if (!strncmp(m, "ISDS210", 7) || !strncmp(m, "DDSO", 4) || !strncmp(m, "HDSO", 4) ||
        !strncmp(m, "ISMSO20A", 8)) return ISDS_FAMILY_210;
    if (!strncmp(m, "ISDS220", 7)) return ISDS_FAMILY_220;
    if (!strncmp(m, "ISDS205", 7) || !strncmp(m, "MDSO", 4)) return ISDS_FAMILY_205;
    if (!strncmp(m, "CARD", 4)) return ISDS_FAMILY_CARD;
    return ISDS_FAMILY_205;
}

typedef struct { const uint8_t *p; int len, pos, err; } rd_t;

static int need(rd_t *r, int n) { if (r->pos + n > r->len) { r->err = 1; return 0; } return 1; }
static uint8_t  u8(rd_t *r)  { if (!need(r, 1)) return 0; return r->p[r->pos++]; }
static uint16_t b16(rd_t *r) { if (!need(r, 2)) return 0; uint16_t v = rd_be16(r->p + r->pos); r->pos += 2; return v; }
static uint32_t b32(rd_t *r) { if (!need(r, 4)) return 0; uint32_t v = rd_be32(r->p + r->pos); r->pos += 4; return v; }

static void parse_osc(rd_t *r, isds_info_t *in)
{
    uint8_t proto = in->proto;
    u8(r);                                   /* block type (2) */
    in->nch = u8(r);
    for (int i = 0; i < in->nch; i++) {
        uint8_t id = u8(r);
        if (i < ISDS_MAX_CH) in->ch_ids[i] = id;
    }
    if (in->nch > ISDS_MAX_CH) in->nch = ISDS_MAX_CH;
    int nr = u8(r);
    in->nrates = 0;
    for (int i = 0; i < nr; i++) {
        uint32_t rate;
        if (proto > 9) {                     /* [index into data array, divisor] */
            uint8_t idx = u8(r), div = u8(r);
            uint32_t base = (idx < in->data_array_n) ? in->data_array[idx] : 0;
            rate = div ? base / div : 0;
        } else {
            rate = b32(r);
        }
        if (in->nrates < ISDS_MAX_RATES) in->rates[in->nrates++] = rate;
    }
    in->bits = u8(r);
    in->sign = u8(r);
    in->ad_min_v = (int32_t)b32(r) / 1000.0;
    in->ad_max_v = (int32_t)b32(r) / 1000.0;
    if (proto > 6) {
        int n = u8(r);
        in->natten = 0;
        for (int i = 0; i < n; i++) {
            uint16_t a = b16(r);
            if (in->natten < ISDS_MAX_ATTEN) in->atten[in->natten++] = a;
        }
    } else {
        in->natten = 1;
        in->atten[0] = b16(r);
    }
    in->ad_bias_mv = b16(r);
    int ng = u8(r);
    in->ngain = 0;
    int na_wire = (proto > 6) ? in->natten : 1;
    for (int g = 0; g < ng; g++) {
        uint16_t gl = b16(r);
        double cl[ISDS_MAX_ATTEN] = {0}, cr[ISDS_MAX_ATTEN] = {0};
        for (int a = 0; a < na_wire; a++) { double v = (int32_t)b32(r) / 1000.0; if (a < ISDS_MAX_ATTEN) cl[a] = v; }
        uint16_t gr = b16(r);
        for (int a = 0; a < na_wire; a++) { double v = (int32_t)b32(r) / 1000.0; if (a < ISDS_MAX_ATTEN) cr[a] = v; }
        if (in->ngain < ISDS_MAX_GAIN) {
            in->gain_l[in->ngain] = gl;
            in->gain_r[in->ngain] = gr;
            memcpy(in->cal_l[in->ngain], cl, sizeof cl);
            memcpy(in->cal_r[in->ngain], cr, sizeof cr);
            in->ngain++;
        }
    }
    if (proto > 6) {
        in->nadc = u8(r);
        for (int c = 0; c < in->nch; c++)
            for (int k = 0; k < in->nadc; k++) {
                uint8_t v = u8(r);
                if (c < ISDS_MAX_CH && k < 16) in->adc_adjust[c][k] = v;
            }
    }
    in->depth_k = b16(r);
    in->min_uv = b16(r);
    in->range_min_mv = (int32_t)b32(r);
    in->range_max_mv = (int32_t)b32(r);
    in->trig_count = u8(r);
    in->trig_styles = (proto > 9) ? b32(r) : b16(r);
    in->trig_sources = u8(r);
    in->trig_pretrigger = u8(r);
    in->trig_level = u8(r);
    if (proto > 9) {
        in->trig_sense = u8(r);
        in->trig_force = u8(r);
        in->trig_holdoff = u8(r);
    }
    if (proto > 5) {
        in->ext_trig_count = u8(r);
        in->ext_trig_styles = u8(r);
    }
    if (proto > 6) in->acdc = u8(r);
    in->has_osc = !r->err;
}

/* Recorder block (type 4, "recorddes"). Not used for the scope itself, but it
 * has to be read to reach what follows it. Each "same as the scope" section is
 * a single 0 byte; otherwise the full section follows. */
static void parse_rec(rd_t *r, isds_info_t *in)
{
    uint8_t proto = in->proto;
    u8(r);                                   /* block type (4) */
    int nch = u8(r);
    for (int i = 0; i < nch; i++) u8(r);
    int nr = u8(r);
    in->rec_nrates = 0;
    for (int i = 0; i < nr; i++) {
        uint32_t rate;
        if (proto > 9) {
            uint8_t idx = u8(r), div = u8(r);
            uint32_t base = (idx < in->data_array_n) ? in->data_array[idx] : 0;
            rate = div ? base / div : 0;
        } else {
            rate = b32(r);
        }
        if (in->rec_nrates < ISDS_MAX_RATES) in->rec_rates[in->rec_nrates++] = rate;
    }
    u8(r); u8(r);                            /* bits, signed */
    if (need(r, 1) && r->p[r->pos] == 0) r->pos++;          /* AdminV/AdmaxV as scope */
    else { b32(r); b32(r); }
    int na = 1;
    if (proto > 6) {
        if (need(r, 1) && r->p[r->pos] == 0) { r->pos++; na = in->natten; }  /* attenuators as scope */
        else { na = u8(r); for (int i = 0; i < na; i++) b16(r); }
    } else {
        b16(r);
    }
    b16(r);                                  /* AD bias */
    if (need(r, 1) && r->p[r->pos] == 0) r->pos++;          /* gains as scope */
    else {
        int ng = u8(r);
        for (int g = 0; g < ng && !r->err; g++) {
            b16(r); for (int a = 0; a < na; a++) b32(r);
            b16(r); for (int a = 0; a < na; a++) b32(r);
        }
    }
    b16(r);                                  /* min resolution, uV */
    if (need(r, 1) && r->p[r->pos] == 0) r->pos++;          /* input range as scope */
    else { b32(r); b32(r); }
    in->rec_packsize = b32(r);
    in->has_rec = !r->err;
}

int isds_parse_info(const uint8_t *buf, int len, isds_info_t *in)
{
    memset(in, 0, sizeof *in);
    if (len <= 36) return ISDS_ERR_PROTO;
    rd_t r = { buf, len, 0, 0 };
    in->proto = u8(&r);
    memcpy(in->manufacturer, buf + 1, 16);
    memcpy(in->model, buf + 17, 16);
    r.pos = 33;
    in->hw_ver = u8(&r);
    in->sw_ver = u8(&r);
    if (in->proto > 9) {
        int n = u8(&r);
        in->data_array_n = 0;
        for (int i = 0; i < n; i++) {
            uint32_t v = b32(&r);
            if (in->data_array_n < ISDS_MAX_RATES) in->data_array[in->data_array_n++] = v;
        }
    }
    in->func_count = u8(&r);
    in->funcs = u8(&r);
    /* One block per function, each starting with its type byte (1 generator,
     * 2 scope, 4 recorder, 8 logic analyser, 16 I/O), in the order the device
     * chooses: an ISDS205B sends scope, recorder, generator. */
    int walked = 0;
    for (int b = 0; b < in->func_count && !r.err && need(&r, 1); b++) {
        uint8_t type = r.p[r.pos];
        if (type == 0x02 && !in->has_osc) parse_osc(&r, in);
        else if (type == 0x04 && !in->has_rec) parse_rec(&r, in);
        else break;                          /* generator / logic / I/O: not needed */
        if (b + 1 == in->func_count) walked = 1;
    }
    if (in->proto > 9 && in->has_osc) {
        /* The unique ID follows the last block. If a block we do not read sits
         * in front of it, it is still the final 8 bytes. */
        const uint8_t *p = NULL;
        if (walked && !r.err && r.len - r.pos >= 8) p = buf + r.pos;
        else if (!walked && len >= r.pos + 8) p = buf + len - 8;
        if (p) {
            in->uid0 = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
            in->uid1 = (uint32_t)p[4] | ((uint32_t)p[5] << 8) | ((uint32_t)p[6] << 16) | ((uint32_t)p[7] << 24);
            in->has_uid = 1;
        }
    }
    return in->has_osc ? ISDS_OK : ISDS_ERR_PROTO;
}

/* ------------------------------------------------------------ frames */

/* [fid, target, cmd, value32, payload...]; multi-byte fields are big-endian
 * when proto > 9, little-endian otherwise. Without payload the frame is 8
 * bytes with a trailing zero. */
int isds_build_cmd(uint8_t proto, uint8_t *o, uint8_t fid, uint8_t tgt, uint8_t cmd,
                   uint32_t value, const void *payload, int plen, int elem)
{
    int be = proto > 9;
    o[0] = fid; o[1] = tgt; o[2] = cmd;
    if (be) { o[3] = value >> 24; o[4] = value >> 16; o[5] = value >> 8; o[6] = value; }
    else    { o[3] = value; o[4] = value >> 8; o[5] = value >> 16; o[6] = value >> 24; }
    if (!payload || plen <= 0) { o[7] = 0; return 8; }
    const uint8_t *p = (const uint8_t *)payload;   /* host order (little-endian) elements */
    for (int i = 0; i < plen; i += elem) {
        for (int k = 0; k < elem; k++)
            o[7 + i + k] = (be && elem > 1) ? p[i + elem - 1 - k] : p[i + k];
    }
    return 7 + plen;
}

/* ------------------------------------------------------------ ctrl pipe */

static void handle_trig_info(isds_dev_t *d, const uint8_t *b, int n, int off)
{
    if (n < off + 5) return;
    d->trig_pos = rd_be32(b + off + 1);
    d->trig_mode_rx = n > 8 ? b[8] : 0;
    if (d->info.bits == 12) {
        d->trig_ad[0] = n > off + 7 ? rd_be16(b + off + 6) : 0;
        d->trig_ad[1] = n > off + 9 ? rd_be16(b + off + 8) : 0;
    } else {
        d->trig_ad[0] = n > off + 6 ? b[off + 6] : 0;
        d->trig_ad[1] = n > 10 ? b[off + 7] : 0;
    }
    d->have_trig = 1;
    logf_(d, "trigger info: pos=%u mode=%u ad=%d,%d", d->trig_pos, d->trig_mode_rx, d->trig_ad[0], d->trig_ad[1]);
}

/* Returns 1 if the message is a reply to (fid, cmd). */
static int handle_ctrl(isds_dev_t *d, const uint8_t *b, int n, int fid, int cmd, int *status)
{
    if (n >= 4 && b[0] == FID_OSC && b[2] == C_NOTIFY) {
        if (b[3] == 0x10) handle_trig_info(d, b, n, 3);       /* trigger happened */
        else if (b[3] == 0x11) logf_(d, "trigger counter update");
        else if (b[3] == 0x12) logf_(d, "frequency meter update");
        return 0;
    }
    if (n >= 3 && b[0] == fid && b[2] == cmd) {
        int st = n >= 4 ? b[3] : 1;
        if (status) *status = st;
        if (fid == FID_OSC && cmd == C_SAMPLE && st == 1) handle_trig_info(d, b, n, 3);
        return 1;
    }
    return 0;
}

static int wait_reply(isds_dev_t *d, int fid, int cmd, int timeout_ms, int *status)
{
    uint8_t b[1024];
    uint64_t end = now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        uint64_t t = now_ms();
        if (t >= end) return ISDS_ERR_TIMEOUT;
        int n = d->tr.read_ctrl(d->tr.ctx, b, sizeof b, (int)(end - t));
        if (n == ISDS_ERR_TIMEOUT) continue;
        if (n < 0) return n;
        if (handle_ctrl(d, b, n, fid, cmd, status)) return ISDS_OK;
    }
}

static void drain_ctrl(isds_dev_t *d, int timeout_ms)
{
    uint8_t b[1024];
    int n;
    while ((n = d->tr.read_ctrl(d->tr.ctx, b, sizeof b, timeout_ms)) > 0)
        handle_ctrl(d, b, n, -1, -1, NULL);
}

static int send_raw(isds_dev_t *d, const uint8_t *f, int len)
{
    int r = d->tr.write(d->tr.ctx, f, len, 2000);
    return r < 0 ? r : ISDS_OK;
}

/* send a command and wait for its [fid, tgt, cmd, status] reply */
static int cmd_ex(isds_dev_t *d, uint8_t tgt, uint8_t cmd, uint32_t value,
                  const void *payload, int plen, int elem, int wait)
{
    uint8_t f[64];
    int len = isds_build_cmd(d->info.proto, f, FID_OSC, tgt, cmd, value, payload, plen, elem);
    int r = send_raw(d, f, len);
    if (r < 0 || !wait) return r;
    int st = 0;
    r = wait_reply(d, FID_OSC, cmd, 2000, &st);
    if (r == ISDS_ERR_TIMEOUT) { logf_(d, "no reply to cmd 0x%02x (ignored)", cmd); return ISDS_OK; }
    if (r < 0) return r;
    if (st == 0x10) {
        /* e.g. the ISDS205B answers every trigger command with 16: it has no
         * hardware trigger. Say so once per command, not on every change. */
        if (cmd < 64 && !(d->unsupported_logged & (1ull << cmd))) {
            d->unsupported_logged |= 1ull << cmd;
            logf_(d, "cmd 0x%02x not supported by this scope (status 16)", cmd);
        }
    } else if (st != 1) {
        logf_(d, "cmd 0x%02x status %d", cmd, st);
    }
    return ISDS_OK;
}

static int cmd_v(isds_dev_t *d, uint8_t tgt, uint8_t cmd, uint32_t value)
{
    return cmd_ex(d, tgt, cmd, value, NULL, 0, 0, 1);
}

/* send-only heartbeat: safe to call from another thread while a capture runs;
 * the echo is picked up by whoever reads the control pipe next */
int isds_heartbeat_send(isds_dev_t *d)
{
    uint8_t f[8];
    isds_build_cmd(d->info.proto, f, FID_SYS, 0x00, 0xFE, 2, NULL, 0, 0);
    return send_raw(d, f, 8);
}

int isds_heartbeat(isds_dev_t *d)
{
    uint8_t f[8];
    isds_build_cmd(d->info.proto, f, FID_SYS, 0x00, 0xFE, 2, NULL, 0, 0);
    int r = send_raw(d, f, 8);
    drain_ctrl(d, 20);
    return r;
}

/* ------------------------------------------------------------ analog maths */

static double ad2v_para(const isds_info_t *in)
{
    double full = (in->bits == 12) ? 4095.0 : 255.0;
    return (in->ad_max_v - in->ad_min_v) / full;
}

static double total_zoom(const isds_info_t *in, int left, int a, int g)
{
    double att = in->atten[a] / 100.0;
    double gain = (left ? in->gain_l[g] : in->gain_r[g]) / 100.0;
    return gain > 0 ? att / gain : att;
}

static double bias_v(const isds_info_t *in, int mdso, int left, int a, int g)
{
    double tz = total_zoom(in, left, a, g);
    double cal = left ? in->cal_l[g][a] : in->cal_r[g][a];
    if (mdso) return (cal / 100.0 + in->ad_min_v) * tz;
    return in->ad_min_v * tz + cal;
}

double isds_raw_to_volt(const isds_info_t *in, int left, int a, int g, double raw)
{
    int mdso = !strncmp(in->model, "MDSO", 4);
    return raw * ad2v_para(in) * total_zoom(in, left, a, g) + bias_v(in, mdso, left, a, g);
}

static int volt_to_ad(isds_dev_t *d, int ch, double v)
{
    const isds_info_t *in = &d->info;
    int left = ch == 0;
    double x = v / d->probe[ch] - bias_v(in, d->mdso, left, d->atten_idx[ch], d->gain_idx[ch]);
    return (int)(x / (ad2v_para(in) * total_zoom(in, left, d->atten_idx[ch], d->gain_idx[ch])));
}

void isds_pick_range(const isds_info_t *in, int left, double min_v, double max_v,
                     int probe, int *atten_idx, int *gain_idx)
{
    const uint16_t *zooms = left ? in->gain_l : in->gain_r;
    double amp = fmax(fabs(min_v), fabs(max_v)) / (probe > 0 ? probe : 1);
    int a = in->natten - 1;
    for (int i = 0; i < in->natten; i++) {
        double lim = in->ad_max_v / zooms[0] * in->atten[i] * 0.8;
        if (lim >= amp) { a = i; break; }
    }
    if (a < 0) a = 0;
    double att = in->atten[a] / 100.0;
    double target = ((in->ad_max_v - in->ad_min_v) / 2.0) / (amp / att);
    int g = 0;
    for (int k = in->ngain - 1; k >= 0; k--) {
        if (target >= zooms[k] / 100.0) { g = k; break; }
    }
    *atten_idx = a;
    *gain_idx = g;
}

double isds_full_scale_v(const isds_dev_t *d, int ch)
{
    if (ch < 0 || ch > 1) return 0;
    const isds_info_t *in = &d->info;
    double tz = total_zoom(in, ch == 0, d->atten_idx[ch], d->gain_idx[ch]);
    return (in->ad_max_v - in->ad_min_v) / 2.0 * tz * d->probe[ch];
}

/* ------------------------------------------------------------ commands */

static int send_inzoom(isds_dev_t *d, int ch)
{
    int a = d->atten_idx[ch];
    if (d->info.proto > 11) { uint8_t idx = (uint8_t)a; return cmd_ex(d, ch + 1, C_INZOOM, 1, &idx, 1, 1, 1); }
    uint16_t z = d->info.atten[a];
    return cmd_ex(d, ch + 1, C_INZOOM, 2, &z, 2, 2, 1);
}

static int send_zoom(isds_dev_t *d, int ch)
{
    int g = d->gain_idx[ch];
    if (d->info.proto > 11) { uint8_t idx = (uint8_t)g; return cmd_ex(d, ch + 1, C_ZOOM, 1, &idx, 1, 1, 1); }
    uint16_t z = ch == 0 ? d->info.gain_l[g] : d->info.gain_r[g];
    return cmd_ex(d, ch + 1, C_ZOOM, 2, &z, 2, 2, 1);
}

static int send_samplectrl(isds_dev_t *d)
{
    if (d->info.proto > 11) { uint8_t idx = (uint8_t)d->rate_idx; return cmd_ex(d, 0xFF, C_SAMPLECTRL, 1, &idx, 1, 1, 1); }
    uint32_t rate = d->info.rates[d->rate_idx];
    return cmd_ex(d, 0xFF, C_SAMPLECTRL, 4, &rate, 4, 4, 1);
}

static int send_trig_level(isds_dev_t *d)
{
    int ch = d->trig_src;
    int lad = volt_to_ad(d, ch, d->trig_level_v);
    int sad = volt_to_ad(d, ch, d->trig_level_v + d->sense_v) - lad;
    int16_t pl[2] = { (int16_t)lad, (int16_t)sad };
    int32_t mv = (int32_t)(d->trig_level_v / d->probe[ch] * 1000.0);
    logf_(d, "trigger level %.3f V -> ad %d, sense ad %d", d->trig_level_v, lad, sad);
    return cmd_ex(d, 0xFF, C_TRIGLEVEL, (uint32_t)mv, pl, 4, 2, 1);
}

static void update_sense(isds_dev_t *d)
{
    int ch = d->trig_src;
    d->sense_v = d->sense_div * ((d->range_max_mv[ch] - d->range_min_mv[ch]) / 1000.0 / 10.0);
}

int isds_set_samplerate(isds_dev_t *d, uint32_t hz)
{
    if (!d->info.nrates) return ISDS_ERR_ARG;
    int best = 0;
    double bd = 1e30;
    for (int i = 0; i < d->info.nrates; i++) {
        double dd = fabs((double)d->info.rates[i] - (double)hz);
        if (dd < bd) { bd = dd; best = i; }
    }
    d->rate_idx = best;
    return send_samplectrl(d);
}

uint32_t isds_get_samplerate(const isds_dev_t *d) { return d->info.nrates ? d->info.rates[d->rate_idx] : 0; }

int isds_set_range_mv(isds_dev_t *d, int ch, int min_mv, int max_mv)
{
    if (ch < 0 || ch > 1 || min_mv >= max_mv) return ISDS_ERR_ARG;
    d->range_min_mv[ch] = min_mv;
    d->range_max_mv[ch] = max_mv;
    isds_pick_range(&d->info, ch == 0, min_mv / 1000.0, max_mv / 1000.0, d->probe[ch],
                    &d->atten_idx[ch], &d->gain_idx[ch]);
    int r = send_inzoom(d, ch);
    if (r == ISDS_OK) r = send_zoom(d, ch);
    if (r == ISDS_OK && d->trig_src == ch) { update_sense(d); r = send_trig_level(d); }
    return r;
}

int isds_set_probe(isds_dev_t *d, int ch, int factor)
{
    if (ch < 0 || ch > 1 || factor <= 0) return ISDS_ERR_ARG;
    d->probe[ch] = factor;
    return ISDS_OK;
}

int isds_set_coupling(isds_dev_t *d, int ch, int ac)
{
    if (ch < 0 || ch > 1) return ISDS_ERR_ARG;
    d->acdc[ch] = ac ? 1 : 0;
    return cmd_v(d, ch + 1, C_ACDC, d->acdc[ch]);
}

int isds_set_trigger_mode(isds_dev_t *d, int mode) { d->trig_mode = mode; return cmd_v(d, 0xFF, C_TRIGMODE, mode); }
int isds_set_trigger_style(isds_dev_t *d, uint32_t s) { d->trig_style = s; return cmd_v(d, 0xFF, C_TRIGSTYLE, s); }

int isds_set_trigger_source(isds_dev_t *d, int ch)
{
    if (ch < 0 || ch > 1) return ISDS_ERR_ARG;
    d->trig_src = ch;
    int r = cmd_v(d, 0xFF, C_TRIGSRC, ch == 0 ? 2 : 4);
    update_sense(d);
    if (r == ISDS_OK) r = send_trig_level(d);
    return r;
}

int isds_set_trigger_level(isds_dev_t *d, double v) { d->trig_level_v = v; return send_trig_level(d); }

int isds_set_trigger_sense_div(isds_dev_t *d, double div)
{
    d->sense_div = div;
    update_sense(d);
    return send_trig_level(d);
}

int isds_set_pretrigger(isds_dev_t *d, int percent)
{
    if (percent < 0 || percent > 100) return ISDS_ERR_ARG;
    d->pretrig = percent;
    return ISDS_OK;
}

int isds_force_trigger(isds_dev_t *d)
{
    uint8_t f[8];
    int len = isds_build_cmd(d->info.proto, f, FID_OSC, 0xFF, C_FORCE, 1, NULL, 0, 0);
    return send_raw(d, f, len);    /* reply (if any) is drained by whoever waits next */
}

void isds_cancel(isds_dev_t *d) { if (d) d->cancel = 1; }
void isds_clear_cancel(isds_dev_t *d) { if (d) d->cancel = 0; }

/* ------------------------------------------------------------ open */

static int handshake(isds_dev_t *d)
{
    uint8_t b[1024];
    int n = 0;
    uint8_t junk[4096];
    while (d->tr.read_ctrl(d->tr.ctx, b, sizeof b, 30) > 0) {}
    while (d->tr.read_data(d->tr.ctx, junk, sizeof junk, 30) > 0) {}
    d->tr.read_data(d->tr.ctx, NULL, 0, 0);

    int ok = 0;
    for (int attempt = 0; attempt < 3 && !ok; attempt++) {
        if (send_raw(d, RESET_SEQ, 10) < 0) return ISDS_ERR_IO;
        uint64_t end = now_ms() + 2000;
        while (now_ms() < end) {
            n = d->tr.read_ctrl(d->tr.ctx, b, sizeof b, 200);
            if (n == 10 && !memcmp(b, RESET_SEQ, 10)) { ok = 1; break; }
            if (n < 0 && n != ISDS_ERR_TIMEOUT) return n;
        }
    }
    if (!ok) { logf_(d, "device did not answer the reset sequence"); return ISDS_ERR_TIMEOUT; }

    uint8_t rd[10];
    srand((unsigned)now_ms());
    for (int i = 0; i < 5; i++) rd[i] = (uint8_t)(rand() & 0xFF);
    if (send_raw(d, rd, 5) < 0) return ISDS_ERR_IO;
    n = d->tr.read_ctrl(d->tr.ctx, b, sizeof b, 2000);
    if (n != 5) { logf_(d, "handshake: expected 5 bytes, got %d", n); return n < 0 ? n : ISDS_ERR_PROTO; }
    memcpy(rd + 5, b, 5);
    if (send_raw(d, rd, 10) < 0) return ISDS_ERR_IO;
    n = d->tr.read_ctrl(d->tr.ctx, b, sizeof b, 2000);
    if (n <= 36) { logf_(d, "handshake: info block too short (%d)", n); return n < 0 ? n : ISDS_ERR_PROTO; }
    int r = isds_parse_info(b, n, &d->info);
    if (r < 0) { logf_(d, "handshake: could not parse the capability block"); return r; }
    uint8_t aa = 0xAA;
    if (send_raw(d, &aa, 1) < 0) return ISDS_ERR_IO;
    n = d->tr.read_ctrl(d->tr.ctx, b, sizeof b, 2000);
    if (n <= 0) { logf_(d, "handshake: no answer to 0xAA"); return n < 0 ? n : ISDS_ERR_PROTO; }
    return ISDS_OK;
}

static int default_setup(isds_dev_t *d)
{
    const isds_info_t *in = &d->info;
    int r;
    if ((r = cmd_v(d, 0xFF, C_RESET, 0)) < 0) return r;
    for (int ch = 0; ch < 2 && ch < in->nch; ch++)
        if ((r = cmd_v(d, ch + 1, C_START, 0)) < 0) return r;
    d->rate_idx = in->nrates - 1;                  /* vendor default: last listed rate */
    if ((r = send_samplectrl(d)) < 0) return r;
    for (int ch = 0; ch < 2; ch++) {
        d->atten_idx[ch] = in->natten - 1;
        d->gain_idx[ch] = in->ngain - 1;
        d->range_min_mv[ch] = d->range_max_mv[ch] = 0;
    }
    if ((r = send_inzoom(d, 0)) < 0 || (r = send_inzoom(d, 1)) < 0) return r;
    if ((r = send_zoom(d, 0)) < 0 || (r = send_zoom(d, 1)) < 0) return r;
    if ((r = cmd_v(d, 1, C_ACDC, 0)) < 0 || (r = cmd_v(d, 2, C_ACDC, 0)) < 0) return r;
    if ((r = cmd_v(d, 0xFF, C_TRIGMODE, ISDS_TRIG_AUTO)) < 0) return r;
    if ((r = cmd_v(d, 0xFF, C_TRIGSTYLE, ISDS_EDGE_RISE)) < 0) return r;
    if ((r = cmd_v(d, 0xFF, C_TRIGSRC, 2)) < 0) return r;
    d->trig_mode = ISDS_TRIG_AUTO;
    d->trig_style = ISDS_EDGE_RISE;
    d->trig_src = 0;
    d->trig_level_v = 0;
    d->sense_div = 0.4;
    d->sense_v = 0;
    return send_trig_level(d);
}

int isds_open(isds_dev_t **out, isds_transport_t tr, isds_log_fn log, void *log_user)
{
    *out = NULL;
    isds_dev_t *d = calloc(1, sizeof *d);
    if (!d) return ISDS_ERR_NOMEM;
    d->tr = tr;
    d->log = log;
    d->log_user = log_user;
    d->probe[0] = d->probe[1] = 1;
    d->pretrig = 50;
    int r = handshake(d);
    if (r == ISDS_OK) {
        d->fam = isds_family_from_model(d->info.model);
        d->mdso = !strncmp(d->info.model, "MDSO", 4);
        logf_(d, "connected: %s %s, protocol %u, hw %u, sw %u, %d rates, depth %uK",
              d->info.manufacturer, d->info.model, d->info.proto, d->info.hw_ver, d->info.sw_ver,
              d->info.nrates, d->info.depth_k);
        r = default_setup(d);
    }
    if (r < 0) { isds_close(d); return r; }
    *out = d;
    return ISDS_OK;
}

void isds_close(isds_dev_t *d)
{
    if (!d) return;
    if (d->info.has_osc) {
        uint8_t f[8];
        for (int ch = 1; ch >= 0; ch--) {        /* vendor closes CH2 then CH1 */
            int len = isds_build_cmd(d->info.proto, f, FID_OSC, ch + 1, C_STOP, 0, NULL, 0, 0);
            if (send_raw(d, f, len) == ISDS_OK) wait_reply(d, FID_OSC, C_STOP, 300, NULL);
        }
    }
    if (d->tr.close) d->tr.close(d->tr.ctx);
    free(d->buf);
    free(d);
}

const isds_info_t *isds_get_info(const isds_dev_t *d) { return &d->info; }
isds_family_t isds_family(const isds_dev_t *d) { return d->fam; }

/* ------------------------------------------------------------ capture */

uint32_t isds_max_samples(const isds_dev_t *d) { return d->info.depth_k ? d->info.depth_k * 1024u : 65536u; }
uint32_t isds_min_samples(const isds_dev_t *d) { return d->fam == ISDS_FAMILY_205 ? 4096u : 1024u; }

/* In AUTO mode a scope triggers by itself when no edge comes. If the firmware
 * has not delivered anything by the end of the record plus a margin, send a
 * forced trigger (harmless if the firmware already auto-triggers). */
static uint64_t auto_force_deadline(isds_dev_t *d, uint32_t n)
{
    if (d->trig_mode != ISDS_TRIG_AUTO) return UINT64_MAX;
    uint32_t rate = d->info.rates[d->rate_idx];
    uint64_t dur = rate ? (uint64_t)n * 1000u / rate : 0;
    return now_ms() + dur + 250;
}

static int read_data_block_ex(isds_dev_t *d, uint8_t *buf, size_t total, int timeout_ms, uint64_t force_at)
{
    size_t got = 0;
    d->xfer_got = 0;
    uint64_t end = timeout_ms < 0 ? UINT64_MAX : now_ms() + (uint64_t)timeout_ms;
    while (got < total) {
        d->xfer_got = got;
        if (d->cancel) return ISDS_ERR_CANCEL;
        uint64_t t = now_ms();
        if (t >= end) return ISDS_ERR_TIMEOUT;
        if (got == 0 && t >= force_at) { isds_force_trigger(d); force_at = UINT64_MAX; }
        /* always ask for the whole rest: the transport keeps reads queued for it */
        int n = d->tr.read_data(d->tr.ctx, buf + got, (int)(total - got), 100);
        if (n > 0) got += (size_t)n;
        else if (n != ISDS_ERR_TIMEOUT && n != 0) return n;
        drain_ctrl(d, 0);                          /* pick up trigger notifications */
    }
    return ISDS_OK;
}

static int sample_cmd(isds_dev_t *d, uint32_t n)
{
    uint32_t pl[2];
    int plen = 0;
    if (d->fam != ISDS_FAMILY_205) {
        uint32_t pre = (uint32_t)((uint64_t)d->pretrig * n / 100u);
        /* same 32-bit arithmetic as the vendor software */
        uint32_t maxrate = d->info.rates[d->info.nrates - 1];
        uint32_t x = (uint32_t)(maxrate * n) / d->info.rates[d->rate_idx];
        if (pre && x) { pl[0] = pre; pl[1] = x; plen = 8; }
        else if (pre) { pl[0] = pre; plen = 4; }
    }
    return cmd_ex(d, 0xFF, C_SAMPLE, n, plen ? pl : NULL, plen, 4, 0);
}

static void fixup_edges(uint8_t *b, uint32_t pairs)
{
    if (pairs < 8) return;
    for (int i = 0; i < 3; i++) { b[2 * i] = b[6]; b[2 * i + 1] = b[7]; }
    for (uint32_t k = pairs - 1; k > pairs - 4; k--) {
        b[2 * k] = b[2 * (pairs - 4)];
        b[2 * k + 1] = b[2 * (pairs - 4) + 1];
    }
}

static void rotate_left(uint8_t *b, size_t len, size_t shift)
{
    if (!shift || shift >= len) return;
    uint8_t *tmp = malloc(shift);
    if (!tmp) return;
    memcpy(tmp, b, shift);
    memmove(b, b + shift, len - shift);
    memcpy(b + len - shift, tmp, shift);
    free(tmp);
}

static int do_capture(isds_dev_t *d, uint32_t n, int timeout_ms, uint8_t **data, size_t *dlen)
{
    const isds_info_t *in = &d->info;
    int bps = in->bits == 12 ? 2 : 1;
    size_t total = (size_t)n * 2u * (size_t)bps;
    if (d->bufcap < total) {
        uint8_t *nb = realloc(d->buf, total);
        if (!nb) return ISDS_ERR_NOMEM;
        d->buf = nb;
        d->bufcap = total;
    }
    drain_ctrl(d, 0);
    d->have_trig = 0;
    d->xfer_got = 0;
    /* Queue the reads before the device starts sending: the ISDS205 streams the
     * record as it records it and drops samples that nothing is waiting for. */
    d->tr.read_data(d->tr.ctx, NULL, 0, 0);
    d->tr.read_data(d->tr.ctx, d->buf, (int)total, 0);
    int r = sample_cmd(d, n);
    if (r < 0) return r;
    uint64_t force_at = auto_force_deadline(d, n);
    if (in->proto > 10 && in->trig_count) {
        /* newer firmware: device answers [02 ff 02 01 ...] once the capture is done */
        int st = 0;
        uint64_t end = timeout_ms < 0 ? UINT64_MAX : now_ms() + (uint64_t)timeout_ms;
        for (;;) {
            if (d->cancel) return ISDS_ERR_CANCEL;
            uint64_t t = now_ms();
            if (t >= end) return ISDS_ERR_TIMEOUT;
            if (t >= force_at) { isds_force_trigger(d); force_at = UINT64_MAX; }
            r = wait_reply(d, FID_OSC, C_SAMPLE, 100, &st);
            if (r == ISDS_OK && st == 1) break;
            if (r < 0 && r != ISDS_ERR_TIMEOUT) return r;
        }
        uint8_t f[8];
        int len = isds_build_cmd(in->proto, f, FID_OSC, 0xFF, C_READ, 0, NULL, 0, 0);
        if ((r = send_raw(d, f, len)) < 0) return r;
    }
    r = read_data_block_ex(d, d->buf, total, timeout_ms, force_at);
    if (r < 0) return r;
    drain_ctrl(d, 5);
    *data = d->buf;
    *dlen = total;
    return ISDS_OK;
}

/* Read and drop the rest of a record, `want` bytes from offset `from` of the
 * capture buffer (continuing the reads already queued for it): wait up to
 * first_ms for the first byte, then stop once nothing has arrived for 200 ms. */
static void swallow_data(isds_dev_t *d, size_t from, size_t want, uint64_t first_ms)
{
    uint64_t t0 = now_ms(), last = t0;
    size_t got = 0;
    int seen = 0;
    if (from > d->bufcap) from = d->bufcap;
    if (want > d->bufcap - from) want = d->bufcap - from;
    while (got < want) {
        uint64_t t = now_ms();
        if (!seen && t - t0 > first_ms) break;
        if (seen && t - last > 200) break;
        int r = d->tr.read_data(d->tr.ctx, d->buf + from + got, (int)(want - got), 50);
        if (r > 0) { got += (size_t)r; seen = 1; last = now_ms(); }
        else if (r != ISDS_ERR_TIMEOUT && r != 0) break;
    }
    d->tr.read_data(d->tr.ctx, NULL, 0, 0);     /* cancel whatever is still queued */
}

static void abort_capture(isds_dev_t *d, uint32_t n)
{
    /* A scope still waiting for its trigger is forced so that it sends the
     * record; a free-running one (ISDS205) is already sending it. Either way,
     * drop what is left of it so the next capture starts clean. */
    isds_force_trigger(d);
    int bps = d->info.bits == 12 ? 2 : 1;
    size_t total = (size_t)n * 2u * (size_t)bps;
    size_t left = total > d->xfer_got ? total - d->xfer_got : 0;
    uint32_t rate = d->info.rates[d->rate_idx];
    uint64_t rec_ms = rate ? (uint64_t)n * 1000u / rate : 0;
    d->cancel = 0;
    if (left) swallow_data(d, d->xfer_got, left, rec_ms + 500);
    d->xfer_got = 0;
    drain_ctrl(d, 50);
}

static void prime_205(isds_dev_t *d)
{
    /* The vendor software throws away its first captures after start-up:
     * one deep capture at the second-fastest listed rate, then it switches
     * back. Do the same so the first real capture looks like theirs. */
    if (d->info.nrates < 2) return;
    int saved = d->rate_idx;
    d->rate_idx = d->info.nrates - 2;
    send_samplectrl(d);
    uint8_t *data; size_t dlen;
    uint32_t n = isds_max_samples(d);
    if (do_capture(d, n, 4000, &data, &dlen) < 0) abort_capture(d, n);
    d->rate_idx = saved;
    send_samplectrl(d);
}

int isds_capture(isds_dev_t *d, uint32_t nsamples, int timeout_ms, isds_capture_t *out)
{
    memset(out, 0, sizeof *out);
    const isds_info_t *in = &d->info;
    if (!in->has_osc || !in->nrates) return ISDS_ERR_PROTO;
    uint32_t n = nsamples;
    if (n < isds_min_samples(d)) n = isds_min_samples(d);
    if (n > isds_max_samples(d)) n = isds_max_samples(d);
    n &= ~1u;
    if (d->cancel) { d->cancel = 0; return ISDS_ERR_CANCEL; }   /* cancelled before arming */

    if (d->fam == ISDS_FAMILY_205 && !d->primed) { d->primed = 1; prime_205(d); }

    uint8_t *b; size_t len;
    int r = do_capture(d, n, timeout_ms, &b, &len);
    if (r < 0) {
        if (r == ISDS_ERR_CANCEL || r == ISDS_ERR_TIMEOUT) abort_capture(d, n);
        return r;
    }

    uint32_t rate = in->rates[d->rate_idx];
    size_t off = 0;           /* byte offset of first sample pair */
    uint32_t count = n;       /* samples per channel to deliver */
    int32_t tidx = -1;
    int bps = in->bits == 12 ? 2 : 1;

    switch (d->fam) {
    case ISDS_FAMILY_205:
        /* device returns n pairs; the first 1028 and last 1024 are guard samples */
        off = 0x808;
        count = (uint32_t)((len - 0x1000) / 2 - 4);
        if (rate == 48000000u) count = 0x3FC;
        if (count > isds_max_samples(d)) count = isds_max_samples(d);
        break;
    case ISDS_FAMILY_210:
    case ISDS_FAMILY_220:
    case ISDS_FAMILY_2062:
    case ISDS_FAMILY_CARD: {
        uint32_t pairs = (uint32_t)(len / (2u * bps));
        if (bps == 1) fixup_edges(b, pairs);
        uint32_t pre = d->fam == ISDS_FAMILY_220 ? pairs / 2 : (uint32_t)((uint64_t)d->pretrig * pairs / 100u);
        uint32_t shift = 0;
        if (d->have_trig) {
            uint32_t tp = d->trig_pos;
            if (pairs <= tp) shift = pre;
            else if (pre <= tp) shift = tp - pre;
            else shift = tp + pairs - pre;
            tidx = (int32_t)pre;
        }
        rotate_left(b, len, (size_t)shift * 2u * bps);
        count = pairs;
        break;
    }
    }

    out->n = count;
    out->nch = 2;
    out->sample_rate = rate;
    out->trig_index = tidx;
    out->trig_info = d->have_trig;
    out->raw_max = bps == 2 ? 4095 : 255;
    for (int ch = 0; ch < 2; ch++) {
        out->v[ch] = malloc(sizeof(double) * count);
        out->raw[ch] = malloc(sizeof(uint16_t) * count);
        if (!out->v[ch] || !out->raw[ch]) { isds_capture_free(out); return ISDS_ERR_NOMEM; }
        int left = ch == 0;
        double k = ad2v_para(in) * total_zoom(in, left, d->atten_idx[ch], d->gain_idx[ch]);
        double c = bias_v(in, d->mdso, left, d->atten_idx[ch], d->gain_idx[ch]);
        double p = d->probe[ch];
        for (uint32_t i = 0; i < count; i++) {
            uint16_t raw;
            if (bps == 2) {
                const uint8_t *q = b + off + (size_t)(2 * i + ch) * 2;
                raw = (uint16_t)((q[0] | (q[1] << 8)) & 0x0FFF);
            } else {
                raw = b[off + 2 * i + ch];
            }
            out->raw[ch][i] = raw;
            out->v[ch][i] = (raw * k + c) * p;
        }
        out->lsb[ch] = fabs(k * p);
    }
    return ISDS_OK;
}

void isds_capture_free(isds_capture_t *c)
{
    for (int ch = 0; ch < ISDS_MAX_CH; ch++) {
        free(c->v[ch]); free(c->raw[ch]);
        c->v[ch] = NULL; c->raw[ch] = NULL;
    }
    c->n = 0;
}

const double *isds_capture_volts(const isds_capture_t *c, int ch)
{
    return (ch >= 0 && ch < ISDS_MAX_CH) ? c->v[ch] : NULL;
}

double isds_capture_lsb(const isds_capture_t *c, int ch)
{
    return (ch >= 0 && ch < ISDS_MAX_CH) ? c->lsb[ch] : 0;
}

int isds_get_range_mv(const isds_dev_t *d, int ch)
{
    return (ch >= 0 && ch < 2) ? d->range_max_mv[ch] : 0;
}

int isds_capture_clipped(const isds_capture_t *c, int ch, uint32_t from, uint32_t count)
{
    if (ch < 0 || ch >= ISDS_MAX_CH || !c->raw[ch]) return 0;
    uint32_t end = from + count > c->n ? c->n : from + count;
    for (uint32_t i = from; i < end; i++)
        if (c->raw[ch][i] == 0 || c->raw[ch][i] >= c->raw_max) return 1;
    return 0;
}
