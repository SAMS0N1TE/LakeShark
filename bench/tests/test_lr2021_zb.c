/* LS_TEST_SOURCES: ls_lora_lr20xx.c with lr2021_zb.inc, against the LR2021 SPI fake.
   The 802.15.4 receiver from the chip's FIFO to the frames an app reads. */
#include <errno.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "ls_lora_lr20xx.c"
#include "lora_fakes.h"
#include "ls_test.h"

/* The receiver's task, one turn at a time: its wait ends the turn. */
static jmp_buf s_turn;
static void (*s_rx)(void *);
static BaseType_t zbt_task(void (*fn)(void *), TaskHandle_t *out)
{
    s_rx = fn;
    *out = (TaskHandle_t)1;
    return pdPASS;
}
static uint32_t zbt_wait(void) { longjmp(s_turn, 1); return 1; }
#undef xTaskCreateWithCaps
#undef ulTaskNotifyTake
#define xTaskCreateWithCaps(fn, name, stack, arg, prio, out, caps) zbt_task(fn, out)
#define ulTaskNotifyTake(clear, ticks) zbt_wait()
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif
/* No card: the writer never runs. */
bool ls_sdcard_mounted(void) { return false; }
#define uxQueueMessagesWaiting(queue) ((void)(queue), 0)
#ifdef __MINGW32__
/* Use the Windows CRT's flush for the included writer. */
#include <io.h>
#define fsync _commit
#endif
#include "lr2021_zb.inc"
#ifdef __MINGW32__
#undef fsync
#endif

static void turn(void)
{
    LS_CHECK(s_rx != NULL);
    if (s_rx && !setjmp(s_turn)) s_rx(NULL);
}

static void up(unsigned channel)
{
    fk_install(FK_LR);
    LS_EQ_INT(ls_lora_start(), ESP_OK);
    fk_install(FK_LR);
    LS_EQ_INT(ls_lora_start(), ESP_OK);
    LS_EQ_INT(lr20xx_zb_start(channel), ESP_OK);
}

static size_t seal(uint8_t *p, size_t len)
{
    uint16_t crc = 0;
    for (size_t i = 0; i < len; i++) crc = ls_154_crc(crc, p[i]);
    p[len] = (uint8_t)crc;
    p[len + 1] = (uint8_t)(crc >> 8);
    return len + 2;
}
static size_t data_frame(uint8_t *p, size_t body, uint8_t seq)
{
    const uint8_t head[9] = {0x61,0x88,seq, 0x62,0x1a, 0,0, 0x34,0x12};
    memcpy(p, head, 9);
    for (size_t i = 0; i < body; i++) p[9 + i] = (uint8_t)(0x55 + i * 7 + seq);
    return seal(p, 9 + body);
}
static size_t ack_frame(uint8_t *p, uint8_t seq)
{
    p[0] = 2; p[1] = 0; p[2] = seq;
    return seal(p, 3);
}

/* n more bytes in the FIFO; done > 0: a frame of that length is complete, heard
   at -rssi dBm. */
static void arrives(const uint8_t *p, size_t n, unsigned done, uint8_t rssi)
{
    memcpy(fk.fifo + fk.fifo_n, p, n);
    fk.fifo_n += (int)n;
    if (!done) return;
    const uint8_t st[8] = {(uint8_t)done, 0, (uint8_t)done, rssi, 0, 0, 88, 0};
    memcpy(fk.engine_status, st, 8);
    fk.irq = LR20XX_IRQ_RX_DONE;
}

LS_CASE(a_frame_its_ack_overtook_is_kept_with_the_ack)
{
    uint8_t p[256];
    lr20xx_zb_frame_t f;
    up(15);
    LS_EQ_UINT(fk.last_freq_hz, 2425000000u);
    const size_t n = data_frame(p, 60, 9), a = ack_frame(p + n, 9);
    arrives(p, n + a, (unsigned)a, 71);
    turn();
    LS_CHECK(lr20xx_zb_read(&f) && f.length == n && f.fcs_ok && !memcmp(f.psdu, p, n) && f.channel == 15);
    LS_CHECK(!f.rssi_half_dbm && !f.lqi_quarter_db);        /* the level is the ACK's */
    LS_CHECK(lr20xx_zb_read(&f) && f.length == a && f.fcs_ok && f.rssi_half_dbm == -142 && f.lqi_quarter_db == 88);
    LS_CHECK(!lr20xx_zb_read(&f));
    LS_CHECK(zb.split == 1 && !zb.errors && fk.mode == LR20XX_MODE_RX);

    /* one alone, good or damaged, as before */
    const size_t m = data_frame(p, 20, 10);
    arrives(p, m, (unsigned)m, 60);
    turn();
    LS_CHECK(lr20xx_zb_read(&f) && f.length == m && f.fcs_ok && f.rssi_half_dbm == -120);
    p[12] ^= 1;
    arrives(p, m, (unsigned)m, 60);
    turn();
    LS_CHECK(lr20xx_zb_read(&f) && f.length == m && !f.fcs_ok && !lr20xx_zb_read(&f));
    LS_CHECK(zb.split == 1 && !zb.errors);
    LS_EQ_INT(lr20xx_zb_stop(), ESP_OK);
    LS_EQ_INT(fk.violations, 0);
}

LS_CASE(a_frame_read_in_two_halves_is_joined)
{
    uint8_t p[256];
    lr20xx_zb_frame_t f;
    up(11);
    const size_t n = data_frame(p, 30, 1), m = data_frame(p + n, 40, 2);
    arrives(p, n + 17, (unsigned)n, 50);                    /* the second has only begun */
    turn();
    LS_CHECK(lr20xx_zb_read(&f) && f.length == n && f.rssi_half_dbm == -100 && !lr20xx_zb_read(&f));
    arrives(p + n + 17, m - 17, (unsigned)m, 65);
    turn();
    LS_CHECK(lr20xx_zb_read(&f) && f.length == m && f.fcs_ok && !memcmp(f.psdu, p + n, m) && f.rssi_half_dbm == -130);
    LS_CHECK(!zb.errors);
    /* its bytes went with the frame before: nothing left, and nothing wrong */
    fk.irq = LR20XX_IRQ_RX_DONE;
    turn();
    LS_CHECK(!lr20xx_zb_read(&f) && !zb.errors && fk.mode == LR20XX_MODE_RX);
    /* a hop forgets a beginning whose end will never come */
    arrives(p, n + 17, (unsigned)n, 50);
    turn();
    LS_CHECK(lr20xx_zb_read(&f));
    LS_EQ_INT(lr20xx_zb_hop(20), ESP_OK);
    LS_EQ_INT(fk.fifo_n, 0);
    arrives(p, n, (unsigned)n, 50);
    turn();
    LS_CHECK(lr20xx_zb_read(&f) && f.length == n && f.fcs_ok && f.channel == 20 && !lr20xx_zb_read(&f) && !zb.errors);
    LS_EQ_INT(lr20xx_zb_stop(), ESP_OK);
}

LS_CASE(bytes_of_no_frame_are_one_error_and_reception_goes_on)
{
    uint8_t p[256];
    lr20xx_zb_frame_t f;
    up(26);
    const size_t n = data_frame(p, 30, 1), m = data_frame(p + n, 40, 2);
    p[5] ^= 4;
    arrives(p, n + m, (unsigned)m, 50);
    turn();
    LS_CHECK(lr20xx_zb_read(&f) && f.length == m && f.fcs_ok && f.rssi_half_dbm == -100 && !lr20xx_zb_read(&f));
    LS_EQ_UINT(zb.errors, 1);
    memset(p, 0x5a, sizeof(p));
    arrives(p, 200, 50, 50);
    turn();
    LS_CHECK(!lr20xx_zb_read(&f));
    LS_EQ_UINT(zb.errors, 2);
    arrives(p, 256, 50, 50);
    turn();
    const size_t k = data_frame(p, 10, 3);
    arrives(p, k, (unsigned)k, 50);
    turn();
    LS_CHECK(lr20xx_zb_read(&f) && f.length == k && f.fcs_ok);
    LS_EQ_INT(lr20xx_zb_stop(), ESP_OK);
}

LS_CASE(a_receiver_started_again_forgets_the_half_it_had)
{
    uint8_t p[256];
    lr20xx_zb_frame_t f;
    up(15);
    const size_t n = data_frame(p, 30, 1), a = ack_frame(p + n, 1);
    for (int how = 0; how < 2; how++) {
        arrives(p, n + 3, (unsigned)n, 50);
        turn();
        LS_CHECK(lr20xx_zb_read(&f) && f.length == n && zb_kept == 3);
        if (how) s_exp_reset = true;            /* the chip had reset */
        else fk.mode = LR20XX_MODE_STBY_XOSC;   /* it had left receive */
        turn();
        LS_CHECK(!lr20xx_zb_read(&f) && fk.mode == LR20XX_MODE_RX && !fk.fifo_n);
        LS_EQ_UINT(zb_kept, 0);
        arrives(p, n + a, (unsigned)a, 50);     /* both, though the first is not the newest */
        turn();
        LS_CHECK(lr20xx_zb_read(&f) && f.length == n && f.fcs_ok);
        LS_CHECK(lr20xx_zb_read(&f) && f.length == a && f.fcs_ok && !lr20xx_zb_read(&f));
        LS_EQ_UINT(zb.errors, 0);
    }
    LS_EQ_INT(lr20xx_zb_stop(), ESP_OK);
}

LS_CASE(a_broken_length_costs_one_read)
{
    uint8_t p[256];
    lr20xx_zb_frame_t f;
    up(15);
    const size_t n = data_frame(p, 30, 1);
    static const uint8_t BAD[] = {0, 1, 128, 255};
    for (unsigned i = 0; i < sizeof BAD; i++) {
        arrives(p, n, BAD[i] ? BAD[i] : 200, 50);
        if (!BAD[i]) fk.engine_status[0] = fk.engine_status[2] = 0;
        turn();
        LS_CHECK(!lr20xx_zb_read(&f) && !fk.fifo_n && fk.mode == LR20XX_MODE_RX);
        LS_EQ_UINT(zb.errors, i + 1);
        arrives(p, n, (unsigned)n, 50);
        turn();
        LS_CHECK(lr20xx_zb_read(&f) && f.length == n && f.fcs_ok && !lr20xx_zb_read(&f));
    }
    LS_EQ_INT(lr20xx_zb_stop(), ESP_OK);
}
