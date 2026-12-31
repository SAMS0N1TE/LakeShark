#ifndef LS_NFC_SUITE_H
#define LS_NFC_SUITE_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { LS_CARD_UNREAD,LS_CARD_ACTIVE,LS_CARD_READ,LS_CARD_AUTH_FAILED,LS_CARD_ERROR,LS_CARD_NAK };
typedef struct {
 bool busy,identified,reading;uint8_t uid[10],uid_len,sak,sectors;
 uint16_t atqa,blocks,read_blocks,current;uint32_t attempts,auth_ok,errors,naks;
 uint8_t block_state[256],sector_keys[40];
 char status[96];
} ls_nfc_suite_status_t;
typedef struct {
 uint32_t kind,error;uint16_t len,capacity,atqa;uint8_t uid[10],uid_len,sak;bool writable;
} ls_nfc_tag_result_t;
bool ls_nfc_tag_open(void);
void ls_nfc_tag_close(void);
int ls_nfc_tag_read(ls_nfc_tag_result_t *out,void *ndef,size_t cap);
int ls_nfc_tag_write(const void *ndef,size_t len);
bool ls_nfc_suite_start(bool read);
void ls_nfc_suite_stop(void);
bool ls_nfc_suite_busy(void);
void ls_nfc_suite_snapshot(ls_nfc_suite_status_t *out);
bool ls_nfc_suite_block(unsigned block,uint8_t out[16],uint16_t *known);
bool ls_nfc_suite_key(bool key_b,const char *hex);
bool ls_nfc_suite_save(void);
bool ls_nfc_suite_sector_key(unsigned sector,bool key_b,const char *hex);
/* Called only by the MIX-RF SPI owner. Exchange uses LSB-first packed bits. */
typedef struct ls_nfc_suite_io {
 bool (*begin)(void);
 void (*end)(void);
 int (*exchange)(const uint8_t*,unsigned,uint8_t*,unsigned,unsigned*,bool);
 bool (*bytes)(const uint8_t *tx,uint8_t *rx,unsigned n); /* the wires themselves, up to 68 bytes */
} ls_nfc_suite_io_t;
ls_nfc_tag_result_t ls_nfc_tag_once(const ls_nfc_suite_io_t *io, uint8_t *data, size_t cap,
                                   const uint8_t *write_data, size_t len,
                                   const uint8_t *uid, unsigned uid_len, bool sdk);
void ls_nfc_suite_step(const ls_nfc_suite_io_t *io);
#ifdef __cplusplus
}
#endif
#endif
