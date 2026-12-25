/* P25 voice over the LAN: the decoded 8 kHz voice the speaker gets, also
   sent as UDP datagrams to one host (the BENCH RX bridge), whether or not
   the speaker is muted. Off until `p25 net <ip> <port>`.

   Datagram: "PV" u16 seq (LE), then up to 640 int16 LE samples at 8 kHz. */
#include "p25_net_voice.h"

#include "esp_attr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lwip/inet.h"
#include "lwip/sockets.h"

#define CHUNK 640

static volatile int s_fd = -1;
static struct sockaddr_in s_to;
static uint16_t s_seq;
static volatile uint32_t s_sent, s_fail;

/* A consumer in the same box: radio B's FM voice gateway (lrb_voice.c). */
static void (*volatile s_tap)(const int16_t *, int);
void p25_voice_set_tap(void (*tap)(const int16_t *pcm8k, int n)) { s_tap = tap; }

void p25_net_voice(const int16_t *pcm8k, int n)
{
    void (*const tap)(const int16_t *, int) = s_tap;
    if (tap && pcm8k && n > 0) tap(pcm8k, n);
    const int fd = s_fd;
    if (fd < 0 || !pcm8k || n <= 0) return;
    static EXT_RAM_BSS_ATTR uint8_t pkt[4 + CHUNK * 2];
    for (int at = 0; at < n; at += CHUNK) {
        const int k = n - at < CHUNK ? n - at : CHUNK;
        pkt[0] = 'P'; pkt[1] = 'V';
        pkt[2] = (uint8_t)s_seq; pkt[3] = (uint8_t)(s_seq >> 8);
        s_seq++;
        memcpy(pkt + 4, pcm8k + at, (size_t)k * 2);   /* the P4 is little endian */
        if (sendto(fd, pkt, 4 + (size_t)k * 2, MSG_DONTWAIT, (struct sockaddr *)&s_to, sizeof(s_to)) < 0) s_fail++;
        else s_sent++;
    }
}

static void net_off(void)
{
    const int fd = s_fd;
    s_fd = -1;
    if (fd >= 0) close(fd);
}

int p25_net_command(int argc, char **argv)
{
    if (argc == 1 && !strcmp(argv[0], "off")) {
        net_off();
        printf("p25 net: off\n");
        return 0;
    }
    if (argc == 2) {
        struct sockaddr_in to = { 0 };
        to.sin_family = AF_INET;
        const long port = strtol(argv[1], NULL, 10);
        if (port < 1 || port > 65535 || inet_pton(AF_INET, argv[0], &to.sin_addr) != 1) {
            printf("p25 net: usage: p25 net <ip> <port> | off\n");
            return 1;
        }
        to.sin_port = htons((uint16_t)port);
        net_off();
        const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (fd < 0) { printf("p25 net: no socket\n"); return 1; }
        s_to = to;
        s_sent = s_fail = 0;
        s_fd = fd;
        printf("p25 net: voice to %s:%ld\n", argv[0], port);
        return 0;
    }
    if (argc == 0) {
        if (s_fd < 0) printf("p25 net: off\n");
        else {
            char ip[16];
            inet_ntop(AF_INET, &s_to.sin_addr, ip, sizeof(ip));
            printf("p25 net: voice to %s:%u, %lu sent, %lu failed\n", ip, (unsigned)ntohs(s_to.sin_port),
                   (unsigned long)s_sent, (unsigned long)s_fail);
        }
        return 0;
    }
    printf("p25 net: usage: p25 net <ip> <port> | off\n");
    return 1;
}
