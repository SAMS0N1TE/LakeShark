/* SETTINGS > BUTTONS: a change is a draft until OK. The keys keep doing what
 * they did while the page is open, nothing is saved, and leaving the page
 * without OK drops the draft. Built with the UI sources and ui_host.c's
 * stubs (its main renamed), by run_keymap_test.py. */
#include "node.h"
#include "node_cfg.h"
#include "node_ui.h"
#include "node_ui_int.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c, msg) do { if(!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); fails++; } } while(0)

static uint32_t T = 3600000u;
static void key(int k) { ui_key(k, T); T += 50; }

/* the A row's value as the page shows it */
static const char *row_val(int row)
{
    static crow_t r[CROWS_MAX];
    memset(r, 0, sizeof(r));
    const int n = cfgpage_rows(CP_KEYS, r);
    return row < n ? r[row].val : "";
}
static bool row_pending(int row)
{
    crow_t r[CROWS_MAX];
    memset(r, 0, sizeof(r));
    const int n = cfgpage_rows(CP_KEYS, r);
    return row < n && r[row].pending;
}

int main(void)
{
    memset(&V, 0, sizeof(V));
    cfg_load();
    cfg_flush();
    uint8_t was[CFG_KEYS];
    memcpy(was, CFG.keymap, sizeof(was));
    char shown[16];

    /* to the A row (X, B, A, ...) and step its function once */
    ui_go_cfg(CP_KEYS, T);
    key(UI_DOWN);
    key(UI_DOWN);
    snprintf(shown, sizeof(shown), "%s", row_val(KM_A));
    key(UI_RIGHT);
    CHECK(!memcmp(CFG.keymap, was, sizeof(was)), "a step on the A row changed the live keymap");
    CHECK(!cfg_dirty(), "a step on the A row marked the settings to save");
    CHECK(strcmp(row_val(KM_A), shown) != 0, "the A row does not show the new function");
    CHECK(row_pending(KM_A), "the A row is not marked pending");

    /* leaving without OK drops it */
    key(UI_BACK);
    CHECK(!memcmp(CFG.keymap, was, sizeof(was)), "leaving the page kept the draft");
    ui_go_cfg(CP_KEYS, T);
    CHECK(!strcmp(row_val(KM_A), shown), "the draft came back after leaving");
    CHECK(!row_pending(KM_A), "the A row is still pending after leaving");
    cfg_flush();

    /* step it again and OK: now it is set and saved */
    key(UI_RIGHT);
    key(UI_OK);
    CHECK(CFG.keymap[KM_A] == (was[KM_A] + 1) % KF_N, "OK did not set the A row's function");
    for(int i = 0; i < CFG_KEYS; i++) if(i != KM_A) CHECK(CFG.keymap[i] == was[i], "OK changed another key");
    CHECK(cfg_dirty(), "OK did not mark the settings to save");
    CHECK(!row_pending(KM_A), "the A row is still pending after OK");

    T += 1000;
    ui_show_mode(MD_METERS, T);
    const int meter_mode = ui_level();
    ui_note("JOB STOPPED", T);
    ui_frame(T, true);
    CHECK(!ui_need_frame(T + 799), "toast expired too early");
    CHECK(ui_need_frame(T + 800), "RF HOLD did not request a frame at toast expiry");
    key(UI_BACK);
    CHECK(ui_level() == meter_mode, "BACK navigated through the stop toast");
    key(UI_BACK);
    CHECK(ui_level() != meter_mode, "next BACK did not navigate");

    T += 1000;
    ui_show_mode(MD_METERS, T);
    ui_note("SAVED TO SD", T);
    T += 800;
    key(UI_BACK);
    CHECK(ui_level() != meter_mode, "an expired toast swallowed BACK");

    printf(fails ? "keymap_test: %d failed\n" : "keymap_test: ok\n", fails);
    return fails ? 1 : 0;
}
