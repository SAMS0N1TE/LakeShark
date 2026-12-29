
#ifndef FM_APP_H
#define FM_APP_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int fm_app_register(void);
void lakeshark_fm_tune_transient(uint32_t hz);

#ifdef __cplusplus
}
#endif

#endif
