#include "lap_sig_private.h"

const lap_sig_chain_t LAP_SIG_CHAINS[LAP_SIG_CHAINS_N] = {
    {"Non Return To Zero", 0, {{0, ""}}},
    {"NRZ + Invert", 1, {{LAP_SIG_OP_INVERT, ""}}},
    {"Manchester I", 1, {{LAP_SIG_OP_EDGE, ""}}},
    {"Manchester II", 2, {{LAP_SIG_OP_EDGE, ""}, {LAP_SIG_OP_INVERT, ""}}},
    {"Differential Manchester", 2, {{LAP_SIG_OP_EDGE, ""}, {LAP_SIG_OP_DIFF, ""}}},
};

typedef struct { uint8_t *out; uint32_t cap, n; bool full; } lap_sig_writer_t;

static void lap_sig_write(lap_sig_writer_t *w, unsigned bit, uint32_t repeat)
{
    if (repeat > w->cap - w->n) {
        w->full = true;
        return;
    }
    memset(w->out + w->n, (int)bit, repeat);
    w->n += repeat;
}

static void lap_sig_copy(lap_sig_writer_t *w, const uint8_t *b, uint32_t n)
{
    if (n > w->cap - w->n) w->full = true;
    else if (n) {
        memcpy(w->out + w->n, b, n);
        w->n += n;
    }
}

static bool lap_sig_number(const char **s, unsigned base, uint32_t *out)
{
    const char *p = *s;
    if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    uint32_t value = 0;
    const char *first = p;
    while (*p) {
        unsigned v = *p >= '0' && *p <= '9' ? (unsigned)(*p - '0') :
            *p >= 'a' && *p <= 'f' ? (unsigned)(*p - 'a' + 10) :
            *p >= 'A' && *p <= 'F' ? (unsigned)(*p - 'A' + 10) : base;
        if (v >= base) break;
        if (value > (UINT32_MAX - v) / base) return false;
        value = value * base + v;
        ++p;
    }
    if (p == first) return false;
    *out = value;
    *s = p;
    return true;
}

/* Encoding.code_substitution: pad once, then slip forward on a miss. */
static uint8_t lap_sig_subst(lap_sig_writer_t *w, const uint8_t *b, uint32_t n,
                              const char *spec, bool decode, uint32_t *errors)
{
    typedef struct { const char *src, *dst; unsigned ns, nd; } lap_sig_pair_t;
    lap_sig_pair_t map[12];
    unsigned size = 0, width = 0;
    for (const char *p = spec; *p;) {
        const char *a = p;
        while (*p == '0' || *p == '1') ++p;
        unsigned na = (unsigned)(p - a);
        if (!na || *p++ != ':') return LAP_SIG_CODE_BAD_PARAMS;
        const char *d = p;
        while (*p == '0' || *p == '1') ++p;
        unsigned nd = (unsigned)(p - d);
        if (!nd || (*p && *p != ';') || size == sizeof(map) / sizeof(map[0])) return LAP_SIG_CODE_BAD_PARAMS;
        map[size] = decode ? (lap_sig_pair_t){a, d, na, nd} : (lap_sig_pair_t){d, a, nd, na};
        if (!size) width = map[size].ns;
        if (width != map[size++].ns) return LAP_SIG_CODE_BAD_PARAMS;
        if (*p) ++p;
    }
    if (!width) return LAP_SIG_CODE_BAD_PARAMS;
    unsigned pad = (width - n % width) % width;
    *errors += pad;
    uint64_t end = (uint64_t)n + pad;
    for (uint64_t i = 0; i < end && !w->full;) {
        unsigned matches = 0, index = 0;
        for (unsigned j = 0; j < size && i + width <= end; ++j) {
            unsigned k = 0;
            while (k < width && (i + k < n ? b[i + k] : 0) == map[j].src[k] - '0') ++k;
            if (k == width) { ++matches; index = j; }
        }
        if (matches == 1)
            for (unsigned k = 0; k < map[index].nd; ++k)
                lap_sig_write(w, (unsigned)(map[index].dst[k] - '0'), 1);
        if (matches) i += width;
        else {
            lap_sig_write(w, i < n ? b[i] : 0, 1);
            ++i;
            ++*errors;
        }
    }
    return LAP_SIG_CODE_OK;
}

static uint8_t lap_sig_cut(lap_sig_writer_t *w, const uint8_t *b, uint32_t n, const char *spec)
{
    uint32_t mode, pos = UINT32_MAX, len = 1;
    if (!lap_sig_number(&spec, 10, &mode) || mode > 3 || *spec++ != ';') return LAP_SIG_CODE_BAD_CUT;
    if (mode < 2) {
        uint8_t pattern[47];
        len = 0;
        while (*spec == '0' || *spec == '1') pattern[len++] = (uint8_t)(*spec++ - '0');
        if (!len || *spec) return LAP_SIG_CODE_BAD_CUT;
        if (n > len) pos = lap_sig_find_pattern(b, n - 1, pattern, len);
    } else if (!lap_sig_number(&spec, 10, &pos) || *spec) return LAP_SIG_CODE_BAD_CUT;
    if (pos >= n) return LAP_SIG_CODE_NO_PREAMBLE;
    if (mode & 1u) lap_sig_copy(w, b, pos + len);
    else lap_sig_copy(w, b + pos, n - pos);
    return LAP_SIG_CODE_OK;
}

static uint8_t lap_sig_morse(lap_sig_writer_t *w, const uint8_t *b, uint32_t n,
                              const char *spec, bool decode, uint32_t *errors)
{
    uint32_t lo, hi, wait;
    if (!lap_sig_number(&spec, 10, &lo) || *spec++ != ';' ||
        !lap_sig_number(&spec, 10, &hi) || *spec++ != ';' ||
        !lap_sig_number(&spec, 10, &wait) || *spec || lo >= hi) {
        ++*errors;
        return LAP_SIG_CODE_BAD_PARAMS;
    }
    if (!decode) {
        for (uint32_t i = 0; i < n && !w->full; ++i) {
            lap_sig_write(w, 0, wait);
            lap_sig_write(w, 1, b[i] ? hi : lo);
        }
        lap_sig_write(w, 0, wait);
    } else {
        for (uint32_t i = 0; i < n && !w->full;) {
            uint32_t start = i;
            while (i < n && b[i]) ++i;
            uint32_t count = i - start;
            if (count) {
                *errors += count > lo && count < hi;
                lap_sig_write(w, count >= hi, 1);
            }
            if (i < n) ++i;
        }
    }
    return LAP_SIG_CODE_OK;
}

/* Encoding.apply_data_whitening: nine-bit LFSR and duplicate tail. */
static uint8_t lap_sig_whiten(lap_sig_writer_t *w, const uint8_t *b, uint32_t n,
                               const char *spec, bool decode)
{
    uint8_t sync[184];
    unsigned len = 0;
    if (spec[0] == '0' && (spec[1] == 'x' || spec[1] == 'X')) spec += 2;
    while (*spec && *spec != ';') {
        char digit[2] = {*spec++, 0};
        const char *p = digit;
        uint32_t value;
        if (!lap_sig_number(&p, 16, &value)) return LAP_SIG_CODE_BAD_PARAMS;
        for (unsigned j = 4; j; --j) sync[len++] = (uint8_t)((value >> (j - 1)) & 1u);
    }
    uint32_t poly, crc = 0;
    if (!len || *spec++ != ';' || !lap_sig_number(&spec, 16, &poly) || !poly || poly > 255)
        return LAP_SIG_CODE_BAD_PARAMS;
    if (*spec && (*spec++ != ';' || !lap_sig_number(&spec, 10, &crc) || *spec || crc > 1))
        return LAP_SIG_CODE_BAD_PARAMS;
    if (decode && n > 1 && b[n - 1] == b[n - 2]) --n;
    uint32_t pos = n > len ? lap_sig_find_pattern(b, n - 1, sync, len) : UINT32_MAX;
    if (decode && pos == UINT32_MAX) {
        lap_sig_copy(w, b, n);
        return LAP_SIG_CODE_NO_SYNC;
    }
    uint32_t first = pos == UINT32_MAX ? 0 : pos + len;
    uint32_t stop = n & ~UINT32_C(7), check = 0;
    if (crc && !decode) {
        if (stop < first || stop - first < 16) return LAP_SIG_CODE_BAD_INPUT;
        stop -= 16;
        check = lap_sig_crc(&LAP_SIG_CRCS[4], b + first, stop - first);
    }
    lap_sig_copy(w, b, first);
    unsigned lfsr = 511, stream = 255;
    for (uint32_t i = first; i < n && !w->full; ++i) {
        unsigned k = (i - first) & 7u;
        unsigned bit = b[i];
        if (crc && !decode && i >= stop && i - stop < 16) bit = (check >> (15 - (i - stop))) & 1u;
        lap_sig_write(w, bit ^ ((stream >> (7 - k)) & 1u), 1);
        unsigned parity = lfsr & poly;
        parity ^= parity >> 4;
        parity ^= parity >> 2;
        parity ^= parity >> 1;
        lfsr = (lfsr >> 1) | ((parity & 1u) << 8);
        if (k == 7) stream = lfsr & 255u;
    }
    if (!decode && w->n && !w->full) lap_sig_write(w, w->out[w->n - 1], 1);
    return LAP_SIG_CODE_OK;
}

static unsigned lap_sig_wsp_bit(const uint8_t *b, uint32_t n, uint32_t i, bool decode)
{
    if (!decode) return b[i];
    return i && i <= n ? b[i - 1] ^ 1u : 1u;
}

static unsigned lap_sig_wsp_word(const uint8_t *b, uint32_t n, uint32_t i, unsigned width, bool decode)
{
    unsigned value = 0;
    for (unsigned j = 0; j < width; ++j) value = value * 2 + lap_sig_wsp_bit(b, n, i + j, decode);
    return value;
}

/* Encoding.code_enocean: inverted telegram with two inverse check bits per byte. */
static uint8_t lap_sig_wsp(lap_sig_writer_t *w, const uint8_t *b, uint32_t n,
                           bool decode, uint32_t *errors)
{
    uint32_t len = n + (decode ? 3u : 0u);
    uint32_t i = 0;
    while (i < len && lap_sig_wsp_bit(b, n, i, decode)) ++i;
    uint32_t start = i ? i - 1 : len;
    uint8_t state = LAP_SIG_CODE_OK;
    if (len - start < 8 || lap_sig_wsp_word(b, n, start, 8, decode) != 0xaa)
        state = LAP_SIG_CODE_NO_PREAMBLE;
    else if (len - start < 12 || lap_sig_wsp_word(b, n, start + 8, 4, decode) != 9)
        state = LAP_SIG_CODE_NO_SYNC;
    uint32_t end = len;
    if (!state) {
        while (end - start >= 16 && lap_sig_wsp_word(b, n, end - 4, 4, decode) != 11) --end;
        if (end - start < 16) state = LAP_SIG_CODE_NO_EOF;
        else if ((!decode && (end - start - 16) % 8) ||
                 (decode && (end - start - 16) % 12 != 10 && (end - start - 16) % 12 != 0))
            state = LAP_SIG_CODE_BAD_INPUT;
    }
    if (state) {
        for (i = 0; i < len && !w->full; ++i) lap_sig_write(w, lap_sig_wsp_bit(b, n, i, decode), 1);
        return state;
    }
    for (i = start; i < start + 12; ++i) lap_sig_write(w, lap_sig_wsp_bit(b, n, i, decode) ^ !decode, 1);
    end -= 4;
    if (decode) {
        for (; i < end && !w->full; i += 12) {
            unsigned value = lap_sig_wsp_word(b, n, i, 10, true);
            *errors += ((value >> 7) & 1u) == ((value >> 6) & 1u);
            *errors += ((value >> 3) & 1u) == ((value >> 2) & 1u);
            if (end - i >= 12) {
                unsigned pair = lap_sig_wsp_word(b, n, i + 10, 2, true);
                *errors += (pair & 2u) != 0;
                *errors += (pair & 1u) == 0;
            }
            static const unsigned positions[] = {9, 8, 7, 5, 4, 3, 1, 0};
            for (unsigned j = 0; j < 8; ++j) lap_sig_write(w, (value >> positions[j]) & 1u, 1);
        }
    } else {
        for (; i < end && !w->full; i += 8) {
            for (unsigned j = 0; j < 8; ++j) {
                lap_sig_write(w, b[i + j] ^ 1u, 1);
                if (j == 2 || j == 5) lap_sig_write(w, b[i + j], 1);
            }
            if (i + 8 < end) { lap_sig_write(w, 1, 1); lap_sig_write(w, 0, 1); }
        }
    }
    for (unsigned j = 0; j < 4; ++j) lap_sig_write(w, ((11u >> (3 - j)) & 1u) ^ !decode, 1);
    if (!decode) lap_sig_write(w, 0, 1);
    return LAP_SIG_CODE_OK;
}

static bool lap_sig_carrier_bit(char p)
{
    return p == '0' || p == '1' || p == '*';
}

/* Encoding.code: individual steps consume one buffer and write the next. */
static uint8_t lap_sig_step(const lap_sig_step_t *step, bool dec, const uint8_t *b, uint32_t n,
                            lap_sig_writer_t *w, uint32_t *error)
{
    const char *arg = step->param;
    unsigned end = 0;
    while (end < sizeof(step->param) && arg[end]) ++end;
    if (end == sizeof(step->param)) return LAP_SIG_CODE_BAD_PARAMS;
    switch (step->op) {
    case LAP_SIG_OP_INVERT:
    case LAP_SIG_OP_DIFF: {
        unsigned prev = 0;
        for (uint32_t i = 0; i < n && !w->full; ++i) {
            unsigned v = step->op == LAP_SIG_OP_INVERT ? b[i] ^ 1u : b[i] ^ prev;
            lap_sig_write(w, v, 1);
            prev = dec ? b[i] : v;
        }
        return LAP_SIG_CODE_OK;
    }
    case LAP_SIG_OP_EDGE:
        if (dec) {
            for (uint32_t i = 1; i < n && !w->full; ++i) {
                if (b[i] == b[i - 1]) ++*error;
                else lap_sig_write(w, b[i++], 1);
            }
        } else for (uint32_t i = 0; i < n && !w->full; ++i) {
            lap_sig_write(w, b[i] ^ 1u, 1);
            lap_sig_write(w, b[i], 1);
        }
        return LAP_SIG_CODE_OK;
    case LAP_SIG_OP_REDUNDANCY: {
        if (!*arg) arg = "2";
        uint32_t multiple;
        if (!lap_sig_number(&arg, 10, &multiple) || *arg || !multiple) return LAP_SIG_CODE_BAD_PARAMS;
        for (uint32_t i = 0; i < n && !w->full;) {
            unsigned v = b[i];
            if (dec) {
                uint32_t start = i++;
                while (i < n && b[i] == v) ++i;
                lap_sig_write(w, v, (i - start) / multiple);
                if (i < n && (i - start) % multiple) ++*error;
            } else {
                lap_sig_write(w, v, multiple);
                ++i;
            }
        }
        return LAP_SIG_CODE_OK;
    }
    case LAP_SIG_OP_CARRIER: {
        if (!*arg) arg = "1_";
        unsigned len = (unsigned)strlen(arg), data = 0, pos = 0;
        for (unsigned i = 0; i < len; ++i) data += !lap_sig_carrier_bit(arg[i]);
        if (!data) return LAP_SIG_CODE_BAD_PARAMS;
        for (uint32_t i = 0; i < n && !w->full;) {
            char c = arg[pos];
            if (!lap_sig_carrier_bit(c)) lap_sig_write(w, b[i++], 1);
            else if (!dec) lap_sig_write(w, c == '1', 1);
            else if (c != '*') *error += b[i++] != (unsigned)(c - '0');
            else ++i;
            pos = (pos + 1) % len;
        }
        if (!dec) while (pos && lap_sig_carrier_bit(arg[pos])) {
            lap_sig_write(w, arg[pos] == '1', 1);
            pos = (pos + 1) % len;
        }
        return LAP_SIG_CODE_OK;
    }
    case LAP_SIG_OP_BITORDER: {
        uint32_t whole = n & ~UINT32_C(7);
        *error += n - whole;
        for (uint32_t i = 0; i < whole && !w->full; ++i) lap_sig_write(w, b[i ^ 7u], 1);
        lap_sig_copy(w, b + whole, n - whole);
        return LAP_SIG_CODE_OK;
    }
    case LAP_SIG_OP_SUBST:
        return lap_sig_subst(w, b, n, *arg ? arg : "0:1;1:0;", dec, error);
    case LAP_SIG_OP_CUT:
        if (dec) return lap_sig_cut(w, b, n, *arg ? arg : "0;1010");
        lap_sig_copy(w, b, n);
        return LAP_SIG_CODE_OK;
    case LAP_SIG_OP_MORSE:
        return lap_sig_morse(w, b, n, *arg ? arg : "1;3;1", dec, error);
    case LAP_SIG_OP_WHITEN_CC1101:
        return lap_sig_whiten(w, b, n, *arg ? arg : "e9cae9ca;21;0", dec);
    case LAP_SIG_OP_WSP:
        return lap_sig_wsp(w, b, n, dec, error);
    default:
        return LAP_SIG_CODE_BAD_PARAMS;
    }
}

int lap_sig_code(const lap_sig_chain_t *c, bool decode, const uint8_t *in, uint32_t n,
                 uint8_t *out, uint32_t max, lap_sig_ws_t *ws, lap_sig_code_stat_t *st)
{
    if (!c || !in || !out || c->nstep > 6 || n > INT_MAX - 3u) return LAP_SIG_EINVAL;
    lap_sig_code_stat_t stat = {0};
    if (!c->nstep || !n) {
        if (n > max) return LAP_SIG_ESPACE;
        memcpy(out, in, n);
        if (st) *st = stat;
        return (int)n;
    }
    uint8_t *scratch = NULL;
    uint32_t bank = 0;
    if (c->nstep > 1) {
        if (!ws || !ws->buf || !ws->size) return LAP_SIG_ESPACE;
        scratch = ws->buf;
        size_t capacity = c->nstep == 2 ? ws->size : ws->size / 2;
        bank = capacity > INT_MAX - 3u ? INT_MAX - 3u : (uint32_t)capacity;
    }
    static const uint8_t priority[] = {255, 3, 4, 2, 5, 1, 6};
    for (unsigned i = 0; i < c->nstep; ++i) {
        const lap_sig_step_t *step = c->step + (decode ? i : c->nstep - 1 - i);
        bool final = i + 1 == c->nstep;
        uint32_t cap = final ? max : bank;
        if (cap > INT_MAX - 3u) cap = INT_MAX - 3u;
        uint8_t *target = final ? out : scratch + (i & 1u) * (size_t)bank;
        lap_sig_writer_t w = {target, cap, 0, false};
        uint32_t errors = 0;
        uint8_t state = lap_sig_step(step, decode, in, n, &w, &errors);
        if ((state == LAP_SIG_CODE_BAD_PARAMS || state == LAP_SIG_CODE_BAD_INPUT ||
             state == LAP_SIG_CODE_BAD_CUT || state == LAP_SIG_CODE_NO_PREAMBLE) && !w.n)
            lap_sig_copy(&w, in, n);
        if (w.full) return LAP_SIG_ESPACE;
        stat.errors = errors > UINT32_MAX - stat.errors ? UINT32_MAX : stat.errors + errors;
        if (priority[state] < priority[stat.state]) stat.state = state;
        in = target;
        n = w.n;
    }
    if (st) *st = stat;
    return (int)n;
}

/* Compare the five default decodings without materializing their output. */
int lap_sig_guess_chain(const lap_sig_msgs_t *m)
{
    if (!lap_sig_message_set(m)) return LAP_SIG_EINVAL;
    int best = LAP_SIG_CHAIN_NRZ;
    float best_error = INFINITY;
    for (int type = 0; type < LAP_SIG_CHAINS_N; ++type) {
        uint64_t bits = 0, errors = 0;
        uint32_t preambles = 0;
        for (uint32_t row = 0; row < m->nmsg; ++row) {
            const uint8_t *b = m->bit + m->msg[row].first_bit;
            uint32_t n = m->msg[row].nbits, runs = 0, first_width = 0, second_width = 0;
            unsigned last = 2, prev = 0;
            uint32_t width = 0;
            for (uint32_t i = type >= LAP_SIG_CHAIN_MANCHESTER_I; i < n; ++i) {
                unsigned v = b[i];
                if (type >= LAP_SIG_CHAIN_MANCHESTER_I) {
                    if (v == b[i - 1]) { ++errors; continue; }
                    ++i;
                }
                if (type == LAP_SIG_CHAIN_NRZ_INVERT || type == LAP_SIG_CHAIN_MANCHESTER_II) v ^= 1u;
                if (type == LAP_SIG_CHAIN_DIFF_MANCHESTER) {
                    unsigned next = v ^ prev;
                    prev = v;
                    v = next;
                }
                ++bits;
                if (runs < 6 && v != last) {
                    if (runs == 1) first_width = width;
                    else if (runs == 2) second_width = width;
                    else if (runs && width != (runs & 1u ? first_width : second_width)) runs = 6;
                    ++runs;
                    width = 0;
                    last = v;
                }
                ++width;
                if (runs == 6 && width == second_width) ++preambles;
            }
        }
        if (!preambles || !bits) continue;
        float score = lap_sig_u64_to_float(errors) / lap_sig_u64_to_float(bits);
        if (score < best_error) {
            best_error = score;
            best = type;
        }
    }
    return best;
}
