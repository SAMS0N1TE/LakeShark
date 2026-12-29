/* API 2.16, lap_cell_*: permission, ownership, a search over made-up cells
 * (bench/shims/ls_lap_cell_sim.c) and the records an app gets. */
#include "ls_lap_api.h"
#include "../../components/lakeshark/apps/cell/cell_core.h"
#include "../../components/lakeshark/apps/cell/cell_book.h"
#include "../../app-sdk/lib/lap_cell_csv.h"
#include "ls_lap_cell.h"
#include "ls_lap_radio.h"
#include "ls_lap_sys.h"
#include "ls_lap_net.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32_t now = 1000;
static uint32_t ms(void) { return now; }
extern uint32_t (*ls_lap_api_host_clock)(void);
bool ls_lap_cell_sim_step(const char *c);
void ls_lap_cell_sim_rtl_broadcast(uint32_t hz, const cell_heard_t *heard);
static unsigned checks;
#define OK(x) do { assert(x); checks++; } while (0)

static void begin(const char *id, unsigned caps)
{
    ls_lap_api_begin(id, 1, 0);
    ls_lap_sys_begin();
    lap_app_t a = { .api_major = LAP_API_MAJOR, .api_minor = LAP_API_MINOR, .flags = (uint8_t)caps };
    snprintf(a.id, sizeof(a.id), "%s", id);
    ls_lap_radio_begin(&a);
    ls_lap_net_begin(false);
    ls_lap_api_callback(true);
}
static void end(void)
{
    ls_lap_api_callback(false);
    ls_lap_sys_end();
    ls_lap_sys_service();
    ls_lap_api_cleanup();
}
static void run(unsigned t)
{
    ls_lap_api_callback(false);
    for (unsigned i = 0; i < t; i += 50) { now += 50; ls_lap_cell_service(); }
    ls_lap_api_callback(true);
}

int main(void)
{
    ls_lap_api_host_clock = ms;
    static lap_cell_band_t band[32];
    static lap_cell_t cell[64];
    static lap_cell_level_t level[64];
    lap_cell_status_t st;
    char text[96];

    char line[192];
    lap_cell_t sample = { .nets = 2, .net = { {1, 1, 2}, {1, 2, 3} }, .flags = LAP_CELL_NAMED | LAP_CELL_POS,
                          .earfcn = UINT32_MAX, .level_tenths = INT16_MIN, .lat = 10.12345, .lon = -20.54321 };
    OK(lap_cell_csv_row(line, sizeof(line), NULL) && !strstr(line, "lat"));
    OK(lap_cell_csv_row(line, sizeof(line), &sample) && strstr(line, "001-01 001-002"));
    OK(!strstr(line, "10.12345") && !strstr(line, "-32768") && !strstr(line, "4294967295"));
    const size_t row_len = strlen(line);
    OK(lap_cell_csv_row(line, row_len + 1, &sample) == row_len && !strcmp(line + row_len - 2, "\r\n"));
    OK(!lap_cell_csv_row(line, row_len, &sample) && !line[0]);
    sample.flags = 0;
    OK(lap_cell_csv_row(line, sizeof(line), &sample) && !strstr(line, "001-01"));
    OK(!lap_cell_csv_row(line, 8, &sample) && !line[0]);
    sample.nets = LAP_CELL_NETS + 1;
    OK(!lap_cell_csv_row(line, sizeof(line), &sample));

    /* Outside a callback, and without the permission, there is nothing. */
    OK(lap_cell_start(LAP_CELL_ALL_BANDS, 0, 0) == LAP_RX_EINVAL && lap_cell_serial() == 0);
    lap_c6_tx_t wave={0};
    lap_c6_result_t result;
    OK(lap_c6_tx(&wave)==LAP_RX_EACCES);
    begin("txonly", LAP_CAP_RADIO_TX);
    wave.listen=1;
    OK(lap_c6_tx(&wave)==LAP_RX_EACCES);
    wave.listen=0;
    OK(lap_c6_tx(&wave)==LAP_RX_ENODEV);
    OK(lap_c6_result(&result)==LAP_RX_ENODEV);
    end();
    begin("nocap", 0);
    OK(lap_c6_tx(&wave)==LAP_RX_EACCES);
    OK(lap_c6_result(&result)==LAP_RX_EACCES);
    OK(lap_cell_start(LAP_CELL_ALL_BANDS, 0, 0) == LAP_RX_EACCES);
    OK(lap_cell_status(&st) == LAP_RX_EACCES);
    lap_cell_t *held = ls_lap_calloc(4, sizeof(*held));
    OK(lap_cells(held, 4, sizeof(*held), 0) == LAP_RX_EACCES && lap_cell_serial() == 0);
    lap_cell_band_t *b4 = ls_lap_calloc(4, sizeof(*b4));
    OK(lap_cell_bands(b4, 4) == 4 && b4[3].size == sizeof(*b4));        /* the band table is no secret */
    OK(!strcmp(lap_cell_operator(310, 410, 3), "AT&T") && !lap_cell_operator(1, 1, 2)[0]);
    ls_lap_free(held); ls_lap_free(b4);
    end();

    begin("cells", LAP_CAP_RADIO_RX);
    ls_lap_api_set_image(band, sizeof(band));
    const int bands = lap_cell_bands(band, 32);
    ls_lap_api_set_image(NULL, 0);
    int b12 = -1;
    for (int i = 0; i < bands; i++) { OK(band[i].index == i && band[i].high_hz > band[i].low_hz); if (band[i].band == 12) b12 = i; }
    OK(bands == 12 && band[11].band == 29 && band[11].first_earfcn == 9660 && b12 >= 0 && band[b12].first_earfcn == 5010);
    /* What it will not take. */
    OK(lap_cell_start(LAP_CELL_C6_LTE,0,0)==LAP_RX_ENODEV && lap_cell_start(LAP_CELL_C6_NR,0,0)==LAP_RX_ENODEV);
    OK(lap_cell_start(bands, 0, 0) == LAP_RX_ERANGE && lap_cell_start(-2, 0, 0) == LAP_RX_ERANGE);
    OK(lap_cell_start(0, 739050000, 0) == LAP_RX_ERANGE && lap_cell_start(0, 1981250000, 0) == LAP_RX_ERANGE);
    OK(lap_cell_start(0, 0, 8) == LAP_RX_EINVAL && lap_cell_status(NULL) == LAP_RX_EINVAL);
    ls_lap_cell_sim_step("cellrx=0");
    OK(lap_cell_start(b12, 0, 0) == LAP_RX_ENODEV);
    OK(lap_cell_status(&st) == 0 && !st.receiver && st.state == LAP_CELL_IDLE && strstr(st.text, "RTL-SDR"));
    ls_lap_cell_sim_step("cellrx=1");

    /* One band, once: it waits its turn, looks, and ends by itself. */
    const uint32_t before = lap_cell_serial();
    OK(lap_cell_start(b12, 0, 0) == LAP_RX_OPENING && ls_lap_cell_wanted());
    OK(lap_cell_status(&st) == 0 && st.size == sizeof(st) && st.mine && st.state == LAP_CELL_WAITING && st.band == -1);
    run(600);
    OK(lap_cell_status(&st) == 0 && st.state >= LAP_CELL_POWER && st.band == b12 && st.hz >= band[b12].low_hz && st.steps == 3);
    run(3000);
    OK(lap_cell_status(&st) == 0 && !st.mine && st.state == LAP_CELL_IDLE && st.ended == 0 && !ls_lap_cell_wanted());
    OK(lap_cell_serial() != before && st.serial == lap_cell_serial() && st.cells == 3 && st.named == 3);

    /* The records, strongest first, in the app's own spacing. */
    ls_lap_api_set_image(cell, sizeof(cell));
    int n = lap_cells(cell, 64, sizeof(cell[0]), LAP_CELLS_BY_LEVEL);
    OK(n == 3 && cell[0].size == sizeof(lap_cell_t) && cell[0].version == 1);
    for (int i = 1; i < n; i++) OK(cell[i - 1].level_tenths >= cell[i].level_tenths);
    const lap_cell_t *c = NULL;
    for (int i = 0; i < n; i++) if (cell[i].pci == 95) c = &cell[i];
    OK(c && c->hz == 740000000 && c->band == 12 && c->earfcn == 5120 && c->rb == 50 && c->ports == 4);
    OK((c->flags & (LAP_CELL_NAMED | LAP_CELL_POS | LAP_CELL_HIGH_RATE)) == (LAP_CELL_NAMED | LAP_CELL_POS | LAP_CELL_HIGH_RATE));
    OK(c->nets == 1 && c->net[0].mcc == 310 && c->net[0].mnc == 410 && c->net[0].mnc_digits == 3);
    OK(c->area == 4120 && c->cell_id == 17945873 && !strcmp(c->name, "AT&T") && c->age_s < 10);
    OK(fabs(c->lat - 40.3079) < 1e-6 && fabs(c->lon + 73.4544) < 1e-6 && c->first_unix && c->looks == 1);
    OK(lap_cells(cell, 1, sizeof(cell[0]), LAP_CELLS_BY_CHANNEL) == 1 && cell[0].hz == 732500000);
    OK(lap_cells(cell, 64, sizeof(cell[0]), LAP_CELLS_BY_LEVEL | LAP_CELLS_ONLY_CHECK) == 0);
    OK(lap_cells(cell, 64, sizeof(cell[0]) - 1, 0) == LAP_RX_EINVAL && lap_cells(cell, 0, sizeof(cell[0]), 0) == LAP_RX_EINVAL);
    OK(lap_cells(cell, 64, sizeof(cell[0]), 3) == LAP_RX_EINVAL && lap_cells(cell, 64, sizeof(cell[0]), 48) == LAP_RX_EINVAL);
    OK(lap_cells(NULL, 4, sizeof(cell[0]), 0) == LAP_RX_EINVAL);
    typedef struct { lap_cell_t c; uint32_t own; } wide_t;
    wide_t *w = ls_lap_calloc(3, sizeof(*w));
    w[1].own = 77;
    OK(lap_cells(&w[0].c, 3, sizeof(*w), 0) == 3 && w[1].own == 77 && w[2].c.size == sizeof(lap_cell_t));
    ls_lap_free(w);

    /* One channel, until told to stop: the levels pile up. */
    lap_cells(cell, 64, sizeof(cell[0]), LAP_CELLS_BY_LEVEL);
    uint32_t id = 0;
    for (int i = 0; i < 3; i++) if (cell[i].pci == 95) id = cell[i].id;
    OK(lap_cell_start(0, 740000000, 0) == LAP_RX_OPENING);
    run(8000);
    OK(lap_cell_status(&st) == 0 && st.mine && st.hz == 740000000 && st.band == b12);
    ls_lap_api_set_image(level, sizeof(level));
    n = lap_cell_levels(id, level, 64);
    OK(n >= 15 && level[0].age_s >= level[n - 1].age_s && level[n - 1].level_tenths < -500);
    OK(lap_cell_levels(id, level, 4) == 4 && lap_cell_levels(65535, level, 4) == 0 && lap_cell_levels(1u << 20, level, 4) == LAP_RX_EINVAL);
    /* Switching to the regional walk starts at its first wide row, B12. */
    cell_region_use(CELL_REGION_US);
    OK(lap_cell_start(LAP_CELL_ALL_BANDS, 0, 0) == LAP_RX_OPENING);
    run(900);
    OK(lap_cell_status(&st) == 0 && st.mine && st.band == b12);
    lap_cell_stop();
    run(1000);
    cell_region_use(CELL_REGION_ALL);
    /* Changing over: the running look lets go first. */
    OK(lap_cell_start(LAP_CELL_ALL_BANDS, 0, LAP_CELL_KEEP_GOING) == LAP_RX_OPENING);
    run(60000);
    OK(lap_cell_status(&st) == 0 && st.mine && st.cells == 8 && st.named == 7);       /* round and round */
    /* The dongle comes out: it says so and picks up again when it is back. */
    ls_lap_cell_sim_step("cellrx=0"); run(1000);
    OK(lap_cell_status(&st) == 0 && st.mine && st.ended == LAP_RX_ENODEV && !st.receiver && st.state == LAP_CELL_WAITING);
    ls_lap_cell_sim_step("cellrx=1"); run(4000);
    OK(lap_cell_status(&st) == 0 && st.state >= LAP_CELL_POWER);
    lap_cell_stop();
    run(1000);
    OK(lap_cell_status(&st) == 0 && !st.mine && st.state == LAP_CELL_IDLE && !ls_lap_cell_wanted());
    /* Check marks in words: none of these has one. */
    OK(lap_cell_check_text(id, LAP_CELL_CHECK_AREA, text, sizeof(text)) == 0 && !text[0]);
    OK(lap_cell_check_text(id, 3, text, sizeof(text)) == LAP_RX_EINVAL && lap_cell_check_text(id, 128, text, sizeof(text)) == LAP_RX_EINVAL);
    /* Closing the app takes its search along; the list stays for the next one. */
    OK(lap_cell_start(LAP_CELL_ALL_BANDS, 0, LAP_CELL_KEEP_GOING) == LAP_RX_OPENING);
    run(1000);
    end();
    OK(!ls_lap_cell_wanted());
    begin("next", LAP_CAP_RADIO_RX);
    OK(lap_cell_start(b12, 0, 0) == LAP_RX_OPENING);
    run(400);
    OK(lap_cell_status(&st) == 0 && st.mine && st.cells == 8);
    run(4000);
    OK(lap_cell_status(&st) == 0 && !st.mine && st.ended == 0);

    /* A carrier can enter the book on its MIB and gain names on a later look. */
    const uint32_t rtl_hz = 764500000;
    cell_heard_t rtl = { .pci = 41, .level10 = -822, .n_rb = 25, .ports = 2, .mib_sure = true };
    ls_lap_cell_sim_rtl_broadcast(rtl_hz, &rtl);
    ls_lap_api_set_image(cell, sizeof(cell));
    n = lap_cells(cell, 64, sizeof(cell[0]), LAP_CELLS_BY_LEVEL);
    c = NULL;
    for (int i = 0; i < n; i++) if (cell[i].hz == rtl_hz) c = &cell[i];
    OK(c && !(c->flags & LAP_CELL_NAMED) && !c->nets && !strcmp(c->name, "PCI 41"));
    const lte_sib1_t sib = { .plmns = 2, .plmn = {{310, 410, 3, false}, {1, 7, 2, false}}, .cell_id = 501, .tac = 42 };
    rtl.sib1 = &sib;
    ls_lap_cell_sim_rtl_broadcast(rtl_hz, &rtl);
    n = lap_cells(cell, 64, sizeof(cell[0]), LAP_CELLS_BY_LEVEL);
    c = NULL;
    for (int i = 0; i < n; i++) if (cell[i].hz == rtl_hz) c = &cell[i];
    OK(c && (c->flags & LAP_CELL_NAMED) && !(c->flags & LAP_CELL_HIGH_RATE) && !strcmp(c->name, "AT&T"));
    OK(c->nets == 2 && c->net[1].mcc == 1 && c->net[1].mnc == 7 && c->net[1].mnc_digits == 2);
    end();
    /* The C6 fixture stays opt-in, even in an app with permission. */
    static int16_t iq[2 * LAP_C6_PAIRS];
    lap_c6_plan_t plan = {.center_hz=2412000000u, .rate_hz=16000000, .steps=2, .step_hz=5000000};
    lap_c6_look_t look;
    begin("look", LAP_CAP_RADIO_RX);
    OK(lap_c6_start(&plan)==LAP_RX_ENODEV);
#ifdef _WIN32
    OK(_putenv_s("LAPSIM_C6", "fixture")==0);
#else
    OK(setenv("LAPSIM_C6", "fixture", 1)==0);
#endif
    OK(lap_c6_start(&plan)==0);
    OK(lap_c6_tx(&wave)==LAP_RX_EACCES);
    ls_lap_api_set_image(iq, sizeof(iq));
    OK(lap_c6_read(iq,LAP_C6_PAIRS-1,&look)==LAP_RX_EINVAL);
    OK(lap_c6_read(iq,LAP_C6_PAIRS,&look)==LAP_C6_PAIRS);
    OK(look.number==1 && look.center_hz==2412000000u && iq[0]==1024 && iq[3]==1024);
    OK(lap_c6_read(iq,LAP_C6_PAIRS,&look)==LAP_C6_PAIRS);
    OK(look.number==2 && look.center_hz==2417000000u);
    lap_c6_stop();
    OK(lap_c6_read(iq,LAP_C6_PAIRS,&look)==LAP_RX_EAGAIN);
    ls_lap_api_set_image(NULL, 0);
    end();
    begin("burst", LAP_CAP_RADIO_TX);
    OK(lap_c6_start(&plan)==LAP_RX_EACCES);
    OK(lap_c6_tx(&wave)==LAP_RX_EINVAL);
    wave=(lap_c6_tx_t){.channel=1,.steps=2,.repeats=2,.backoff_db=20,.dwell_us=1000};
    OK(lap_c6_tx(&wave)==0);
    OK(lap_c6_tx(&wave)==LAP_RX_EBUSY);
    OK(lap_c6_result(&result)==0);
    OK(lap_c6_result(&result)==1 && result.bursts==4 && result.off_us==34000);
    OK(lap_c6_tx(&wave)==0);
    lap_c6_stop();
    OK(lap_c6_result(&result)==LAP_RX_EAGAIN);
    end();
    printf("test_lap_cell: %u checks passed\n", checks);
    return 0;
}
