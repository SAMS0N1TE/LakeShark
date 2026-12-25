/* lap_ndef: what is written comes back in words, foreign and broken messages are told apart. */
#include "../lib/lap_ndef.h"
#include <stdio.h>
#include <string.h>
static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static lap_ndef_t m;
int main(void)
{
    uint8_t b[400];
    int n = lap_ndef_text(b, sizeof(b), "Hello");
    OK(n == 12 && lap_ndef_read(&m, b, (size_t)n) == 1 && m.r[0].kind == LAP_NDEF_TEXT && !strcmp(m.r[0].text, "Hello") && m.r[0].head == 4 && m.r[0].len == 8);
    n = lap_ndef_link(b, sizeof(b), "https://www.example.org/a");
    OK(b[4] == 2 && lap_ndef_read(&m, b, (size_t)n) == 1 && m.r[0].kind == LAP_NDEF_LINK && !strcmp(m.r[0].text, "https://www.example.org/a"));
    n = lap_ndef_link(b, sizeof(b), "tel:5550100");
    OK(lap_ndef_read(&m, b, (size_t)n) == 1 && m.r[0].kind == LAP_NDEF_PHONE && !strcmp(m.r[0].text, "tel:5550100"));
    n = lap_ndef_wifi(b, sizeof(b), "ATTIC", "made up key");
    OK(n > 0 && n <= 141 && lap_ndef_read(&m, b, (size_t)n) == 1 && m.r[0].kind == LAP_NDEF_WIFI && !strcmp(m.r[0].text, "ATTIC") && !strcmp(m.r[0].more, "made up key"));
    OK(lap_ndef_wifi(b, 60, "ATTIC", "made up key") == 0 && lap_ndef_text(b, 8, "too long") == 0);
    /* a contact, long record with four length bytes, then an app */
    static const char v[] = "BEGIN:VCARD\r\nVERSION:3.0\r\nN:Example;Ann\r\nFN:Ann Example\r\nTEL;TYPE=cell:555 0100\r\nEMAIL:ann@example.org\r\nEND:VCARD\r\n";
    n = 0; b[n++] = 0x82; b[n++] = 10; b[n++] = 0; b[n++] = 0; b[n++] = 0; b[n++] = sizeof(v) - 1;
    memcpy(b + n, "text/vcard", 10); n += 10; memcpy(b + n, v, sizeof(v) - 1); n += sizeof(v) - 1;
    memcpy(b + n, "\x54\x0f\x0b" "android.com:pkg" "org.example", 29); n += 29;
    OK(lap_ndef_read(&m, b, (size_t)n) == 2 && !m.bad && m.r[0].kind == LAP_NDEF_CONTACT && !strcmp(m.r[0].text, "Ann Example") && !strcmp(m.r[0].more, "555 0100  ann@example.org"));
    OK(m.r[1].kind == LAP_NDEF_APP && !strcmp(m.r[1].text, "org.example") && m.r[1].at == n - 29);
    OK(lap_ndef_read(&m, b, (size_t)n - 5) == 1 && m.bad);             /* cut off */
    /* a poster: link and title inside one record */
    uint8_t in[80], out[100];
    int a = lap_ndef_text(in, sizeof(in), "The lake"); in[0] &= 0xBF;
    a += lap_ndef_link(in + a, sizeof(in) - (size_t)a, "http://example.org");
    out[0] = 0xD1; out[1] = 2; out[2] = (uint8_t)a; out[3] = 'S'; out[4] = 'p'; memcpy(out + 5, in, (size_t)a);
    OK(lap_ndef_read(&m, out, (size_t)a + 5) == 1 && m.r[0].kind == LAP_NDEF_LINK && !strcmp(m.r[0].text, "http://example.org") && !strcmp(m.r[0].more, "The lake"));
    /* any bytes at all: it must only not fall over */
    uint32_t x = 1;
    for (int k = 0; k < 200000; k++) {
        const size_t l = (x >> 8) % sizeof(b);
        for (size_t i = 0; i < l && i < 40; i++) { x = x * 1103515245u + 12345u; b[i] = (uint8_t)(x >> 16); }
        if (k & 1) b[0] = 0xD1, b[1] = 2, b[3] = 'S', b[4] = 'p';
        lap_ndef_read(&m, b, l);
        for (int i = 0; i < m.n; i++) if (memchr(m.r[i].text, 0, sizeof(m.r[i].text)) == NULL || memchr(m.r[i].more, 0, sizeof(m.r[i].more)) == NULL || m.r[i].at + m.r[i].head + m.r[i].len > (int)l) { OK(!"out of bounds"); k = 200000; }
    }
    OK(!strcmp(lap_ndef_card(0x0044, 0, 144), "NTAG213") && !strcmp(lap_ndef_card(4, 8, 0), "MIFARE Classic 1K") && !strcmp(lap_ndef_card(0x0344, 0x20, 0), "MIFARE DESFire"));
    if (!bad) puts("ndef ok");
    return bad;
}
