#ifndef CALL_ARCHIVE_H
#define CALL_ARCHIVE_H
#include "call_store.h"
typedef enum { CALL_P25, CALL_FM, CALL_P25_P2, CALL_DMR, CALL_INPUTS } call_input_t;
/* Appended, never reordered: the stored keys are "opt<index>". */
typedef enum { CALL_OPT_P25, CALL_OPT_FM, CALL_OPT_MIN_MS, CALL_OPT_DAYS,
               CALL_OPT_FILTER, CALL_OPT_UTC_QUARTERS, CALL_OPT_DMR,
               /* Keep a DMR call the Basic Privacy key descrambled. Off by
                  default: the standing promise is that a call flagged
                  encrypted is never written, and only an operator who set a
                  key and heard speech come out can say this one is not. */
               CALL_OPT_DMR_BP,
               CALL_OPTIONS } call_option_t;
typedef struct {
    uint64_t total, free, archive;
    bool valid, paused;
} call_archive_storage_t;
void call_archive_storage(call_archive_storage_t *out);
/* SD worker only; host tests supply the card query. */
bool call_archive_card_space(uint64_t *total, uint64_t *free);
void call_archive_init(void);
bool call_archive_ready(void);
/* Read stored/default FM policy without starting the archive/retention worker.
 * False means the safe NVS read failed; it never means recording is disabled. */
bool call_archive_fm_saved_option(bool *enabled);
/* Decoder-owned entry points: no filesystem access or waiting. */
void call_archive_audio(call_input_t input, uint32_t hz, uint32_t tg,
                        uint32_t source, bool clear, const int16_t *pcm, unsigned n);
/* How the audio that follows was come by, for the metadata of recordings
 * opened from here on: true once a key had to be applied to it. Read when a
 * recording opens, so a decoder sets it before the audio of a call, and it
 * stays what it was set to until that decoder says otherwise. */
void call_archive_descrambled(call_input_t input, bool on);
void call_archive_gate(call_input_t input, uint32_t hz, bool open);
void call_archive_end(call_input_t input, bool discard);
int call_archive_option(call_option_t option);
void call_archive_set_option(call_option_t option, int value);
const char *call_archive_talkgroups(void);
bool call_archive_set_talkgroups(const char *text);
void call_archive_refresh(void);
int call_archive_count(void);
bool call_archive_entry(int index, call_entry_t *entry);
bool call_archive_protect(const char *path,bool protect);
bool call_archive_delete(const char *path);
bool call_archive_busy(void);
unsigned call_archive_peak(void);
unsigned call_archive_drops(void);
unsigned call_archive_errors(void);
#ifdef CALL_ARCHIVE_HOST_TEST
void call_archive_test_load_options(bool (*read)(void *, int, int32_t *), void *context);
bool call_archive_test_pump(const char *root);
unsigned call_archive_test_wakes(void);
#endif
#endif
