#pragma once
#include <stdbool.h>
#include <stdint.h>

#define UI_W 128
#define UI_H 64
extern uint8_t ui_fb[UI_W * UI_H / 8];

enum { UI_LEFT, UI_RIGHT, UI_UP, UI_DOWN, UI_OK, UI_BACK, UI_MENU, UI_NEXT, UI_CFG, UI_STOP, UI_HOME, UI_MAIN, UI_SCREEN };
enum { PK_X, PK_B, PK_A, PK_Y, PK_ALT, PK_ALT_HOLD, PK_MENU, PK_MENU_HOLD, PK_OK_HOLD, PK_OK, PK_SU, PK_SD, PK_SL, PK_SR, PK_N };

void ui_run(const char *cmd);
bool ui_live(void);

void ui_init(uint32_t now_ms);
bool ui_need_frame(uint32_t now);
int ui_frame(uint32_t now_ms, bool quiet);
void ui_tick(uint32_t now_ms, bool radio_idle);
void ui_splash(const char *stage, int step, int steps, uint32_t now_ms);
void ui_key(int key, uint32_t now_ms);
void ui_phys(int pk, uint32_t now_ms);
bool ui_dismiss_toast(uint32_t now_ms);
void ui_note(const char *msg, uint32_t now_ms);
bool ui_screen(const char *name, uint32_t now_ms);
void ui_log(const char *line);
