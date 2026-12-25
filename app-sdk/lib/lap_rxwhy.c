/* See lap_rxwhy.h. */
#include "lap_rxwhy.h"
#include <stdio.h>
#include <string.h>

static const char USE[] = "in use by ", WAIT[] = "waits for ";

/* The name in lap_radio_info_t.why. Older firmware has the owner's own word
   there, "fm" or "p25", and HOME writes them large. */
static bool named(const lap_radio_info_t *r, char *name, size_t n)
{
    const char *w = !strncmp(r->why, USE, sizeof(USE) - 1) ? r->why + sizeof(USE) - 1 : !strncmp(r->why, WAIT, sizeof(WAIT) - 1) ? r->why + sizeof(WAIT) - 1 : NULL;
    size_t i = 0;
    if (!w || !*w || !n) return false;
    for (; w[i] && i + 1 < n; i++) name[i] = w[i] >= 'a' && w[i] <= 'z' ? (char)(w[i] - 32) : w[i];
    name[i] = 0;
    return true;
}
static int all(lap_radio_info_t *r)
{
    const int n = lap_radio_list(r, LAP_RADIOS_MAX);
    return n > 0 ? n : 0;
}
bool lap_rx_holder(int radio, char *name, size_t n)
{
    lap_radio_info_t r[LAP_RADIOS_MAX];
    return radio >= 0 && radio < all(r) && named(&r[radio], name, n);
}
static bool iq(const lap_radio_info_t *r) { return r->present && (r->features & LAP_RXF_IQ); }
static const char *why(char *out, size_t n, int err, int radio, bool packets)
{
    lap_radio_info_t r[LAP_RADIOS_MAX];
    char the[24] = "the radio", who[20], a[80];
    const char *b = "", *c = "";                /* the way out, and a shorter one */
    const int nr = all(r);
    if (radio < 0 && !packets && (err == LAP_RX_EBUSY || err == LAP_RX_ENODEV)) {       /* none would do: is one held? */
        bool free = false;
        for (int i = nr - 1; i >= 0; i--) if (iq(&r[i])) { if (r[i].busy) radio = i; else free = true; }
        err = radio >= 0 || (free && err == LAP_RX_EBUSY) ? LAP_RX_EBUSY : free ? LAP_RX_EAGAIN : LAP_RX_ENODEV;     /* one that is free is there */
    }
    const lap_radio_info_t *me = radio >= 0 && radio < nr ? &r[radio] : NULL;
    const bool usb = me && (me->kind == LAP_RADIO_KIND_RTL || me->kind == LAP_RADIO_KIND_HACKRF);
    if (!n) return out;
    size_t room = n;
    const int cols = lap_cols();
    if (cols > 20 && (size_t)cols - 1 < room) room = (size_t)cols - 1;      /* a column free at each side */
    if (me) snprintf(the, sizeof(the), "the %.15s", me->name);
    switch (err) {
    case LAP_RX_EBUSY: {
        bool other = false;                     /* one that would do in its place */
        for (int i = 0; i < nr; i++) other |= i != radio && iq(&r[i]) && !r[i].busy && !r[i].why[0];
        if (me && (me->busy || !packets) && named(me, who, sizeof(who))) {
            if (me->busy) snprintf(a, sizeof(a), "%s is using %s.", who, the);
            else snprintf(a, sizeof(a), "%s is receiving.", who);          /* on another radio, and apps share one session */
            b = other ? " Stop it there, or pick another radio." : " Stop it there first."; c = " Stop it there.";
        } else {
            snprintf(a, sizeof(a), "Another app is using %s.", the);
            b = " RADIOS on the top bar shows it."; c = " See RADIOS.";
        }
        break;
    }
    case LAP_RX_EACCES: snprintf(a, sizeof(a), "This app may not use %s.", me ? the : "radios"); b = " Open it again and pick ALLOW."; break;
    case LAP_RX_EAGAIN: snprintf(a, sizeof(a), "%s is not ready yet.", the); b = " Try again in a moment."; break;
    case LAP_RX_ENODEV:
        if (!me) { snprintf(a, sizeof(a), "No radio."); b = " Fit the LR2021 or plug in an SDR."; }
        else { snprintf(a, sizeof(a), usb ? "%s is unplugged." : "%s does not answer.", the); b = usb ? " Plug it in again." : " Open the app again."; }
        break;
    case LAP_RX_EUNSUPPORTED: snprintf(a, sizeof(a), "%s cannot do this.", the); b = " Pick another radio."; break;
    case LAP_RX_ERANGE:
        if (me && me->max_hz) snprintf(a, sizeof(a), "%s works from %u to %u MHz.", the, (unsigned)(me->min_hz / 1000000u), (unsigned)(me->max_hz / 1000000u));
        else snprintf(a, sizeof(a), "%s does not go there.", the);
        b = " Tune inside that, or pick another radio.";
        break;
    case LAP_RX_EIO: snprintf(a, sizeof(a), "%s stopped answering.", the); b = usb ? " Unplug it and plug it in again." : " Open the app again."; break;
    case LAP_RX_ENOMEM: snprintf(a, sizeof(a), "The board is out of memory."); b = " Stop an app that runs in the background."; break;
    default: snprintf(a, sizeof(a), "%s did not take these settings.", the); break;
    }
    if (a[0] == 't') a[0] = 'T';
    const size_t la = strlen(a);
    snprintf(out, n, "%s%s", a, la + strlen(b) < room ? b : la + strlen(c) < room ? c : "");
    return out;
}
const char *lap_rx_why(char *out, size_t n, int err, int radio) { return why(out, n, err, radio, false); }
const char *lap_packet_why(char *out, size_t n, int err, int radio) { return why(out, n, err, radio, true); }
const char *lap_rx_lost(char *out, size_t n, const lap_rx_status_t *st)
{
    const double all = (double)st->delivered + (double)st->dropped, f = all > 0 ? (double)st->dropped / all : 0;
    if (!n) return out;
    out[0] = 0;
    if (st->dropped) snprintf(out, n, f < 0.01 ? "LOST <1%%" : "LOST %.0f%%", f * 100);
    return out;
}
