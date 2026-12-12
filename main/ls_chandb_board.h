#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void ls_chandb_board_start(void);
bool ls_chandb_board_ready(void);
void ls_chandb_board_p25(uint32_t hz, int nac, int wacn, int sysid, int rfss, int site);
void ls_chandb_board_dmr(uint32_t hz, unsigned cc, uint32_t tg);
bool ls_chandb_board_save(void);
void ls_chandb_board_tick(void);
int ls_chandb_command(int argc, char **argv);

#ifdef __cplusplus
}
#endif
