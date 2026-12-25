#include "lap_hidkeys.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static void is(const char *t, int mod, int use, const char *name) {
    uint8_t r[8];
    char b[40];
    if (!lap_hid_shortcut(t, r) || r[0] != mod || r[2] != use) { printf("%s: %d %d\n", t, r[0], r[2]); assert(0); }
    lap_hid_name(r, b, sizeof(b));
    if (strcmp(b, name)) { printf("%s: %s\n", t, b); assert(0); }
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    is("ctrl+c", 1, 6, "CTRL+C"); is("Ctrl + Shift + Esc", 3, 41, "CTRL+SHIFT+ESC"); is("win-l", 8, 15, "WIN+L"); is("cmd+shift+4", 10, 33, "SHIFT+WIN+4");
    is("alt f4", 4, 61, "ALT+F4"); is("f12", 0, 69, "F12"); is("page down", 0, 78, "PAGEDOWN"); is("print screen", 0, 70, "PRINT"); is("caps lock", 0, 57, "CAPS");
    is("win", 8, 0, "WIN"); is("ctrl++", 3, 46, "CTRL+SHIFT+="); is("ctrl+-", 1, 45, "CTRL+-"); is("ctrl+plus", 1, 46, "CTRL+="); is("right", 0, 79, "RIGHT"); is("ctrl+/", 1, 56, "CTRL+/"); is("space", 0, 44, "SPACE");
    uint8_t r[8];
    char small[6];
    assert(!lap_hid_shortcut("ctrl+nonsense", r) && !r[0]);
    assert(!lap_hid_shortcut("a+b", r) && !lap_hid_shortcut("", r) && !lap_hid_shortcut("+", r) == 0);
    assert(!lap_hid_shortcut("averyveryverylongword", r));
    for (int c = 32; c < 127; c++) assert(lap_hid_char((char)c, r) && r[2] >= 4 && r[2] <= 56 && (r[0] & ~2) == 0);
    assert(lap_hid_char('A', r) && r[0] == 2 && r[2] == 4 && lap_hid_char('@', r) && r[0] == 2 && r[2] == 31 && lap_hid_char('\n', r) && r[2] == 40);
    assert(!lap_hid_char('\0', r) && !lap_hid_char((char)0xe4, r));
    lap_hid_shortcut("ctrl+shift+backspace", r);
    assert(lap_hid_name(r, small, sizeof(small)) == 5 && !strcmp(small, "CTRL+"));
    puts("ok");
    return 0;
}
