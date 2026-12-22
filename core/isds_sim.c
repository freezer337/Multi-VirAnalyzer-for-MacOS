/*
 * isds_sim.c - a simulated ISDS scope speaking the same USB protocol.
 * Used for the app's demo mode and for tests. Signals: CH1 = 1 kHz sine
 * (3.2 Vpp), CH2 = 2 kHz 0..3.3 V square wave.
 *
 * Environment overrides: ISDS_SIM_PROTO (default 10).
 */
#include "isds.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "isds205b_info.h"

#define SQ 32
#define SMAX 512

typedef struct {
    pthread_mutex_t mu;
    int phase;                 /* 0 reset, 1 hs1, 2 hs2, 3 hs3, 4 run */
    uint8_t proto;
    char model[17];
    isds_family_t fam;
    uint32_t rates[16];
    int nrates;
    uint16_t atten[2];
    uint16_t gain[4];          /* CH1 gain steps (x100) */
    uint16_t gain2[4];         /* CH2 gain steps */
    double cal[4][2][2];       /* [gain][ch][atten] V */
    double ad_min, ad_span;    /* ADC input span, V */
    uint32_t depth_k;
    int replica;               /* behave like the real ISDS205B(1.1): fixed descriptor,
                                  no hardware trigger, real capture timing */

    /* settings from host commands */
    uint32_t rate;
    uint16_t inzoom[2], zoom[2];
    int ac[2];
    int trig_mode, trig_src;
    uint32_t trig_style;
    double trig_level_v;
    uint32_t pending_n;
    int pending_armed;         /* waiting for a trigger (normal/single mode) */
    uint32_t last_n;

    /* output queues */
    uint8_t q[SQ][SMAX];
    int qlen[SQ], qhead, qcount;
    uint8_t *data;
    size_t dlen, dpos;
    double data_ready_at;
    double t0;
    unsigned seed;
} sim_t;

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void push_ctrl(sim_t *s, const uint8_t *b, int n)
{
    if (s->qcount == SQ || n > SMAX) return;
    int slot = (s->qhead + s->qcount) % SQ;
    memcpy(s->q[slot], b, (size_t)n);
    s->qlen[slot] = n;
    s->qcount++;
}

static void be32w(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void be16w(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v; }

static int info_block(sim_t *s, uint8_t *b)
{
    int p = 0;
    uint8_t pr = s->proto;
    b[p++] = pr;
    memset(b + p, 0, 32);
    memcpy(b + p, "instrustar", 10);
    memcpy(b + p + 16, s->model, strlen(s->model));
    p += 32;
    b[p++] = 7; b[p++] = 1;                       /* hw, sw */
    if (pr > 9) {
        b[p++] = (uint8_t)s->nrates;
        for (int i = 0; i < s->nrates; i++) { be32w(b + p, s->rates[i]); p += 4; }
    }
    b[p++] = 1; b[p++] = 0x02;                    /* one function: oscilloscope */
    /* oscilloscope block */
    b[p++] = 0x02; b[p++] = 2; b[p++] = 1; b[p++] = 2;
    b[p++] = (uint8_t)s->nrates;
    for (int i = 0; i < s->nrates; i++) {
        if (pr > 9) { b[p++] = (uint8_t)i; b[p++] = 1; }
        else { be32w(b + p, s->rates[i]); p += 4; }
    }
    b[p++] = 8; b[p++] = 0;                       /* 8 bit, unsigned */
    be32w(b + p, (uint32_t)-1000); p += 4;        /* ADC span -1..+1 V */
    be32w(b + p, 1000); p += 4;
    if (pr > 6) { b[p++] = 2; be16w(b + p, s->atten[0]); p += 2; be16w(b + p, s->atten[1]); p += 2; }
    else { be16w(b + p, s->atten[0]); p += 2; }
    be16w(b + p, 1000); p += 2;                   /* AD bias mV */
    b[p++] = 4;
    int na = pr > 6 ? 2 : 1;
    for (int g = 0; g < 4; g++) {
        be16w(b + p, s->gain[g]); p += 2;
        for (int a = 0; a < na; a++) { be32w(b + p, (uint32_t)(int32_t)lround(s->cal[g][0][a] * 1000)); p += 4; }
        be16w(b + p, s->gain[g]); p += 2;
        for (int a = 0; a < na; a++) { be32w(b + p, (uint32_t)(int32_t)lround(s->cal[g][1][a] * 1000)); p += 4; }
    }
    if (pr > 6) b[p++] = 0;                       /* no ADC adjust table */
    be16w(b + p, (uint16_t)s->depth_k); p += 2;
    be16w(b + p, 1000); p += 2;                   /* min resolution uV */
    be32w(b + p, (uint32_t)-50000); p += 4;
    be32w(b + p, 50000); p += 4;
    b[p++] = 3;                                   /* trigger kinds */
    if (pr > 9) { be32w(b + p, 0x07); p += 4; } else { be16w(b + p, 0x07); p += 2; }
    b[p++] = 0x06;                                /* CH1 | CH2 */
    b[p++] = 1; b[p++] = 1;                       /* pre-trigger, level */
    if (pr > 9) { b[p++] = 1; b[p++] = 1; b[p++] = 1; }
    if (pr > 5) { b[p++] = 0; b[p++] = 0; }
    if (pr > 6) b[p++] = 1;                       /* AC/DC switch */
    if (pr > 9) {                                 /* unique id, little-endian */
        uint32_t id0 = 0x51D0C0DE, id1 = 0x00000205;
        memcpy(b + p, &id0, 4); memcpy(b + p + 4, &id1, 4); p += 8;
    }
    return p;
}

static int idx_of(const uint16_t *arr, int n, uint16_t v)
{
    for (int i = 0; i < n; i++) if (arr[i] == v) return i;
    return 0;
}

static double sig(sim_t *s, int ch, double t)
{
    double v;
    if (ch == 0) {
        v = 1.6 * sin(2 * M_PI * 1000.0 * t);
    } else {
        double ph = fmod(t * 2000.0, 1.0);
        if (ph < 0) ph += 1.0;
        double edge = 0.004;                      /* finite rise time */
        if (ph < edge) v = 3.3 * ph / edge;
        else if (ph < 0.5) v = 3.3;
        else if (ph < 0.5 + edge) v = 3.3 * (1 - (ph - 0.5) / edge);
        else v = 0;
        if (s->ac[1]) v -= 1.65;
    }
    s->seed = s->seed * 1103515245u + 12345u;
    v += ((int)((s->seed >> 16) & 0x7FFF) / 32767.0 - 0.5) * 0.02;
    return v;
}

static uint8_t to_raw(sim_t *s, int ch, double v)
{
    const uint16_t *gt = ch ? s->gain2 : s->gain;
    int a = idx_of(s->atten, 2, s->inzoom[ch]);
    int g = idx_of(gt, 4, s->zoom[ch]);
    double tz = (s->atten[a] / 100.0) / (gt[g] / 100.0);
    double ad2v = s->ad_span / 255.0;
    double bias = s->ad_min * tz + s->cal[g][ch][a];
    double r = (v - bias) / (ad2v * tz);
    if (r < 0) r = 0;
    if (r > 255) r = 255;
    return (uint8_t)lround(r);
}

/* time offset at which the trigger source crosses the level on the chosen edge */
static int find_trigger_phase(sim_t *s, double *t_cross)
{
    int ch = s->trig_src;
    double period = ch == 0 ? 1e-3 : 5e-4;
    double prev = sig(s, ch, 0), lvl = s->trig_level_v;
    int steps = 2000;
    for (int i = 1; i <= steps; i++) {
        double t = period * i / steps;
        double v = sig(s, ch, t);
        int rise = prev < lvl && v >= lvl, fall = prev > lvl && v <= lvl;
        int want_rise = s->trig_style & (ISDS_EDGE_RISE | ISDS_EDGE_ANY);
        int want_fall = s->trig_style & (ISDS_EDGE_FALL | ISDS_EDGE_ANY);
        if ((rise && want_rise) || (fall && want_fall)) { *t_cross = t; return 1; }
        prev = v;
    }
    return 0;
}

static void produce_capture(sim_t *s, uint32_t n, int forced)
{
    double tc = 0;
    int trig = !forced && find_trigger_phase(s, &tc);
    if (!trig) { s->seed = s->seed * 1103515245u + 12345u; tc = (s->seed % 1000) * 1e-6; }
    uint32_t tidx;                                  /* index where the trigger lands */
    uint32_t pre = s->fam == ISDS_FAMILY_220 ? n / 2 : n / 2;
    if (s->fam == ISDS_FAMILY_205) tidx = 1028 + (n - 2052) / 2;
    else tidx = pre;
    free(s->data);
    s->data = malloc((size_t)n * 2);
    s->dlen = (size_t)n * 2;
    s->dpos = 0;
    double dt = 1.0 / (double)s->rate;
    for (uint32_t i = 0; i < n; i++) {
        double t = tc + ((double)i - (double)tidx) * dt;
        s->data[2 * i] = to_raw(s, 0, sig(s, 0, t));
        s->data[2 * i + 1] = to_raw(s, 1, sig(s, 1, t));
    }
    uint32_t pos = tidx;
    if (s->fam != ISDS_FAMILY_205) {
        /* emulate the device's circular buffer: rotate right by R, report pos */
        s->seed = s->seed * 1103515245u + 12345u;
        uint32_t R = (s->seed >> 8) % n;
        uint8_t *tmp = malloc(s->dlen);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t j = (i + R) % n;
            tmp[2 * j] = s->data[2 * i];
            tmp[2 * j + 1] = s->data[2 * i + 1];
        }
        free(s->data);
        s->data = tmp;
        for (int k = 0; k < 3; k++) { s->data[2 * k] = 0; s->data[2 * k + 1] = 0; }
        pos = (pre + R) % n;
        uint8_t note[11] = {0x02, 0xFF, 0xFF, 0x10, 0, 0, 0, 0, 0x01, 0x80, 0x80};
        uint8_t rep[11] = {0x02, 0xFF, 0x02, 0x01, 0, 0, 0, 0, 0x01, 0x80, 0x80};
        be32w(note + 4, pos);
        be32w(rep + 4, pos);
        if (s->proto > 10) push_ctrl(s, rep, 11);
        else push_ctrl(s, note, 11);
    } else if (s->proto > 10) {
        uint8_t rep[11] = {0x02, 0xFF, 0x02, 0x01, 0, 0, 0, 0, 0x01, 0x80, 0x80};
        be32w(rep + 4, pos);
        push_ctrl(s, rep, 11);
    }
    double dur = n * dt;
    if (dur > 0.25 && !s->replica) dur = 0.25;
    s->data_ready_at = now_s() + dur + (s->replica ? 0.007 : 0.005);
    if (s->proto > 10) s->data_ready_at = 1e30;     /* wait for the read command */
}

static void handle_cmd(sim_t *s, const uint8_t *d, int len)
{
    uint8_t fid = d[0], tgt = d[1], cmd = d[2];
    int be = s->proto > 9;
    uint32_t val = be ? ((uint32_t)d[3] << 24 | (uint32_t)d[4] << 16 | (uint32_t)d[5] << 8 | d[6])
                      : ((uint32_t)d[3] | (uint32_t)d[4] << 8 | (uint32_t)d[5] << 16 | (uint32_t)d[6] << 24);
    const uint8_t *pl = d + 7;
    int plen = len - 7;
#define PL16(i) (be ? (uint16_t)(pl[i] << 8 | pl[(i) + 1]) : (uint16_t)(pl[i] | pl[(i) + 1] << 8))
#define PL32(i) (be ? ((uint32_t)pl[i] << 24 | (uint32_t)pl[(i)+1] << 16 | (uint32_t)pl[(i)+2] << 8 | pl[(i)+3]) \
                    : ((uint32_t)pl[i] | (uint32_t)pl[(i)+1] << 8 | (uint32_t)pl[(i)+2] << 16 | (uint32_t)pl[(i)+3] << 24))
    if (fid == 0x00 && cmd == 0xFE) { push_ctrl(s, d, 8); return; }
    if (fid != 0x02) return;
    uint8_t ok[4] = {fid, tgt, cmd, 1};
    int ch = (tgt >= 1 && tgt <= 2) ? tgt - 1 : 0;
    if (s->replica) {
        /* the real ISDS205B has no hardware trigger: it answers the trigger
         * commands with status 16 and starts every capture straight away */
        if (cmd == 0x11 || cmd == 0x13 || cmd == 0x14 || cmd == 0x18) {
            uint8_t no[4] = {fid, tgt, cmd, 0x10};
            push_ctrl(s, no, 4);
            return;
        }
        if (cmd == 0x02) {
            uint32_t n = val;
            if (n < 2 || n > s->depth_k * 1024u) n = 4096;
            s->last_n = n;
            produce_capture(s, n, 1);
            return;
        }
    }
    switch (cmd) {
    case 0x02: {
        uint32_t n = val;
        if (n < 2 || n > s->depth_k * 1024u) n = 4096;
        s->last_n = n;
        int crosses;
        double tc;
        crosses = find_trigger_phase(s, &tc);
        if (s->trig_mode != ISDS_TRIG_AUTO && !crosses) {
            s->pending_n = n;                    /* armed, waiting for force */
            s->pending_armed = 1;
            return;
        }
        produce_capture(s, n, 0);
        return;
    }
    case 0x03:
        s->data_ready_at = now_s();
        return;
    case 0x04: if (plen >= 2) s->zoom[ch] = PL16(0); else if (plen == 1) s->zoom[ch] = (ch ? s->gain2 : s->gain)[pl[0] & 3]; break;
    case 0x06: if (plen >= 2) s->inzoom[ch] = PL16(0); else if (plen == 1) s->inzoom[ch] = s->atten[pl[0] & 1]; break;
    case 0x08: if (plen >= 4) s->rate = PL32(0); else if (plen == 1 && pl[0] < s->nrates) s->rate = s->rates[pl[0]]; break;
    case 0x11: s->trig_mode = (int)val; break;
    case 0x13: s->trig_level_v = (int32_t)val / 1000.0; break;
    case 0x14: s->trig_src = val == 4 ? 1 : 0; break;
    case 0x18: s->trig_style = val; break;
    case 0x19: s->ac[ch] = val ? 1 : 0; break;
    case 0x25:
        if (s->pending_armed) { s->pending_armed = 0; produce_capture(s, s->pending_n, 1); }
        break;
    default: break;
    }
    push_ctrl(s, ok, 4);
#undef PL16
#undef PL32
}

static const uint8_t RESET_SEQ[10] = {0xff,0xff,0xff,0xff,0xff,0x11,0x22,0x33,0x44,0x55};

static int s_write(void *ctx, const uint8_t *buf, int len, int timeout_ms)
{
    (void)timeout_ms;
    sim_t *s = ctx;
    pthread_mutex_lock(&s->mu);
    if (len == 10 && !memcmp(buf, RESET_SEQ, 10)) {
        s->phase = 1;
        s->qcount = 0;
        push_ctrl(s, RESET_SEQ, 10);
    } else if (s->phase == 1 && len == 5) {
        uint8_t dd[5];
        for (int i = 0; i < 5; i++) { s->seed = s->seed * 1103515245u + 12345u; dd[i] = (uint8_t)(s->seed >> 16); }
        push_ctrl(s, dd, 5);
        s->phase = 2;
    } else if (s->phase == 2 && len == 10) {
        uint8_t b[512];
        int n;
        if (s->replica) { n = (int)sizeof ISDS205B_V11_INFO; memcpy(b, ISDS205B_V11_INFO, (size_t)n); }
        else n = info_block(s, b);
        push_ctrl(s, b, n);
        s->phase = 3;
    } else if (s->phase == 3 && len == 1 && buf[0] == 0xAA) {
        uint8_t aa = 0xAA;
        push_ctrl(s, &aa, 1);
        s->phase = 4;
    } else if (s->phase == 4 && len >= 8) {
        handle_cmd(s, buf, len);
    }
    pthread_mutex_unlock(&s->mu);
    return len;
}

static void sleep_s(double t)
{
    if (t <= 0) return;
    struct timespec ts = { (time_t)t, (long)((t - (time_t)t) * 1e9) };
    nanosleep(&ts, NULL);
}

static int s_read_ctrl(void *ctx, uint8_t *buf, int maxlen, int timeout_ms)
{
    sim_t *s = ctx;
    double end = now_s() + (timeout_ms > 0 ? timeout_ms / 1000.0 : 0);
    for (;;) {
        pthread_mutex_lock(&s->mu);
        if (s->qcount) {
            int slot = s->qhead;
            int n = s->qlen[slot] < maxlen ? s->qlen[slot] : maxlen;
            memcpy(buf, s->q[slot], (size_t)n);
            s->qhead = (s->qhead + 1) % SQ;
            s->qcount--;
            pthread_mutex_unlock(&s->mu);
            return n;
        }
        pthread_mutex_unlock(&s->mu);
        if (now_s() >= end) return ISDS_ERR_TIMEOUT;
        sleep_s(0.002);
    }
}

static int s_read_data(void *ctx, uint8_t *buf, int maxlen, int timeout_ms)
{
    sim_t *s = ctx;
    if (maxlen <= 0) return 0;
    double end = now_s() + (timeout_ms > 0 ? timeout_ms / 1000.0 : 0);
    for (;;) {
        pthread_mutex_lock(&s->mu);
        if (s->data && s->dpos < s->dlen && now_s() >= s->data_ready_at) {
            size_t n = s->dlen - s->dpos;
            if (n > (size_t)maxlen) n = (size_t)maxlen;
            memcpy(buf, s->data + s->dpos, n);
            s->dpos += n;
            pthread_mutex_unlock(&s->mu);
            return (int)n;
        }
        pthread_mutex_unlock(&s->mu);
        if (now_s() >= end) return ISDS_ERR_TIMEOUT;
        sleep_s(0.002);
    }
}

static void s_close(void *ctx)
{
    sim_t *s = ctx;
    pthread_mutex_destroy(&s->mu);
    free(s->data);
    free(s);
}

int isds_sim_open(isds_transport_t *tr, const char *model)
{
    sim_t *s = calloc(1, sizeof *s);
    if (!s) return ISDS_ERR_NOMEM;
    pthread_mutex_init(&s->mu, NULL);
    const char *pe = getenv("ISDS_SIM_PROTO");
    s->proto = (uint8_t)(pe ? atoi(pe) : 10);
    snprintf(s->model, sizeof s->model, "%s", model && *model ? model : "ISDS205B");
    s->fam = isds_family_from_model(s->model);
    static const uint32_t rates[] = {11718, 23437, 46875, 93750, 187500, 375000, 750000, 1500000,
                                     3000000, 6000000, 12000000, 24000000, 48000000};
    s->nrates = (int)(sizeof rates / sizeof rates[0]);
    memcpy(s->rates, rates, sizeof rates);
    s->atten[0] = 100; s->atten[1] = 1000;
    s->gain[0] = 100; s->gain[1] = 200; s->gain[2] = 500; s->gain[3] = 1000;
    static const double cal[4][2][2] = {
        {{0.012, -0.040}, {-0.007, 0.025}},
        {{0.006, -0.020}, {-0.004, 0.013}},
        {{0.003, -0.009}, {-0.002, 0.006}},
        {{0.001, -0.004}, {-0.001, 0.003}},
    };
    memcpy(s->cal, cal, sizeof cal);
    memcpy(s->gain2, s->gain, sizeof s->gain2);
    s->ad_min = -1.0; s->ad_span = 2.0;
    s->depth_k = 64;
    s->rate = rates[12];
    s->inzoom[0] = s->inzoom[1] = 1000;
    s->zoom[0] = s->zoom[1] = 1000;
    if (!strcmp(s->model, "ISDS205B(1.1)")) {
        /* replica of a real ISDS205B: take everything from its descriptor */
        isds_info_t in;
        if (isds_parse_info(ISDS205B_V11_INFO, (int)sizeof ISDS205B_V11_INFO, &in) == ISDS_OK &&
            in.natten == 2 && in.ngain == 4) {
            s->replica = 1;
            s->proto = in.proto;
            s->nrates = in.nrates;
            memcpy(s->rates, in.rates, sizeof(uint32_t) * (size_t)in.nrates);
            for (int a = 0; a < 2; a++) s->atten[a] = in.atten[a];
            for (int g = 0; g < 4; g++) {
                s->gain[g] = in.gain_l[g];
                s->gain2[g] = in.gain_r[g];
                for (int a = 0; a < 2; a++) { s->cal[g][0][a] = in.cal_l[g][a]; s->cal[g][1][a] = in.cal_r[g][a]; }
            }
            s->ad_min = in.ad_min_v;
            s->ad_span = in.ad_max_v - in.ad_min_v;
            s->depth_k = in.depth_k;
            s->rate = s->rates[s->nrates - 1];
            s->inzoom[0] = s->inzoom[1] = s->atten[1];
            s->zoom[0] = s->gain[3];
            s->zoom[1] = s->gain2[3];
        }
    }
    s->trig_style = ISDS_EDGE_RISE;
    s->seed = 12345;
    s->t0 = now_s();
    tr->ctx = s;
    tr->write = s_write;
    tr->read_ctrl = s_read_ctrl;
    tr->read_data = s_read_data;
    tr->close = s_close;
    return ISDS_OK;
}
