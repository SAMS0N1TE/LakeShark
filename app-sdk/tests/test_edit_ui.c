/* lap_edit over a small made-up screen: typing, the cursor by tap, the keyboard's
   layers, wrapping, the bar, what does not fit, reading only, one line. */
#include "lap_edit.c"
#include "ls_textbuf.c"
#include <stdio.h>
#include <stdarg.h>
enum { W = 40, H = 30 };
static char cell[H][W];
static int outside, bad;
#define OK(x) do { if (!(x)) { bad++; printf("line %d: %s\n", __LINE__, #x); } } while (0)
static void put(int x, int y, int c) { if (x < 0 || y < 0 || x >= W || y >= H) outside++; else cell[y][x] = c > 0 && c < 127 ? (char)c : '%'; }
void lap_put_cell(int x, int y, int16_t c, uint8_t a) { (void)a; put(x, y, (int)c); }
void lap_put_str(int x, int y, const char *s, uint8_t a) { (void)a; while (*s) put(x++, y, *s++); }
void lap_fill(int x, int y, int w, int h, int16_t c, uint8_t a) { (void)a; for (int r = 0; r < h; r++) for (int k = 0; k < w; k++) put(x + k, y + r, (int)c); }
void lap_hline(int x, int y, int n, int16_t c, uint8_t a) { lap_fill(x, y, n, 1, c, a); }
void lap_vline(int x, int y, int n, int16_t c, uint8_t a) { lap_fill(x, y, 1, n, c, a); }

static lap_edit_t e;
static char text[200];
static int frame(int h)
{
    memset(cell, ' ', sizeof(cell));
    const int k = lap_edit_keyboard_rows(&e, W, h);
    lap_edit_draw(&e, 0, 0, W, h - k, 7);
    lap_edit_keyboard(&e, 0, h - k, W, k);
    return k;
}
static bool tap_word(const char *word)          /* the key with that word on it */
{
    for (int y = e.ky; y < H; y++) for (int x = 0; x + (int)strlen(word) <= W; x++)
        if (!strncmp(&cell[y][x], word, strlen(word)) && (!x || cell[y][x - 1] == ' ')) return lap_edit_touch(&e, x, y);
    printf("no key %s\n", word); bad++;
    return false;
}
int main(void)
{
    lap_edit_init(&e, text, sizeof(text), "");
    OK(frame(H) >= 12 && frame(H) <= H - 6);
    tap_word("H"); OK(e.layer == LOWER);                    /* the first letter is a capital */
    frame(H); tap_word("i"); frame(H); tap_word("SPACE"); frame(H); tap_word("123"); frame(H); tap_word("7"); frame(H); tap_word("1/2"); frame(H); tap_word("[");
    frame(H); tap_word("ABC"); frame(H); tap_word("RET"); frame(H); tap_word("x"); frame(H); tap_word("DEL");
    OK(!strcmp(text, "Hi 7[\n") && e.buf.dirty);
    lap_edit_saved(&e); OK(!e.buf.dirty);
    frame(H); tap_word("shf"); frame(H); tap_word("Shf"); frame(H); tap_word("A"); frame(H); tap_word("B"); frame(H); tap_word("CAP"); frame(H); tap_word("c");
    OK(!strcmp(text, "Hi 7[\nABc"));

    OK(lap_edit_key(&e, LAP_KEY_CHAR, 'd') && !lap_edit_keyboard_rows(&e, W, H));       /* a real keyboard: the touch one leaves */
    frame(H); OK(!strncmp(cell[0], "Hi 7[", 5) && !strncmp(cell[1], "ABcd", 4));
    OK(lap_edit_touch(&e, 2, 0) && e.buf.cursor == 2 && lap_edit_keyboard_rows(&e, W, H));   /* and a tap calls it back */
    OK(lap_edit_type(&e, "there") && !strcmp(text, "Hithere 7[\nABcd"));
    OK(!lap_edit_key(&e, LAP_KEY_BACK, 0) && !lap_edit_key(&e, LAP_KEY_TAB, 0) && !lap_edit_key(&e, LAP_KEY_F2, 0));
    OK(!lap_edit_touch(&e, 2, H + 3));

    lap_edit_init(&e, text, 8, "1234567"); OK(!lap_edit_type(&e, "8") && e.full && !strcmp(text, "1234567"));
    OK(lap_edit_key(&e, LAP_KEY_BACKSPACE, 0) && !e.full && e.buf.len == 6);

    char many[180] = ""; for (int i = 0; i < 40; i++) sprintf(many + strlen(many), "%d\n", i);
    lap_edit_init(&e, text, sizeof(text), many); e.keyboard = false;
    OK(frame(10) == 0 && e.buf.scroll == 31 && cell[9][W - 1] == '#');
    OK(lap_edit_touch(&e, W - 1, 0) && !e.buf.scroll); frame(10); OK(cell[0][0] == '0' && cell[0][W - 1] == '#');
    lap_edit_key(&e, LAP_KEY_WHEEL_DOWN, 0); frame(10); OK(cell[0][0] == '3');
    lap_edit_key(&e, LAP_KEY_CHAR, 'z'); frame(10); OK(e.buf.scroll == 31);               /* back to the cursor */

    e.flags = LAP_EDIT_READ; lap_edit_init(&e, text, sizeof(text), text);
    OK(!lap_edit_key(&e, LAP_KEY_CHAR, 'q') && !lap_edit_type(&e, "q") && !lap_edit_keyboard_rows(&e, W, H));
    e.buf.cursor = 0; frame(10); OK(lap_edit_key(&e, LAP_KEY_DOWN, 0)); frame(10); OK(cell[0][0] == '1');
    e.flags = LAP_EDIT_ONE_LINE; lap_edit_init(&e, text, sizeof(text), "");
    OK(!lap_edit_key(&e, LAP_KEY_ENTER, 0) && !lap_edit_type(&e, "a\nb") && lap_edit_type(&e, "ab"));

    e.flags = 0; lap_edit_init(&e, text, sizeof(text), "one two three four five six seven eight nine ten");
    for (int h = 1; h <= H; h++) frame(h);                   /* no size draws outside */
    for (int w = 0; w < 6; w++) lap_edit_draw(&e, 0, 0, w, 3, 7);
    OK(!outside);
    printf("%d wrong, %d outside\n", bad, outside);
    return bad != 0;
}
