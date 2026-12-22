/*
 * Unit tests for the isds core.
 *
 * The expected wire frames below were recorded from Instrustar's own SDK
 * library (libvdso, Linux build) driving a simulated ISDS205B, protocol 10,
 * with the same descriptor block as isds_sim.c. Our core must send the same
 * bytes for the same calls.
 *
 *   cc -O1 -I../core -o test_core test_core.c ../core/isds.c ../core/isds_sim.c -lm -lpthread && ./test_core
 */
#include "isds.h"
#include "isds205b_info.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---------------------------------------------------------- recording transport */

typedef struct {
    isds_transport_t inner;
    char frames[512][80];
    int n;
    int data_chunk, data_delay_ms;  /* optional: hand out data slowly, like a streaming scope */
} rec_t;

static int r_write(void *ctx, const uint8_t *b, int len, int to)
{
    rec_t *r = ctx;
    if (r->n < 512) {
        char *p = r->frames[r->n++];
        for (int i = 0; i < len && i < 24; i++) p += sprintf(p, i ? " %02x" : "%02x", b[i]);
    }
    return r->inner.write(r->inner.ctx, b, len, to);
}
static int r_ctrl(void *ctx, uint8_t *b, int m, int t) { rec_t *r = ctx; return r->inner.read_ctrl(r->inner.ctx, b, m, t); }
static int r_data(void *ctx, uint8_t *b, int m, int t)
{
    rec_t *r = ctx;
    if (r->data_chunk && m > r->data_chunk) m = r->data_chunk;
    if (r->data_delay_ms) { struct timespec ts = {0, r->data_delay_ms * 1000000L}; nanosleep(&ts, NULL); }
    return r->inner.read_data(r->inner.ctx, b, m, t);
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}
static void r_close(void *ctx) { rec_t *r = ctx; r->inner.close(r->inner.ctx); }

static isds_dev_t *open_recorded(const char *model, rec_t *rec)
{
    memset(rec, 0, sizeof *rec);
    if (isds_sim_open(&rec->inner, model) != ISDS_OK) return NULL;
    isds_transport_t t = { rec, r_write, r_ctrl, r_data, r_close };
    isds_dev_t *d = NULL;
    if (isds_open(&d, t, NULL, NULL) != ISDS_OK) return NULL;
    return d;
}

/* compare the frames recorded since `from` with the expected list */
static int expect(rec_t *r, int from, const char *what, const char **exp, int nexp)
{
    int ok = 1;
    for (int i = 0; i < nexp; i++) {
        const char *got = from + i < r->n ? r->frames[from + i] : "(nothing)";
        checks++;
        if (strcmp(got, exp[i])) {
            fails++; ok = 0;
            printf("FAIL %s frame %d\n     want %s\n     got  %s\n", what, i, exp[i], got);
        }
    }
    if (r->n - from != nexp) {
        fails++; ok = 0;
        printf("FAIL %s: %d frames sent, expected %d\n", what, r->n - from, nexp);
        for (int i = from; i < r->n; i++) printf("     sent %s\n", r->frames[i]);
    }
    checks++;
    return ok;
}

#define EXPECT(r, from, what, ...) do { const char *e_[] = { __VA_ARGS__ }; \
    expect(r, from, what, e_, (int)(sizeof e_ / sizeof e_[0])); } while (0)

/* ---------------------------------------------------------- tests */

static void test_vendor_frames(void)
{
    rec_t rec;
    isds_dev_t *d = open_recorded("ISDS205B", &rec);
    CHECK(d != NULL, "open ISDS205B sim");
    if (!d) return;

    /* handshake: reset sequence, 5 random bytes, 10 bytes echo, 0xAA */
    CHECK(!strcmp(rec.frames[0], "ff ff ff ff ff 11 22 33 44 55"), "handshake start %s", rec.frames[0]);
    CHECK(strlen(rec.frames[1]) == 14, "5-byte challenge");
    CHECK(strlen(rec.frames[2]) == 29 && !strncmp(rec.frames[2], rec.frames[1], 14), "challenge + reply");
    CHECK(!strcmp(rec.frames[3], "aa"), "0xAA confirm");

    /* default setup, byte for byte as the vendor library sends it */
    EXPECT(&rec, 4, "default setup",
           "02 ff 12 00 00 00 00 00",
           "02 01 01 00 00 00 00 00",
           "02 02 01 00 00 00 00 00",
           "02 ff 08 00 00 00 04 02 dc 6c 00",
           "02 01 06 00 00 00 02 03 e8",
           "02 02 06 00 00 00 02 03 e8",
           "02 01 04 00 00 00 02 03 e8",
           "02 02 04 00 00 00 02 03 e8",
           "02 01 19 00 00 00 00 00",
           "02 02 19 00 00 00 00 00",
           "02 ff 11 00 00 00 00 00",
           "02 ff 18 00 00 00 01 00",
           "02 ff 14 00 00 00 02 00",
           "02 ff 13 00 00 00 00 00 80 00 00");

    int m = rec.n; isds_heartbeat(d);
    EXPECT(&rec, m, "heartbeat", "00 00 fe 00 00 00 02 00");

    m = rec.n; isds_set_samplerate(d, 48000000);
    EXPECT(&rec, m, "rate 48M", "02 ff 08 00 00 00 04 02 dc 6c 00");
    m = rec.n; isds_set_samplerate(d, 11718);
    EXPECT(&rec, m, "rate 11718", "02 ff 08 00 00 00 04 00 00 2d c6");

    m = rec.n; isds_set_range_mv(d, 0, -100, 100);
    EXPECT(&rec, m, "CH1 +/-100 mV", "02 01 06 00 00 00 02 00 64", "02 01 04 00 00 00 02 03 e8",
           "02 ff 13 00 00 00 00 00 7e 00 0a");
    m = rec.n; isds_set_range_mv(d, 0, -1000, 1000);
    EXPECT(&rec, m, "CH1 +/-1 V", "02 01 06 00 00 00 02 03 e8", "02 01 04 00 00 00 02 03 e8",
           "02 ff 13 00 00 00 00 00 80 00 0a");
    m = rec.n; isds_set_range_mv(d, 0, -20000, 20000);
    EXPECT(&rec, m, "CH1 +/-20 V", "02 01 06 00 00 00 02 03 e8", "02 01 04 00 00 00 02 00 64",
           "02 ff 13 00 00 00 00 00 80 00 14");
    m = rec.n; isds_set_range_mv(d, 1, -500, 500);
    EXPECT(&rec, m, "CH2 +/-500 mV", "02 02 06 00 00 00 02 00 64", "02 02 04 00 00 00 02 00 c8");

    m = rec.n; isds_set_coupling(d, 0, 1); isds_set_coupling(d, 1, 0);
    EXPECT(&rec, m, "coupling", "02 01 19 00 00 00 01 00", "02 02 19 00 00 00 00 00");

    m = rec.n; isds_set_trigger_mode(d, 1); isds_set_trigger_mode(d, 2); isds_set_trigger_mode(d, 0);
    EXPECT(&rec, m, "trigger mode", "02 ff 11 00 00 00 01 00", "02 ff 11 00 00 00 02 00", "02 ff 11 00 00 00 00 00");

    m = rec.n; isds_set_trigger_style(d, 2); isds_set_trigger_style(d, 4); isds_set_trigger_style(d, 1);
    EXPECT(&rec, m, "trigger edge", "02 ff 18 00 00 00 02 00", "02 ff 18 00 00 00 04 00", "02 ff 18 00 00 00 01 00");

    /* Source CH2. The level and its ADC code match the vendor exactly; the
     * sense band differs on purpose: the vendor library derives it from CH1's
     * range even when CH2 is the source (it sends 01 98 = 408 counts, more
     * than the whole 8-bit scale). We use the source channel's own range. */
    m = rec.n; isds_set_trigger_source(d, 1);
    EXPECT(&rec, m, "source CH2", "02 ff 14 00 00 00 04 00", "02 ff 13 00 00 00 00 00 80 00 0a");
    m = rec.n; isds_set_trigger_level(d, 0.5);
    EXPECT(&rec, m, "level +0.5 V", "02 ff 13 00 00 01 f4 01 00 00 0a");
    m = rec.n; isds_set_trigger_level(d, -1.2);
    EXPECT(&rec, m, "level -1.2 V", "02 ff 13 ff ff fb 50 ff 4f 00 0a");

    m = rec.n; isds_force_trigger(d);
    EXPECT(&rec, m, "force", "02 ff 25 00 00 00 01 00");

    m = rec.n; isds_close(d);
    EXPECT(&rec, m, "close", "02 02 10 00 00 00 00 00", "02 01 10 00 00 00 00 00");
}

static void test_capture_frames_220(void)
{
    rec_t rec;
    isds_dev_t *d = open_recorded("ISDS220B", &rec);
    CHECK(d != NULL, "open ISDS220B sim");
    if (!d) return;
    isds_set_samplerate(d, 48000000);
    isds_set_pretrigger(d, 50);
    int m = rec.n;
    isds_capture_t c;
    int r = isds_capture(d, 4096, 3000, &c);
    CHECK(r == ISDS_OK, "220 capture: %s", isds_strerror(r));
    /* pre = 50% of n; x = (uint32)(maxrate * n) / rate, 32-bit overflow as in the vendor code */
    CHECK(m < rec.n && !strcmp(rec.frames[m], "02 ff 02 00 00 10 00 00 00 08 00 00 00 00 45"),
          "220 sample command, got %s", m < rec.n ? rec.frames[m] : "-");
    if (r == ISDS_OK) {
        CHECK(c.n == 4096, "220 sample count %u", c.n);
        CHECK(c.trig_index == 2048, "220 trigger index %d", c.trig_index);
        /* the simulator puts a rising zero crossing of CH1 exactly at the trigger point */
        int t = c.trig_index;
        CHECK(c.v[0][t - 3] < 0.05 && c.v[0][t + 3] > -0.05 && c.v[0][t + 20] > c.v[0][t - 20],
              "220 rotation puts the rising edge at the trigger: %.3f %.3f", c.v[0][t - 3], c.v[0][t + 3]);
        isds_capture_free(&c);
    }
    isds_close(d);
}

static double vmin_(const double *v, uint32_t n) { double m = 1e9; for (uint32_t i = 0; i < n; i++) if (v[i] < m) m = v[i]; return m; }
static double vmax_(const double *v, uint32_t n) { double m = -1e9; for (uint32_t i = 0; i < n; i++) if (v[i] > m) m = v[i]; return m; }

static void test_capture_205(void)
{
    rec_t rec;
    isds_dev_t *d = open_recorded("ISDS205B", &rec);
    CHECK(d != NULL, "open ISDS205B sim");
    if (!d) return;
    isds_set_samplerate(d, 1500000);
    isds_set_range_mv(d, 0, -2000, 2000);
    isds_set_range_mv(d, 1, -5000, 5000);
    int m = rec.n;
    isds_capture_t c;
    int r = isds_capture(d, 8192, 3000, &c);
    CHECK(r == ISDS_OK, "205 capture: %s", isds_strerror(r));
    /* first capture: vendor-style warm-up at the second fastest rate with the full depth */
    EXPECT(&rec, m, "205 warm-up + capture",
           "02 ff 08 00 00 00 04 01 6e 36 00",
           "02 ff 02 00 01 00 00 00",
           "02 ff 08 00 00 00 04 00 16 e3 60",
           "02 ff 02 00 00 20 00 00");
    if (r == ISDS_OK) {
        CHECK(c.n == 6140, "205 delivers (2n - 0x1000)/2 - 4 samples: %u", c.n);
        CHECK(c.sample_rate == 1500000, "205 rate %u", c.sample_rate);
        double lo = vmin_(c.v[0], c.n), hi = vmax_(c.v[0], c.n);
        CHECK(fabs(hi - 1.6) < 0.05 && fabs(lo + 1.6) < 0.05, "CH1 sine +/-1.6 V, got %.3f..%.3f", lo, hi);
        lo = vmin_(c.v[1], c.n); hi = vmax_(c.v[1], c.n);
        CHECK(fabs(hi - 3.3) < 0.08 && fabs(lo) < 0.08, "CH2 square 0..3.3 V, got %.3f..%.3f", lo, hi);
        isds_capture_free(&c);
    }
    /* a second capture needs no warm-up */
    m = rec.n;
    r = isds_capture(d, 8192, 3000, &c);
    CHECK(r == ISDS_OK, "205 second capture");
    EXPECT(&rec, m, "205 second capture", "02 ff 02 00 00 20 00 00");
    if (r == ISDS_OK) isds_capture_free(&c);

    /* probe factor scales the result */
    isds_set_probe(d, 0, 10);
    isds_set_range_mv(d, 0, -20000, 20000);
    r = isds_capture(d, 8192, 3000, &c);
    if (r == ISDS_OK) {
        double hi = vmax_(c.v[0], c.n);
        CHECK(fabs(hi - 16.0) < 0.6, "x10 probe: CH1 peak %.2f V, want 16", hi);
        isds_capture_free(&c);
    }
    isds_close(d);
}

static void test_cancel(void)
{
    rec_t rec;
    isds_dev_t *d = open_recorded("ISDS205B", &rec);
    if (!d) { CHECK(0, "open"); return; }
    isds_capture_t c;
    isds_capture(d, 8192, 3000, &c);          /* warm-up out of the way */
    isds_capture_free(&c);
    isds_set_trigger_mode(d, ISDS_TRIG_NORMAL);
    isds_set_trigger_level(d, 9.0);           /* never reached: capture waits */
    isds_cancel(d);                           /* cancel before the capture starts */
    int r = isds_capture(d, 8192, 2000, &c);
    CHECK(r == ISDS_ERR_CANCEL, "early cancel returns at once, got %s", isds_strerror(r));
    r = isds_capture(d, 8192, 300, &c);
    CHECK(r == ISDS_ERR_TIMEOUT, "normal mode without a trigger times out, got %s", isds_strerror(r));
    isds_set_trigger_mode(d, ISDS_TRIG_AUTO);
    r = isds_capture(d, 8192, 3000, &c);
    CHECK(r == ISDS_OK, "auto mode forces a trigger, got %s", isds_strerror(r));
    if (r == ISDS_OK) isds_capture_free(&c);
    isds_close(d);
}

static void test_pick_range(void)
{
    rec_t rec;
    isds_dev_t *d = open_recorded("ISDS205B", &rec);
    if (!d) { CHECK(0, "open"); return; }
    const isds_info_t *in = isds_get_info(d);
    /* pairs checked against the vendor library's choices on the wire */
    struct { double mv; int atten100, gain100; } t[] = {
        {5000, 1000, 200}, {100, 100, 1000}, {1000, 1000, 1000}, {20000, 1000, 100}, {500, 100, 200},
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        int a = -1, g = -1;
        isds_pick_range(in, 1, -t[i].mv / 1000, t[i].mv / 1000, 1, &a, &g);
        CHECK(a >= 0 && g >= 0 && in->atten[a] == t[i].atten100 && in->gain_l[g] == t[i].gain100,
              "+/-%g mV -> x%.2f gain %.2f (got x%.2f gain %.2f)", t[i].mv, t[i].atten100 / 100.0,
              t[i].gain100 / 100.0, a >= 0 ? in->atten[a] / 100.0 : -1, g >= 0 ? in->gain_l[g] / 100.0 : -1);
    }
    CHECK(in->proto == 10 && in->nrates == 13 && in->rates[12] == 48000000 && in->rates[0] == 11718, "rate table");
    CHECK(in->natten == 2 && in->ngain == 4 && in->depth_k == 64 && in->bits == 8, "descriptor fields");
    CHECK(fabs(in->cal_l[0][1] + 0.040) < 1e-9 && fabs(in->cal_r[3][1] - 0.003) < 1e-9, "calibration table");
    CHECK(isds_family(d) == ISDS_FAMILY_205, "family from model");
    isds_close(d);

    CHECK(isds_family_from_model("ISDS220B") == ISDS_FAMILY_220, "220 family");
    CHECK(isds_family_from_model("ISDS210A") == ISDS_FAMILY_210, "210 family");
    CHECK(isds_family_from_model("ISDS2062") == ISDS_FAMILY_2062, "2062 family");
    CHECK(isds_family_from_model("MDSO-XY") == ISDS_FAMILY_205, "MDSO family");
}

/* The descriptor a real ISDS205B(1.1) sends (only its unique id replaced).
 * It arrives as five USB packets (64+64+64+64+51 bytes); the scope block comes
 * first, then the recorder and the generator blocks. */
static void test_real_205b_descriptor(void)
{
    isds_info_t in;
    int r = isds_parse_info(ISDS205B_V11_INFO, (int)sizeof ISDS205B_V11_INFO, &in);
    CHECK(r == ISDS_OK, "real ISDS205B descriptor parses: %s", isds_strerror(r));
    CHECK(!strcmp(in.model, "ISDS205B(1.1)") && !strcmp(in.manufacturer, "YiXingDianZi"),
          "model '%s', manufacturer '%s'", in.model, in.manufacturer);
    CHECK(in.proto == 10 && in.func_count == 3 && in.funcs == 0x07, "protocol %u, %u functions 0x%02x",
          in.proto, in.func_count, in.funcs);
    CHECK(in.nrates == 5 && in.rates[0] == 1000000 && in.rates[3] == 16000000 && in.rates[4] == 48000000,
          "scope rates: %d, %u..%u", in.nrates, in.rates[0], in.rates[in.nrates ? in.nrates - 1 : 0]);
    CHECK(in.bits == 8 && fabs(in.ad_min_v + 0.5) < 1e-9 && fabs(in.ad_max_v - 0.5) < 1e-9, "ADC 8 bit, +/-0.5 V");
    CHECK(in.natten == 2 && in.atten[0] == 265 && in.atten[1] == 1326, "attenuators x2.65 x13.26");
    CHECK(in.ngain == 4 && in.gain_l[0] == 113 && in.gain_l[3] == 1590 && in.gain_r[0] == 111 && in.gain_r[3] == 1560,
          "gain steps");
    CHECK(fabs(in.cal_l[0][1] + 0.322) < 1e-9 && fabs(in.cal_r[0][1] + 0.187) < 1e-9 && fabs(in.cal_l[3][0] - 0.001) < 1e-9,
          "calibration offsets");
    CHECK(in.depth_k == 1024 && in.range_min_mv == -6000 && in.range_max_mv == 6000, "1M samples, +/-6 V");
    CHECK(in.trig_count == 0 && in.trig_sources == 0, "no hardware trigger");
    CHECK(in.acdc == 1, "AC/DC switch");
    CHECK(in.has_rec && in.rec_nrates == 13 && in.rec_rates[0] == 32000 && in.rec_rates[12] == 24000000 &&
          in.rec_packsize == 32768, "recorder block: %d rates %u..%u, pack %u", in.rec_nrates, in.rec_rates[0],
          in.rec_rates[in.rec_nrates ? in.rec_nrates - 1 : 0], in.rec_packsize);
    CHECK(in.has_uid && in.uid0 == 0x51D0C0DEu && in.uid1 == 0x205u, "unique id from the last 8 bytes: %08X %08X",
          in.uid0, in.uid1);
    /* what the first version did: only the first 64-byte packet */
    r = isds_parse_info(ISDS205B_V11_INFO, 64, &in);
    CHECK(r != ISDS_OK, "a descriptor cut at the first USB packet is rejected");
}

typedef struct { isds_dev_t *d; int after_ms; } canceller_t;
static void *cancel_later(void *arg)
{
    canceller_t *c = arg;
    struct timespec ts = {c->after_ms / 1000, (c->after_ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
    isds_cancel(c->d);
    return NULL;
}

/* The simulator's replica of the ISDS205B(1.1): free-running (trigger commands
 * answered with status 16), captures take as long as their record. */
static void test_replica_205b(void)
{
    rec_t rec;
    isds_dev_t *d = open_recorded("ISDS205B(1.1)", &rec);
    CHECK(d != NULL, "open the ISDS205B(1.1) replica");
    if (!d) return;
    const isds_info_t *in = isds_get_info(d);
    CHECK(!strcmp(in->model, "ISDS205B(1.1)") && in->trig_sources == 0 && isds_family(d) == ISDS_FAMILY_205,
          "replica descriptor");
    isds_capture_t c;
    isds_set_range_mv(d, 0, -2000, 2000);
    isds_set_range_mv(d, 1, -5000, 5000);
    isds_set_trigger_mode(d, ISDS_TRIG_NORMAL);
    isds_set_trigger_level(d, 9.0);                  /* ignored: no hardware trigger */
    int r = isds_capture(d, 4096, 3000, &c);
    CHECK(r == ISDS_OK, "captures in Normal mode without waiting: %s", isds_strerror(r));
    if (r == ISDS_OK) { CHECK(c.n == 1020 && c.trig_index == -1, "48 MSa/s: 1020 samples (%u)", c.n); isds_capture_free(&c); }
    isds_set_samplerate(d, 1000000);
    double t = now_s();
    r = isds_capture(d, 65536, 3000, &c);
    t = now_s() - t;
    CHECK(r == ISDS_OK, "1 MSa/s capture: %s", isds_strerror(r));
    if (r == ISDS_OK) {
        CHECK(c.n == 63484, "65536 requested -> 63484 delivered (%u)", c.n);
        CHECK(t > 0.060 && t < 0.4, "the capture lasts as long as its record (%.0f ms)", t * 1000);
        isds_capture_free(&c);
    }

    /* Cancel in the middle of a record that is already arriving: only the rest
     * is dropped (this used to stall for 1.5 s), and the next record is clean. */
    rec.data_chunk = 131072;
    rec.data_delay_ms = 80;
    canceller_t cc = {d, 400};
    pthread_t th;
    pthread_create(&th, NULL, cancel_later, &cc);
    t = now_s();
    r = isds_capture(d, 262144, 5000, &c);           /* 262 ms record, then 4 slow chunks */
    t = now_s() - t;
    pthread_join(th, NULL);
    CHECK(r == ISDS_ERR_CANCEL, "cancel while the record arrives: %s", isds_strerror(r));
    CHECK(t < 1.2, "cancel returns once the rest has drained (%.0f ms)", t * 1000);
    if (r == ISDS_OK) isds_capture_free(&c);
    rec.data_chunk = 0;
    rec.data_delay_ms = 0;
    r = isds_capture(d, 65536, 3000, &c);
    CHECK(r == ISDS_OK, "next capture after a cancel: %s", isds_strerror(r));
    if (r == ISDS_OK) {
        double lo = 1e9, hi = -1e9, lo2 = 1e9, hi2 = -1e9;
        for (uint32_t i = 0; i < c.n; i++) {
            if (c.v[0][i] < lo) lo = c.v[0][i];
            if (c.v[0][i] > hi) hi = c.v[0][i];
            if (c.v[1][i] < lo2) lo2 = c.v[1][i];
            if (c.v[1][i] > hi2) hi2 = c.v[1][i];
        }
        CHECK(fabs(hi - 1.6) < 0.08 && fabs(lo + 1.6) < 0.08, "and it is clean: CH1 %.2f..%.2f V", lo, hi);
        CHECK(fabs(hi2 - 3.3) < 0.15 && fabs(lo2) < 0.15, "CH2 %.2f..%.2f V", lo2, hi2);
        isds_capture_free(&c);
    }
    isds_close(d);
}

int main(void)
{
    test_real_205b_descriptor();
    test_replica_205b();
    test_vendor_frames();
    test_capture_frames_220();
    test_capture_205();
    test_cancel();
    test_pick_range();
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
