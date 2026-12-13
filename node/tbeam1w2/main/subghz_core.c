/* The node uses the P4's pure LR433/PWM decoders and its .sub codec. */
#include "node_subghz.h"
#include "rec_ism.h"
#include "subghz_pwm.h"
#include "subghz_file.h"
#include "ls_sub_fsk.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

size_t sub_workspace_bytes(void) { return sizeof(rec_ism_work_t); }

static uint32_t hash(uint32_t h, const char *s)
{
    while(*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

void sub_describe(const int32_t *edges, sub_signal_t *s, void *workspace)
{
    lr433_msg_t m;
    subghz_pwm_t pwm;
    char identity[36];
    if(workspace && rec_ism_decode_edges(edges, (int)s->n, s->dev != 0, workspace, &m, 1)) {
        snprintf(s->proto, sizeof(s->proto), "%s", lr433_proto_label(m.proto));
        snprintf(identity, sizeof(identity), "%u/%s/%d", m.proto, m.id, m.channel);
        if(lr433_proto_class(m.proto) == LR433_TPMS && !isnan(m.kpa) && !isnan(m.temp_c))
            snprintf(s->value, sizeof(s->value), "%.0fkPa %.0fC", (double)m.kpa, (double)m.temp_c);
        else if(!isnan(m.temp_c)) snprintf(s->value, sizeof(s->value), "%.1fC", (double)m.temp_c);
        else if(!isnan(m.kpa)) snprintf(s->value, sizeof(s->value), "%.0fKPA", (double)m.kpa);
        else if(m.consumption >= 0) snprintf(s->value, sizeof(s->value), "%lld", (long long)m.consumption);
        else if(!isnan(m.humidity)) snprintf(s->value, sizeof(s->value), "%.0f%% RH", (double)m.humidity);
        else if(!isnan(m.wind_ms)) snprintf(s->value, sizeof(s->value), "%.1fM/S", (double)m.wind_ms);
        else if(!isnan(m.rain_mm)) snprintf(s->value, sizeof(s->value), "%.1fMM", (double)m.rain_mm);
        else snprintf(s->value, sizeof(s->value), "%s", m.id);
    } else if(!s->dev && subghz_pwm_decode(edges, (int)s->n, &pwm)) {
        snprintf(s->proto, sizeof(s->proto), "%s", pwm.family ? pwm.family : "PWM");
        snprintf(s->value, sizeof(s->value), "%uB 0x%0*llX", pwm.bits, (pwm.bits + 3) / 4,
                 (unsigned long long)pwm.value);
        snprintf(identity, sizeof(identity), "%s", s->value);
    } else return;
    s->key = hash(hash(2166136261u, s->proto), identity);
    if(!s->key) s->key = 1;
}

bool sub_write(const char *path, const sub_signal_t *s, const int32_t *edges)
{
    subghz_file_t f = {.freq_hz = s->hz, .bitrate = s->dev ? s->baud : 0, .deviation_hz = s->dev};
    ls_sub_mod_t mod = {.bitrate = s->dev ? s->baud : 0, .deviation_hz = s->dev};
    /* The CC1101's async filter needs a data rate even for FSK whose
       symbol clock was inconclusive. Keep the measured timings unchanged. */
    if(s->dev) {
        if(!mod.bitrate) mod.bitrate = 10000;
        if(mod.bitrate < 600) mod.bitrate = 600;
        if(mod.bitrate > 300000) mod.bitrate = 300000;
        if(mod.deviation_hz < 600) mod.deviation_hz = 600;
        if(mod.deviation_hz > 200000) mod.deviation_hz = 200000;
    }
    char preset[448];
    const size_t n = ls_sub_preset_text(&mod, preset, sizeof(preset));
    if(!n || n >= sizeof(preset)) return false;
    size_t used = n;
    if(s->dev && !s->baud) {
        /* Preserve the measured deviation even when the symbol rate is unknown. */
        const int extra = snprintf(preset + n, sizeof(preset) - n, "# %lu Hz deviation\n", (unsigned long)s->dev);
        if(extra < 0 || (size_t)extra >= sizeof(preset) - n) return false;
        used += (size_t)extra;
    }
    if(s->proto[0]) {
        const int extra = snprintf(preset + used, sizeof(preset) - used, "# NodeProtocol: %s\n", s->proto);
        if(extra < 0 || (size_t)extra >= sizeof(preset) - used) return false;
    }
    return subghz_file_save(path, &f, edges, (int)s->n, preset);
}

bool sub_load(const char *path, sub_signal_t *s, int32_t *edges, char *line)
{
    subghz_file_t f;
    subghz_file_begin(&f);
    FILE *in = fopen(path, "r");
    if(!in) return false;
    char proto[sizeof(s->proto)] = "";
    bool version = false;
    unsigned lines = 0;
    while(++lines <= 256 && fgets(line, SUBGHZ_FILE_LINE_BYTES, in)) {
        if(!strchr(line, '\n') && !feof(in)) { f.invalid = true; break; }
        if(!strncmp(line, "Version: ", 9)) version = line[9] == '1' && strchr("\r\n", line[10]);
        if(!strncmp(line, "# NodeProtocol: ", 16)) {
            const size_t n = strcspn(line + 16, "\r\n");
            if(n && n < sizeof(proto)) snprintf(proto, sizeof(proto), "%.*s", (int)n, line + 16);
            for(size_t i = 0; proto[i]; i++)
                if((unsigned char)proto[i] < 32 || (unsigned char)proto[i] > 126) { proto[0] = 0; break; }
        }
        subghz_file_line(&f, line, edges, SUB_EDGES);
    }
    if(ferror(in) || !feof(in)) f.invalid = true;
    fclose(in);
    if(!version || !f.filetype_ok || !f.freq_hz || f.invalid ||
       f.edges_total != f.edges || f.edges < 2 || f.span_us > 900000 ||
       strcmp(f.protocol, "RAW")) return false;
    *s = (sub_signal_t){.hz = f.freq_hz, .n = (unsigned)f.edges};
    memcpy(s->proto, proto, sizeof(proto));
    if(!strcmp(f.preset, "FuriHalSubGhzPresetOok650Async") ||
       !strcmp(f.preset, "FuriHalSubGhzPresetOok270Async"))
        return !f.deviation_hz && edges[0] > 0;
    if(!f.cc_fsk_valid ||
       (strcmp(f.preset, "FuriHalSubGhzPreset2FSKDev238Async") &&
        strcmp(f.preset, "FuriHalSubGhzPreset2FSKDev476Async") &&
        (strcmp(f.preset, "FuriHalSubGhzPresetCustom") || strcmp(f.custom_module, "CC1101"))))
        return false;
    s->dev = f.deviation_hz;
    s->baud = f.bitrate;
    const unsigned d = f.cc_fsk.deviatn;
    if(!s->dev) s->dev = (uint32_t)(((uint64_t)26000000 * (8u + (d & 7u)) << ((d >> 4) & 7u)) >> 17);
    if(!s->baud) s->baud = (uint32_t)(((uint64_t)26000000 * (256u + f.cc_fsk.mdmcfg3) <<
                                      (f.cc_fsk.mdmcfg4 & 15u)) >> 28);
    return true;
}

size_t sub_iq(const sub_signal_t *s, const int32_t *edges, uint32_t *rate, int8_t *iq, size_t cap)
{
    static const uint32_t rates[] = {125000, 250000, 500000, 1000000, 76800, 38400, 19200, 9600, 4800};
    uint32_t shortest = UINT32_MAX;
    uint64_t span = 0;
    for(unsigned i = 0; i < s->n; i++) {
        if(!edges[i] || edges[i] == INT32_MIN) return 0;
        const uint32_t us = (uint32_t)(edges[i] < 0 ? -edges[i] : edges[i]);
        if(us < shortest) shortest = us;
        span += us;
    }
    if(!span || span > 900000) return 0;
    *rate = 0;
    for(unsigned i = 0; i < sizeof(rates)/sizeof(rates[0]); i++) {
        const uint32_t r = rates[i];
        if((uint64_t)shortest * r >= 1000000u && r > 2ull * s->dev &&
           (span * r + 500000u) / 1000000u <= cap) { *rate = r; break; }
    }
    if(!*rate) return 0;
    const float step = 6.28318530718f * (float)s->dev / (float)*rate;
    const float c = cosf(step), q = sinf(step);
    float pr = 1, pi = 0;
    size_t pos = 0;
    span = 0;
    for(unsigned i = 0; i < s->n; i++) {
        const bool high = edges[i] > 0;
        span += (uint32_t)(high ? edges[i] : -edges[i]);
        const size_t end = (size_t)((span * *rate + 500000u) / 1000000u);
        if(!s->dev) {
            for(; pos < end; pos++) { iq[2 * pos] = high ? 48 : 0; iq[2 * pos + 1] = 0; }
            continue;
        }
        const float sin_step = high ? q : -q;
        for(; pos < end; pos++) {
            iq[2 * pos] = (int8_t)lrintf(48 * pr);
            iq[2 * pos + 1] = (int8_t)lrintf(48 * pi);
            const float next = pr * c - pi * sin_step;
            pi = pi * c + pr * sin_step;
            pr = next;
            if((pos & 1023u) == 1023u) {
                const float norm = 1.0f / sqrtf(pr * pr + pi * pi);
                pr *= norm;
                pi *= norm;
            }
        }
    }
    return pos;
}
