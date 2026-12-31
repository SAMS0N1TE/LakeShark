/* Scripted session seam for the experiment UI/readout tests. */
#include "lorafam_module_fake.h"
#include "ls_experiments.h"
#include <string.h>
lr20xx_engine_t lf_engine;
unsigned lf_preset, lf_channel, lf_fec, lf_restarts;
int lf_result;
uint8_t lf_data[255];
lr20xx_engine_packet_t lf_packet;
esp_err_t lf_begin_error;
esp_err_t lr20xx_exp_begin(lr20xx_engine_t e,unsigned p,unsigned c,unsigned f)
{ lf_engine=e; lf_preset=p; lf_channel=c; lf_fec=f; return lf_begin_error; }
int lr20xx_exp_poll(uint8_t *buf,size_t n,lr20xx_engine_packet_t *out)
{ *out=lf_packet; if(lf_result>0 && (size_t)lf_result<=n) memcpy(buf,lf_data,lf_result); int r=lf_result; lf_result=0; return r; }
esp_err_t lr20xx_exp_end(void) { return ESP_OK; }
ls_lora_chip_t lf_chip = LS_LORA_CHIP_LR20XX;
ls_fsk_cfg_t lf_fsk;
int lf_fsk_ready, lf_fsk_ends;
uint8_t lf_fsk_data[255];
#ifndef LF_OWN_FITTED
ls_lora_chip_t ls_lora_fitted(void) { return lf_chip; }
#endif
esp_err_t ls_lora_fsk_begin(const ls_fsk_cfg_t *c) { lf_fsk = *c; return lf_begin_error; }
esp_err_t ls_lora_fsk_end(void) { lf_fsk_ends++; return ESP_OK; }
int ls_lora_fsk_poll(uint8_t *buf, size_t n, float *dbm)
{ if (!lf_fsk_ready || n < 255) return 0; lf_fsk_ready = 0; memcpy(buf, lf_fsk_data, 255); *dbm = -81.5f; return 255; }
const ls_experiment_t *ls_exp_running(void) { return NULL; }
void ls_exp_start(const ls_experiment_t *e) { (void)e; lf_restarts++; }
