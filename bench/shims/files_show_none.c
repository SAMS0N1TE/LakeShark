/* LOCKER hands a file to FILES; this target has no FILES page. */
#include <stdbool.h>
bool ls_scr_files_show_path(const char *path, void (*done)(void)) { (void)done; return path && *path; }
