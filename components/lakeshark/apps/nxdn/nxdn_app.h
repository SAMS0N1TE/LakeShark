#ifndef LS_NXDN_APP_H
#define LS_NXDN_APP_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void nxdn_samples(const int16_t *samples, int count);
void nxdn_app_seen(void);
bool nxdn_app_listening(void);
bool nxdn_app_voice(void);
void nxdn_app_set_voice(bool on);
void ls_chandb_board_nxdn(unsigned ran, uint32_t tg);

#ifdef __cplusplus
}
#endif

#endif
