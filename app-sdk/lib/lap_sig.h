/* lap_sig: what a captured burst is and what it says.
 *
 * The analysis core of Universal Radio Hacker (github.com/jopohl/urh,
 * GPL-3, as LakeShark), ported to C for apps: from raw I/Q to modulation,
 * symbol rate and threshold, to bits and messages, through line codings,
 * to labelled fields (preamble, sync, length, sequence number, checksum),
 * and back to bits for transmit. URH's own rules and constants are kept
 * where they decide a result; the places this port goes further say so.
 *
 * Input is what lap_burst_read gives: signed 8-bit I/Q pairs. Nothing here
 * calls the firmware, allocates, or keeps state between calls: every
 * buffer is the caller's, and lap_sig_ws_need() says how much scratch an
 * analysis of N pairs takes. Float is single precision only and stays out
 * of per-sample loops where integers do the job (the P4 has no double FPU).
 *
 * Typical use (one burst):
 *     lap_sig_ws_t ws = { buf, lap_sig_ws_need(pairs) };
 *     lap_sig_params_t p;
 *     lap_sig_estimate(iq, pairs, rate, &ws, &p);       // what it is
 *     lap_sig_msgs_t m = { msgs, 0, 32, bits, 0, 8192, NULL };
 *     lap_sig_demod(iq, pairs, rate, &p, &ws, &m);      // its bits, per message
 *     lap_sig_code(&LAP_SIG_CHAINS[LAP_SIG_CHAIN_MANCHESTER_I], true, ...);
 *     lap_sig_find_fields(&m, ...);                     // where the fields are
 */
#ifndef LAP_SIG_H
#define LAP_SIG_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- scratch ------------------------------------------------------------ */

typedef struct {
    void *buf;                  /* caller memory, 8-byte aligned (PSRAM is fine) */
    size_t size;
} lap_sig_ws_t;
/* Bytes of scratch lap_sig_estimate and lap_sig_demod need for `pairs`:
   about 4 bytes a pair plus a fixed part (under 128 KB) for the
   modulation test. Smaller scratch returns LAP_SIG_ESPACE, never overruns. */
size_t lap_sig_ws_need(uint32_t pairs);

enum {
    LAP_SIG_OK = 0,
    LAP_SIG_MORE = 1,           /* lap_sig_estimate_step: not done yet, call again */
    LAP_SIG_EINVAL = -1,        /* bad argument */
    LAP_SIG_ESPACE = -2,        /* scratch or an output array is too small */
    LAP_SIG_ENOSIGNAL = -3,     /* nothing over the noise */
    LAP_SIG_EUNSURE = -4,       /* a value could not be estimated (params say which are set) */
};

/* ---- what it is ----------------------------------------------------------- */

enum {
    LAP_SIG_OOK = 1,            /* on-off keying: the carrier is there or not */
    LAP_SIG_ASK,                /* two amplitude levels, both on */
    LAP_SIG_FSK,                /* frequency shift */
    LAP_SIG_PSK,                /* phase shift (BPSK) */
    LAP_SIG_CHIRP,              /* LoRa-style chirps: named, not demodulated here */
};
/* Which fields of lap_sig_params_t an estimate filled. */
enum {
    LAP_SIG_HAVE_MOD = 1u, LAP_SIG_HAVE_NOISE = 2u, LAP_SIG_HAVE_CENTER = 4u,
    LAP_SIG_HAVE_SPS = 8u, LAP_SIG_HAVE_TOL = 16u, LAP_SIG_HAVE_FSK = 32u,
    LAP_SIG_HAVE_CHIRP = 64u,
};
typedef struct {
    /* What the slicer uses (URH's Signal parameters). An app may set them by
       hand and call lap_sig_demod without an estimate. */
    uint8_t mod;                /* LAP_SIG_* */
    uint8_t bits_per_symbol;    /* 1 (2 levels); 2 for 4-FSK/4-ASK set by hand */
    uint16_t tolerance;         /* samples: runs this short are glitches, absorbed */
    float sps;                  /* samples per symbol, fractional (see below) */
    int16_t center;             /* slicer threshold in demod units (LAP_SIG_DEMOD_*) */
    int16_t center_spacing;     /* between thresholds when bits_per_symbol > 1 */
    uint32_t noise_sq;          /* |I|^2 + |Q|^2 at or under this is noise (int8 units) */
    uint16_t pause_symbols;     /* quiet longer than this many symbols ends a message (URH 8) */
    uint16_t have;              /* LAP_SIG_HAVE_* */
    /* Measured, for display, the TX settings and the user. */
    float baud;                 /* rate_hz / sps */
    float offset_hz;            /* carrier from the capture centre (FSK: midway between the tones) */
    float deviation_hz;         /* FSK: half the distance between the two tones */
    float snr_db;               /* burst level over the noise */
    float chirp_bw_hz;          /* LAP_SIG_CHIRP: swept bandwidth, nearest LoRa bandwidth */
    uint8_t chirp_sf;           /* LAP_SIG_CHIRP: spreading factor 5..12 */
    uint8_t chirp_up;           /* LAP_SIG_CHIRP: 1 up-chirps, 0 down */
    uint16_t segments;          /* parts over the noise the estimate saw */
    int16_t leak;               /* OOK whose spaces hold a weak carrier that a limiting receiver
                                   makes as strong as the marks: leak_times its phase from
                                   theirs, Q15 of pi. The phase is sliced then, 0 slices the
                                   strength. */
    uint8_t leak_times;         /* 2, for transmitters whose marks come up either way round;
                                   1 when the leak is half a turn from every mark */
} lap_sig_params_t;
/* Estimates everything from one capture, URH's AutoInterpretation.estimate
   step for step: noise level (quietest 1 percent chunks), segments over it,
   modulation (URH's wavelet/variance/spectrum test, first 100 segments),
   centre (histogram peaks), plateaus from the first quarter of each
   segment, tolerance, glitch merge, samples per symbol (divisor histogram).
   Beyond URH: a chirp test runs first (LoRa is named, not sliced); sps is
   then refined to a fraction by fitting every run of every segment to a
   whole number of symbols (URH keeps an integer, which drifts over long
   frames); FSK tones give offset and deviation. Returns LAP_SIG_OK,
   LAP_SIG_EUNSURE with the fields it did set in `have`, or an error. */
int lap_sig_estimate(const int8_t *iq, uint32_t pairs, uint32_t rate_hz,
                     lap_sig_ws_t *ws, lap_sig_params_t *out);

/* As above, with an optional mean noise power in raw IQ8 units (I*I + Q*Q
   averaged over noise). Pass 0 when unknown. The sample threshold selected
   by the estimator is returned in noise_sq for use by lap_sig_demod. */
int lap_sig_estimate_floor(const int8_t *iq, uint32_t pairs, uint32_t rate_hz,
                           float floor_power, lap_sig_ws_t *ws, lap_sig_params_t *out);

/* As lap_sig_estimate_floor, with the sample threshold given (noise_sq, raw
   IQ8 units; 0 leaves it to the estimator). For a receiver that levels its
   output, where a burst sits only a few dB over the floor and the estimator's
   own threshold (the loudest noise sample expected) lands above the burst. */
int lap_sig_estimate_level(const int8_t *iq, uint32_t pairs, uint32_t rate_hz,
                           float floor_power, uint32_t noise_sq, lap_sig_ws_t *ws,
                           lap_sig_params_t *out);

/* The same in slices, for a long capture on the screen task: begin once, then
   step until it returns something other than LAP_SIG_MORE, which is what
   lap_sig_estimate_level would have returned, with *out filled. A step is a
   pass or two over the samples. The samples and the workspace have to stay
   as they are in between; to give up, just stop calling. */
int lap_sig_estimate_begin(const int8_t *iq, uint32_t pairs, uint32_t rate_hz,
                           float floor_power, uint32_t noise_sq, lap_sig_ws_t *ws);
int lap_sig_estimate_step(lap_sig_ws_t *ws, uint32_t pairs, lap_sig_params_t *out);

/* A recording of something whose modulation and clock are known, such as what
   this board just sent: p->mod and p->sps go in and only the slicing is
   looked for (center, noise_sq, tolerance), which holds up where a receiver
   is overloaded and an estimate from nothing does not. LAP_SIG_OK when the
   edges keep that clock, with sps and baud as measured; LAP_SIG_EUNSURE when
   they do not, and then sps and baud stay as given. */
int lap_sig_estimate_known(const int8_t *iq, uint32_t pairs, uint32_t rate_hz,
                           float floor_power, lap_sig_ws_t *ws, lap_sig_params_t *p);

/* ---- demodulation and slicing --------------------------------------------- */

/* Demod units (int16): ASK/OOK = |x| / 180.31 in Q15; FSK = phase step per
   sample in Q15 of pi (so +-32767 = +-pi rad/sample); PSK = the Costas loop
   output in Q15. LAP_SIG_NOISE marks a sample under the noise. */
#define LAP_SIG_NOISE INT16_MIN
/* One demodulated value per pair (URH afp_demod), out[pairs]. */
void lap_sig_demod_values(const int8_t *iq, uint32_t pairs, const lap_sig_params_t *p, int16_t *out);

typedef struct {
    uint32_t first_bit, nbits;  /* the message's bits: bit[first_bit .. first_bit + nbits) */
    uint32_t start_pair, end_pair; /* where it sits in the capture */
    uint32_t pause_pairs;       /* quiet after it, to the next message or the end */
    int16_t level_tenths_dbfs;  /* mean level over its bits */
    uint16_t errors;            /* filled by lap_sig_code when decoding into a set */
} lap_sig_msg_t;
typedef struct {
    lap_sig_msg_t *msg;         /* caller array */
    uint32_t nmsg, max_msg;
    uint8_t *bit;               /* caller array, one byte per bit (0 or 1) */
    uint32_t nbit, max_bit;
    uint32_t *bit_pair;         /* optional (NULL): the pair each bit starts at, max_bit entries */
} lap_sig_msgs_t;
/* Slices the capture with p (URH grab_pulse_lens + _ppseq_to_bits: glitches
   up to tolerance absorbed, each run = round(run / sps) symbols with .5
   rounding down, gaps over pause_symbols split messages, short ASK gaps are
   zeros) and appends the messages to *out. Returns the messages added, or a
   negative error (LAP_SIG_ESPACE when out filled up: what fit is kept). */
int lap_sig_demod(const int8_t *iq, uint32_t pairs, uint32_t rate_hz, const lap_sig_params_t *p,
                  lap_sig_ws_t *ws, lap_sig_msgs_t *out);

/* ---- line codings (URH Encoding) ------------------------------------------ */

enum {
    LAP_SIG_OP_INVERT = 1,      /* every bit flipped */
    LAP_SIG_OP_DIFF,            /* differential: out[i] = in[i] != in[i-1] */
    LAP_SIG_OP_EDGE,            /* Manchester edge trigger: 01 -> 1, 10 -> 0 */
    LAP_SIG_OP_REDUNDANCY,      /* param "N": one bit per N equal bits */
    LAP_SIG_OP_CARRIER,         /* param pattern, e.g. "1_": 0/1 fixed, * don't care, other = data */
    LAP_SIG_OP_BITORDER,        /* bits reversed inside each byte */
    LAP_SIG_OP_SUBST,           /* param "src:dst;src:dst;" */
    LAP_SIG_OP_CUT,             /* param "mode;value": 0 from pattern, 1 to pattern, 2 from bit, 3 to bit */
    LAP_SIG_OP_MORSE,           /* param "low;high;wait" */
    LAP_SIG_OP_WHITEN_CC1101,   /* param "sync_hex;poly_hex;crc" (PN9 after the sync) */
    LAP_SIG_OP_WSP,             /* EnOcean wireless short packet */
};
typedef struct { uint8_t op; char param[47]; } lap_sig_step_t;
typedef struct { char name[24]; uint8_t nstep; lap_sig_step_t step[6]; } lap_sig_chain_t;
/* URH's five default decodings, in this order. */
enum {
    LAP_SIG_CHAIN_NRZ, LAP_SIG_CHAIN_NRZ_INVERT, LAP_SIG_CHAIN_MANCHESTER_I,
    LAP_SIG_CHAIN_MANCHESTER_II, LAP_SIG_CHAIN_DIFF_MANCHESTER, LAP_SIG_CHAINS_N
};
extern const lap_sig_chain_t LAP_SIG_CHAINS[LAP_SIG_CHAINS_N];
/* Error states, as URH reports them per message. */
enum {
    LAP_SIG_CODE_OK = 0, LAP_SIG_CODE_NO_PREAMBLE, LAP_SIG_CODE_NO_SYNC, LAP_SIG_CODE_NO_EOF,
    LAP_SIG_CODE_BAD_INPUT, LAP_SIG_CODE_BAD_CUT, LAP_SIG_CODE_BAD_PARAMS,
};
typedef struct { uint32_t errors; uint8_t state; } lap_sig_code_stat_t;
/* Decodes (decode true: steps in order) or encodes (false: reversed) n bits
   into out (one byte per bit). Returns the bits written, or LAP_SIG_ESPACE.
   in, out and scratch must not overlap. With two steps, ws holds one
   intermediate. With three or more, its two equal halves each hold an
   intermediate. Pass NULL for zero or one step. */
int lap_sig_code(const lap_sig_chain_t *c, bool decode, const uint8_t *in, uint32_t n,
                 uint8_t *out, uint32_t max, lap_sig_ws_t *ws, lap_sig_code_stat_t *st);
/* Guesses the coding of a set of messages: the chain (of the five) whose
   decode has the fewest errors per bit and still keeps a preamble. */
int lap_sig_guess_chain(const lap_sig_msgs_t *m);

/* ---- views ------------------------------------------------------------- */

/* Hex (4 bits a digit, last digit zero padded) and ASCII (8 bits a char,
   '.' for unprintable) of bits[first .. first + n). Return chars written,
   NUL included in cap. */
uint32_t lap_sig_hex(const uint8_t *bit, uint32_t n, char *out, uint32_t cap);
uint32_t lap_sig_ascii(const uint8_t *bit, uint32_t n, char *out, uint32_t cap);
/* Packs bits MSB first (lap_tx_bits order); returns bytes written. */
uint32_t lap_sig_pack(const uint8_t *bit, uint32_t n, uint8_t *out, uint32_t cap);
/* Align on a bit pattern (URH align_messages): off[i] = how far message i is
   shifted right so the first match lines up with the latest one (0 when the
   pattern is absent). Returns how many messages hold the pattern. */
int lap_sig_align(const lap_sig_msgs_t *m, const uint8_t *pat, uint32_t npat, uint32_t *off);
/* Columns of message `a` that differ from reference `ref` after alignment:
   sets diff[j] = 1 for each differing bit column j < cap. Returns columns. */
uint32_t lap_sig_diff(const lap_sig_msgs_t *m, uint32_t ref, uint32_t a, const uint32_t *off,
                      uint8_t *diff, uint32_t cap);

/* Min/max of one trace per screen column, for drawing a burst: columns
   cover pairs [first, last). kind: envelope (Q15 of full scale) or
   instantaneous frequency (Q15 of pi rad/sample, NOISE where quiet). */
enum { LAP_SIG_TRACE_ENV = 1, LAP_SIG_TRACE_FREQ, LAP_SIG_TRACE_DEMOD };
int lap_sig_trace(const int8_t *iq, uint32_t first, uint32_t last, int kind, const lap_sig_params_t *p,
                  int cols, int16_t *lo, int16_t *hi);

/* ---- fields (URH labels and AWRE) ----------------------------------------- */

enum {
    LAP_SIG_F_PREAMBLE = 1, LAP_SIG_F_SYNC, LAP_SIG_F_LENGTH, LAP_SIG_F_SRC, LAP_SIG_F_DST,
    LAP_SIG_F_SEQ, LAP_SIG_F_TYPE, LAP_SIG_F_DATA, LAP_SIG_F_CHECKSUM, LAP_SIG_F_CUSTOM,
};
enum { LAP_SIG_SHOW_BIT, LAP_SIG_SHOW_HEX, LAP_SIG_SHOW_ASCII, LAP_SIG_SHOW_DEC };
typedef struct {
    uint8_t type;               /* LAP_SIG_F_* */
    uint8_t show;               /* LAP_SIG_SHOW_* */
    uint8_t little_endian;      /* LENGTH/SEQ wider than 8 bits */
    int8_t crc;                 /* CHECKSUM: index in LAP_SIG_CRCS, -1 none */
    uint16_t start, end;        /* bits [start, end) of the decoded message */
    uint16_t data_start, data_end; /* CHECKSUM: the bits it covers */
    float score;                /* how sure the finder was, 0..1 */
} lap_sig_field_t;
/* Finds the fields of a set of messages that share a format (URH
   FormatFinder): preamble and sync from where messages first differ,
   length (byte count after the sync, Gaussian score), sequence number
   (constant step per byte column), checksum (every catalog CRC over every
   data start, best match over the set, score >= 0.9 on 2+ messages).
   Messages are taken from m->bit as given (decode them first). Returns
   fields written (sorted by start), or an error. Addresses need several
   senders and are left to lap_sig_find_addresses. The workspace is 1 KB at
   least; with a byte for each bit of the shortest message the checksum
   search is many times faster. */
int lap_sig_find_fields(const lap_sig_msgs_t *m, lap_sig_ws_t *ws, lap_sig_field_t *out, int max);
/* URH AddressEngine: source and destination with 2+ participants, told
   apart by level (participant[i] for each message, 0..n-1). */
int lap_sig_find_addresses(const lap_sig_msgs_t *m, const uint8_t *participant, lap_sig_ws_t *ws,
                           lap_sig_field_t *out, int max);
/* Value of a field in message i (big or little endian per the field). */
uint64_t lap_sig_field_value(const lap_sig_msgs_t *m, uint32_t i, const lap_sig_field_t *f);

/* ---- checksums -------------------------------------------------------------- */

typedef struct {
    char name[20];
    uint8_t order;              /* 8, 16 or 32 */
    uint32_t poly, init, xorout;
    uint8_t refin, refout, little_endian;
} lap_sig_crc_t;
/* URH's catalog (STANDARD_CHECKSUMS), longest first: CRC32, CRC16, CRC16
   CCITT, CRC16 NRSC-5, CRC16 CC1101, CRC16 CDMA2000, CRC8, CRC8 CCITT, CRC8
   Bluetooth, CRC8 DARC, CRC8 NRSC-5. */
#define LAP_SIG_NCRC 11
extern const lap_sig_crc_t LAP_SIG_CRCS[LAP_SIG_NCRC];
/* CRC of n bits (URH util.crc: MSB-first register, refin reverses each
   byte's bits and skips a trailing partial byte, then xorout, refout,
   little_endian byte swap). */
uint32_t lap_sig_crc(const lap_sig_crc_t *c, const uint8_t *bit, uint32_t n);
typedef struct { int8_t crc; uint16_t data_start, data_end, crc_start; uint8_t trash; } lap_sig_crc_hit_t;
/* Finds a catalog CRC in one message: for 0..6 trailing junk bits, every
   catalog entry, every data start (brute force, exact). 1 found, 0 not. */
int lap_sig_crc_guess(const uint8_t *bit, uint32_t n, lap_sig_crc_hit_t *hit);
/* After an edit: rewrites the checksum field of message bits from its
   data range. 0, or LAP_SIG_EINVAL when f is not a CRC field. */
int lap_sig_crc_fix(const lap_sig_field_t *f, uint8_t *bit, uint32_t n);

/* ---- transmit side -------------------------------------------------------- */

/* Settings for lap_tx_bits from an estimate: modulation (FSK -> LAP_BITS_FSK,
   OOK/ASK -> LAP_BITS_OOK), bitrate = round(baud), deviation, and the
   frequency = capture centre + offset. Returns 0, or LAP_SIG_EUNSURE when
   the estimate lacks what TX needs (chirps, PSK). Fills the three numbers
   only; the caller owns the rest of its lap_bits_config_t. */
int lap_sig_tx_settings(const lap_sig_params_t *p, uint64_t capture_hz, uint8_t *modulation,
                        uint32_t *bitrate, uint32_t *deviation_hz, uint64_t *frequency_hz);
/* Bits to I/Q (URH Modulator): continuous-phase FSK at +-dev, OOK, at
   rate_hz, `amp` peak (1..127), `pause` quiet pairs after. For lap_tx_iq and
   for drawing what will be sent. Returns pairs written, or LAP_SIG_ESPACE. */
int lap_sig_modulate(const uint8_t *bit, uint32_t n, uint8_t mod, float baud, float dev_hz,
                     uint32_t rate_hz, int amp, uint32_t pause, int8_t *iq, uint32_t max_pairs);

#ifdef __cplusplus
}
#endif
#endif /* LAP_SIG_H */
