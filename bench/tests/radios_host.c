#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
void ls_radios_test_lock(void);
void ls_radios_test_unlock(void);
#undef portENTER_CRITICAL
#undef portEXIT_CRITICAL
#define portENTER_CRITICAL(mux) ls_radios_test_lock()
#define portEXIT_CRITICAL(mux) ls_radios_test_unlock()
#include "../../components/lakeshark/radio/ls_radios.c"
