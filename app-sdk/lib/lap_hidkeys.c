#include "lap_hidkeys.h"
#include <string.h>

static const struct { const char *name; uint8_t use; } KEY[] = {      /* the first name of a key is the one it is shown by */
    {"ENTER", 40}, {"RETURN", 40}, {"ESC", 41}, {"ESCAPE", 41}, {"BACKSPACE", 42}, {"TAB", 43}, {"SPACE", 44}, {"CAPS", 57}, {"CAPSLOCK", 57},
    {"PRINT", 70}, {"PRTSC", 70}, {"PRINTSCREEN", 70}, {"SCROLL", 71}, {"PAUSE", 72}, {"INSERT", 73}, {"INS", 73}, {"HOME", 74}, {"PAGEUP", 75}, {"PGUP", 75},
    {"DELETE", 76}, {"DEL", 76}, {"END", 77}, {"PAGEDOWN", 78}, {"PGDN", 78}, {"RIGHT", 79}, {"LEFT", 80}, {"DOWN", 81}, {"UP", 82}, {"MENU", 101},
    {"MINUS", 45}, {"PLUS", 46}, {"F10", 67}, {"F11", 68}, {"F12", 69}};
static const struct { const char *name; uint8_t bit; } MOD[] = {
    {"CTRL", 1}, {"CONTROL", 1}, {"STRG", 1}, {"SHIFT", 2}, {"ALT", 4}, {"OPTION", 4}, {"WIN", 8}, {"CMD", 8}, {"COMMAND", 8}, {"SUPER", 8}, {"META", 8}, {"GUI", 8}, {"ALTGR", 64}};
/* usages 30 to 56 and their characters without and with SHIFT; 0 where the key has none */
static const char LOW[] = "1234567890\n\033\b\t -=[]\\\0;'`,./", HIGH[] = "!@#$%^&*()\0\0\0\0\0_+{}|\0:\"~<>?";

bool lap_hid_char(char c, uint8_t r[8]) {
    memset(r, 0, 8);
    if (c >= 'a' && c <= 'z') { r[2] = (uint8_t)(c - 'a' + 4); return true; }
    if (c >= 'A' && c <= 'Z') { r[0] = 2; r[2] = (uint8_t)(c - 'A' + 4); return true; }
    if (!c) return false;
    for (int i = 0; i < 27; i++) {
        if (LOW[i] == c) { r[2] = (uint8_t)(30 + i); return true; }
        if (HIGH[i] == c) { r[0] = 2; r[2] = (uint8_t)(30 + i); return true; }
    }
    return false;
}
static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
bool lap_hid_shortcut(const char *t, uint8_t r[8]) {
    char w[14], join[14] = "";
    uint8_t one[8];
    memset(r, 0, 8);
    while (*t) {
        int n = 0;
        while (*t == ' ' || ((*t == '+' || *t == '-') && t[1 + strspn(t + 1, " ")])) t++;      /* the last one is a key */
        if (!*t) break;
        if (*t == '+' || *t == '-') w[n++] = *t++;
        else while (*t && *t != '+' && *t != '-' && *t != ' ' && n < 13) w[n++] = up(*t++);
        w[n] = 0;
        if (n == 13) goto bad;
        bool ok = false;
        for (unsigned i = 0; i < sizeof(MOD) / sizeof(MOD[0]) && !ok; i++) if (!r[2] && !strcmp(w, MOD[i].name)) { r[0] |= MOD[i].bit; ok = true; }
        if (ok) continue;
        if (r[2]) goto bad;
        if (!strcmp(w, "PAGE") || !strcmp(w, "PRINT") || !strcmp(w, "CAPS")) {              /* "page down" */
            const char *q = t;
            while (*q == ' ') q++;
            if (up(*q) == 'D' || up(*q) == 'U' || up(*q) == 'S' || up(*q) == 'L') { strcpy(join, w); continue; }
        }
        if (join[0]) {
            if (strlen(join) + strlen(w) > 13) goto bad;
            memmove(w + strlen(join), w, strlen(w) + 1); memcpy(w, join, strlen(join)); join[0] = 0;
        }
        for (unsigned i = 0; i < sizeof(KEY) / sizeof(KEY[0]) && !ok; i++) if (!strcmp(w, KEY[i].name)) { r[2] = KEY[i].use; ok = true; }
        if (!ok && w[0] == 'F' && w[1] >= '1' && w[1] <= '9' && !w[2]) { r[2] = (uint8_t)(57 + w[1] - '0'); ok = true; }
        if (!ok && !w[1] && lap_hid_char(w[0] >= 'A' && w[0] <= 'Z' ? (char)(w[0] + 32) : w[0], one)) { r[0] |= one[0]; r[2] = one[2]; ok = true; }
        if (!ok) goto bad;
    }
    if (r[0] || r[2]) return true;
bad:
    memset(r, 0, 8);
    return false;
}
int lap_hid_name(const uint8_t r[8], char *out, size_t cap) {
    size_t n = 0;
    char one[3] = "", f[3] = "F1";
    const char *k = NULL;
    if (!cap) return 0;
    out[0] = 0;
#define ADD(s) do { const char *s_ = (s); if (n && n + 1 < cap) out[n++] = '+'; while (*s_ && n + 1 < cap) out[n++] = *s_++; out[n] = 0; } while (0)
    for (int b = 0; b < 8; b++) if (r[0] >> b & 1) ADD(b == 6 ? "ALTGR" : (b & 3) == 0 ? "CTRL" : (b & 3) == 1 ? "SHIFT" : (b & 3) == 2 ? "ALT" : "WIN");
    const uint8_t u = r[2];
    if (!u) return (int)n;
    for (unsigned i = 0; i < sizeof(KEY) / sizeof(KEY[0]) && !k; i++) if (KEY[i].use == u && u != 45 && u != 46) k = KEY[i].name;
    if (!k && u >= 4 && u <= 29) { one[0] = (char)('A' + u - 4); k = one; }
    if (!k && u >= 58 && u <= 66) { f[1] = (char)('1' + u - 58); k = f; }
    if (!k && u >= 30 && u <= 56 && LOW[u - 30]) { one[0] = LOW[u - 30]; k = one; }
    ADD(k ? k : "?");
#undef ADD
    return (int)n;
}
