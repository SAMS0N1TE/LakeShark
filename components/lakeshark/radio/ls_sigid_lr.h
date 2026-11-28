#ifndef LS_SIGID_LR_H
#define LS_SIGID_LR_H
#include "esp_err.h"
#include "sigid.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Synchronous, task context. Takes and returns its own mesh lease. */
esp_err_t ls_sigid_capture(uint32_t hz, unsigned ms, sigid_result_t *out);
/* 100..2000 ms. A miss leaves the ranking intact and returns ESP_ERR_NOT_FOUND. */
esp_err_t ls_sigid_confirm(sigid_result_t *out, unsigned ms);
int ls_sigid_command(int argc, char **argv);
#ifndef __cplusplus
#include <stdatomic.h>
esp_err_t ls_sigid_capture_cancelable(uint32_t hz, unsigned ms, sigid_result_t *out, const atomic_bool *cancel);
esp_err_t ls_sigid_console_start(uint64_t hz, unsigned ms);
void ls_sigid_print(const sigid_result_t *out, unsigned ms);
#endif
#ifdef __cplusplus
}
#endif
#endif
