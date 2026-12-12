#ifdef ESP_PLATFORM
#include "ls_nodes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_console.h"

static EXT_RAM_BSS_ATTR ls_node_t s_rows[LS_NODES_MAX];

static bool parse_ref(const char *s, uint8_t *net, uint64_t *id)
{
    if (!s || strlen(s) < 4 || s[2] != ':') return false;
    *net = ls_node_net_from_tag(s);
    *id = ls_node_id_from_hex(s + 3);
    return *net && *id;
}

static void id_text(const ls_node_t *n, char *out, size_t cap)
{
    if (n->net == LS_NODE_NET_MESHCORE || n->net == LS_NODE_NET_PARTY)
        snprintf(out, cap, "%016llX", (unsigned long long)n->id);
    else snprintf(out, cap, "%08llx", (unsigned long long)n->id);
}

static void list(int limit)
{
    const int n = ls_nodes_copy(s_rows, LS_NODES_MAX, 0);
    printf("nodes %d/%d seq %lu%s\n", ls_nodes_count(), LS_NODES_MAX, (unsigned long)ls_nodes_seq(),
           ls_nodes_dirty() ? " unsaved" : "");
    for (int i = 0; i < n && i < limit; i++) {
        const ls_node_t *r = &s_rows[i];
        char id[20], age[16], link[24] = "", pos[32] = "";
        id_text(r, id, sizeof(id));
        const uint32_t a = ls_nodes_age_s(r);
        if (a == UINT32_MAX) snprintf(age, sizeof(age), "saved");
        else snprintf(age, sizeof(age), "%lus%s", (unsigned long)a, r->seq ? "" : "*");
        if (r->flags & LS_NODE_F_POS) snprintf(pos, sizeof(pos), " %.5f,%.5f", r->lat_e7 / 1e7, r->lon_e7 / 1e7);
        if (r->link_net) snprintf(link, sizeof(link), " =%s:%llX", ls_node_net_tag(r->link_net), (unsigned long long)r->link_id);
        printf("%s:%s %-20.20s %-4.4s r%u %s", ls_node_net_tag(r->net), id, r->name[0] ? r->name : "-",
               r->short_name[0] ? r->short_name : "-", r->role, age);
        if (r->rssi_tenths != LS_NODE_SIG_UNKNOWN) printf(" %ddB", r->rssi_tenths / 10);
        if (r->hops != LS_NODE_HOPS_UNKNOWN) printf(" h%u", r->hops);
        if (r->via != LS_NODE_VIA_UNKNOWN) printf(" via%u", r->via);
        printf("%s%s%s\n", pos, link, r->flags & LS_NODE_F_FAV ? " fav" : "");
    }
}

static int nodes_cmd(int argc, char **argv)
{
    const char *a = argc > 1 ? argv[1] : "";
    uint8_t na = 0, nb = 0;
    uint64_t ia = 0, ib = 0;
    if (!*a || !strcmp(a, "list")) { list(argc > 2 ? atoi(argv[2]) : 40); return 0; }
    if (!strcmp(a, "save")) { printf("save %s\n", ls_nodes_save(LS_NODES_PATH) ? "ok" : "failed"); return 0; }
    if (!strcmp(a, "load")) { printf("load %d\n", ls_nodes_load(LS_NODES_PATH)); return 0; }
    if (!strcmp(a, "age")) { printf("aged out %d\n", ls_nodes_age(argc > 2 ? (uint32_t)atol(argv[2]) : LS_NODES_MAX_AGE_S)); return 0; }
    if (!strcmp(a, "clear")) { ls_nodes_clear(argc > 2 ? ls_node_net_from_tag(argv[2]) : 0); printf("cleared\n"); return 0; }
    if (!strcmp(a, "link") && argc > 3 && parse_ref(argv[2], &na, &ia) && parse_ref(argv[3], &nb, &ib)) {
        printf("link %s\n", ls_nodes_link(na, ia, nb, ib) ? "ok" : "refused");
        return 0;
    }
    if (!strcmp(a, "unlink") && argc > 2 && parse_ref(argv[2], &na, &ia)) {
        printf("unlink %s\n", ls_nodes_unlink(na, ia) ? "ok" : "not linked");
        return 0;
    }
    if (!strcmp(a, "fav") && argc > 2 && parse_ref(argv[2], &na, &ia)) {
        const bool on = argc < 4 || strcmp(argv[3], "off");
        printf("fav %s\n", ls_nodes_set_fav(na, ia, on) ? (on ? "on" : "off") : "no such node");
        return 0;
    }
    if (!strcmp(a, "forget") && argc > 2 && parse_ref(argv[2], &na, &ia)) {
        printf("forget %s\n", ls_nodes_forget(na, ia) ? "ok" : "no such node");
        return 0;
    }
    printf("nodes [list [n]] | save | load | age [secs] | clear [MC|MT|LW|PT] | link MC:<id> MT:<id> | "
           "unlink NET:<id> | fav NET:<id> [on|off] | forget NET:<id>\n");
    return 1;
}

void ls_nodes_console_register(void)
{
    static const esp_console_cmd_t c = {
        .command = "nodes",
        .help = "Every mesh in one node table: 'nodes' lists, 'nodes link MC:<id> MT:<id>' marks the same person",
        .hint = "[list|save|load|age|clear|link|unlink|fav|forget]",
        .func = nodes_cmd,
        .argtable = NULL,
    };
    esp_console_cmd_register(&c);
}
#endif
