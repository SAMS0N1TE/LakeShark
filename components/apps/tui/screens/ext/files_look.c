#include "files_look.h"
#include "../../../../lakeshark/core/ls_mem_plain.h"
#include "esp_heap_caps.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#if defined(ESP_PLATFORM) && __GNUC__ >= 12
#pragma GCC optimize ("Os")
#endif

look_is_t look_is(const char *name)
{
    static const struct { const char *ext; look_is_t is; } T[] = {
        {"sub", LOOK_IS_CAPTURE}, {"cu8", LOOK_IS_CAPTURE}, {"iq", LOOK_IS_CAPTURE}, {"cs16", LOOK_IS_CAPTURE}, {"c16", LOOK_IS_CAPTURE},
        {"wav", LOOK_IS_SOUND}, {"mp3", LOOK_IS_SOUND}, {"flac", LOOK_IS_SOUND}, {"ogg", LOOK_IS_SOUND}, {"m4a", LOOK_IS_SOUND},
        {"bmp", LOOK_IS_PICTURE}, {"png", LOOK_IS_PICTURE}, {"jpg", LOOK_IS_PICTURE}, {"jpeg", LOOK_IS_PICTURE}, {"mjpg", LOOK_IS_PICTURE},
        {"ctile", LOOK_IS_MAP}, {"cartotui", LOOK_IS_MAP}, {"lap", LOOK_IS_APP}, {"lsm", LOOK_IS_APP}, {"lsr", LOOK_IS_APP},
        {"txt", LOOK_IS_TEXT}, {"csv", LOOK_IS_TEXT}, {"gpx", LOOK_IS_TEXT}, {"json", LOOK_IS_TEXT}, {"log", LOOK_IS_TEXT},
        {"md", LOOK_IS_TEXT}, {"ini", LOOK_IS_TEXT}, {"cfg", LOOK_IS_TEXT}, {"nmea", LOOK_IS_TEXT}, {"meta", LOOK_IS_TEXT},
    };
    const char *dot = strrchr(name, '.');
    if (dot) for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++) if (!strcasecmp(dot + 1, T[i].ext)) return T[i].is;
    return LOOK_IS_OTHER;
}

static uint32_t le(const uint8_t *p, int n)
{
    uint32_t v = 0;
    while (n--) v = v << 8 | p[n];
    return v;
}

/* The first recording lines of a .sub: its frequency and its pulses. */
static void read_sub(look_t *l)
{
    double mhz = 0;
    char how[24] = "";
    while (l->pulses < LOOK_PULSES_MAX && fgets((char *)l->line, sizeof(l->line), l->f)) {
        char *s = (char *)l->line;
        if (!strncmp(s, "Frequency:", 10)) mhz = strtod(s + 10, NULL) / 1e6;
        else if (!strncmp(s, "Protocol:", 9)) sscanf(s + 9, " %23s", how);
        else if (!strncmp(s, "RAW_Data:", 9))
            for (char *p = s + 9, *end; l->pulses < LOOK_PULSES_MAX; p = end) {
                const long v = strtol(p, &end, 10);
                if (end == p) break;
                if (v) l->pulse[l->pulses++] = (int32_t)v;
            }
    }
    if (mhz > 0) snprintf(l->head, sizeof(l->head), "%.3f MHz  %s", mhz, how);
    else snprintf(l->head, sizeof(l->head), "%s", how);
    l->kind = LOOK_PULSES;
}

static bool wav_begin(look_t *l)
{
    const size_t n = fread(l->line, 1, 512, l->f);
    if (n < 44 || memcmp(l->line, "RIFF", 4) || memcmp(l->line + 8, "WAVE", 4)) return false;
    uint32_t rate = 0;
    for (size_t at = 12; at + 8 <= n;) {
        const uint32_t len = le(l->line + at + 4, 4);
        if (!memcmp(l->line + at, "fmt ", 4) && at + 24 <= n) {
            l->channels = (int)le(l->line + at + 10, 2);
            rate = le(l->line + at + 12, 4);
            l->bits = (int)le(l->line + at + 22, 2);
            if (le(l->line + at + 8, 2) != 1) return false;       /* not plain samples */
        } else if (!memcmp(l->line + at, "data", 4)) {
            l->data = (long)at + 8;
            l->data_n = (long)len;
            break;
        }
        at += 8 + len + (len & 1);
    }
    if (!l->data || !rate || l->channels < 1 || (l->bits != 16 && l->bits != 8)) return false;
    if (fseek(l->f, 0, SEEK_END) == 0) {                          /* a call cut short says more than it holds */
        const long end = ftell(l->f);
        if (l->data_n > end - l->data || l->data_n <= 0) l->data_n = end - l->data;
    }
    const double secs = (double)l->data_n / ((double)rate * l->channels * (l->bits / 8));
    snprintf(l->head, sizeof(l->head), secs < 60 ? "%.1f s  %lu Hz %s" : "%.0f s  %lu Hz %s", secs, (unsigned long)rate, l->channels > 1 ? "stereo" : "mono");
    l->waves = LOOK_WAVE_MAX;
    l->kind = LOOK_SOUND;
    return true;
}
static bool wav_step(look_t *l)
{
    const int unit = l->bits / 8 * l->channels;
    const long slice = l->data_n / l->waves / unit * unit;
    if (fseek(l->f, l->data + slice * l->waves_done, SEEK_SET) != 0) return false;
    const size_t n = fread(l->line, 1, slice > 0 && slice < 2048 ? (size_t)slice : 2048, l->f);
    int top = 0;
    if (l->bits == 16) for (size_t i = 0; i + 1 < n; i += 2) { const int v = abs((int16_t)le(l->line + i, 2)); if (v > top) top = v; }
    else for (size_t i = 0; i < n; i++) { const int v = abs((int)l->line[i] - 128) << 8; if (v > top) top = v; }
    l->wave[l->waves_done++] = top / 32768.0f;
    return l->waves_done < l->waves;
}

static bool bmp_begin(look_t *l, int room_w, int room_h)
{
    if (room_w < 16 || room_h < 16 || fread(l->line, 1, 54, l->f) != 54 || memcmp(l->line, "BM", 2)) return false;
    l->data = (long)le(l->line + 10, 4);
    l->src_w = (int32_t)le(l->line + 18, 4);
    const int32_t h = (int32_t)le(l->line + 22, 4);
    l->src_h = h < 0 ? -h : h;
    l->upright = h < 0;
    l->bpp = (int)le(l->line + 28, 2) / 8;
    l->rgb565 = l->bpp == 2 && le(l->line + 30, 4) == 3;
    if (l->src_w < 1 || l->src_h < 1 || l->src_w > 4096 || l->src_h > 4096 || l->bpp < 2 || l->bpp > 4) return false;
    l->stride = (l->src_w * l->bpp + 3) & ~3;
    /* as large as the room takes it, never larger than it is */
    l->pw = room_w < l->src_w ? room_w : l->src_w;
    l->ph = (int)((int64_t)l->pw * l->src_h / l->src_w);
    if (l->ph > room_h || l->ph > l->src_h) { l->ph = room_h < l->src_h ? room_h : l->src_h; l->pw = (int)((int64_t)l->ph * l->src_w / l->src_h); }
    if (l->pw < 1 || l->ph < 1) return false;
    l->px = ls_mem_plain(heap_caps_calloc((size_t)l->pw * l->ph, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!l->px) return false;
    snprintf(l->head, sizeof(l->head), "%d x %d", l->src_w, l->src_h);
    l->kind = LOOK_PICTURE;
    return true;
}
/* One row of the small picture. The source row is read in the pieces the
   row's pixels fall in, so a wide picture needs no buffer of its width. */
static bool bmp_step(look_t *l)
{
    const int y = l->rows_done, sy = (int)((int64_t)y * l->src_h / l->ph);
    const long row = l->data + (long)(l->upright ? sy : l->src_h - 1 - sy) * l->stride;
    long have = 0, have_n = 0;
    uint16_t *out = l->px + (size_t)y * l->pw;
    for (int x = 0; x < l->pw; x++) {
        const long at = (long)((int64_t)x * l->src_w / l->pw) * l->bpp;
        if (!x || at + l->bpp > have + have_n) {
            if (fseek(l->f, row + at, SEEK_SET) != 0) return false;
            have = at;
            have_n = (long)fread(l->line, 1, l->stride - at < (long)sizeof(l->line) ? (size_t)(l->stride - at) : sizeof(l->line), l->f);
            if (have_n < l->bpp) return false;
        }
        const uint8_t *p = l->line + (at - have);
        if (l->bpp == 2) {
            const uint16_t v = (uint16_t)le(p, 2);
            out[x] = l->rgb565 ? v : (uint16_t)((v & 0x7fe0) << 1 | (v & 0x1f));
        } else out[x] = (uint16_t)((p[2] >> 3) << 11 | (p[1] >> 2) << 5 | p[0] >> 3);
    }
    l->serial++;
    return ++l->rows_done < l->ph;
}

/* PNG and JPEG say their size up front; the picture itself is not drawn. */
static void other_picture(look_t *l)
{
    const uint8_t *p = (const uint8_t *)l->raw;
    if (l->raw_n >= 24 && !memcmp(p, "\x89PNG", 4)) {
        const unsigned w = p[16] << 24 | p[17] << 16 | p[18] << 8 | p[19], h = p[20] << 24 | p[21] << 16 | p[22] << 8 | p[23];
        snprintf(l->head, sizeof(l->head), "PNG %u x %u", w, h);
    } else if (l->raw_n >= 4 && p[0] == 0xff && p[1] == 0xd8)
        for (int i = 2; i + 9 < l->raw_n && p[i] == 0xff;) {
            if (p[i + 1] >= 0xc0 && p[i + 1] <= 0xc2) { snprintf(l->head, sizeof(l->head), "JPEG %d x %d", p[i + 7] << 8 | p[i + 8], p[i + 5] << 8 | p[i + 6]); break; }
            i += 2 + (p[i + 2] << 8 | p[i + 3]);
        }
}

static void stop(look_t *l)
{
    if (l->f) fclose(l->f);
    if (l->d) closedir(l->d);
    l->f = NULL;
    l->d = NULL;
}
void look_close(look_t *l)
{
    stop(l);
    heap_caps_free(l->px);
    l->px = NULL;
    l->kind = LOOK_NONE;
}

void look_open(look_t *l, const char *path, bool folder, uint32_t size, int room_w, int room_h)
{
    look_close(l);
    const uint32_t serial = l->serial + 1;
    memset(l, 0, sizeof(*l));
    l->serial = serial;
    if (folder) {
        l->d = opendir(path);
        snprintf(l->path, sizeof(l->path), "%s", path);
        l->kind = l->d ? LOOK_FOLDER : LOOK_UNREADABLE;
        return;
    }
    l->f = fopen(path, "rb");
    if (!l->f) { l->kind = LOOK_UNREADABLE; return; }
    const look_is_t is = look_is(path);
    const char *dot = strrchr(path, '.');
    if (dot && !strcasecmp(dot, ".sub")) {
        read_sub(l);
        if (l->pulses) { stop(l); return; }
        rewind(l->f);                                 /* a key file: its text says it best */
        l->raw_n = (int)fread(l->raw, 1, LOOK_RAW_MAX, l->f);
        l->kind = LOOK_TEXT;
        stop(l);
        return;
    }
    if (dot && !strcasecmp(dot, ".wav") && wav_begin(l)) return;
    if (dot && !strcasecmp(dot, ".bmp") && bmp_begin(l, room_w, room_h)) return;
    rewind(l->f);
    l->head[0] = 0;
    l->raw_n = (int)fread(l->raw, 1, LOOK_RAW_MAX, l->f);
    l->raw[l->raw_n] = 0;
    l->kind = is == LOOK_IS_TEXT ? LOOK_TEXT : LOOK_BYTES;
    if (is == LOOK_IS_PICTURE) other_picture(l);
    if (!size) snprintf(l->head, sizeof(l->head), "empty");
    stop(l);
}

bool look_step(look_t *l)
{
    bool more = false;
    if (l->d) {
        for (int i = 0; i < 24; i++) {
            const struct dirent *e = readdir(l->d);
            if (!e || l->dirs + l->files >= 2000) { more = false; break; }
            more = true;
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
#ifdef DT_DIR
            const bool dir = e->d_type == DT_DIR;
#else
            struct stat st;
            snprintf((char *)l->line, sizeof(l->line), "%s/%s", l->path, e->d_name);
            const bool dir = stat((char *)l->line, &st) == 0 && S_ISDIR(st.st_mode);
#endif
            if (dir) l->dirs++; else l->files++;
            const int n = (int)strlen(e->d_name);
            if (l->raw_n + n + 3 < LOOK_RAW_MAX) l->raw_n += snprintf(l->raw + l->raw_n, (size_t)(LOOK_RAW_MAX - l->raw_n), "%s%s\n", e->d_name, dir ? "/" : "");
        }
        snprintf(l->head, sizeof(l->head), "%d folder%s  %d file%s", l->dirs, l->dirs == 1 ? "" : "s", l->files, l->files == 1 ? "" : "s");
    } else if (l->f && l->kind == LOOK_SOUND) {
        for (int i = 0; i < 6 && (more = wav_step(l)); i++) { }
    } else if (l->f && l->kind == LOOK_PICTURE) {
        for (int i = 0; i < 12 && (more = bmp_step(l)); i++) { }
    }
    if (!more) stop(l);
    return more;
}
