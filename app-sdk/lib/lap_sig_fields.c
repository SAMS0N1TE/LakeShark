#include "lap_sig_private.h"

uint32_t lap_sig_pack(const uint8_t *bit, uint32_t n, uint8_t *out, uint32_t cap)
{
    if (!bit || !out) return 0;
    uint32_t bytes = n / 8 + (n % 8 != 0);
    if (bytes > cap) bytes = cap;
    for (uint32_t i = 0; i < bytes; ++i) {
        uint32_t count = n - i * 8u;
        if (count > 8) count = 8;
        out[i] = (uint8_t)(lap_sig_read_bits(bit + 8u * i, count, false) << (8u - count));
    }
    return bytes;
}

static uint32_t lap_sig_text(const uint8_t *bit, uint32_t n, char *out, uint32_t cap, unsigned width)
{
    if (!out || !cap) return 0;
    uint32_t chars = bit ? n / width + (n % width != 0) : 0;
    if (chars >= cap) chars = cap - 1;
    for (uint32_t i = 0; i < chars; ++i) {
        uint32_t count = n - i * width;
        if (count > width) count = width;
        unsigned value = (unsigned)lap_sig_read_bits(bit + i * width, count, false) << (width - count);
        out[i] = width == 4 ? "0123456789abcdef"[value] : value >= 32 && value <= 126 ? (char)value : '.';
    }
    out[chars] = 0;
    return chars;
}

uint32_t lap_sig_hex(const uint8_t *bit, uint32_t n, char *out, uint32_t cap)
{
    return lap_sig_text(bit, n, out, cap, 4);
}

uint32_t lap_sig_ascii(const uint8_t *bit, uint32_t n, char *out, uint32_t cap)
{
    return lap_sig_text(bit, n, out, cap, 8);
}

/* ProtocolAnalyzer.align_messages: align the first match in each row. */
int lap_sig_align(const lap_sig_msgs_t *m, const uint8_t *pat, uint32_t npat, uint32_t *off)
{
    if (!lap_sig_message_set(m) || !pat || !npat || !off || m->nmsg > INT_MAX) return LAP_SIG_EINVAL;
    uint32_t latest = 0;
    int found = 0;
    for (uint32_t i = 0; i < m->nmsg; ++i) {
        const lap_sig_msg_t *s = m->msg + i;
        off[i] = lap_sig_find_pattern(m->bit + s->first_bit, s->nbits, pat, npat);
        if (off[i] == UINT32_MAX) continue;
        if (off[i] > latest) latest = off[i];
        ++found;
    }
    for (uint32_t i = 0; i < m->nmsg; ++i) off[i] = off[i] == UINT32_MAX ? 0 : latest - off[i];
    return found;
}

/* TableModel.find_differences: compare from the first shared column. */
uint32_t lap_sig_diff(const lap_sig_msgs_t *m, uint32_t ref, uint32_t a, const uint32_t *off,
                      uint8_t *diff, uint32_t cap)
{
    if (!lap_sig_message_set(m) || ref >= m->nmsg || a >= m->nmsg || !diff) return 0;
    const lap_sig_msg_t *r = m->msg + ref, *s = m->msg + a;
    uint32_t x = off ? off[ref] : 0, y = off ? off[a] : 0;
    uint64_t end_r = (uint64_t)x + r->nbits, end_s = (uint64_t)y + s->nbits;
    uint64_t upper = end_r > end_s ? end_r : end_s;
    uint32_t n = upper > cap ? cap : (uint32_t)upper;
    memset(diff, 0, n);
    for (uint32_t i = x > y ? x : y; i < n; ++i)
        diff[i] = i >= end_r || i >= end_s || m->bit[r->first_bit + i - x] != m->bit[s->first_bit + i - y];
    return n;
}

uint64_t lap_sig_field_value(const lap_sig_msgs_t *m, uint32_t i, const lap_sig_field_t *f)
{
    if (!f || !lap_sig_message_set(m) || i >= m->nmsg || f->end > m->msg[i].nbits ||
        f->start >= f->end || f->end - f->start > 64) return 0;
    return lap_sig_read_bits(m->bit + m->msg[i].first_bit + f->start,
                             f->end - f->start, f->little_endian);
}

static lap_sig_field_t lap_sig_field(unsigned type, unsigned show, uint32_t start, uint32_t end, float score)
{
    return (lap_sig_field_t){(uint8_t)type, (uint8_t)show, 0, -1,
                             (uint16_t)start, (uint16_t)end, 0, 0, score};
}

/* awre_util.get_raw_preamble_position: more than two full pattern repeats. */
static uint32_t lap_sig_preamble(const uint8_t *b, uint32_t n, uint32_t *start, uint32_t *lower)
{
    for (uint32_t i = 0; i + 5 < n; ++i) {
        uint32_t j = i + 1;
        while (j < n && b[j] == b[i]) ++j;
        if (j == n) break;
        uint32_t k = j + 1;
        while (k < n && b[k] == b[j]) ++k;
        if (k == n) break;
        uint32_t width = k - i, end = k;
        while (end < n && b[end] == b[i + (end - i) % width]) ++end;
        uint32_t repeats = (end - i) / width;
        if (repeats < 2) continue;
        if (repeats == 2) break;
        *start = i;
        *lower = i + (repeats - 1) * width;
        return i + repeats * width;
    }
    *start = *lower = 0;
    return 0;
}

/* Preprocessor: use shared prefix through the first differing bit. */
static uint32_t lap_sig_prefix(const lap_sig_msgs_t *m, lap_sig_field_t *pre, lap_sig_field_t *sync)
{
    const uint8_t *first = m->bit + m->msg[0].first_bit;
    uint32_t common = m->msg[0].nbits, start, lower;
    uint32_t upper = lap_sig_preamble(first, common, &start, &lower);
    uint32_t differences = 0;
    for (uint32_t i = 1; i < m->nmsg; ++i) {
        const lap_sig_msg_t *s = m->msg + i;
        const uint8_t *b = m->bit + s->first_bit;
        uint32_t end = s->nbits < common ? s->nbits : common, j = 0;
        while (j < end && first[j] == b[j]) ++j;
        differences += j < end;
        common = j;
    }
    if (upper > common) upper = lower <= common ? lower : 0;
    if (upper > start) *pre = lap_sig_field(LAP_SIG_F_PREAMBLE, LAP_SIG_SHOW_BIT, start, upper, 1.0f);
    if (!differences || common <= upper) return upper;
    uint32_t width = (common - upper) & ~UINT32_C(3);
    if (width > 8) width &= ~UINT32_C(7);
    if (width) *sync = lap_sig_field(LAP_SIG_F_SYNC, LAP_SIG_SHOW_HEX, upper, upper + width, 1.0f);
    return upper + width;
}

static bool lap_sig_checksum_match(const lap_sig_msgs_t *m, uint32_t i, unsigned kind,
                                    uint32_t start, unsigned trash)
{
    const lap_sig_msg_t *s = m->msg + i;
    const lap_sig_crc_t *c = LAP_SIG_CRCS + kind;
    if (s->nbits <= c->order + trash + start) return false;
    uint32_t stop = s->nbits - c->order - trash;
    const uint8_t *b = m->bit + s->first_bit;
    return lap_sig_crc(c, b + start, stop - start) == lap_sig_read_bits(b + stop, c->order, false);
}

/* Mark every data start whose CRC matches in message i. A CRC is linear, so
   one walk from the last bit back to the first gives it for all of them:
   the register after n bits is the start value stepped n times, plus for
   each 1 bit what that bit alone leaves behind. */
static void lap_sig_checksum_starts(const lap_sig_msgs_t *m, uint32_t i, unsigned kind, unsigned trash,
                                    uint32_t starts, uint8_t *hit)
{
    const lap_sig_msg_t *s = m->msg + i;
    const lap_sig_crc_t *c = LAP_SIG_CRCS + kind;
    if (s->nbits <= c->order + trash) return;
    const uint32_t stop = s->nbits - c->order - trash;
    const uint8_t *b = m->bit + s->first_bit;
    const uint32_t high = UINT32_C(1) << (c->order - 1), mask = high | (high - 1);
    /* The register that would print as the value found in the message. */
    uint32_t want = (uint32_t)lap_sig_read_bits(b + stop, c->order, false), t = 0;
    if (c->little_endian) {
        for (unsigned k = 0; k < c->order; k += 8) t = (t << 8) | ((want >> k) & 255u);
        want = t;
    }
    if (c->refout) {
        t = 0;
        for (unsigned k = 0; k < c->order; ++k) t = (t << 1) | ((want >> k) & 1u);
        want = t;
    }
    want = (want ^ c->xorout) & mask;
    /* Reflected input takes whole bytes, so its end moves with the start. */
    const uint32_t step = c->refin ? 8 : 1;
    for (uint32_t rest = 0; rest < step && rest < stop; ++rest) {
        uint32_t from = stop - rest, sum = 0, one = c->poly & mask, reg = c->init & mask;
        if (from < starts && reg == want) hit[from] = 1;
        while (from >= step) {
            from -= step;
            for (uint32_t k = 0; k < step; ++k) {
                if (b[from + k]) sum ^= one;
                one = ((one << 1) ^ (one & high ? c->poly : 0)) & mask;
                reg = ((reg << 1) ^ (reg & high ? c->poly : 0)) & mask;
            }
            if (from < starts && (sum ^ reg) == want) hit[from] = 1;
        }
    }
}

/* ChecksumEngine: score each CRC and data start across the shared format. */
static lap_sig_field_t lap_sig_checksum(const lap_sig_msgs_t *m, uint32_t min, uint32_t begin,
                                        uint8_t *hits, size_t room)
{
    lap_sig_field_t result = {0};
    uint32_t best = 0, misses = m->nmsg / 10;
    for (unsigned k = 0; k < LAP_SIG_NCRC; ++k) {
        unsigned width = LAP_SIG_CRCS[k].order;
        for (unsigned trash = 0; trash <= 6 && width + trash < min; ++trash) {
            uint32_t stop = min - width - trash;
            uint32_t preferred = begin < stop ? begin : 0;
            /* A start that misses in the first misses + 1 messages is out. */
            const bool marked = stop <= room;
            if (marked) {
                memset(hits, 0, stop);
                for (uint32_t i = 0; i <= misses; ++i) lap_sig_checksum_starts(m, i, k, trash, stop, hits);
            }
            for (uint32_t j = 0; j < stop; ++j) {
                uint32_t start = (preferred + j) % stop;
                if (marked && !hits[start]) continue;
                uint32_t hit = 0, miss = 0;
                for (uint32_t i = 0; i < m->nmsg && miss <= misses; ++i) {
                    if (lap_sig_checksum_match(m, i, k, start, trash)) ++hit;
                    else ++miss;
                }
                if (miss > misses || hit < 2 || hit <= best) continue;
                best = hit;
                uint32_t end = m->msg[0].nbits - width - trash;
                result = lap_sig_field(LAP_SIG_F_CHECKSUM, LAP_SIG_SHOW_HEX, end, end + width,
                                       (float)hit / (float)m->nmsg);
                result.crc = (int8_t)k;
                result.data_start = (uint16_t)start;
                result.data_end = (uint16_t)end;
                if (hit == m->nmsg) return result;
            }
        }
    }
    return result;
}

/* LengthEngine: score byte-count windows with sigma two bytes. */
static lap_sig_field_t lap_sig_length(const lap_sig_msgs_t *m, uint32_t first, uint32_t last, bool crc)
{
    lap_sig_field_t best = {0};
    for (uint32_t pos = first; pos + 8 <= last; pos += 8) {
        for (unsigned width = 8; width <= 64 && pos + width <= last; width *= 2) {
            for (unsigned le = 0; le <= (width > 8 ? 1u : 0u); ++le) {
                float score = 0.0f;
                uint64_t prior = 0;
                bool varies = false, fixed_offset = true;
                int64_t overhead = 0;
                for (uint32_t i = 0; i < m->nmsg; ++i) {
                    const lap_sig_msg_t *s = m->msg + i;
                    uint64_t value = lap_sig_read_bits(m->bit + s->first_bit + pos, width, le != 0);
                    uint32_t bytes = (s->nbits - first + 7) / 8;
                    float d = (lap_sig_u64_to_float(value) - (float)bytes) * 0.5f;
                    score += expf(-0.5f * d * d);
                    if (i && value != prior) varies = true;
                    prior = value;
                    if (value > bytes) fixed_offset = false;
                    else if (!i) overhead = (int64_t)bytes - (int64_t)value;
                    else if ((int64_t)bytes - (int64_t)value != overhead) fixed_offset = false;
                }
                if (!varies) continue;
                score /= (float)m->nmsg;
                if (crc && fixed_offset && overhead <= 16 && score < 0.75f) score = 0.75f;
                score /= 1.0f + 0.25f * (float)((pos - first) / 8);
                if (score >= 0.1f && (score > best.score || (score == best.score && width > (unsigned)(best.end - best.start)))) {
                    best = lap_sig_field(LAP_SIG_F_LENGTH, LAP_SIG_SHOW_DEC, pos, pos + width, score);
                    best.little_endian = (uint8_t)le;
                }
            }
        }
    }
    return best;
}

/* SequenceNumberEngine: count nonzero differences, including byte wrap. */
static lap_sig_field_t lap_sig_sequence(const lap_sig_msgs_t *m, uint32_t first, uint32_t last,
                                        uint32_t *hist)
{
    lap_sig_field_t best = {0};
    for (uint32_t pos = first; pos + 8 <= last; pos += 8) {
        for (unsigned width = 8; width <= 16 && pos + width <= last; width += 8) {
            for (unsigned le = 0; le <= (width > 8 ? 1u : 0u); ++le) {
                memset(hist, 0, 256 * sizeof(*hist));
                unsigned previous = 0, initial = 0, third = 0;
                bool distinct = false, have_third = false;
                uint32_t count = 0, best_count = 0;
                for (uint32_t i = 0; i < m->nmsg; ++i) {
                    unsigned value = (unsigned)lap_sig_read_bits(m->bit + m->msg[i].first_bit + pos, width, le != 0);
                    if (!i) initial = value;
                    else {
                        if (value != initial && !have_third) { third = value; have_third = true; }
                        distinct |= have_third && value != initial && value != third;
                        unsigned delta = (value - previous) & ((1u << width) - 1u);
                        if (delta) {
                            ++count;
                            if (delta < 256 && ++hist[delta] > best_count) best_count = hist[delta];
                        }
                    }
                    previous = value;
                }
                if (!count || !distinct || (uint64_t)best_count * 4 < (uint64_t)count * 3) continue;
                float score = (float)best_count / (float)count;
                if (count < (m->nmsg - 1) / 2) continue;
                if (score > best.score || (score == best.score && pos == first && width == 16 && !le))
                    best = lap_sig_field(LAP_SIG_F_SEQ, LAP_SIG_SHOW_DEC, pos, pos + width, score);
                if (best.start == pos && best.end == pos + width && best.score == score)
                    best.little_endian = (uint8_t)le;
            }
        }
    }
    return best;
}

int lap_sig_find_fields(const lap_sig_msgs_t *m, lap_sig_ws_t *ws, lap_sig_field_t *out, int max)
{
    if (!lap_sig_message_set(m) || !out || max < 0) return LAP_SIG_EINVAL;
    if (!m->nmsg || !max) return 0;
    if (!lap_sig_workspace(ws, 256 * sizeof(uint32_t))) return LAP_SIG_ESPACE;
    uint32_t min = UINT16_MAX;
    for (uint32_t i = 0; i < m->nmsg; ++i) {
        if (m->msg[i].nbits > UINT16_MAX) return LAP_SIG_EINVAL;
        if (m->msg[i].nbits < min) min = m->msg[i].nbits;
    }
    if (!min) return 0;
    lap_sig_field_t pre = {0}, sync = {0}, len = {0}, seq = {0}, crc = {0};
    uint32_t begin = lap_sig_prefix(m, &pre, &sync);
    if (m->nmsg >= 2) {
        crc = lap_sig_checksum(m, min, begin, ws->buf, ws->size);
        uint32_t last = crc.type ? min - (m->msg[0].nbits - crc.start) : min;
        len = lap_sig_length(m, begin, last, crc.type != 0);
        if (m->nmsg >= 3) seq = lap_sig_sequence(m, len.type ? len.end : begin, last, ws->buf);
    }
    lap_sig_field_t fields[] = {pre, sync, len, seq, crc};
    int n = 0;
    for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        if (!fields[i].type) continue;
        if (n == max) return LAP_SIG_ESPACE;
        out[n++] = fields[i];
    }
    return n;
}

/* AddressEngine: score same-participant source and cross-participant swaps. */
int lap_sig_find_addresses(const lap_sig_msgs_t *m, const uint8_t *participant, lap_sig_ws_t *ws,
                           lap_sig_field_t *out, int max)
{
    if (!lap_sig_message_set(m) || !participant || !out || max < 0) return LAP_SIG_EINVAL;
    if (m->nmsg < 2 || !max) return 0;
    if (!lap_sig_workspace(ws, 256 * (sizeof(uint64_t) + sizeof(bool)))) return LAP_SIG_ESPACE;
    uint64_t *addresses = ws->buf;
    bool *seen = (bool *)(addresses + 256);
    uint32_t min = UINT16_MAX;
    bool several = false;
    for (uint32_t i = 0; i < m->nmsg; ++i) {
        if (m->msg[i].nbits > UINT16_MAX) return LAP_SIG_EINVAL;
        if (m->msg[i].nbits < min) min = m->msg[i].nbits;
        several |= participant[i] != participant[0];
    }
    if (!several || min < 16) return 0;
    lap_sig_field_t pre = {0}, sync = {0}, src = {0}, dst = {0};
    uint32_t begin = lap_sig_prefix(m, &pre, &sync);
    float best = 0.0f;
    for (uint32_t width = 8; width <= 64; width += 4) {
        for (uint32_t pos = begin; pos + width <= min; pos += 4) {
            memset(seen, 0, 256 * sizeof(*seen));
            uint32_t own = 0;
            for (uint32_t i = 0; i < m->nmsg; ++i) {
                unsigned who = participant[i];
                uint64_t value = lap_sig_read_bits(m->bit + m->msg[i].first_bit + pos, width, false);
                if (!seen[who]) { addresses[who] = value; seen[who] = true; }
                own += addresses[who] == value;
            }
            if ((uint64_t)own * 10 < (uint64_t)m->nmsg * 9) continue;
            bool unique = true;
            for (unsigned i = 0; i < 256 && unique; ++i) if (seen[i])
                for (unsigned j = 0; j < i; ++j)
                    if (seen[j] && addresses[i] == addresses[j]) { unique = false; break; }
            if (!unique) continue;
            for (unsigned side = 0; side < 2; ++side) {
                if (!side && pos < begin + width) continue;
                uint32_t other = side ? pos + width : pos - width;
                if (other + width > min) continue;
                uint32_t swaps = 0;
                for (uint32_t i = 0; i < m->nmsg; ++i) {
                    uint64_t v = lap_sig_read_bits(m->bit + m->msg[i].first_bit + other, width, false);
                    for (unsigned j = 0; j < 256; ++j) {
                        if (seen[j] && j != participant[i] && addresses[j] == v) {
                            ++swaps;
                            break;
                        }
                    }
                }
                float score = (float)swaps / (float)m->nmsg;
                if (score < 0.5f || score <= best) continue;
                best = score;
                src = lap_sig_field(LAP_SIG_F_SRC, LAP_SIG_SHOW_HEX, pos, pos + width,
                                    (float)own / (float)m->nmsg);
                dst = lap_sig_field(LAP_SIG_F_DST, LAP_SIG_SHOW_HEX, other, other + width, score);
            }
        }
    }
    if (!src.type) return 0;
    if (max < 2) return LAP_SIG_ESPACE;
    out[0] = src.start < dst.start ? src : dst;
    out[1] = src.start < dst.start ? dst : src;
    return 2;
}
