/* LakeShark Node apps: small text files in /apps on the SD card.
 *
 *   # FOBS.nap
 *   name FOBS
 *   info key fobs and garage remotes
 *   row 433.92 = census 433.92
 *   row HUNT   = census 433.92; wait 30; census 315; wait 30; loop
 *
 * Each row is a menu entry; its steps are node commands (watch, survey,
 * census, wd on, note, screen, stop ...) plus wait N (seconds), loop (back to
 * the first step) and end. One row runs at a time. A command from a person
 * (a key, the console, the P4) that starts or stops a job ends the row.
 * Install: copy the file to /apps on the card, or `app put NAME` then the
 * lines then a single "." (nap_put.py does that over USB). See APPS.md. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define APP_NAME_MAX 16
#define APP_ROWS_MAX 8

void apps_load(void);              /* (re)read /apps; the SD writer calls it after a mount */
int apps_count(void);
const char *apps_name(int i);
const char *apps_info(int i);
bool apps_native(int i);              /* an .elf app (SDK.md): OK opens it */
int apps_find_native(const char *file);   /* /apps/FILE.elf in the list, or -1 */
int apps_rows(int i);
const char *apps_row(int i, int r);   /* a row's label */
int apps_running(void);               /* the app running a row, or -1 */
int apps_running_row(void);
const char *apps_doing(void);         /* "WAIT 12", or the last command sent */

/* node_main.c hooks */
bool apps_capture(const char *line);  /* true: the line was taken by `app put` */
void apps_user_cmd(const char *cmd);  /* a command a person sent: a job command ends a running row */
void apps_cmd(int argc, char **argv, const char *line);
void apps_init(void);
