/* Transition state for READ and READ RAW landing on a capture card. */
#ifndef SUBGHZ_CARD_H
#define SUBGHZ_CARD_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t seen, capture;
    bool waiting, info;
} subghz_card_t;

static inline void subghz_card_arm(subghz_card_t *card,uint32_t heard)
{
    card->seen=heard;
    card->waiting=true;
}

static inline void subghz_card_open(subghz_card_t *card,uint32_t id)
{
    card->capture=id;
    card->info=false;
    card->waiting=false;
}

static inline bool subghz_card_arrived(subghz_card_t *card,uint32_t heard,uint32_t id)
{
    if (!card->waiting || heard==card->seen || !id) return false;
    subghz_card_open(card,id);
    return true;
}
#endif
