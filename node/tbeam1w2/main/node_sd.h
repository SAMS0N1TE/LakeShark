/* LakeShark Node: the SD card (exFAT or FAT32) on the radio's SPI bus.
 *
 * Every emitted line goes to a session log, /sd/node/NNNN.log; wardrive
 * lines with a GPS fix also go to a WiGLE CSV, /sd/node/NNNN_wigle.csv.
 * Lines wait in PSRAM and reach the card only while no radio job runs: the
 * card shares the radio's bus, and its clock would land in what the radio
 * hears. A job's lines are written when it stops. */
#pragma once
#include <stdbool.h>
#include <stddef.h>

enum { SD_NONE, SD_OFF, SD_LOGGING, SD_FAULT };
enum { SDF_SAVED = 2, SDF_WPT, SDF_TRACK, SDF_HEARD, SDF_NODES, SDF_PAGERS, SDF_METERS, SDF_WATCH, SDF_PAGER_LOG, SDF_N };
void sd_put(int kind, const char *line);
void sd_put_daily(int kind, const char *line);    /* row starts with YYYYMMDD, or 00000000 for unset UTC */
void sd_put_pager(const char *jsonl, size_t len);
void sd_info(unsigned *card_mb, unsigned *free_mb, unsigned *session, unsigned *queued);

void sd_init(void);          /* after the radio has set up its bus */
void sd_map_wake(void);
void sd_line(const char *s, unsigned n);   /* node_emit hands every line here */
int sd_state(void);          /* SD_NONE .. SD_FAULT */
bool sd_mounted(void);
void sd_cmd(int argc, char **argv);   /* console: sd [on|off|flush|ls dir|cat file [line]] */
