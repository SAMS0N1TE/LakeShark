/* Shortcuts and text as reports of a USB or Bluetooth keyboard, for
   lap_hid_device_send(h, report, 8) with LAP_HID_KEYBOARD.
       uint8_t r[8];
       if (lap_hid_shortcut("ctrl+shift+m", r)) lap_hid_device_send(h, r, 8);
       ...then eight zeros, or the key stays down.
   Characters are those of a US keyboard: a report names a key, not a letter,
   so a computer set to another layout makes something else of some of them. */
#ifndef LAP_HIDKEYS_H
#define LAP_HIDKEYS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* "ctrl+c", "win+l", "cmd+shift+4", "alt+f4", "f5", "page down", "win". Any
   case, + or - or spaces between; one key at the end, or modifiers alone.
   False when it does not know a word; r is zeroed then. */
bool lap_hid_shortcut(const char *text, uint8_t r[8]);
/* The report for one character; \n is ENTER, \t TAB. False when no US key has it. */
bool lap_hid_char(char c, uint8_t r[8]);
/* What a report presses, "CTRL+SHIFT+M". Its length. */
int lap_hid_name(const uint8_t r[8], char *out, size_t cap);
/* The first byte a computer writes to a keyboard (LAP_PERIPHERAL_WRITE). */
enum { LAP_HID_LED_NUM = 1, LAP_HID_LED_CAPS = 2, LAP_HID_LED_SCROLL = 4 };
#ifdef __cplusplus
}
#endif
#endif
