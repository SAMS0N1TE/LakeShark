/* See ls_home_layout.h. */
#include "ls_home_layout.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "ls_icons.h"

/* The directory as it ships. Apps a build does not have, or a board has not
   installed, are left out when HOME draws it, so naming a store app here only
   decides where it lands once someone installs it.

   LS-1244: SUB-GHZ is one tile. 3.4.0-rc1 put READ, RECORD, RAW and SAVED
   FILES beside it in a SUB-GHZ folder and FREQ ANALYZER under SPECTRUM, each
   a link into a page the app's own front page already lists, so every page
   showed twice and the analyzer looked like an app of its own. They are
   back in the one app. Links still read; none ship.

   LS-1245: store apps land in CUSTOM APPS itself. With an INSTALLED folder
   inside it, measured on a T-Display-P4 with three store apps not named
   here: CUSTOM APPS showed one tile, INSTALLED, badged +3, which reads as a
   count that is wrong. DEV & TEST still hides until it holds something.

   3.4.0: flat. Nineteen folders, most holding one to four apps, meant two
   or three taps and a guess to reach anything.
   Every app now sits right in its group except games, the SDK samples and
   the health tools. RADIO is what you listen to, SIGNALS what you look at,
   catch and replay; store apps the layout does not name land in USER. */
const char LS_HL_DEFAULT_TEXT[] =
    "# LakeShark HOME 1\n"
    "= RADIO|Listen, decode|@cat_radio|#yellow\n"
    " fm\n radio\n p25\n adsb\n digi\n pagers\n iridium\n wmbus\n meters\n freqs\n scanner_db\n"
    "= SIGNALS|Catch + replay|@cat_signals|#green\n"
    " falls\n learn\n spectre\n sweep\n burst\n level\n dissect\n subghz\n tmach\n tv\n"
    " lorasniff\n labs\n mixrf\n rflab\n experiments\n nfc_tags\n"
    "= SURVEY|Detect, locate|@cat_survey|#red\n"
    " detector\n drones\n cell\n bughunt\n fox\n rfsurvey\n"
    "= NETWORKS|Wi-Fi BLE LAN|@cat_net|#cyan\n"
    " wardrive\n wifi_survey\n wifi_watch\n wifi_energy\n tap\n"
    " ble_explorer\n zigbee\n dect\n ble_beacon\n gatt_sensor\n lan_scan\n net_diag\n throughput\n packet_io\n rtltcp\n"
    "= FIELD|Map + navigate|@cat_field|#green\n"
    " map\n gps\n compass\n gps_sky\n notes\n track_viewer\n tiles\n map3d\n"
    "= COMMS|Mesh + chat|@cat_comms|#magenta\n"
    " mesh\n meshtastic\n chat\n party\n meshlang\n"
    "= SYSTEM|Device setup|@cat_system|#white\n"
    " set\n radios\n routines\n link\n update\n store\n files\n packs\n pins\n"
    " + ADVANCED|Health, shell|!builtin\n"
    "  diag\n  terminal\n"
    "= USER|Games + yours|@cat_user|#blue|!user\n"
    " music\n sound_board\n reminder\n"
    " + GAMES|Play\n"
    "  modules\n  halflife\n  native_slot\n  carrier\n  pinball\n  fishnoid\n  dice\n  dice3d\n  meshling\n  board_gamepad\n"
    " + DEV & TEST|SDK samples|!dev\n"
    "  example\n  custom_decoder\n  decoder-viewer\n  desktop_export\n  hackrf_signal\n"
    "  tcp_probe\n  service_logger\n  service_notifier\n  lora_hunt_demo\n  topic_reader\n"
    "  topic_writer\n  scoped_files\n  audio_probe\n  morse\n  sentry\n";

/* ------------------------------------------------------------ names -- */

static const char *const ICON_NAMES[LS_ICON__COUNT] = {
    [LS_ICON_SHARK] = "shark", [LS_ICON_TOWER] = "tower", [LS_ICON_WAVE] = "wave",
    [LS_ICON_PLANE] = "plane", [LS_ICON_RECORD] = "record", [LS_ICON_FALLS] = "falls",
    [LS_ICON_MAP] = "map", [LS_ICON_FILES] = "files", [LS_ICON_GEAR] = "gear",
    [LS_ICON_PAGER] = "pager", [LS_ICON_CHIP] = "chip", [LS_ICON_STAR] = "star",
    [LS_ICON_MESH] = "mesh", [LS_ICON_SAT] = "sat", [LS_ICON_POWER] = "power",
    [LS_ICON_WIRELESS] = "wireless", [LS_ICON_LABS] = "labs", [LS_ICON_JOURNAL] = "journal",
    [LS_ICON_COMPASS] = "compass", [LS_ICON_MUSIC] = "music", [LS_ICON_EXPERIMENT] = "experiment",
    [LS_ICON_TERMINAL] = "terminal", [LS_ICON_UPDATE] = "update", [LS_ICON_TILES] = "tiles",
    [LS_ICON_DRONE] = "drone", [LS_ICON_SWEEP] = "sweep", [LS_ICON_DETECTOR] = "detector",
    [LS_ICON_CELL] = "cell", [LS_ICON_SUBGHZ] = "subghz", [LS_ICON_HEAT] = "heat",
    [LS_ICON_FOX] = "fox", [LS_ICON_DIGI] = "digi", [LS_ICON_TMACH] = "tmach",
    [LS_ICON_RADIO] = "radio", [LS_ICON_FREQS] = "freqs", [LS_ICON_METER] = "meter",
    [LS_ICON_PINS] = "pins", [LS_ICON_BOOTLOG] = "bootlog", [LS_ICON_STORE] = "store",
    [LS_ICON_PACKS] = "packs", [LS_ICON_WARDRIVE] = "wardrive", [LS_ICON_PARTY] = "party",
    [LS_ICON_LOCKER] = "locker", [LS_ICON_CHAT] = "chat", [LS_ICON_RTLTCP] = "rtltcp", [LS_ICON_ROUTINES] = "routines", [LS_ICON_LORASNIFF] = "lorasniff", [LS_ICON_ZIGBEE] = "zigbee", [LS_ICON_LEARN] = "learn", [LS_ICON_DECT] = "dect",
    [LS_ICON_CAT_RADIO] = "cat_radio", [LS_ICON_CAT_SURVEY] = "cat_survey",
    [LS_ICON_CAT_NET] = "cat_net", [LS_ICON_CAT_FIELD] = "cat_field",
    [LS_ICON_CAT_COMMS] = "cat_comms", [LS_ICON_CAT_SYSTEM] = "cat_system",
    [LS_ICON_CAT_USER] = "cat_user", [LS_ICON_CAT_SIGNALS] = "cat_signals",
    [LS_ICON_TV] = "tv", [LS_ICON_BRIDGE] = "bridge", [LS_ICON_XLATE] = "xlate",
};

int ls_hl_icon_by_name(const char *name)
{
    for (int i = 1; name && i < LS_ICON__COUNT; i++)
        if (ICON_NAMES[i] && !strcmp(ICON_NAMES[i], name)) return i;
    return 0;
}

const char *ls_hl_icon_name(int icon)
{
    return icon > 0 && icon < LS_ICON__COUNT ? ICON_NAMES[icon] : NULL;
}

/* The eight TUI colours by name: black (0) is "none". */
static const char *const HUES[8] = { NULL, "red", "green", "yellow", "blue", "magenta", "cyan", "white" };

static int hue_by_name(const char *s)
{
    for (int i = 1; i < 8; i++) if (!strcmp(HUES[i], s)) return i;
    return 0;
}

static const char *const DROPS[4] = { NULL, "builtin", "user", "dev" };

/* ------------------------------------------------------------ tree -- */

static bool used(const ls_hl_t *l, int i)
{
    return i >= 0 && i < l->n && l->node[i].kind != LS_HL_FREE;
}

bool ls_hl_is_container(const ls_hl_t *l, int node)
{
    return used(l, node) && (l->node[node].kind == LS_HL_GROUP || l->node[node].kind == LS_HL_FOLDER);
}

int ls_hl_depth(const ls_hl_t *l, int node)
{
    int d = 0;
    for (int guard = 0; used(l, node) && l->node[node].parent >= 0 && guard < LS_HL_NODES; guard++) {
        node = l->node[node].parent;
        d++;
    }
    return d;
}

bool ls_hl_within(const ls_hl_t *l, int node, int ancestor)
{
    for (int guard = 0; used(l, node) && guard < LS_HL_NODES; guard++) {
        if (node == ancestor) return true;
        node = l->node[node].parent;
    }
    return false;
}

/* How many levels of folders sit under `node`, itself counted. */
static int height(const ls_hl_t *l, int node)
{
    if (!ls_hl_is_container(l, node)) return 0;
    int h = 0;
    for (int i = 0; i < l->n; i++)
        if (used(l, i) && l->node[i].parent == node) {
            const int c = height(l, i);
            if (c > h) h = c;
        }
    return 1 + h;
}

int ls_hl_children(const ls_hl_t *l, int parent, int16_t *out, int cap)
{
    int n = 0;
    for (int i = 0; i < l->n && n < cap; i++) {
        if (!used(l, i) || l->node[i].parent != parent) continue;
        /* Insertion by order; ties keep their index order. */
        int at = n++;
        while (at > 0 && l->node[out[at - 1]].order > l->node[i].order) {
            out[at] = out[at - 1];
            at--;
        }
        out[at] = (int16_t)i;
    }
    return n;
}

int ls_hl_find_app(const ls_hl_t *l, const char *id)
{
    if (!id) return -1;
    for (int i = 0; i < l->n; i++)
        if (used(l, i) && l->node[i].kind == LS_HL_APP && !strcmp(l->node[i].ref, id)) return i;
    return -1;
}

int ls_hl_drop(const ls_hl_t *l, ls_hl_drop_t d)
{
    for (int i = 0; d && i < l->n; i++)
        if (ls_hl_is_container(l, i) && l->node[i].drop == d) return i;
    /* Unmarked: the user's own place for dev apps, else the last group. */
    if (d == LS_HL_DROP_DEV) return ls_hl_drop(l, LS_HL_DROP_USER);
    int16_t g[LS_HL_GROUPS];
    const int n = ls_hl_children(l, -1, g, LS_HL_GROUPS);
    return n ? g[n - 1] : -1;
}

static int next_order(const ls_hl_t *l, int parent)
{
    int o = 0;
    for (int i = 0; i < l->n; i++)
        if (used(l, i) && l->node[i].parent == parent && l->node[i].order >= o) o = l->node[i].order + 1;
    return o;
}

static int alloc(ls_hl_t *l)
{
    for (int i = 0; i < l->n; i++)
        if (l->node[i].kind == LS_HL_FREE) return i;
    return l->n < LS_HL_NODES ? l->n++ : -1;
}

static void copy(char *dst, size_t cap, const char *src)
{
    snprintf(dst, cap, "%s", src ? src : "");
}

static int count_groups(const ls_hl_t *l)
{
    int n = 0;
    for (int i = 0; i < l->n; i++) n += used(l, i) && l->node[i].kind == LS_HL_GROUP;
    return n;
}

bool ls_hl_move(ls_hl_t *l, int node, int parent)
{
    if (!used(l, node)) return false;
    if (l->node[node].kind == LS_HL_GROUP) return false;
    if (!ls_hl_is_container(l, parent) || ls_hl_within(l, parent, node)) return false;
    if (ls_hl_depth(l, parent) + height(l, node) > LS_HL_DEPTH) return false;
    if (l->node[node].parent == parent) return true;
    l->node[node].parent = (int16_t)parent;
    l->node[node].order = (int16_t)next_order(l, parent);
    l->gen++;
    return true;
}

bool ls_hl_shift(ls_hl_t *l, int node, int dir)
{
    if (!used(l, node) || (dir != -1 && dir != 1)) return false;
    int16_t sib[LS_HL_NODES];
    const int n = ls_hl_children(l, l->node[node].parent, sib, LS_HL_NODES);
    int at = -1;
    for (int i = 0; i < n; i++) if (sib[i] == node) at = i;
    const int to = at + dir;
    if (at < 0 || to < 0 || to >= n) return false;
    /* Renumber the run so equal orders can swap too. */
    for (int i = 0; i < n; i++) l->node[sib[i]].order = (int16_t)i;
    l->node[sib[at]].order = (int16_t)to;
    l->node[sib[to]].order = (int16_t)at;
    l->gen++;
    return true;
}

static int add(ls_hl_t *l, int kind, int parent, const char *name, const char *ref)
{
    const int i = alloc(l);
    if (i < 0) return -1;
    memset(&l->node[i], 0, sizeof(l->node[i]));
    l->node[i].kind = (uint8_t)kind;
    l->node[i].parent = (int16_t)parent;
    l->node[i].order = (int16_t)next_order(l, parent);
    copy(l->node[i].name, sizeof(l->node[i].name), name);
    copy(l->node[i].ref, sizeof(l->node[i].ref), ref);
    l->gen++;
    return i;
}

int ls_hl_add_folder(ls_hl_t *l, int parent, const char *name)
{
    if (!ls_hl_is_container(l, parent) || !name || !*name) return -1;
    if (ls_hl_depth(l, parent) + 1 > LS_HL_DEPTH) return -1;
    return add(l, LS_HL_FOLDER, parent, name, NULL);
}

int ls_hl_add_group(ls_hl_t *l, const char *name)
{
    if (!name || !*name || count_groups(l) >= LS_HL_GROUPS) return -1;
    return add(l, LS_HL_GROUP, -1, name, NULL);
}

int ls_hl_add_app(ls_hl_t *l, int parent, const char *id)
{
    if (!ls_hl_is_container(l, parent) || !id || !*id || ls_hl_find_app(l, id) >= 0) return -1;
    return add(l, LS_HL_APP, parent, NULL, id);
}

bool ls_hl_remove(ls_hl_t *l, int node)
{
    if (!ls_hl_is_container(l, node)) return false;
    ls_hl_node_t *f = &l->node[node];
    if (f->kind == LS_HL_GROUP) {
        if (count_groups(l) <= 1) return false;
        for (int i = 0; i < l->n; i++) if (used(l, i) && l->node[i].parent == node) return false;
    } else {
        /* Its contents take its place, in their order. */
        int16_t kid[LS_HL_NODES], sib[LS_HL_NODES];
        const int nk = ls_hl_children(l, node, kid, LS_HL_NODES);
        const int ns = ls_hl_children(l, f->parent, sib, LS_HL_NODES);
        int o = 0;
        for (int i = 0; i < ns; i++) {
            if (sib[i] == node) {
                for (int k = 0; k < nk; k++) {
                    l->node[kid[k]].parent = f->parent;
                    l->node[kid[k]].order = (int16_t)o++;
                }
            } else {
                l->node[sib[i]].order = (int16_t)o++;
            }
        }
        /* A drop mark moves to where the apps now are. */
        if (f->drop && f->parent >= 0 && !l->node[f->parent].drop) l->node[f->parent].drop = f->drop;
    }
    memset(f, 0, sizeof(*f));
    f->parent = -2;
    l->gen++;
    return true;
}

bool ls_hl_rename(ls_hl_t *l, int node, const char *name)
{
    if (!ls_hl_is_container(l, node) && !(used(l, node) && l->node[node].kind == LS_HL_LINK)) return false;
    if (!name) return false;
    char clean[LS_HL_NAME];
    int n = 0;
    for (const char *p = name; *p && n < LS_HL_NAME - 1; p++) {
        char c = *p == '|' || *p == '\n' || *p == '\r' || *p == '\t' ? ' ' : *p;
        if (n == 0 && c == ' ') continue;
        clean[n++] = (char)toupper((unsigned char)c);
    }
    while (n && clean[n - 1] == ' ') n--;
    clean[n] = 0;
    if (!n) return false;
    copy(l->node[node].name, sizeof(l->node[node].name), clean);
    l->gen++;
    return true;
}

/* ------------------------------------------------------------ text -- */

static void trim(char *s)
{
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\r' || e[-1] == '\t')) *--e = 0;
}

static bool valid_id(const char *s)
{
    if (!*s) return false;
    for (; *s; s++)
        if (!(isalnum((unsigned char)*s) || *s == '_' || *s == '-' || *s == '.')) return false;
    return true;
}

static void say(char *err, size_t cap, int line, const char *what)
{
    if (err && cap) snprintf(err, cap, "line %d: %s", line, what);
}

/* Reads into a scratch tree and copies it over `l` only when it all reads:
   a bad file never leaves HOME half-built. Static: the tree is 15 KB and the
   callers run on stacks that cannot spare it. One caller at a time (UI). */
bool ls_hl_parse(ls_hl_t *l, const char *text, char *err, size_t err_cap)
{
    /* In PSRAM: 15 KB of internal RAM is DMA pool the radios need. */
    EXT_RAM_BSS_ATTR static ls_hl_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (err && err_cap) err[0] = 0;
    if (!text) { say(err, err_cap, 0, "no text"); return false; }
    int stack[LS_HL_DEPTH + 1];          /* the open container at each level */
    for (int i = 0; i <= LS_HL_DEPTH; i++) stack[i] = -1;
    int line_no = 0;
    const char *p = text;
    /* A layout saved by a PC editor may open with a UTF-8 byte order mark. */
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
    while (*p) {
        char line[160];
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        line_no++;
        if (len >= sizeof(line)) { say(err, err_cap, line_no, "line too long"); return false; }
        memcpy(line, p, len);
        line[len] = 0;
        p += len + (eol ? 1 : 0);
        trim(line);
        int depth = 0;
        while (line[depth] == ' ') depth++;
        char *s = line + depth;
        if (!*s || *s == '#') continue;

        const char kind_ch = *s;
        const int kind = kind_ch == '=' ? LS_HL_GROUP : kind_ch == '+' ? LS_HL_FOLDER
                       : kind_ch == '>' ? LS_HL_LINK : LS_HL_APP;
        if (kind == LS_HL_GROUP && depth) { say(err, err_cap, line_no, "a group is not indented"); return false; }
        if (kind != LS_HL_GROUP && depth < 1) { say(err, err_cap, line_no, "only a group starts a line"); return false; }
        /* Folders go LS_HL_DEPTH deep; an app or link sits one level under
           the deepest, where EDIT can put it. */
        const bool holds = kind == LS_HL_GROUP || kind == LS_HL_FOLDER;
        if (depth > LS_HL_DEPTH + (holds ? 0 : 1)) { say(err, err_cap, line_no, "too deep"); return false; }
        const int parent = kind == LS_HL_GROUP ? -1 : stack[depth - 1];
        if (kind != LS_HL_GROUP && parent < 0) { say(err, err_cap, line_no, "not inside a group or folder"); return false; }
        if (kind == LS_HL_GROUP && count_groups(&tmp) >= LS_HL_GROUPS) { say(err, err_cap, line_no, "more than nine groups"); return false; }

        if (kind != LS_HL_APP) s++;
        while (*s == ' ') s++;
        /* name|field|field... */
        char *field[8];
        int nf = 0;
        field[nf++] = s;
        for (char *q = s; *q && nf < 8; q++)
            if (*q == '|') { *q = 0; field[nf++] = q + 1; }
        for (int i = 0; i < nf; i++) { while (*field[i] == ' ') field[i]++; trim(field[i]); }

        if (kind == LS_HL_APP) {
            if (!valid_id(field[0])) { say(err, err_cap, line_no, "not an app id"); return false; }
            if (ls_hl_find_app(&tmp, field[0]) >= 0) continue;     /* named twice: the first stands */
        } else if (!*field[0]) { say(err, err_cap, line_no, "no name"); return false; }

        const int i = add(&tmp, kind, parent, kind == LS_HL_APP ? NULL : field[0], kind == LS_HL_APP ? field[0] : NULL);
        if (i < 0) { say(err, err_cap, line_no, "too many entries"); return false; }
        ls_hl_node_t *nd = &tmp.node[i];
        if (kind != LS_HL_APP) {
            /* Names read as they are drawn. */
            for (char *c = nd->name; *c; c++) *c = (char)toupper((unsigned char)*c);
        }
        for (int f = 1; f < nf; f++) {
            const char *v = field[f];
            if (!*v) continue;
            if (*v == '@') nd->icon = (uint8_t)ls_hl_icon_by_name(v + 1);
            else if (*v == '#') nd->hue = (uint8_t)hue_by_name(v + 1);
            else if (*v == '!') {
                for (int d = 1; d < 4; d++) if (!strcmp(DROPS[d], v + 1)) nd->drop = (uint8_t)d;
            } else if (kind == LS_HL_LINK && !nd->ref[0]) {
                if (!strchr(v, ':')) { say(err, err_cap, line_no, "a link is app:place"); return false; }
                copy(nd->ref, sizeof(nd->ref), v);
            } else if (kind != LS_HL_APP) {
                copy(nd->sub, sizeof(nd->sub), v);
            }
        }
        if (kind == LS_HL_LINK && !nd->ref[0]) { say(err, err_cap, line_no, "a link needs app:place"); return false; }
        if (kind == LS_HL_GROUP || kind == LS_HL_FOLDER) {
            stack[depth] = i;
            for (int d = depth + 1; d <= LS_HL_DEPTH; d++) stack[d] = -1;
        }
    }
    if (!count_groups(&tmp)) { say(err, err_cap, line_no, "no groups"); return false; }
    const uint32_t gen = l->gen;
    *l = tmp;
    l->gen = gen + 1;
    return true;
}

static bool put(char *out, size_t cap, size_t *at, const char *fmt, const char *a)
{
    const int n = snprintf(out + *at, cap - *at, fmt, a ? a : "");
    if (n < 0 || (size_t)n >= cap - *at) return false;
    *at += (size_t)n;
    return true;
}

static bool write_node(const ls_hl_t *l, int i, int depth, char *out, size_t cap, size_t *at)
{
    const ls_hl_node_t *nd = &l->node[i];
    for (int d = 0; d < depth; d++) if (!put(out, cap, at, " ", NULL)) return false;
    if (nd->kind == LS_HL_APP) return put(out, cap, at, "%s\n", nd->ref);
    if (!put(out, cap, at, nd->kind == LS_HL_GROUP ? "= %s" : nd->kind == LS_HL_FOLDER ? "+ %s" : "> %s", nd->name))
        return false;
    if (nd->kind == LS_HL_LINK && !put(out, cap, at, "|%s", nd->ref)) return false;
    if (nd->sub[0] && !put(out, cap, at, "|%s", nd->sub)) return false;
    if (ls_hl_icon_name(nd->icon) && !put(out, cap, at, "|@%s", ls_hl_icon_name(nd->icon))) return false;
    if (nd->hue > 0 && nd->hue < 8 && !put(out, cap, at, "|#%s", HUES[nd->hue])) return false;
    if (nd->drop > 0 && nd->drop < 4 && !put(out, cap, at, "|!%s", DROPS[nd->drop])) return false;
    if (!put(out, cap, at, "\n", NULL)) return false;
    if (nd->kind == LS_HL_LINK) return true;
    int16_t kid[LS_HL_NODES];
    const int n = ls_hl_children(l, i, kid, LS_HL_NODES);
    for (int k = 0; k < n; k++)
        if (!write_node(l, kid[k], depth + 1, out, cap, at)) return false;
    return true;
}

size_t ls_hl_write(const ls_hl_t *l, char *out, size_t cap)
{
    if (!out || !cap) return 0;
    size_t at = 0;
    out[0] = 0;
    if (!put(out, cap, &at, "# LakeShark HOME 1\n", NULL)) return 0;
    int16_t g[LS_HL_GROUPS];
    const int n = ls_hl_children(l, -1, g, LS_HL_GROUPS);
    for (int i = 0; i < n; i++)
        if (!write_node(l, g[i], 0, out, cap, &at)) { out[0] = 0; return 0; }
    return at;
}

void ls_hl_default(ls_hl_t *l)
{
    char err[64];
    if (!ls_hl_parse(l, LS_HL_DEFAULT_TEXT, err, sizeof(err))) {
        /* Cannot happen once the tests pass; never leave HOME with nothing. */
        memset(l, 0, sizeof(*l));
        add(l, LS_HL_GROUP, -1, "APPS", NULL);
        l->node[0].drop = LS_HL_DROP_USER;
    }
}
