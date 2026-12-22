/*
 * isds - open-source driver core for Instrustar ISDS USB oscilloscopes
 * (ISDS205/210/220/2062 family, USB VID 0xD4A2 PID 0x5661).
 *
 * Clean-room reimplementation written from protocol observations; it does not
 * contain vendor code. Transport-agnostic: plug in libusb (macOS/Linux),
 * the built-in simulator, or a microcontroller USB host stack.
 */
#ifndef ISDS_H
#define ISDS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ISDS_VID          0xD4A2
#define ISDS_PID_ISDS     0x5661   /* ISDS205/210/220/2062 ("UsbDevVer5") */
#define ISDS_PID_MSO2021  0x5662   /* MSO20/21 (different firmware family) */

#define ISDS_EP_OUT       0x01
#define ISDS_EP_CTRL_IN   0x81
#define ISDS_EP_DATA_IN   0x82

/* errors (negative) */
#define ISDS_OK            0
#define ISDS_ERR_IO       -1
#define ISDS_ERR_TIMEOUT  -2
#define ISDS_ERR_PROTO    -3
#define ISDS_ERR_ARG      -4
#define ISDS_ERR_NOMEM    -5
#define ISDS_ERR_NODEV    -6
#define ISDS_ERR_CANCEL   -7

/* trigger modes (device values) */
#define ISDS_TRIG_AUTO     0
#define ISDS_TRIG_NORMAL   1
#define ISDS_TRIG_SINGLE   2

/* trigger styles (bit values, as in the vendor SDK) */
#define ISDS_EDGE_RISE     0x0001
#define ISDS_EDGE_FALL     0x0002
#define ISDS_EDGE_ANY      0x0004

/* data-processing family, chosen from the model string like the vendor does */
typedef enum {
    ISDS_FAMILY_205 = 0,      /* ISDS205*, *MDSO*          */
    ISDS_FAMILY_210,          /* ISDS210*, DDSO*, HDSO*, ISMSO20A */
    ISDS_FAMILY_220,          /* ISDS220*                  */
    ISDS_FAMILY_2062,         /* ISDS2062* (12-bit)        */
    ISDS_FAMILY_CARD          /* *CARD* (untested)         */
} isds_family_t;

#define ISDS_MAX_RATES  64
#define ISDS_MAX_ATTEN  8
#define ISDS_MAX_GAIN   32
#define ISDS_MAX_CH     4

typedef struct {
    /* main block */
    uint8_t  proto;                 /* protocol version */
    char     manufacturer[17];
    char     model[17];
    uint8_t  hw_ver, sw_ver;
    int      data_array_n;
    uint32_t data_array[ISDS_MAX_RATES];
    uint8_t  func_count, funcs;     /* funcs: bit0 DDS, bit1 scope, bit2 recorder, bit3 logic, bit4 IO */
    uint32_t uid0, uid1;            /* "only id" pair (proto > 9) */
    int      has_uid;

    /* oscilloscope block */
    int      has_osc;
    int      has_rec;                /* recorder block present and read */
    int      rec_nrates;
    uint32_t rec_rates[ISDS_MAX_RATES];  /* recorder (streaming) rates, Hz */
    uint32_t rec_packsize;
    uint8_t  nch;
    uint8_t  ch_ids[ISDS_MAX_CH];
    int      nrates;
    uint32_t rates[ISDS_MAX_RATES]; /* Hz, as listed by the device */
    uint8_t  bits;                  /* 8 or 12 */
    uint8_t  sign;
    double   ad_min_v, ad_max_v;    /* ADC input span */
    int      natten;
    uint16_t atten[ISDS_MAX_ATTEN]; /* input attenuation x100 (e.g. 100 = 1x, 1000 = 10x) */
    uint16_t ad_bias_mv;
    int      ngain;
    uint16_t gain_l[ISDS_MAX_GAIN], gain_r[ISDS_MAX_GAIN];             /* x100 */
    double   cal_l[ISDS_MAX_GAIN][ISDS_MAX_ATTEN], cal_r[ISDS_MAX_GAIN][ISDS_MAX_ATTEN]; /* V */
    int      nadc;
    uint8_t  adc_adjust[ISDS_MAX_CH][16];
    uint32_t depth_k;               /* memory depth in K samples */
    uint32_t min_uv;
    int32_t  range_min_mv, range_max_mv;
    uint8_t  trig_count;
    uint32_t trig_styles;
    uint8_t  trig_sources;          /* bit1 = CH1, bit2 = CH2 */
    uint8_t  trig_pretrigger, trig_level, trig_sense, trig_force, trig_holdoff;
    uint8_t  ext_trig_count, ext_trig_styles;
    uint8_t  acdc;
} isds_info_t;

/* Transport: three pipes. read_* return number of bytes (>=0) or a negative ISDS_ERR_*.
 * ISDS_ERR_TIMEOUT means "nothing arrived in time" and is not fatal.
 *
 * read_data reads one record in a series of calls: the first call names the whole
 * remaining record (buf, maxlen) and each next call continues at buf + bytes so far.
 * A transport may keep reads queued between calls (the USB one does: the ISDS205
 * drops samples when nothing is waiting for them). A call with maxlen 0 drops any
 * read in progress; a call with timeout 0 may just queue the reads and return 0. */
typedef struct {
    void *ctx;
    int  (*write)(void *ctx, const uint8_t *buf, int len, int timeout_ms);
    int  (*read_ctrl)(void *ctx, uint8_t *buf, int maxlen, int timeout_ms);
    int  (*read_data)(void *ctx, uint8_t *buf, int maxlen, int timeout_ms);
    void (*close)(void *ctx);
} isds_transport_t;

typedef struct isds_dev isds_dev_t;

typedef struct {
    uint32_t  n;              /* samples per channel */
    uint8_t   nch;
    double   *v[ISDS_MAX_CH]; /* volts at the probe tip (probe factor applied) */
    uint16_t *raw[ISDS_MAX_CH];
    uint32_t  sample_rate;
    int32_t   trig_index;     /* sample index of the trigger point, -1 if unknown */
    int       trig_info;      /* device reported trigger info for this capture */
    uint16_t  raw_max;        /* full-scale ADC code (255 or 4095) */
    double    lsb[ISDS_MAX_CH]; /* volts per ADC step at the probe tip */
} isds_capture_t;

typedef void (*isds_log_fn)(void *user, const char *msg);

/* --- lifecycle --- */
int  isds_open(isds_dev_t **out, isds_transport_t tr, isds_log_fn log, void *log_user);
void isds_close(isds_dev_t *d);
const isds_info_t *isds_get_info(const isds_dev_t *d);
isds_family_t isds_family(const isds_dev_t *d);
const char *isds_strerror(int err);
int  isds_heartbeat(isds_dev_t *d);
int  isds_heartbeat_send(isds_dev_t *d);   /* thread-safe, does not wait for the echo */
void isds_cancel(isds_dev_t *d);          /* thread-safe: aborts a waiting capture */
void isds_clear_cancel(isds_dev_t *d);    /* forget a cancel that arrived while idle */

/* --- settings (each sends the same frames the vendor software sends) --- */
int  isds_set_samplerate(isds_dev_t *d, uint32_t hz);     /* nearest supported rate */
uint32_t isds_get_samplerate(const isds_dev_t *d);
int  isds_set_range_mv(isds_dev_t *d, int ch, int min_mv, int max_mv); /* ch = 0/1, at probe tip */
int  isds_set_probe(isds_dev_t *d, int ch, int factor);   /* 1, 10, 100 ... (host side only) */
int  isds_set_coupling(isds_dev_t *d, int ch, int ac);
int  isds_set_trigger_mode(isds_dev_t *d, int mode);
int  isds_set_trigger_style(isds_dev_t *d, uint32_t style);
int  isds_set_trigger_source(isds_dev_t *d, int ch);
int  isds_set_trigger_level(isds_dev_t *d, double volts); /* at probe tip */
int  isds_set_trigger_sense_div(isds_dev_t *d, double div);
int  isds_set_pretrigger(isds_dev_t *d, int percent);
int  isds_force_trigger(isds_dev_t *d);
double isds_full_scale_v(const isds_dev_t *d, int ch);     /* +/- volts of the current range (probe applied) */

/* --- capture --- */
uint32_t isds_max_samples(const isds_dev_t *d);
uint32_t isds_min_samples(const isds_dev_t *d);
int  isds_capture(isds_dev_t *d, uint32_t nsamples, int timeout_ms, isds_capture_t *out);
void isds_capture_free(isds_capture_t *c);
const double *isds_capture_volts(const isds_capture_t *c, int ch);   /* convenience for Swift */
double isds_capture_lsb(const isds_capture_t *c, int ch);            /* volts per ADC step */
int  isds_capture_clipped(const isds_capture_t *c, int ch, uint32_t from, uint32_t count); /* ADC at a rail */
int  isds_get_range_mv(const isds_dev_t *d, int ch);                 /* last requested +range */

/* --- pure helpers (exposed for tests / other front ends) --- */
int  isds_parse_info(const uint8_t *buf, int len, isds_info_t *info);
int  isds_build_cmd(uint8_t proto, uint8_t *out, uint8_t fid, uint8_t tgt, uint8_t cmd,
                    uint32_t value, const void *payload, int plen, int elem);
isds_family_t isds_family_from_model(const char *model);
void isds_pick_range(const isds_info_t *info, int left, double min_v, double max_v,
                     int probe, int *atten_idx, int *gain_idx);
double isds_raw_to_volt(const isds_info_t *info, int left, int atten_idx, int gain_idx, double raw);

/* transports provided in this package */
int  isds_usb_open(isds_transport_t *tr, char *errbuf, int errlen);     /* isds_usb.c */
int  isds_usb_present(void);                                           /* a scope is plugged in */
int  isds_sim_open(isds_transport_t *tr, const char *model);            /* isds_sim.c */

#ifdef __cplusplus
}
#endif
#endif
