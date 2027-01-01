#include "ls_tx_unlock.h"
#include "subghz_file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <ctype.h>
#include <fcntl.h>
#include <unistd.h>
#include "ls_textpack.h"
#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "ls_nvs_safe.h"
#endif

bool subghz_file_save(const char *path,const subghz_file_t *f,const int32_t *edges,int count,const char *preset_lines)
{
    if(!path || !f || !edges || count<1 || count>4096 || !f->freq_hz) return false;
    for(int i=0;i<count;i++) if(!edges[i] || edges[i]==INT32_MIN ||
        (i && (edges[i]>0)==(edges[i-1]>0))) return false;
    int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0664);
    if(fd<0) return false;
    FILE *out=fdopen(fd,"w");
    if(!out) {close(fd);unlink(path);return false;}
    bool ok=LS_FPRINTF(t_subghz_file_filetype_flipper_subghz_raw, out,"Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: %lu\n",
        (unsigned long)f->freq_hz)>=0;
    if(ok) ok=preset_lines?fputs(preset_lines,out)>=0:fprintf(out,"Preset: %s\n",f->preset)>=0;
    if(ok) ok=fputs("Protocol: RAW\n",out)>=0;
    if(f->bitrate && f->deviation_hz) ok=ok && fprintf(out,"# %lu baud, %lu Hz deviation, sync %08lX, %u-bit preamble\n",
        (unsigned long)f->bitrate,(unsigned long)f->deviation_hz,(unsigned long)f->sync_word,f->preamble_bits)>=0;
    for(int i=0;ok && i<count;i++) {
        if(i%64==0) ok=fputs("RAW_Data:",out)>=0;
        if(ok) ok=fprintf(out," %ld",(long)edges[i])>=0;
        if(ok && (i%64==63 || i==count-1)) ok=fputc('\n',out)!=EOF;
    }
    if(fclose(out)!=0) ok=false;
    if(!ok) unlink(path);
    return ok;
}

void subghz_file_begin(subghz_file_t *f)
{
    if (f) memset(f, 0, sizeof(*f));
}

static void copy_value(char *out, size_t len, const char *v)
{
    while (*v == ' ') v++;
    size_t n = strcspn(v, "\r\n");
    if (n >= len) n = len - 1;
    memcpy(out, v, n);
    out[n] = 0;
}

/* The number just before `word`, e.g. "4800" in "4800 baud". */
static bool number_before(const char *line, const char *word, unsigned long *out)
{
    const char *at = strstr(line, word);
    if (!at || at == line) return false;
    const char *p = at;
    while (p > line && p[-1] == ' ') p--;
    const char *end = p;
    while (p > line && p[-1] >= '0' && p[-1] <= '9') p--;
    if (p == end || (p > line && (p[-1] == '-' || p[-1] == '.'))) return false;
    errno = 0;
    *out = strtoul(p, NULL, 10);
    return !errno && *out <= UINT32_MAX;
}

/* Both comment layouts this board has written:
     # 4800 baud, 25000 Hz deviation, sync 2DD42DD4, 32-bit preamble
     # 4800 baud, 25000 Hz deviation requested, 24963 Hz encodable
     # 32-bit preamble, sync 2DD42DD4, 8 byte payload */
static void comment(subghz_file_t *f, const char *line)
{
    unsigned long v;
    if (number_before(line, "baud", &v)) f->bitrate = (uint32_t)v;
    if (number_before(line, "Hz deviation", &v)) f->deviation_hz = (uint32_t)v;
    if (number_before(line, "-bit preamble", &v) && v <= UINT16_MAX) f->preamble_bits = (uint16_t)v;
    const char *s = strstr(line, "sync ");
    if (s) f->sync_word = (uint32_t)strtoul(s + 5, NULL, 16);
}

/* Parse register pairs followed by the terminator and eight PA bytes.
   Only modem timing/deviation/offset are applied; board routing and operator
   power remain under the replay driver's control. Never guess a partial preset. */
static void custom_preset(subghz_file_t *f, const char *p)
{
    uint8_t bytes[104], regs[47]={0};
    bool seen[47]={0};
    size_t n=0, i=0;
    f->cc_fsk_valid=f->cc_ook=false;
    f->cc_custom=true;
    while (*p) {
        while (isspace((unsigned char)*p)) p++;
        if (!*p) break;
        if (!isxdigit((unsigned char)*p)) goto bad;
        char *end; errno=0;
        unsigned long v=strtoul(p,&end,16);
        if (errno || v>255 || n==sizeof(bytes) || (*end && !isspace((unsigned char)*end))) goto bad;
        bytes[n++]=(uint8_t)v; p=end;
    }
    while (i+1<n && (bytes[i] || bytes[i+1])) {
        unsigned reg=bytes[i];
        if (reg>=sizeof(regs) || seen[reg]) goto bad;
        seen[reg]=true; regs[reg]=bytes[i+1]; i+=2;
    }
    if (i+10!=n || !seen[8] || !seen[18]) goto bad;
    /* ASK/OOK keys the carrier with the edges: the other registers shape a receiver. */
    f->cc_ook=regs[8]==0x32 && (regs[18]&0x78)==0x30;
    if (f->cc_ook) return;
    if (!seen[16] || !seen[17] || !seen[21]) goto bad;
    /* Async serial, 2-FSK, no Manchester or FEC. Other modulation is unsupported. */
    if (regs[8]!=0x32 || (regs[18]&0x78) || (regs[19]&0x80)) return;
    f->cc_fsk=(subghz_cc_fsk_t){regs[16],regs[17],regs[21],regs[12]};
    f->cc_fsk_valid=true;
    return;
bad:
    f->invalid=true;
}

void subghz_file_line(subghz_file_t *f, const char *line,
                      int32_t *edges, int cap)
{
    if (!f || !line) return;
    if (!strncmp(line, "Filetype:", 9)) {
        f->filetype_ok = strstr(line, "SubGhz") != NULL;
    } else if (!strncmp(line, "Frequency:", 10)) {
        char *end;
        errno=0;
        unsigned long long hz=strtoull(line+10,&end,10);
        while(isspace((unsigned char)*end))end++;
        if(errno || hz>UINT32_MAX || !hz || *end)f->invalid=true;
        f->freq_hz=(uint32_t)hz;
    } else if (!strncmp(line, "Preset:", 7)) {
        copy_value(f->preset, sizeof(f->preset), line + 7);
        if (!f->cc_custom || strcmp(f->preset,"FuriHalSubGhzPresetCustom")) f->cc_fsk_valid=false;
        if (!strcmp(f->preset,"FuriHalSubGhzPreset2FSKDev238Async") ||
            !strcmp(f->preset,"FuriHalSubGhzPreset2FSKDev476Async")) {
            f->cc_fsk=(subghz_cc_fsk_t){0x67,0x83,
                strstr(f->preset,"Dev238")?0x04:0x47,0};
            f->cc_fsk_valid=true;
            f->cc_custom=false;
        }
    } else if (!strncmp(line, "Custom_preset_module:", 21)) {
        copy_value(f->custom_module,sizeof(f->custom_module),line+21);
    } else if (!strncmp(line, "Custom_preset_data:", 19)) {
        custom_preset(f,line+19);
    } else if (!strncmp(line, "Protocol:", 9)) {
        copy_value(f->protocol, sizeof(f->protocol), line + 9);
    } else if (line[0] == '#') {
        comment(f, line);
    } else if (!strncmp(line, "SampleRate:", 11) || !strncmp(line, "Samples:", 8)) {
        bool rate=!strncmp(line,"SampleRate:",11);
        char *end; errno=0;
        unsigned long n=strtoul(line+(rate?11:8),&end,10);
        while(isspace((unsigned char)*end))end++;
        if(errno || *end || !n || n>(rate?125000u:32767u))f->invalid=true;
        if(rate)f->iq_rate=(uint32_t)n;else f->iq_samples=(uint32_t)n;
    } else if (!strncmp(line, "IQ_Data: ", 9)) {
        size_t n=strcspn(line+9,"\r\n");
        if(!n || n%8 || n>128 || f->iq_bytes+n/2>32767u*4u)f->invalid=true;
        else f->iq_bytes+=(uint32_t)(n/2);
        for(size_t i=0;i<n;i++)if(!isxdigit((unsigned char)line[9+i]))f->invalid=true;
    } else if (!strncmp(line, "RAW_Data:", 9)) {
        const char *p = line + 9;
        char *end;
        for (;;) {
            errno = 0;
            const long long v = strtoll(p, &end, 10);
            if (end == p) {
                while (isspace((unsigned char)*p)) p++;
                if (*p) f->invalid = true;
                break;
            }
            p = end;
            if (errno || v > INT32_MAX || v < -INT32_MAX) {
                f->invalid = true;
                continue;
            }
            if (!v) { f->invalid=true; continue; }
            f->edges_total++;
            if (edges && f->edges < cap) {
                if (f->edges && (edges[f->edges-1]>0)==(v>0)) f->invalid=true;
                edges[f->edges++] = (int32_t)v;
                f->span_us += (uint64_t)(v < 0 ? -v : v);
            }
        }
    }
}

const char *subghz_tx_radio_refusal(uint32_t freq_hz, int dbm)
{
    if (!freq_hz) return "no frequency";
    if (!LS_TX_UNLOCKED && (dbm < -10 || dbm > 10)) return "TX power out of range";
    return NULL;
}

const char *subghz_tx_refusal(uint32_t freq_hz, int dbm, size_t edges, uint64_t span_us)
{
    const char *why=subghz_tx_radio_refusal(freq_hz,dbm);
    if(why)return why;
    if (edges < (LS_TX_UNLOCKED ? 2 : 6)) return "too few edges";
    if (!LS_TX_UNLOCKED && edges > 4096) return "too many edges";
    if (!LS_TX_UNLOCKED && span_us > 10000000u) return "longer than 10 s";
    return NULL;
}

int subghz_tx_step_dbm(int step, bool cc1101)
{
    static const int DBM[SUBGHZ_TX_STEPS_MAX] = {-9, 0, 5, 10, 14, 17, 22};
    static const int CC[SUBGHZ_TX_STEPS_MAX] = {-10, 0, 5, 10, 10, 10, 10};
    if (step < 0) step = 0;
    if (step >= SUBGHZ_TX_STEPS) step = SUBGHZ_TX_STEPS - 1;
    return cc1101 ? CC[step] : DBM[step];
}

const char *subghz_tx_step_name(int step)
{
    const char *const NAME[SUBGHZ_TX_STEPS_MAX] =
        {"BENCH", "ROOM", "NORMAL", LS_TX_UNLOCKED ? "+10" : "MAX", "+14", "+17", "FULL"};
    if (step < 0) step = 0;
    if (step >= SUBGHZ_TX_STEPS) step = SUBGHZ_TX_STEPS - 1;
    return NAME[step];
}

uint64_t subghz_span_us(const int32_t *edges, size_t count)
{
    uint64_t span = 0;
    for (size_t i = 0; edges && i < count; i++)
        span += (uint64_t)(edges[i] < 0 ? -(int64_t)edges[i] : edges[i]);
    return span;
}

/* A file carries no power: 0 dBm leaves the sender's own power to its
   check at the moment of sending. */
static bool file_in_policy(const subghz_file_t *f)
{
    return f->edges == f->edges_total &&
        !subghz_tx_refusal(f->freq_hz, 0, (size_t)f->edges_total, f->span_us);
}

bool subghz_file_fsk_params(const subghz_file_t *f, uint32_t *baud, uint32_t *dev)
{
    if (!f || f->invalid) return false;
    const bool custom = !strcmp(f->preset,"FuriHalSubGhzPresetCustom");
    const bool cc = f->cc_fsk_valid && (!custom || !strcmp(f->custom_module,"CC1101"));
    if (custom) {
        if (f->custom_module[0] && !cc) return false;
    } else if (!cc || (strcmp(f->preset,"FuriHalSubGhzPreset2FSKDev238Async") &&
                       strcmp(f->preset,"FuriHalSubGhzPreset2FSKDev476Async"))) return false;

    uint32_t b = f->bitrate, d = f->deviation_hz;
    if (cc) {
        /* CC1101 MDMCFG4.DRATE_E, MDMCFG3.DRATE_M and DEVIATN, 26 MHz crystal. */
        const subghz_cc_fsk_t *r = &f->cc_fsk;
        if (!b) b = (uint32_t)(((26000000ull * (256u + r->mdmcfg3) <<
                              (r->mdmcfg4 & 15u)) + (1u << 27)) >> 28);
        if (!d) d = (uint32_t)((26000000ull * (8u + (r->deviatn & 7u)) *
                    (1u << ((r->deviatn >> 4) & 7u)) + (1u << 16)) >> 17);
    }
    if (!b || !d) return false;
    if (baud) *baud = b;
    if (dev) *dev = d;
    return true;
}

bool subghz_file_is_fsk(const subghz_file_t *f)
{
    return subghz_file_fsk_params(f, NULL, NULL) && f->filetype_ok &&
        !strcmp(f->protocol,"RAW") && file_in_policy(f);
}

bool subghz_file_is_cc_fsk(const subghz_file_t *f)
{
    return f && f->cc_fsk_valid && !f->invalid && f->filetype_ok &&
        (!strcmp(f->preset,"FuriHalSubGhzPreset2FSKDev238Async") ||
         !strcmp(f->preset,"FuriHalSubGhzPreset2FSKDev476Async") ||
         (!strcmp(f->preset,"FuriHalSubGhzPresetCustom") &&
          !strcmp(f->custom_module,"CC1101"))) &&
        !strcmp(f->protocol,"RAW") && file_in_policy(f);
}

bool subghz_file_is_ook(const subghz_file_t *f)
{
    return f && !f->invalid && f->filetype_ok && !strcmp(f->protocol,"RAW") &&
        (!strcmp(f->preset,"FuriHalSubGhzPresetOok650Async") ||
         !strcmp(f->preset,"FuriHalSubGhzPresetOok270Async") ||
         (f->cc_ook && !strcmp(f->preset,"FuriHalSubGhzPresetCustom") && !strcmp(f->custom_module,"CC1101"))) &&
        !f->bitrate && !f->deviation_hz && file_in_policy(f);
}

size_t subghz_ook_symbols(const int32_t *edges, size_t count,
                          uint32_t *out, size_t capacity)
{
    if (!edges || count < (LS_TX_UNLOCKED ? 2 : 6) || (!LS_TX_UNLOCKED && count > 4096)) return 0;
    uint64_t span = 0;
    size_t halves = 0;
    for (size_t i=0;i<count;i++) {
        int64_t v=edges[i];
        if (!v || (i && (v>0)==(edges[i-1]>0))) return 0;
        uint64_t us=v<0?-v:v;
        span+=us;
        if (!LS_TX_UNLOCKED && span>10000000) return 0;
        halves+=(us+32766)/32767;
    }
    /* A trailing low half ensures the final mark completes before EOT. */
    size_t words=(halves+2)/2;
    if (!out) return words;
    if (capacity<words) return 0;
    memset(out,0,words*sizeof(*out));
    size_t at=0;
    for (size_t i=0;i<count;i++) {
        uint32_t us=edges[i]<0?-(int64_t)edges[i]:edges[i];
        while(us) {
            uint32_t n=us>32767?32767:us;
            out[at/2]|=(n | (edges[i]>0?0x8000u:0)) << ((at%2)*16);
            at++;us-=n;
        }
    }
    out[at/2]|=1u<<((at%2)*16);
    return words;
}

bool subghz_file_load(const char *path, subghz_file_t *f, int32_t *edges,
                      int cap, char *line, size_t line_len)
{
    subghz_file_begin(f);
    if (!path || !f || !line || line_len < 16) return false;
#ifdef ESP_PLATFORM
    /* Off the card is internal flash (SPIFFS), and reading it from a PSRAM
       stack asserts in IDF. Refuse with a log line rather than panic; callers
       that read SPIFFS run this on a DRAM stack (ls_nvs_run). */
    if (strncmp(path, "/sdcard/", 8) && !ls_nvs_stack_is_flash_safe()) {
        ESP_LOGE("subghz_file", "refused %s: internal flash from a PSRAM stack", path);
        return false;
    }
#endif
    FILE *fp = fopen(path, "r");
    if (!fp) return false;
    while (fgets(line, (int)line_len, fp)) {
        if (!strchr(line,'\n') && !feof(fp)) f->invalid=true;
        subghz_file_line(f, line, edges, cap);
    }
    if (ferror(fp)) f->invalid=true;
    fclose(fp);
    return f->filetype_ok;
}

bool subghz_file_is_iq(const subghz_file_t *f)
{
    return f && f->filetype_ok && !f->invalid && !strcmp(f->protocol,"LR2021_IQ") &&
        !f->edges_total && f->iq_rate==125000 && f->iq_samples && f->iq_samples<=32767 &&
        f->iq_bytes==f->iq_samples*4u && f->freq_hz>=104000000u && f->freq_hz<=2740000000u;
}
