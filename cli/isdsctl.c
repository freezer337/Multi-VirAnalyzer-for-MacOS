/*
 * isdsctl - command-line tool for Instrustar ISDS USB oscilloscopes.
 *
 *   isdsctl [--sim [MODEL]] [-v] info
 *   isdsctl [--sim [MODEL]] [-v] capture [options]
 *       -r HZ        sample rate (nearest supported)
 *       -1 MV        CH1 range, +/- millivolts at the probe tip (default 5000)
 *       -2 MV        CH2 range (default 5000)
 *       -p1 X -p2 X  probe factor (1, 10, ...)
 *       -ac1 -ac2    AC coupling
 *       -n N         samples per channel (default 8192)
 *       -m MODE      auto | normal | single      (default auto)
 *       -e EDGE      rise | fall | any            (default rise)
 *       -s CH        trigger source 1 | 2         (default 1)
 *       -l VOLTS     trigger level                (default 0)
 *       -c COUNT     number of captures           (default 1)
 *       -o FILE.csv  write samples
 */
#include "../core/isds.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int verbose;

static void logcb(void *u, const char *msg) { (void)u; if (verbose) fprintf(stderr, "[isds] %s\n", msg); }

static void stats(const char *name, const double *v, uint32_t n, uint32_t rate)
{
    double mn = 1e9, mx = -1e9, sum = 0;
    for (uint32_t i = 0; i < n; i++) { if (v[i] < mn) mn = v[i]; if (v[i] > mx) mx = v[i]; sum += v[i]; }
    double mean = sum / n, mid = (mn + mx) / 2, hyst = (mx - mn) * 0.1;
    /* frequency from mid-level crossings with hysteresis */
    int state = v[0] > mid, crossings = 0;
    int64_t first = -1, last = -1;
    for (uint32_t i = 1; i < n; i++) {
        if (!state && v[i] > mid + hyst) {
            state = 1;
            if (first < 0) first = i; else crossings++;
            last = i;
        } else if (state && v[i] < mid - hyst) state = 0;
    }
    double freq = (crossings > 0 && last > first) ? crossings * (double)rate / (double)(last - first) : 0;
    printf("%s: min %+.3f V  max %+.3f V  Vpp %.3f V  mean %+.3f V", name, mn, mx, mx - mn, mean);
    if (freq > 0) printf("  freq %.4g Hz", freq);
    printf("\n");
}

static void print_info(const isds_info_t *in, isds_family_t fam)
{
    static const char *fams[] = {"ISDS205", "ISDS210", "ISDS220", "ISDS2062", "CARD"};
    printf("Device        : %s %s (family %s)\n", in->manufacturer, in->model, fams[fam]);
    printf("Protocol      : %u   hw %u   sw %u\n", in->proto, in->hw_ver, in->sw_ver);
    if (in->has_uid) printf("Unique id     : %08X %08X\n", in->uid0, in->uid1);
    printf("Functions     : 0x%02x%s%s%s%s%s\n", in->funcs, in->funcs & 1 ? " generator" : "",
           in->funcs & 2 ? " scope" : "", in->funcs & 4 ? " recorder" : "", in->funcs & 8 ? " logic" : "",
           in->funcs & 16 ? " io" : "");
    printf("Channels      : %u\n", in->nch);
    printf("Sample rates  :");
    for (int i = 0; i < in->nrates; i++) printf(" %u", in->rates[i]);
    printf(" Hz\n");
    printf("ADC           : %u bit, %s, span %.3f..%.3f V\n", in->bits, in->sign ? "signed" : "unsigned",
           in->ad_min_v, in->ad_max_v);
    printf("Attenuators   :");
    for (int i = 0; i < in->natten; i++) printf(" x%.2f", in->atten[i] / 100.0);
    printf("\nGain steps    :");
    for (int i = 0; i < in->ngain; i++) printf(" %.2f", in->gain_l[i] / 100.0);
    printf("\nCalibration   :\n");
    for (int g = 0; g < in->ngain; g++) {
        printf("  gain %5.2f  CH1", in->gain_l[g] / 100.0);
        for (int a = 0; a < in->natten; a++) printf(" %+.3f", in->cal_l[g][a]);
        printf("   CH2");
        for (int a = 0; a < in->natten; a++) printf(" %+.3f", in->cal_r[g][a]);
        printf(" V\n");
    }
    printf("Memory depth  : %uK samples\n", in->depth_k);
    printf("Input range   : %d..%d mV, min resolution %u uV\n", in->range_min_mv, in->range_max_mv, in->min_uv);
    printf("Trigger       : %u kinds, styles 0x%x, sources 0x%x, pretrigger %u, level %u, sense %u, force %u, holdoff %u\n",
           in->trig_count, in->trig_styles, in->trig_sources, in->trig_pretrigger, in->trig_level,
           in->trig_sense, in->trig_force, in->trig_holdoff);
    printf("AC/DC switch  : %s\n", in->acdc ? "yes" : "no");
}

int main(int argc, char **argv)
{
    const char *sim = NULL, *cmd = NULL, *csv = NULL;
    uint32_t rate = 0, nsamp = 8192;
    int r1 = 5000, r2 = 5000, p1 = 1, p2 = 1, ac1 = 0, ac2 = 0, mode = ISDS_TRIG_AUTO, src = 0, count = 1;
    uint32_t edge = ISDS_EDGE_RISE;
    double level = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
#define NEXT (i + 1 < argc ? argv[++i] : "")
        if (!strcmp(a, "--sim")) { sim = (i + 1 < argc && argv[i + 1][0] != '-' && strcmp(argv[i + 1], "info") && strcmp(argv[i + 1], "capture")) ? argv[++i] : "ISDS205B"; }
        else if (!strcmp(a, "-v")) verbose = 1;
        else if (!strcmp(a, "-r")) rate = (uint32_t)atof(NEXT);
        else if (!strcmp(a, "-1")) r1 = atoi(NEXT);
        else if (!strcmp(a, "-2")) r2 = atoi(NEXT);
        else if (!strcmp(a, "-p1")) p1 = atoi(NEXT);
        else if (!strcmp(a, "-p2")) p2 = atoi(NEXT);
        else if (!strcmp(a, "-ac1")) ac1 = 1;
        else if (!strcmp(a, "-ac2")) ac2 = 1;
        else if (!strcmp(a, "-n")) nsamp = (uint32_t)atoi(NEXT);
        else if (!strcmp(a, "-c")) count = atoi(NEXT);
        else if (!strcmp(a, "-s")) src = atoi(NEXT) == 2 ? 1 : 0;
        else if (!strcmp(a, "-l")) level = atof(NEXT);
        else if (!strcmp(a, "-o")) csv = NEXT;
        else if (!strcmp(a, "-m")) { const char *m = NEXT; mode = !strcmp(m, "normal") ? ISDS_TRIG_NORMAL : !strcmp(m, "single") ? ISDS_TRIG_SINGLE : ISDS_TRIG_AUTO; }
        else if (!strcmp(a, "-e")) { const char *e = NEXT; edge = !strcmp(e, "fall") ? ISDS_EDGE_FALL : !strcmp(e, "any") ? ISDS_EDGE_ANY : ISDS_EDGE_RISE; }
        else if (!cmd) cmd = a;
        else { fprintf(stderr, "unknown argument %s\n", a); return 2; }
    }
    if (!cmd) {
        fprintf(stderr, "usage: isdsctl [--sim [MODEL]] [-v] info|capture [options]  (see source header)\n");
        return 2;
    }

    isds_transport_t tr;
    char err[256] = "";
    int r = sim ? isds_sim_open(&tr, sim) : isds_usb_open(&tr, err, sizeof err);
    if (r < 0) { fprintf(stderr, "open failed: %s %s\n", isds_strerror(r), err); return 1; }
    isds_dev_t *d;
    r = isds_open(&d, tr, logcb, NULL);
    if (r < 0) { fprintf(stderr, "handshake failed: %s (run with -v for details)\n", isds_strerror(r)); return 1; }

    if (!strcmp(cmd, "info")) {
        print_info(isds_get_info(d), isds_family(d));
    } else if (!strcmp(cmd, "capture")) {
        isds_set_probe(d, 0, p1);
        isds_set_probe(d, 1, p2);
        if (rate) isds_set_samplerate(d, rate);
        isds_set_range_mv(d, 0, -r1, r1);
        isds_set_range_mv(d, 1, -r2, r2);
        isds_set_coupling(d, 0, ac1);
        isds_set_coupling(d, 1, ac2);
        isds_set_trigger_mode(d, mode);
        isds_set_trigger_style(d, edge);
        isds_set_trigger_source(d, src);
        isds_set_trigger_level(d, level);
        for (int k = 0; k < count; k++) {
            isds_capture_t c;
            r = isds_capture(d, nsamp, mode == ISDS_TRIG_AUTO ? 5000 : 15000, &c);
            if (r < 0) { fprintf(stderr, "capture failed: %s\n", isds_strerror(r)); break; }
            printf("capture %d: %u samples/ch at %u Sa/s (%.4g s), trigger index %d%s\n", k + 1, c.n, c.sample_rate,
                   c.n / (double)c.sample_rate, c.trig_index, c.trig_info ? " (device reported)" : "");
            stats("CH1", c.v[0], c.n, c.sample_rate);
            stats("CH2", c.v[1], c.n, c.sample_rate);
            if (csv && k == count - 1) {
                FILE *f = fopen(csv, "w");
                if (f) {
                    fprintf(f, "time_s,ch1_v,ch2_v,ch1_raw,ch2_raw\n");
                    for (uint32_t i = 0; i < c.n; i++)
                        fprintf(f, "%.9g,%.5f,%.5f,%u,%u\n", i / (double)c.sample_rate, c.v[0][i], c.v[1][i],
                                c.raw[0][i], c.raw[1][i]);
                    fclose(f);
                    printf("wrote %s\n", csv);
                }
            }
            isds_capture_free(&c);
        }
    } else {
        fprintf(stderr, "unknown command %s\n", cmd);
    }
    isds_close(d);
    return r < 0 ? 1 : 0;
}
