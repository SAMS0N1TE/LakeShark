#include "rtltcp_server.h"

#include <stdio.h>
#include <string.h>

static rtltcp_status_t st = { .port = 1234, .hz = 433920000u };

void lssim_rtltcp_seed(const char *mode)
{
    memset(&st, 0, sizeof(st));
    st.port = 1234;
    st.hz = 433920000u;
    st.rtl_present = true;
    snprintf(st.ip, sizeof(st.ip), "192.168.1.57");
    if (!mode || !strcmp(mode, "off")) return;
    st.on = true;
    st.listening = true;
    if (!strcmp(mode, "listen")) return;
    st.client = true;
    st.streaming = true;
    snprintf(st.peer, sizeof(st.peer), "192.168.1.20");
    st.seconds = 74;
    st.commands = 9;
    st.sent_bytes = 148000000ull;
    st.rate_hz = 1024000u;
    st.bytes_per_s = 1950000u;
    if (!strcmp(mode, "rtl")) {
        st.rtl = true;
        st.hz = 98500000u;
        st.rate_hz = 2048000u;
        st.bytes_per_s = 3900000u;
        st.gain_manual = true;
        st.gain_tenths = 296;
    }
    if (!strcmp(mode, "drops")) {
        st.dropped_bytes = 81920u;
        st.gaps = 3;
        st.refused_clients = 2;
        st.refused_commands = 1;
        snprintf(st.note, sizeof(st.note), "98500000 Hz is outside the LR2021 range");
    }
}

bool rtltcp_start(uint16_t port, bool rtl, char *why, size_t why_len)
{
    if (port) st.port = port;
    st.on = true;
    st.listening = true;
    st.rtl = rtl;
    (void)why;
    (void)why_len;
    return true;
}

void rtltcp_stop(void)
{
    st.on = st.listening = st.client = st.streaming = false;
}

bool ls_rtltcp_running(void)
{
    return st.on;
}

bool rtltcp_set_source(bool rtl)
{
    if (st.client) return false;
    st.rtl = rtl;
    return true;
}

bool rtltcp_set_port(uint16_t port)
{
    if (st.on || !port) return false;
    st.port = port;
    return true;
}

void rtltcp_get_status(rtltcp_status_t *out)
{
    *out = st;
}
