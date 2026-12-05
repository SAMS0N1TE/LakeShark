/* API 2.4: packet/edge sniffer, recorder and explicit sender. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
/* Everything is drawn into a column: OX its left edge, W its width and H
   the rows above the keys, so landscape can set two side by side and no
   text runs into the keys. */
static int W, H, OX;
static void cell(int x, int y, int16_t ch, uint8_t a) {
    if (x >= 0 && x < W && y >= 0 && y < H) lap_put_cell(OX + x, y, ch, a);
}
static void print(int x, int y, uint8_t attr, const char *fmt, ...) {
    char text[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    for (int i = 0; text[i]; i++) cell(x + i, y, (unsigned char)text[i], attr);
}

static int radio = -1, rxh, recording, replay, txh, error;
static unsigned received, replayed;
static uint32_t modes;
static char filename[33], last[64], radio_name[24];
static lap_packet_config_t cfg;
static lap_record_status_t recstat;

/* What the screen draws: the last packet's bytes (or edges), each packet's
   strength, the live level four times a second, and when packets came. */
static uint8_t last_pkt[64];
static int32_t last_edges[48];
static int last_len, last_n_edges;
static lap_packet_meta_t last_meta;
#define LIVE 96
static float live[LIVE];            /* dBm, one every 250 ms; NAN none */
static uint8_t live_pk[LIVE];       /* packets in that slot */
static int16_t live_pk_rssi[LIVE];  /* the strongest of them, tenths */
static int live_n;
static uint32_t live_at;
static int16_t live_now = INT16_MIN;
#define PKTS 96
static float pkt_rssi[PKTS];
static int pkt_n;
static uint32_t pkt_at;             /* lap_millis() of the last one, for its glow */
#define HEARD 24
static struct { uint32_t at, seq; uint16_t len; int16_t rssi; uint8_t head[10], n, edges; } heard_[HEARD];
static int heard_n;
static void live_push(void) {
    if (live_n == LIVE) {
        memmove(live, live + 1, sizeof(live) - sizeof(live[0]));
        memmove(live_pk, live_pk + 1, sizeof(live_pk) - 1);
        memmove(live_pk_rssi, live_pk_rssi + 1, sizeof(live_pk_rssi) - sizeof(live_pk_rssi[0]));
        live_n--;
    }
    live[live_n] = live_now == INT16_MIN ? NAN : live_now / 10.0f;
    live_pk[live_n] = 0;
    live_pk_rssi[live_n] = INT16_MIN;
    live_n++;
}
static void got_packet(const lap_packet_meta_t *m, const uint8_t *p, const int32_t *e, int n) {
    last_meta = *m;
    if (e) { last_n_edges = n < 48 ? n : 48; memcpy(last_edges, e, (size_t)last_n_edges * sizeof(int32_t)); last_len = 0; }
    else { last_len = n < 64 ? n : 64; memcpy(last_pkt, p, (size_t)last_len); last_n_edges = 0; }
    if (pkt_n == PKTS) { memmove(pkt_rssi, pkt_rssi + 1, sizeof(pkt_rssi) - sizeof(pkt_rssi[0])); pkt_n--; }
    pkt_rssi[pkt_n++] = m->rssi_tenths_dbm == INT16_MIN ? NAN : m->rssi_tenths_dbm / 10.0f;
    pkt_at = lap_millis();
    if (heard_n == HEARD) { memmove(heard_, heard_ + 1, sizeof(heard_) - sizeof(heard_[0])); heard_n--; }
    heard_[heard_n].at = pkt_at;
    heard_[heard_n].seq = m->sequence;
    heard_[heard_n].len = m->length;
    heard_[heard_n].rssi = m->rssi_tenths_dbm;
    heard_[heard_n].edges = e != NULL;
    heard_[heard_n].n = (uint8_t)(e ? 0 : n < 10 ? n : 10);
    if (!e) memcpy(heard_[heard_n].head, p, heard_[heard_n].n);
    heard_n++;
    if (live_n) {
        live_pk[live_n - 1]++;
        if (live_pk_rssi[live_n - 1] == INT16_MIN || m->rssi_tenths_dbm > live_pk_rssi[live_n - 1]) live_pk_rssi[live_n - 1] = m->rssi_tenths_dbm;
    }
}
static void close_rx(void) {
    if (rxh > 0)
        lap_packet_close(rxh);
    rxh = 0;
    if (replay > 0)
        lap_replay_close(replay);
    replay = 0;
}
static void listen(void) {
    if (radio < 0)
        return;
    rxh =
        cfg.modulation == LAP_MOD_OOK ? lap_edges_open(radio, &cfg) : lap_packet_open(radio, &cfg);
    if (rxh < 0) {
        error = rxh;
        rxh = 0;
    }
}
static void enter(void) {
    radio = -1;
    rxh = recording = replay = txh = error = 0;
    received = replayed = 0;
    filename[0] = 0;
    last[0] = 0;
    radio_name[0] = 0;
    recstat = (lap_record_status_t){0};
    last_len = last_n_edges = live_n = pkt_n = heard_n = 0;
    live_at = lap_millis();
    live_now = INT16_MIN;
    pkt_at = 0;
    cfg = (lap_packet_config_t){.size = sizeof(cfg),
                                .version = 1,
                                .frequency_hz = 433920000,
                                .bitrate = 4800,
                                .bandwidth_hz = 125000,
                                .deviation_hz = 5000,
                                .sync_word = 0x12,
                                .preamble = 8,
                                .modulation = LAP_MOD_LORA,
                                .sf = 7,
                                .coding_rate = 5,
                                .crc = 1,
                                .power_dbm = 0};
    lap_caps_t caps;
    if (lap_caps(&caps, sizeof(caps)) < 0 || !(caps.hardware & LAP_HW_PACKET))
        return;
    for (int i = 0; i < caps.radio_count; i++) {
        lap_radio_modes_t m;
        if (!lap_radio_modes(i, &m) && (m.modes & LAP_MODE_LORA)) {
            radio = i;
            modes = m.modes;
            break;
        }
    }
    listen();
}
static void leave(void) {
    close_rx();
    if (recording > 0 && recstat.state <= LAP_IO_RUNNING)
        lap_record_stop(recording);
    if (txh > 0)
        lap_tx_cancel(txh);
}
/* ---- pictures ------------------------------------------------------------ */
#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define FAINT A(LAP_BLACK | LAP_BRIGHT)
static void rule(int y, const char *t, uint8_t hue) {
    for (int x = 1; x < W - 1; x++) cell(x, y, '-', A(hue & 7));
    print(3, y, A(hue), " %s ", t);
}
/* a strength's colour: strong green, middling yellow, weak red */
static uint8_t level_hue(float dbm) {
    return dbm != dbm ? LAP_WHITE : dbm >= -70 ? LAP_GREEN | LAP_BRIGHT : dbm >= -95 ? LAP_YELLOW | LAP_BRIGHT : LAP_RED | LAP_BRIGHT;
}
/* a braille line of v[], two values a cell, newest at the right; NAN a gap */
static void plot(int x, int y, int w, int h, const float *v, int n, float lo, float hi, uint8_t attr) {
    static uint8_t d[6][48];
    static const uint8_t bit[2][4] = {{0x01, 0x02, 0x04, 0x40}, {0x08, 0x10, 0x20, 0x80}};
    if (w > 48) w = 48;
    if (h > 6) h = 6;
    memset(d, 0, sizeof(d));
    const int cols = w * 2, rows = h * 4, first = n > cols ? n - cols : 0, x0 = cols - (n - first);
    int prev = -1;
    for (int i = first; i < n; i++) {
        if (v[i] != v[i]) { prev = -1; continue; }
        float t = (v[i] - lo) / (hi - lo);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        const int r = rows - 1 - (int)(t * (float)(rows - 1) + 0.5f), c = x0 + i - first;
        int a = r, b = r;
        if (prev >= 0 && prev < r) a = prev + 1;
        if (prev > r) b = prev - 1;
        for (int k = a; k <= b; k++) d[k / 4][c / 2] |= bit[c & 1][k & 3];
        prev = r;
    }
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++)
            if (d[r][c]) cell(x + c, y + r, LAP_BRAILLE(d[r][c]), attr);
}
/* The air: an aerial, the mode in use, the live level four times a second
   and, under it on the same clock, a tick where each packet came. */
static int air(int y) {
    static const char *const mast[5] = {"\\ | /", " \\|/ ", "  |  ", "  |  ", " /_\\ "};
    const bool hot = pkt_at && lap_millis() - pkt_at < 400;
    for (int r = 0; r < 5; r++)
        for (int c = 0; mast[r][c]; c++)
            if (mast[r][c] != ' ') cell(1 + c, y + 1 + r, mast[r][c], A(r < 2 && hot ? LAP_GREEN | LAP_BRIGHT : LAP_CYAN));
    static const char *const mods[3] = {"LoRa", "FSK", "OOK"};
    int x = 1;
    rule(y, "AIR", LAP_CYAN | LAP_BRIGHT);
    x = 9;
    for (int i = 0; i < 3; i++) {
        const bool on = cfg.modulation == i + 1;
        print(x, y, on ? LAP_ATTR(LAP_BLACK, LAP_CYAN | LAP_BRIGHT) : A(LAP_CYAN), " %s ", mods[i]);
        x += (int)strlen(mods[i]) + 3;
    }
    if (cfg.modulation == LAP_MOD_LORA)
        print(x + 1, y, A(LAP_WHITE), "%.3f SF%u %uk", cfg.frequency_hz / 1e6, cfg.sf, (unsigned)(cfg.bandwidth_hz / 1000));
    else print(x + 1, y, A(LAP_WHITE), "%.3f %ub/s", cfg.frequency_hz / 1e6, (unsigned)cfg.bitrate);
    /* the live level, -130..-30 dBm */
    const int gx = 8, gw = W - gx - 7 > 44 ? 44 : W - gx - 7, gh = 5;
    for (int r = 0; r < gh; r++)
        for (int c = 0; c < gw; c++) cell(gx + c, y + 1 + r, r == gh - 1 && c % 2 == 0 ? '.' : ' ', FAINT);
    plot(gx, y + 1, gw, gh, live, live_n, -130, -30, A(LAP_BLUE | LAP_BRIGHT));
    const float now = live_n ? live[live_n - 1] : NAN;
    if (now == now) print(gx + gw + 1, y + 1, A(level_hue(now)), "%4.0f", (double)now);
    else print(gx + gw + 1, y + 1, FAINT, "  --");
    print(gx + gw + 1, y + 2, FAINT, " dBm");
    print(gx + gw + 1, y + 4, FAINT, "-130");
    print(gx + gw + 1, y + 1 + gh, FAINT, "pkts");
    /* the packets, on the same clock: two slots a cell */
    const int first = live_n > gw * 2 ? live_n - gw * 2 : 0, x0 = gw * 2 - (live_n - first);
    for (int c = 0; c < gw; c++) cell(gx + c, y + 1 + gh, c % 4 ? ' ' : '.', FAINT);
    for (int i = first; i < live_n; i++) {
        if (!live_pk[i]) continue;
        const int c = (x0 + i - first) / 2;
        const float d = live_pk_rssi[i] == INT16_MIN ? NAN : live_pk_rssi[i] / 10.0f;
        cell(gx + c, y + 1 + gh, '|', live_pk[i] > 1 ? A(level_hue(d)) : A(level_hue(d) & 7));
    }
    print(gx, y + 2 + gh, FAINT, "-%us", (unsigned)(gw / 2));
    print(gx + gw - 3, y + 2 + gh, FAINT, "now");
    return gh + 3;
}
/* The last packet: its bytes in hex and text, coloured by what they are; an
   OOK capture as its pulse train instead. */
static int last_packet(int y) {
    char t[64];
    if (!last_len && !last_n_edges) {
        rule(y, "LAST PACKET", LAP_MAGENTA | LAP_BRIGHT);
        print(2, y + 1, FAINT, radio < 0 ? "no packet radio" : "nothing heard yet");
        return 2;
    }
    const float r = last_meta.rssi_tenths_dbm == INT16_MIN ? NAN : last_meta.rssi_tenths_dbm / 10.0f;
    if (r == r) snprintf(t, sizeof(t), "LAST %u %s  %.0f dBm  #%lu", last_meta.length, last_n_edges ? "edges" : "bytes",
                         (double)r, (unsigned long)last_meta.sequence);
    else snprintf(t, sizeof(t), "LAST %u %s  #%lu", last_meta.length, last_n_edges ? "edges" : "bytes", (unsigned long)last_meta.sequence);
    rule(y, t, LAP_MAGENTA | LAP_BRIGHT);
    y++;
    if (last_n_edges) {
        /* high and low in turn, each edge's time scaled to the width */
        int32_t total = 0;
        for (int i = 0; i < last_n_edges; i++) total += last_edges[i] < 0 ? -last_edges[i] : last_edges[i];
        const int w = W - 4;
        int x = 2;
        for (int i = 0; i < last_n_edges && x < 2 + w; i++) {
            const int32_t d = last_edges[i] < 0 ? -last_edges[i] : last_edges[i];
            int n = total ? (int)((int64_t)d * w / total) : 1;
            if (n < 1) n = 1;
            const bool high = i % 2 == 0;
            for (int k = 0; k < n && x < 2 + w; k++, x++) {
                cell(x, y, high ? '_' : ' ', A(LAP_GREEN | LAP_BRIGHT));
                cell(x, y + 1, high ? ' ' : '_', A(LAP_GREEN));
            }
            if (x < 2 + w) cell(x, y + 1, '|', A(LAP_GREEN | LAP_BRIGHT));
        }
        print(2, y + 2, FAINT, "%d edges, %ld us shown", last_n_edges, (long)total);
        return 4;
    }
    const int rows = (last_len + 7) / 8;
    for (int rr = 0; rr < rows; rr++) {
        print(1, y + rr, FAINT, "%02x", rr * 8);
        for (int k = 0; k < 8 && rr * 8 + k < last_len; k++) {
            const uint8_t b = last_pkt[rr * 8 + k];
            const uint8_t hue = !b ? LAP_BLACK | LAP_BRIGHT : b >= 32 && b < 127 ? LAP_CYAN | LAP_BRIGHT : b == 0xFF ? LAP_RED : LAP_MAGENTA | LAP_BRIGHT;
            print(4 + k * 3 + (k >= 4), y + rr, A(hue), "%02x", b);
            cell(31 + k, y + rr, b >= 32 && b < 127 ? b : '.', A(b >= 32 && b < 127 ? LAP_WHITE | LAP_BRIGHT : LAP_BLACK | LAP_BRIGHT));
        }
        cell(29, y + rr, '|', FAINT);
    }
    if (last_meta.length > last_len) print(1, y + rows, FAINT, "+%d more bytes", last_meta.length - last_len);
    return rows + 1 + (last_meta.length > last_len);
}
/* every packet's strength so far, oldest at the left */
static int strengths(int y, int h) {
    char t[48];
    float lo = 0, hi = -200, sum = 0;
    int got = 0;
    for (int i = 0; i < pkt_n; i++)
        if (pkt_rssi[i] == pkt_rssi[i]) { if (!got || pkt_rssi[i] < lo) lo = pkt_rssi[i]; if (!got || pkt_rssi[i] > hi) hi = pkt_rssi[i]; sum += pkt_rssi[i]; got++; }
    snprintf(t, sizeof(t), "EACH PACKET  %u", received);
    rule(y, t, LAP_YELLOW | LAP_BRIGHT);
    const int gw = W - 2 - 9 > 44 ? 44 : W - 2 - 9;
    for (int r = 0; r < h; r++)
        for (int c = 0; c < gw; c++) cell(2 + c, y + 1 + r, r == h - 1 && c % 2 == 0 ? '.' : ' ', FAINT);
    if (got) {
        const float a = lo - 5, b = hi + 5 > a + 20 ? hi + 5 : a + 20;
        plot(2, y + 1, gw, h, pkt_rssi, pkt_n, a, b, A(level_hue(sum / got)));
        print(3 + gw, y + 1, A(level_hue(hi)), "%4.0f", (double)hi);
        print(3 + gw, y + 2, A(LAP_WHITE), "%4.0f", (double)(sum / got));
        print(3 + gw, y + h, A(level_hue(lo)), "%4.0f", (double)lo);
    } else print(3, y + 1, FAINT, "no strengths yet");
    return h + 1;
}
/* The recorder: two reels and the tape between, the bytes so far against
   the file's cap; the reels' spokes step with the blocks written. */
static int recorder(int y) {
    rule(y, "RECORDER", LAP_RED | LAP_BRIGHT);
    const bool on = recording > 0 && recstat.state <= LAP_IO_RUNNING;
    const uint8_t h = on ? A(LAP_RED | LAP_BRIGHT) : recording > 0 ? A(LAP_WHITE) : FAINT;
    static const char spoke[4] = {'|', '/', '-', '\\'};
    const char s = spoke[recstat.blocks % 4];
    char l[16], r[16];
    snprintf(l, sizeof(l), "( %c )", s);
    snprintf(r, sizeof(r), "( %c )", s);
    print(3, y + 1, h, ".-----.");
    print(3, y + 2, h, "%s", l);
    print(3, y + 3, h, "'-----'");
    print(16, y + 1, h, ".-----.");
    print(16, y + 2, h, "%s", r);
    print(16, y + 3, h, "'-----'");
    for (int c = 9; c < 16; c++) cell(c, y + 3, '_', h);
    const int mw = W - 28 > 22 ? 22 : W - 28;
    const unsigned long cap = 1024ul * 1024ul, b = (unsigned long)recstat.bytes;
    const int n = (int)(b * (unsigned long)mw / cap);
    cell(25, y + 2, '[', FAINT);
    for (int c = 0; c < mw; c++) cell(26 + c, y + 2, c < n ? '=' : '.', c < n ? A(LAP_RED | LAP_BRIGHT) : FAINT);
    cell(26 + mw, y + 2, ']', FAINT);
    if (recording > 0) print(25, y + 1, A(LAP_WHITE), "%lu B  %lu blocks", b, (unsigned long)recstat.blocks);
    else print(25, y + 1, FAINT, "RECORD keeps what is heard");
    print(25, y + 3, recstat.dropped ? A(LAP_RED | LAP_BRIGHT) : FAINT, "%s %lu dropped", on ? "REC" : recording > 0 ? "done" : "idle",
          (unsigned long)recstat.dropped);
    return 4;
}
/* The packets as they came, newest first: how long ago, size, strength as
   ticks, and the first bytes as text. The newest glows for a moment. */
static void heard(int y, int rows) {
    if (rows < 2) return;
    rule(y, "HEARD", LAP_GREEN | LAP_BRIGHT);
    if (!heard_n) { print(3, y + 1, FAINT, "nothing yet"); return; }
    const uint32_t now = lap_millis();
    for (int i = 0; i < rows - 1 && i < heard_n; i++) {
        const int k = heard_n - 1 - i, r = y + 1 + i;
        const uint32_t ago = now - heard_[k].at;
        const bool fresh = ago < 600;
        if (ago < 10000) print(1, r, fresh ? A(LAP_GREEN | LAP_BRIGHT) : A(LAP_WHITE), "%4.1fs", ago / 1000.0);
        else print(1, r, FAINT, "%4lus", (unsigned long)(ago / 1000 > 9999 ? 9999 : ago / 1000));
        print(7, r, A(LAP_CYAN), "%3uB", heard_[k].len);
        const float d = heard_[k].rssi == INT16_MIN ? NAN : heard_[k].rssi / 10.0f;
        const int ticks = d != d ? 0 : d >= -50 ? 8 : d <= -130 ? 0 : (int)((d + 130) / 10);
        cell(12, r, '[', FAINT);
        for (int t = 0; t < 8; t++) cell(13 + t, r, t < ticks ? '|' : '.', t < ticks ? A(level_hue(d)) : FAINT);
        cell(21, r, ']', FAINT);
        if (d == d) print(23, r, A(level_hue(d)), "%4.0f", (double)d);
        if (heard_[k].edges) { print(29, r, A(LAP_GREEN), "edges"); continue; }
        for (int b = 0; b < heard_[k].n && 29 + b < W - 1; b++) {
            const uint8_t c = heard_[k].head[b];
            cell(29 + b, r, c >= 32 && c < 127 ? c : '.', c >= 32 && c < 127 ? A(fresh ? LAP_WHITE | LAP_BRIGHT : LAP_WHITE) : FAINT);
        }
        print(40, r, FAINT, "#%lu", (unsigned long)heard_[k].seq);
    }
}
/* What an error number means, for the status rows. */
static const char *err_text(int e) {
    switch (e) {
    case LAP_RX_EINVAL: return "the radio refused these settings";
    case LAP_RX_EACCES: return "radio access not granted";
    case LAP_RX_EBUSY: return "radio busy: RADIOS on the top bar frees it";
    case LAP_RX_EAGAIN: return "not ready: try again";
    case LAP_RX_ENODEV: return "the radio is gone";
    case LAP_RX_EUNSUPPORTED: return "this radio cannot do that";
    case LAP_RX_EIO: return "radio I/O error";
    case LAP_RX_ERANGE: return "out of the radio's range";
    case LAP_RX_ENOMEM: return "out of memory";
    case LAP_IO_ESIZE: return "too large";
    case LAP_IO_EPOWER: return "over the radio's power limit";
    case LAP_IO_EDUTY: return "over the transmit duty limit: wait";
    case LAP_IO_ETHERMAL: return "amplifier too hot: wait";
    case LAP_IO_ERXPORT: return "that port only receives";
    case LAP_IO_EFORMAT: return "the capture cannot be read";
    case LAP_IO_ECANCELLED: return "cancelled";
    case LAP_IO_ENOSPC: return "the SD card is full";
    default: return "failed";
    }
}
static const char *rec_word(int32_t st) {
    switch (st) {
    case LAP_IO_QUEUED: return "starting";
    case LAP_IO_RUNNING: return "recording";
    case LAP_IO_DONE: return "saved";
    case LAP_IO_FAILED: return "failed";
    case LAP_IO_CANCELLED: return "stopped";
    default: return "";
    }
}
/* The radio, the counts, the last packet, the capture and any error, in
   words, above the pictures (rows 1-4). */
static void status_rows(void) {
    if (radio >= 0 && !radio_name[0]) {
        static lap_radio_info_t list[LAP_RADIOS_MAX];
        const int n = lap_radio_list(list, LAP_RADIOS_MAX);
        snprintf(radio_name, sizeof(radio_name), "%s", radio < n ? list[radio].name : "radio");
    }
    print(1, 1, A(LAP_CYAN | LAP_BRIGHT), "PACKET I/O");
    if (radio < 0) print(13, 1, LAP_UI_WARN, "No supported packet radio fitted");
    else print(13, 1, A(LAP_WHITE), "%s  %u packets  %u replayed", radio_name, received, replayed);
    print(1, 2, A(LAP_CYAN), "LAST");
    print(9, 2, last[0] ? A(LAP_WHITE | LAP_BRIGHT) : FAINT, "%s", last[0] ? last : "nothing heard yet");
    print(1, 3, A(LAP_CYAN), "CAPTURE");
    if (filename[0]) print(9, 3, A(LAP_WHITE), "%s  %s", filename, rec_word(recstat.state));
    else print(9, 3, FAINT, "none");
    if (error) print(1, 4, LAP_UI_WARN, "! %s (%d)", err_text(error), error);
}
static int keys_h;                  /* the finger keys at the bottom */
static void pictures(int y) {
    W = lap_cols();
    H = lap_rows() - keys_h;
    OX = 0;
    if (W >= 100) {
        /* Landscape: too few rows for one column. The air, the last packet
           and the strengths on the left; the recorder and HEARD on the right. */
        const int full = W, top = y;
        W = full / 2;
        y += air(y) + 1;
        y += last_packet(y) + 1;
        if (H - y >= 3) strengths(y, H - y - 1 < 4 ? H - y - 1 : 4);
        OX = full / 2;
        W = full - full / 2;
        y = top;
        y += recorder(y) + 1;
        heard(y, H - y);
        OX = 0;
        W = full;
        return;
    }
    y += air(y) + 1;
    y += last_packet(y) + 1;
    y += strengths(y, 4) + 1;
    y += recorder(y) + 1;
    heard(y, H - y);
}

static void draw(void) {
    if (radio < 0 && !(lap_frame() % 25)) {
        lap_caps_t c;
        lap_caps(&c, sizeof(c));
        for (int i = 0; i < c.radio_count; i++) {
            lap_radio_modes_t m;
            if (!lap_radio_modes(i, &m) && (m.modes & LAP_MODE_LORA)) {
                radio = i;
                modes = m.modes;
                listen();
                break;
            }
        }
    }
    if (txh > 0) {
        lap_io_status_t s;
        if (!lap_tx_status(txh, &s) && s.state >= LAP_IO_DONE) {
            error = s.error;
            txh = 0;
            listen();
        }
    }
    if (recording > 0)
        lap_record_status(recording, &recstat);
    if (replay > 0) {
        lap_record_status_t s;
        lap_replay_status(replay, &s);
    }
    lap_packet_meta_t meta;
    uint8_t packet[255];
    int32_t edges[256];
    int h = replay > 0 ? replay : rxh;
    if (h > 0) {
        int n = cfg.modulation == LAP_MOD_OOK
                    ? lap_edges_read(h, edges, 256, &meta)
                    : (replay > 0 ? lap_replay_read(h, packet, sizeof(packet), &meta)
                                  : lap_packet_read(h, packet, sizeof(packet), &meta));
        if (n > 0) {
            received++;
            if (meta.flags & LAP_DATA_REPLAY)
                replayed++;
            if (meta.rssi_tenths_dbm == INT16_MIN)
                snprintf(last, sizeof(last), "%u bytes %s", meta.length,
                         (meta.flags & LAP_DATA_REPLAY) ? "REPLAY" : "RX");
            else
                snprintf(last, sizeof(last), "%u bytes %s  %.1f dBm", meta.length,
                         (meta.flags & LAP_DATA_REPLAY) ? "REPLAY" : "RX", meta.rssi_tenths_dbm / 10.0);
            if (cfg.modulation == LAP_MOD_OOK) got_packet(&meta, NULL, edges, n);
            else got_packet(&meta, packet, NULL, n);
        }
        if (rxh > 0) {
            lap_io_status_t s;
            lap_packet_status(rxh, &s);
            if (s.error)
                error = s.error;
            if (lap_radio_rssi(rxh, &meta) == 0) live_now = meta.rssi_tenths_dbm;
        }
    }
    if (h <= 0) live_now = INT16_MIN;
    for (uint32_t now = lap_millis(); now - live_at >= 250; live_at += 250) {
        live_push();
        if (now - live_at > 30000) live_at = now - 250;
    }
    W = lap_cols();
    H = lap_rows();
    OX = 0;
    status_rows();
    /* Every command as a finger key; the letters still work. The ones that
       cannot run right now are shown dim rather than hidden. */
    static lap_btn_t k[9];
    static char rec_v[16];
    const bool rec_on = recording > 0 && recstat.state <= LAP_IO_RUNNING;
    const bool cap_done = filename[0] && recstat.state == LAP_IO_DONE;
    if (rec_on) snprintf(rec_v, sizeof(rec_v), "%lu B", (unsigned long)recstat.bytes);
    k[0] = (lap_btn_t){"MODE", cfg.modulation == LAP_MOD_OOK ? "OOK" : cfg.modulation == LAP_MOD_FSK ? "FSK" : "LORA", 'f', false, radio < 0 || txh || rec_on, false};
    k[1] = (lap_btn_t){rec_on ? "STOP REC" : "RECORD", rec_on ? rec_v : NULL, 'r', rec_on, rxh <= 0 && !rec_on, false};
    k[2] = (lap_btn_t){"MARK", NULL, 'm', false, !rec_on, false};
    k[3] = (lap_btn_t){"SEND", "test", 't', txh > 0, radio < 0 || txh || !(modes & LAP_MODE_TX_PACKET), false};
    k[4] = (lap_btn_t){"REPLAY", "here", 'p', replay > 0, !cap_done, false};
    k[5] = (lap_btn_t){"SEEK", "start", 'k', false, replay <= 0, false};
    k[6] = (lap_btn_t){"RF REPLAY", NULL, 'b', false, !cap_done || txh || radio < 0, false};
    k[7] = (lap_btn_t){"IQ TX", NULL, 'i', false, radio < 0 || txh || !(modes & LAP_MODE_TX_IQ), false};
    /* Stopped (or a replay closed), the same key listens again. */
    const bool idle = rxh <= 0 && replay <= 0 && !txh;
    k[8] = (lap_btn_t){idle ? "LISTEN" : "STOP", NULL, 'x', false, radio < 0, false};
    keys_h = lap_ui_keys_rows(9);
    pictures(5);
    lap_ui_keys(0, lap_rows() - keys_h, lap_cols(), keys_h, k, 9, -1);
}
static bool act(char ch);
static bool key(lap_key_t key, char ch) {
    if (key != LAP_KEY_CHAR || radio < 0)
        return false;
    return act(ch);
}
static bool touch(int col, int row) {
    if (row >= lap_rows() - keys_h) {
        const int b = lap_ui_key_hit(col, row);
        static const char LET[9] = {'f', 'r', 'm', 't', 'p', 'k', 'b', 'i', 'x'};
        if (b >= 0 && b < 9 && radio >= 0) act(LET[b]);
    }
    return true;
}
static bool act(char ch) {
    if (ch == 'x') {
        if (rxh <= 0 && replay <= 0 && !txh) {   /* LISTEN */
            listen();
            if (rxh > 0) error = 0;
            return true;
        }
        close_rx();
        if (recording > 0)
            lap_record_stop(recording);
        if (txh > 0)
            lap_tx_cancel(txh);
        return true;
    }
    if (ch == 'f' && (!recording || recstat.state >= LAP_IO_DONE) && !txh) {
        close_rx();
        if (cfg.modulation == LAP_MOD_LORA && (modes & LAP_MODE_FSK)) {
            cfg.modulation = LAP_MOD_FSK;
            cfg.sync_bits = 32;
            cfg.sync_word = 0x2dd42dd4;
            cfg.payload_bytes = 16;
            cfg.preamble = 32;
            cfg.crc = 0;
        } else if (cfg.modulation == LAP_MOD_FSK && (modes & LAP_MODE_EDGES)) {
            cfg.modulation = LAP_MOD_OOK;
            cfg.sync_bits = 8;
            cfg.sync_word = 0xaa;
            cfg.payload_bytes = 64;
        } else {
            cfg.modulation = LAP_MOD_LORA;
            cfg.sync_word = 0x12;
            cfg.sync_bits = 0;
            cfg.preamble = 8;
            cfg.payload_bytes = 0;
            cfg.crc = 1;
        }
        listen();
        return true;
    }
    if (ch == 'r' && rxh > 0) {
        if (recording > 0 && recstat.state <= LAP_IO_RUNNING) {
            error = lap_record_stop(recording);
        } else {
            snprintf(filename, sizeof(filename), "capture-%lu.lsr", (unsigned long)lap_millis());
            lap_record_config_t c = {.size = sizeof(c),
                                     .version = 1,
                                     .source = rxh,
                                     .format = cfg.modulation == LAP_MOD_OOK ? LAP_RECORD_EDGES
                                                                             : LAP_RECORD_PACKETS,
                                     .frequency_hz = cfg.frequency_hz,
                                     .rate_hz = cfg.bitrate,
                                     .max_bytes = 1024 * 1024};
            strcpy(c.name, filename);
            recording = lap_record_start(&c);
            if (recording < 0) {
                error = recording;
                recording = 0;
            }
        }
        return true;
    }
    if (ch == 'm' && recording > 0 && recstat.state <= LAP_IO_RUNNING) {
        error = lap_record_mark(recording, "operator mark");
        return true;
    }
    if (ch == 'p' && filename[0] && recstat.state == LAP_IO_DONE) {
        close_rx();
        recording = 0;
        replay = lap_replay_open(filename);
        if (replay < 0) {
            error = replay;
            replay = 0;
        }
        return true;
    }
    if (ch == 'k' && replay > 0) {
        error = lap_replay_seek(replay, 0);
        return true;
    }
    if ((ch == 't' || ch == 'i' || ch == 'b') && !txh) {
        lap_caps_t c;
        lap_caps(&c, sizeof(c));
        if (!(c.granted & LAP_CAP_RADIO_TX)) {
            error = LAP_RX_EACCES;
            return true;
        }
        /* A key shown dim does nothing: it does not stop the listening. */
        const bool can = ch == 't' ? (modes & LAP_MODE_TX_PACKET) != 0
                       : ch == 'i' ? (modes & LAP_MODE_TX_IQ) != 0
                                   : filename[0] && recstat.state == LAP_IO_DONE;
        if (!can)
            return true;
        close_rx();
        if (ch == 't' && (modes & LAP_MODE_TX_PACKET)) {
            static const uint8_t frame[16] = "LakeShark SDK24";
            txh = lap_tx_packet(radio, &cfg, frame, sizeof(frame));
        } else if (ch == 'i' && (modes & LAP_MODE_TX_IQ)) {
            int8_t iq[256] = {0};
            txh = lap_tx_iq(radio, &cfg, iq, 128, 125000);
        } else if (ch == 'b' && filename[0] && recstat.state == LAP_IO_DONE)
            txh = lap_tx_replay(radio, &cfg, filename);
        if (txh < 0) {               /* refused: say why and listen again */
            error = txh;
            txh = 0;
            listen();
        }
        return true;
    }
    return false;
}
LAP_ICON_PX("....................", ".................e..", "..9997777777.....e..", "..9997777777.....e..",
            "..9997777777.....e..", ".................e..", ".................e..", ".................e..",
            "......bbb7777777eee.", "......bbb7777777.e..", "......bbb7777777.d..", "................ddd.",
            ".................d..", ".................d..", "..aaa7777777.....d..", "..aaa7777777.....d..",
            "..aaa7777777.....d..", "....................");

LAP_APP(.id = "packet_io", .name = "PACKET I/O", .sub = "sniff / record / send", .version = "1.0.3",
        .author = "LakeShark", .icon = LAP_ICON_WAVE, .color = LAP_CYAN,
        .flags = LAP_CAP_RADIO_RX | LAP_CAP_RADIO_TX, .enter = enter, .leave = leave, .draw = draw,
        .key = key, .touch = touch);
