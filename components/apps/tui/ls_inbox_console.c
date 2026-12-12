#ifdef ESP_PLATFORM
#include "ls_inbox.h"
#include "ls_nodes.h"
#include "ls_notify.h"
#include "ls_xlate.h"
#include "ls_mesh.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_console.h"

static EXT_RAM_BSS_ATTR ls_inbox_thread_t s_thr[LS_INBOX_THREADS];
static EXT_RAM_BSS_ATTR ls_inbox_msg_t s_msg[LS_INBOX_MAX];
static EXT_RAM_BSS_ATTR char s_text[LS_INBOX_TEXT + 1];

static const char *state_name(uint8_t s)
{
    static const char *const N[] = { "in", "queued", "sending", "sent", "heard", "acked", "failed", "waiting" };
    return s < sizeof(N) / sizeof(N[0]) ? N[s] : "?";
}

static int threads(void) { return ls_inbox_threads(s_thr, LS_INBOX_THREADS); }

static void list(void)
{
    const int n = threads();
    printf("inbox unread %d (MC %d MT %d LW %d) badge %d seq %lu\n", ls_inbox_unread(),
           ls_inbox_unread_net(LS_NODE_NET_MESHCORE), ls_inbox_unread_net(LS_NODE_NET_MESHTASTIC),
           ls_inbox_unread_net(LS_NODE_NET_LORAWAN), ls_notify_unread(), (unsigned long)ls_inbox_seq());
    for (int i = 0; i < n; i++) {
        const ls_inbox_thread_t *t = &s_thr[i];
        printf("%2d %-5s %s%-20.20s n%-3u u%-3u reply %s%s%s\n", i,
               t->kind == LS_INBOX_T_ALL ? "ALL" : ls_inbox_net_tag(t->nets),
               t->kind == LS_INBOX_T_DM ? "@" : t->kind == LS_INBOX_T_CHAN ? "#" : "", t->name, t->count, t->unread,
               ls_node_net_tag(t->reply_net ? t->reply_net : t->net), t->link_net ? " linked " : "",
               t->link_net ? ls_node_net_tag(t->link_net) : "");
    }
}

static void show(int i, int lim, bool xl)
{
    const int n = threads();
    if (i < 0 || i >= n) { printf("no thread %d\n", i); return; }
    const int k = ls_inbox_msgs(&s_thr[i], s_msg, LS_INBOX_MAX);
    const uint32_t now = ls_inbox_now();
    for (int j = k > lim ? k - lim : 0; j < k; j++) {
        const ls_inbox_msg_t *m = &s_msg[j];
        printf("%s %5lus %-7s %s%s %s: %s\n", ls_node_net_tag(m->net), (unsigned long)(now - m->unix),
               state_name(m->state), m->flags & LS_INBOX_DM ? "@" : "#", m->flags & LS_INBOX_SEEN ? " " : "*",
               m->name[0] ? m->name : "-", m->text);
        int lang = 0;
        if (xl && !(m->flags & LS_INBOX_MINE) && lap_xlate_gist(m->text, ~0u, s_text, sizeof(s_text), &lang) > 0)
            printf("      = %s %s\n", lap_xlate_lang_code(lang), s_text);
    }
}

static int send_to(int i, const char *net_s, int argc, char **argv, int first)
{
    const int n = threads();
    if (i <= 0 || i >= n) { printf("pick a thread from 'inbox' (not ALL)\n"); return 1; }
    const ls_inbox_thread_t *t = &s_thr[i];
    uint8_t net = t->reply_net ? t->reply_net : t->net;
    if (net_s) {
        const uint8_t want = ls_node_net_from_tag(net_s);
        if (want != t->net && want != t->link_net) { printf("%s is not this person's network\n", net_s); return 1; }
        net = want;
    }
    s_text[0] = 0;
    for (int a = first; a < argc; a++) {
        if (a > first) strncat(s_text, " ", sizeof(s_text) - strlen(s_text) - 1);
        strncat(s_text, argv[a], sizeof(s_text) - strlen(s_text) - 1);
    }
    if (!s_text[0]) { printf("nothing to send\n"); return 1; }
    const uint64_t peer = t->kind == LS_INBOX_T_DM ? (net == t->net ? t->peer : t->link_id) : 0;
    if (net != LS_NODE_NET_MESHCORE) {
        const uint32_t tok = ls_inbox_queue(net, LS_INBOX_OUT_TEXT, peer, t->kind == LS_INBOX_T_CHAN ? t->chan : 0,
                                            s_text, 0, 0);
        printf("%s %s\n", ls_node_net_tag(net), tok ? (ls_inbox_live(net) ? "handed to the app" : "waiting for the app")
                                                     : "outbox full");
        return tok ? 0 : 1;
    }
    esp_err_t err;
    if (peer) {
        char id[17];
        snprintf(id, sizeof(id), "%016llX", (unsigned long long)peer);
        err = ls_mesh_send_dm_id(id, s_text);
    } else {
        err = ls_mesh_send_text_on(t->chan, s_text);
    }
    printf("MC %s\n", err == ESP_OK ? "queued" : esp_err_to_name(err));
    return err == ESP_OK ? 0 : 1;
}

int ls_inbox_console_command(int argc, char **argv)
{
    const char *a = argc > 1 ? argv[1] : "";
    if (!*a || !strcmp(a, "list")) { list(); return 0; }
    if (!strcmp(a, "show") && argc > 2) { show(atoi(argv[2]), argc > 3 ? atoi(argv[3]) : 12, false); return 0; }
    if (!strcmp(a, "xl") && argc > 2 && argv[2][0] >= '0' && argv[2][0] <= '9') {
        show(atoi(argv[2]), argc > 3 ? atoi(argv[3]) : 12, true);
        return 0;
    }
    if (!strcmp(a, "xl") && argc > 2) {
        s_text[0] = 0;
        char in[LS_INBOX_TEXT] = "";
        for (int i = 2; i < argc; i++) {
            if (i > 2) strncat(in, " ", sizeof(in) - strlen(in) - 1);
            strncat(in, argv[i], sizeof(in) - strlen(in) - 1);
        }
        int lang = 0;
        const int r = lap_xlate_gist(in, ~0u, s_text, sizeof(s_text), &lang);
        printf("xl ready %d -> %d %s %s\n", lap_xlate_ready(), r, r > 0 ? lap_xlate_lang_code(lang) : "-", s_text);
        return 0;
    }
    if (!strcmp(a, "read")) {
        if (argc > 2 && strcmp(argv[2], "all")) {
            const int i = atoi(argv[2]);
            if (i >= 0 && i < threads()) printf("read %d\n", ls_inbox_read(&s_thr[i]));
        } else {
            ls_inbox_read_all();
            printf("all read\n");
        }
        return 0;
    }
    if (!strcmp(a, "send") && argc > 3) {
        const bool picked = ls_node_net_from_tag(argv[3]) && strlen(argv[3]) == 2;
        return send_to(atoi(argv[2]), picked ? argv[3] : NULL, argc, argv, picked ? 4 : 3);
    }
    printf("inbox [list] | show <i> [n] | xl <i> [n] | xl <text> | read <i>|all | send <i> [MC|MT] <text>\n");
    return 1;
}

void ls_inbox_console_register(void)
{
    static const esp_console_cmd_t c = {
        .command = "inbox",
        .help = "MESH's one inbox: 'inbox' lists conversations from every network, 'inbox send 2 MT hi' replies",
        .hint = "[list|show|xl|read|send]",
        .func = ls_inbox_console_command,
        .argtable = NULL,
    };
    esp_console_cmd_register(&c);
}
#endif
