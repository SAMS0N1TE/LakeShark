#include "../../../app-sdk/include/lakeshark_app.h"
#include "ls_inbox.h"
#include "ls_nodes.h"

#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(lap_msg_t) == 288, "lap_msg_t is app ABI");
_Static_assert(sizeof(lap_msg_out_t) == 240, "lap_msg_out_t is app ABI");
_Static_assert((int)LAP_MSG_WAITING == (int)LS_INBOX_WAITING && (int)LAP_MSG_FAILED == (int)LS_INBOX_FAILED, "states match");

static bool app_net(uint8_t net) { return net == LAP_NET_MESHTASTIC || net == LAP_NET_LORAWAN; }

int lap_msg_put(const lap_msg_t *in)
{
    if (!in || in->size < sizeof(lap_msg_t) || in->version != 1 || !app_net(in->net) || !in->id || !in->text[0] ||
        in->state > LAP_MSG_FAILED)
        return LAP_RX_EINVAL;
    ls_inbox_msg_t m;
    memset(&m, 0, sizeof(m));
    m.net = in->net;
    m.id = (in->id & 0x7FFFFFFFu) ? (in->id & 0x7FFFFFFFu) : 1u;
    m.unix = in->unix;
    m.peer = (in->flags & LAP_MSG_DM) ? in->peer : 0;
    m.from = in->from;
    m.rssi_tenths = in->rssi_tenths;
    m.snr_tenths = in->snr_tenths;
    m.chan = in->chan;
    m.state = in->state;
    m.hops = in->hops;
    m.lang = in->lang;
    if (in->flags & LAP_MSG_DM) m.flags |= LS_INBOX_DM;
    if (in->flags & LAP_MSG_MINE) m.flags |= LS_INBOX_MINE;
    if (in->flags & LAP_MSG_READ) m.flags |= LS_INBOX_SEEN;
    memcpy(m.name, in->name, sizeof(m.name) - 1);
    memcpy(m.chan_name, in->chan_name, sizeof(m.chan_name) - 1);
    memcpy(m.text, in->text, sizeof(m.text) - 1);
    return ls_inbox_put(&m) ? 0 : 1;
}

int lap_msg_seen(uint8_t net, uint64_t peer, uint8_t chan)
{
    return app_net(net) ? ls_inbox_seen(net, peer, chan) : LAP_RX_EINVAL;
}

int lap_msg_take(uint8_t net, lap_msg_out_t *out)
{
    if (!out || out->size < sizeof(lap_msg_out_t) || !app_net(net)) return LAP_RX_EINVAL;
    ls_inbox_tx_note(net, out->tx == 1);
    ls_inbox_out_t o;
    if (!ls_inbox_take(net, &o)) return 0;
    const uint16_t size = out->size;
    memset(out, 0, sizeof(*out));
    out->size = size;
    out->version = 1;
    out->net = o.net;
    out->kind = o.kind;
    out->chan = o.chan;
    out->token = o.token;
    out->peer = o.peer;
    out->lat = o.lat;
    out->lon = o.lon;
    memcpy(out->text, o.text, sizeof(out->text) - 1);
    return 1;
}
