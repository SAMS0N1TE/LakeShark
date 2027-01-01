/* PACKS, in SYSTEM: the frequency data packs on the card (ls_packs.h).

   The globe at the top shows them: each US state filled by what is on the
   card for it (green installed, yellow an update waits, cyan marked), and it
   turns to the region under the cursor. Under it what the card holds and
   what the service is doing (the bar moves with bytes on the wire), one big
   INSTALL MY AREA with its radius, then the catalog as a tree: country, and
   for the US its states; a row's column of kind letters says what is in it
   (P25 DMR NXDN FM AIR WX MAR). Tap rows (or states on the globe) to mark
   them, then INSTALL or REMOVE; UPDATE ALL refreshes what has a newer date.
   Installing is the user's choice; the position only picks among what is
   installed. LANGUAGES, above the countries, holds the translator languages
   (MESHTASTIC's), which belong to no place; APP DATA, after it, the raw
   files apps read (ble-ids, ble-flows, ...), one row each. P25, FM and FREQS open this from
   their HERE lists, and BACK returns there. */
#include "../../ls_app.h"
#include "../../ls_calls.h"
#include "../../ls_dist.h"
#include "../../ls_here.h"
#include "../../ls_globe.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "scr_sq_kit.h"
#include "ls_location.h"
#include "ls_textpack.h"
#include "esp_attr.h"
#include "../../ls_slide.h"
#include "scr_sq_kit.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define HUE   TUI_CYAN
#define UMAX  400
#define RMAX  48
#define A(f, b) TUI_ATTR(f, b)
#define BR(c) ((uint8_t)((c) | TUI_BRIGHT))
#ifdef ESP_PLATFORM
#define OUTLINES NULL
#else
#include <stdlib.h>
#define OUTLINES getenv("LSSIM_OUTLINES")
#endif

/* One installable unit: a US state, or a country, or the global table. */
typedef struct {
    char cc[3], sub[4];
    uint16_t first, count, kinds, inst, upd;
    uint32_t bytes, ibytes;
    uint8_t sel;
} unit_t;
typedef struct { int16_t u; uint8_t head; } vis_t;

static EXT_RAM_BSS_ATTR unit_t s_u[UMAX];
static EXT_RAM_BSS_ATTR vis_t s_vis[UMAX + 64];
static EXT_RAM_BSS_ATTR ls_pack_region_t s_row[RMAX];
static EXT_RAM_BSS_ATTR char s_ids[64][32];
static EXT_RAM_BSS_ATTR char s_say[80];
static int s_nu, s_nvis, s_cur, s_first, s_per = 2, s_rows, s_ncat = -1;
static uint16_t s_inst = 0xFFFF, s_upd = 0xFFFF;
static uint32_t s_used;
static char s_open[3] = "US";
static bool s_find_here, s_near;      /* s_near: the borders are in: the view goes where the cursor is */
static int s_km_i = 1;
static tui_rect s_list, s_globe;
static const float KM[] = { 25, 50, 100, 200 }, MI[] = { 15, 30, 60, 120 };
static float reach_km(void) { return ls_units_imperial() ? MI[s_km_i] * 1.609344f : KM[s_km_i]; }
/* Fingers: the list scrolls under a drag (s_lfree: the cursor may be off
   screen until a key moves it); the globe turns under one, and zooms by its
   [+] [-] keys. A drag's lift is not a tap. */
static ls_slide_pick_t s_ldrag;
static bool s_lfree;
static struct { bool held, moved; float lat0, lon0; int64_t lift_us; } s_gd;
static tui_rect s_zin, s_zout;
/* No Wi-Fi: the status lines are a key to LINK, where Wi-Fi is joined. */
static tui_rect s_wkey;

static int link_app(void)
{
    for (int i = 0; i < ls_app_count(); i++) {
        const ls_app_t *a = ls_app_at(i);
        if (a && !strcmp(a->id, "link")) return i;
    }
    return -1;
}
/* The radius in words, miles or kilometres. */
static const char *radius_text(char *t, size_t n)
{
    const float km = KM[s_km_i];
    if (sq_miles()) snprintf(t, n, "%d mi", km < 30 ? 15 : km < 60 ? 30 : km < 150 ? 60 : 125);
    else snprintf(t, n, "%.0f km", (double)km);
    return t;
}
static void open_link(void) { const int l = link_app(); if (l >= 0) ls_app_open(l); }

/* ------------------------------------------------------------- the model -- */

static void build(void)
{
    const int n = ls_packs_catalog_regions(NULL, 0, 0);
    const int old = s_nu;
    int nu = 0, ndata = 0;
    if (s_near)             /* the catalog's order again, so the marks find their rows */
        for (int i = 1; i < old; i++) {
            const unit_t u = s_u[i];
            int j = i;
            for (; j && s_u[j - 1].first > u.first; j--) s_u[j] = s_u[j - 1];
            s_u[j] = u;
        }
    s_used = 0;
    for (int skip = 0; skip < n;) {
        const int got = ls_packs_catalog_regions(s_row, skip, RMAX);
        if (got <= 0) break;
        for (int i = 0; i < got; i++) {
            const ls_pack_region_t *r = &s_row[i];
            /* each app data pack is a unit of its own under APP DATA: number it */
            char sub[4];
            if (!strcmp(r->cc, LS_PACK_DATA_CC)) snprintf(sub, sizeof(sub), "%u", (unsigned)(++ndata % 1000));
            else snprintf(sub, sizeof(sub), "%s", r->sub);
            unit_t *u = nu ? &s_u[nu - 1] : NULL;
            if (!u || strcmp(u->cc, r->cc) || strcmp(u->sub, sub)) {
                if (nu >= UMAX) break;
                u = &s_u[nu++];
                const uint8_t keep = nu <= old && !strcmp(u->cc, r->cc) && !strcmp(u->sub, sub) ? u->sel : 0;
                memset(u, 0, sizeof(*u));
                strcpy(u->cc, r->cc); strcpy(u->sub, sub);
                u->first = (uint16_t)(skip + i);
                u->sel = keep;
            }
            u->count++;
            u->kinds |= r->kinds;
            u->bytes += r->bytes;
            if (r->installed) { u->inst++; u->ibytes += r->bytes; s_used += r->bytes; }
            u->upd += r->updatable;
        }
        skip += got;
    }
    s_nu = nu;
    s_near = false;
    s_ncat = n;
    ls_globe_refill();
}

/* A country whose units carry states is a header with its states under it;
   so is LANGUAGES, with a language a unit, and APP DATA, a pack a unit. */
static bool has_subs(int u) { return s_u[u].sub[0] != 0; }
static bool is_lang(const unit_t *u) { return !strcmp(u->cc, LS_PACK_LANG_CC); }
static bool is_data(const unit_t *u) { return !strcmp(u->cc, LS_PACK_DATA_CC); }

/* What an app data pack is for; an id missing here shows "app data". */
static const char *data_for(const char *id)
{
    if (!strcmp(id, "ble-ids")) return LS_TEXT(t_packs_data_bleids, "Bluetooth names for every BLE app");
    if (!strcmp(id, "ble-flows")) return LS_TEXT(t_packs_data_bleflows, "BLE EXPLORER flows");
    if (!strcmp(id, "bughunt-ids")) return LS_TEXT(t_packs_data_bughunt, "BUGHUNT names");
    return LS_TEXT(t_packs_data_any, "app data");
}

/* What a pack id holds, in words: "lm-us-nh" -> "radio systems". The
   catalog names packs by kind and place; the place is already on the row. */
static const char *pack_words(const char *id)
{
    static const char *const W[][2] = { { "lm-", "radio systems" }, { "aw-", "air + weather" },
                                        { "mar-", "marine" }, { "ham-", "ham repeaters" },
                                        { "bc-", "broadcast" }, { "uls-", "FCC licences" } };
    for (unsigned i = 0; i < sizeof(W) / sizeof(W[0]); i++)
        if (!strncmp(id, W[i][0], strlen(W[i][0]))) return W[i][1];
    return id;
}

/* The name after its two letters in a list of them, or nothing. */
static const char *packed_name(const char *S, const char *sub)
{
    static char out[24];
    for (const char *p = S; *p; ) {
        const char *bar = strchr(p, '|');
        if (p[0] == sub[0] && p[1] == sub[1] && !sub[2]) {
            const int n = (int)(bar - p - 2) < (int)sizeof(out) - 1 ? (int)(bar - p - 2) : (int)sizeof(out) - 1;
            memcpy(out, p + 2, (size_t)n);
            out[n] = 0;
            return out;
        }
        p = bar + 1;
    }
    return "";
}

/* A US state's name when the globe has no outlines to name it (no MAP). */
static const char *us_state(const char *sub)
{
    static const char S[] =
        "ALAlabama|AKAlaska|AZArizona|ARArkansas|CACalifornia|COColorado|CTConnecticut|DEDelaware|"
        "DCWashington DC|FLFlorida|GAGeorgia|HIHawaii|IDIdaho|ILIllinois|INIndiana|IAIowa|KSKansas|"
        "KYKentucky|LALouisiana|MEMaine|MDMaryland|MAMassachusetts|MIMichigan|MNMinnesota|"
        "MSMississippi|MOMissouri|MTMontana|NENebraska|NVNevada|NHNew Hampshire|NJNew Jersey|"
        "NMNew Mexico|NYNew York|NCNorth Carolina|NDNorth Dakota|OHOhio|OKOklahoma|OROregon|"
        "PAPennsylvania|RIRhode Island|SCSouth Carolina|SDSouth Dakota|TNTennessee|TXTexas|UTUtah|"
        "VTVermont|VAVirginia|WAWashington|WVWest Virginia|WIWisconsin|WYWyoming|PRPuerto Rico|"
        "GUGuam|VIVirgin Islands|ASAmerican Samoa|MPN. Mariana Is.|";
    return packed_name(S, sub);
}
/* A country's, on the square screen: a row there has the width for it. */
static const char *country(const char *cc)
{
    static const char S[] =
        "AEUnited Arab Emirates|AFAfghanistan|ALAlbania|AMArmenia|AOAngola|ARArgentina|"
        "ATAustria|AUAustralia|AZAzerbaijan|BABosnia|BBBarbados|BDBangladesh|BEBelgium|"
        "BFBurkina Faso|BGBulgaria|BHBahrain|BJBenin|BNBrunei|BOBolivia|BRBrazil|BSBahamas|"
        "BTBhutan|BWBotswana|BYBelarus|BZBelize|CACanada|CDDR Congo|CFCentral African Rep.|"
        "CGCongo|CHSwitzerland|CIIvory Coast|CLChile|CMCameroon|CNChina|COColombia|CRCosta Rica|"
        "CUCuba|CVCape Verde|CYCyprus|CZCzechia|DEGermany|DJDjibouti|DKDenmark|"
        "DODominican Republic|DZAlgeria|ECEcuador|EEEstonia|EGEgypt|EREritrea|ESSpain|"
        "ETEthiopia|FIFinland|FJFiji|FRFrance|GAGabon|GBUnited Kingdom|GEGeorgia|GHGhana|"
        "GLGreenland|GMGambia|GNGuinea|GRGreece|GTGuatemala|GYGuyana|HKHong Kong|HNHonduras|"
        "HRCroatia|HTHaiti|HUHungary|IDIndonesia|IEIreland|ILIsrael|INIndia|IQIraq|IRIran|"
        "ISIceland|ITItaly|JMJamaica|JOJordan|JPJapan|KEKenya|KGKyrgyzstan|KHCambodia|"
        "KPNorth Korea|KRSouth Korea|KWKuwait|KZKazakhstan|LALaos|LBLebanon|LILiechtenstein|"
        "LKSri Lanka|LRLiberia|LSLesotho|LTLithuania|LULuxembourg|LVLatvia|LYLibya|MAMorocco|"
        "MCMonaco|MDMoldova|MEMontenegro|MGMadagascar|MKNorth Macedonia|MLMali|MMMyanmar|"
        "MNMongolia|MRMauritania|MTMalta|MUMauritius|MVMaldives|MWMalawi|MXMexico|MYMalaysia|"
        "MZMozambique|NANamibia|NCNew Caledonia|NENiger|NGNigeria|NINicaragua|NLNetherlands|"
        "NONorway|NPNepal|NZNew Zealand|OMOman|PAPanama|PEPeru|PGPapua New Guinea|PHPhilippines|"
        "PKPakistan|PLPoland|PRPuerto Rico|PTPortugal|PYParaguay|QAQatar|RORomania|RSSerbia|"
        "RURussia|RWRwanda|SASaudi Arabia|SDSudan|SESweden|SGSingapore|SISlovenia|SKSlovakia|"
        "SLSierra Leone|SNSenegal|SOSomalia|SRSuriname|SSSouth Sudan|SVEl Salvador|SYSyria|"
        "SZEswatini|TDChad|TGTogo|THThailand|TJTajikistan|TMTurkmenistan|TNTunisia|TRTurkey|"
        "TTTrinidad and Tobago|TWTaiwan|TZTanzania|UAUkraine|UGUganda|USUnited States|UYUruguay|"
        "UZUzbekistan|VEVenezuela|VNVietnam|XKKosovo|YEYemen|ZASouth Africa|ZMZambia|ZWZimbabwe|";
    return packed_name(S, cc);
}

/* "PT" -> "Portuguese". LANGUAGES lists whatever LANG rows the catalog has;
   a code missing here shows as the code alone. */
static const char *lang_name(const char *code)
{
    static const char *const L[][2] = { { "PT", "Portuguese" }, { "FR", "French" }, { "DE", "German" },
                                        { "IT", "Italian" }, { "NL", "Dutch" }, { "UK", "Ukrainian" },
                                        { "RU", "Russian" }, { "PL", "Polish" } };
    for (unsigned i = 0; i < sizeof(L) / sizeof(L[0]); i++) if (!strcmp(code, L[i][0])) return L[i][1];
    return "";
}

static void visible(void)
{
    s_nvis = 0;
    for (int u = 0; u < s_nu && s_nvis < (int)(sizeof(s_vis) / sizeof(s_vis[0])) - 1; u++) {
        if (has_subs(u) && (!u || strcmp(s_u[u - 1].cc, s_u[u].cc))) s_vis[s_nvis++] = (vis_t){ (int16_t)u, 1 };
        if (!has_subs(u) || !strcmp(s_u[u].cc, s_open)) s_vis[s_nvis++] = (vis_t){ (int16_t)u, 0 };
    }
    if (s_cur >= s_nvis) s_cur = s_nvis ? s_nvis - 1 : 0;
}

/* Nearest first, countries and the states in them, once the outlines are in to
   say where each one is. Rows of one country stay together. */
static void code_of(const unit_t *u, char code[8]);
static void nearest(void)
{
    static EXT_RAM_BSS_ATTR float km[UMAX], top[UMAX];
    double la, lo, brg, m;
    if (s_near || !s_nu || !ls_globe_has_shapes() || ls_location_here(&la, &lo) == LS_LOC_SRC_NONE) return;
    s_near = s_find_here = true;
    for (int i = 0; i < s_nu; i++) {
        char code[8];
        float a, o;
        code_of(&s_u[i], code);
        km[i] = 1e9f;
        if (ls_globe_region(code, NULL, 0, &a, &o)) { ls_geo_bearing_range(la, lo, a, o, &brg, &m); km[i] = (float)m; }
        const bool same = i && !strcmp(s_u[i].cc, s_u[i - 1].cc);
        top[i] = same && top[i - 1] < km[i] ? top[i - 1] : km[i];
    }
    for (int i = s_nu - 2; i >= 0; i--) if (!strcmp(s_u[i].cc, s_u[i + 1].cc)) top[i] = top[i + 1];
    for (int i = 1; i < s_nu; i++) {
        const unit_t u = s_u[i];
        const float k = km[i], t = top[i];
        int j = i;
        for (; j > 0 && (top[j - 1] > t || (top[j - 1] == t && !strcmp(s_u[j - 1].cc, u.cc) && km[j - 1] > k)); j--) { s_u[j] = s_u[j - 1]; km[j] = km[j - 1]; top[j] = top[j - 1]; }
        s_u[j] = u; km[j] = k; top[j] = t;
    }
}

static void size_text(uint32_t b, char *out, size_t n)
{
    if (b >= 1000000) snprintf(out, n, "%.1fM", (double)b / 1e6);
    else snprintf(out, n, "%luK", (unsigned long)((b + 999) / 1000));
}

static void code_of(const unit_t *u, char code[8])
{
    if (u->sub[0]) snprintf(code, 8, "%s-%s", u->cc, u->sub);
    else snprintf(code, 8, "%s", u->cc);
}

/* Turn the globe to the unit under the cursor. */
static void aim(void)
{
    if (s_cur < 0 || s_cur >= s_nvis) return;
    char code[8];
    float la, lo;
    code_of(&s_u[s_vis[s_cur].u], code);
    if (s_vis[s_cur].head) code[2] = 0;
    if (ls_globe_region(code, NULL, 0, &la, &lo)) ls_globe_target(la, lo, code[2] ? 4.0f : 2.0f);
}

static uint8_t fill(const char *code, void *ctx)
{
    (void)ctx;
    if (strncmp(code, "US-", 3)) return 0;
    for (int u = 0; u < s_nu; u++) {
        const unit_t *x = &s_u[u];
        if (strcmp(x->cc, "US") || strcmp(x->sub, code + 3)) continue;
        return x->sel ? BR(TUI_CYAN) : x->upd ? BR(TUI_YELLOW) : x->inst == x->count ? BR(TUI_GREEN)
             : x->inst ? TUI_GREEN : 0;
    }
    return 0;
}

static int marked(bool installed)
{
    int n = 0;
    for (int u = 0; u < s_nu; u++)
        if (s_u[u].sel) n += installed ? s_u[u].inst : s_u[u].count - s_u[u].inst;
    return n;
}

static int total_upd(void)
{
    int n = 0;
    for (int u = 0; u < s_nu; u++) n += s_u[u].upd;
    return n;
}

/* op 0 install the marked, 1 remove the marked, 2 every update. */
static void act(int op)
{
    const char *ptr[64];
    int n = 0;
    for (int u = 0; u < s_nu && n < 64; u++) {
        if (op < 2 ? !s_u[u].sel : !s_u[u].upd) continue;
        const int got = ls_packs_catalog_regions(s_row, s_u[u].first, s_u[u].count < RMAX ? s_u[u].count : RMAX);
        for (int i = 0; i < got && n < 64; i++) {
            const bool want = op == 0 ? !s_row[i].installed : op == 1 ? s_row[i].installed : s_row[i].updatable;
            if (want) { snprintf(s_ids[n], sizeof(s_ids[n]), "%s", s_row[i].id); ptr[n] = s_ids[n]; n++; }
        }
        if (op < 2) s_u[u].sel = 0;
    }
    const int q = !n ? 0 : op == 1 ? ls_packs_remove(ptr, n) : ls_packs_install(ptr, n);
    if (!n) snprintf(s_say, sizeof(s_say), "%s", op == 2 ? LS_TEXT(t_packs_no_upd, "Every pack is up to date.")
                                                         : LS_TEXT(t_packs_mark_first, "Tap regions to mark them first."));
    else snprintf(s_say, sizeof(s_say), "%s %d pack%s", op == 1 ? "removing" : "getting", q, q == 1 ? "" : "s");
    ls_globe_refill();
}

static void area(void)
{
    double la, lo;
    if (ls_location_here(&la, &lo) == LS_LOC_SRC_NONE) {
        snprintf(s_say, sizeof(s_say), "%s", LS_TEXT(t_packs_nofix, "No position: wait for a GPS fix or set HOME."));
        ls_location_want();
        return;
    }
    ls_packs_install_around(la, lo, reach_km(), 0);
    char d[12];
    ls_dist_text(d, sizeof(d), reach_km() * 1000.0);
    snprintf(s_say, sizeof(s_say), "getting every pack within %s", d);
}

static void back(void)
{
    const ls_app_t *home = ls_app_by_id("home");
    const int to = ls_packs_back >= 0 ? ls_packs_back : home ? ls_tui_screen_index_of(home->screen) : 0;
    ls_packs_back = -1;
    ls_tui_screen_show(to);
}

/* -------------------------------------------------------------- drawing -- */

/* The fixed column of kind letters, so rows read down as a matrix. */
static void kinds_col(tui_surface *sf, tui_rect c, int x, int y, uint16_t kinds)
{
    for (int i = 0; i < 7; i++)
        tui_put_char(sf, c, x + i, y, kinds & (1u << i) ? LS_HERE_GLYPH[i] : '.',
                     kinds & (1u << i) ? A(LS_HERE_HUE[i], TUI_BLACK) : LS_ATTR_FAINT);
    tui_put_char(sf, c, x + 7, y, kinds & LS_PK_LIC ? 'L' : '.', kinds & LS_PK_LIC ? A(BR(TUI_MAGENTA), TUI_BLACK) : LS_ATTR_FAINT);
}

/* The card without the globe's outlines: a wire globe of its own. */
static void status(tui_surface *sf, tui_rect r, const ls_packs_status_t *st)
{
    char t[64], a[12];
    size_text(s_used, a, sizeof(a));
    snprintf(t, sizeof(t), "ON CARD %u pack%s  %sB", st->installed, st->installed == 1 ? "" : "s", a);
    tui_put_str(sf, r, r.x, r.y, t, ls_ink(LS_INK_STRONG, A(BR(TUI_WHITE), TUI_BLACK)));
    if (st->updatable) {
        snprintf(t, sizeof(t), "%u update%s", st->updatable, st->updatable == 1 ? "" : "s");
        tui_put_str(sf, r, r.x + r.w - (int)strlen(t), r.y, t, A(BR(TUI_YELLOW), TUI_BLACK));
    }
    if (r.h < 2) return;
    uint8_t at = LS_ATTR_DIM;
    if (st->state == LS_PACKS_FETCHING) {
        ls_packs_status_text(t, sizeof(t));
        tui_put_str(sf, r, r.x, r.y + 1, t, A(BR(TUI_YELLOW), TUI_BLACK));
        if (st->total) {
            const int x = r.x + (int)strlen(t) + 1;
            char b[24], c[12];
            size_text(st->got, b, sizeof(b)); size_text(st->total, c, sizeof(c));
            snprintf(b + strlen(b), sizeof(b) - strlen(b), "/%s", c);
            ls_meter_ascii(sf, r, x, r.y + 1, r.x + r.w - x - (int)strlen(b) - 1, (float)st->got / (float)st->total, TUI_YELLOW);
            tui_put_str(sf, r, r.x + r.w - (int)strlen(b), r.y + 1, b, A(TUI_YELLOW, TUI_BLACK));
        }
        return;
    }
    const char *s = s_say;
    if (st->state == LS_PACKS_NO_WIFI && link_app() >= 0) {
        s = " NO WI-FI: JOIN ONE IN LINK  w ";
        at = A(TUI_BLACK, BR(TUI_YELLOW));
        s_wkey = tui_rect_make(r.x, r.y, r.w, 2);
    }
    else if (st->state == LS_PACKS_NO_WIFI) { s = LS_TEXT(t_packs_nowifi_s, "No Wi-Fi now: join one in LINK."); at = A(BR(TUI_RED), TUI_BLACK); }
    else if (st->state == LS_PACKS_FAILED) { s = LS_TEXT(t_packs_failed, "A download failed; it tries again in 10 min"); at = A(BR(TUI_RED), TUI_BLACK); }
    else if (!s[0]) { ls_packs_status_text(t, sizeof(t)); s = t; }
    tui_put_str(sf, r, r.x, r.y + 1, s, at);
}

static void row(tui_surface *sf, tui_rect r, int y, int v, bool cur)
{
    const unit_t *u = &s_u[s_vis[v].u];
    const bool head = s_vis[v].head;
    char t[80], sz[12];
    uint8_t at = cur ? ls_ink(LS_INK_SELECT, A(TUI_BLACK, HUE)) : ls_ink(LS_INK_STRONG, A(BR(TUI_WHITE), TUI_BLACK));
    if (cur) tui_fill(sf, tui_rect_make(r.x, y, r.w, 1), ' ', at);
    char code[8], name[24] = "";
    const bool lang = is_lang(u), data = is_data(u);
    ls_pack_region_t one;
    memset(&one, 0, sizeof(one));
    if (data && !head) (void)ls_packs_catalog_regions(&one, u->first, 1);
    code_of(u, code);
    if (head) code[2] = 0;
    if (lang) snprintf(name, sizeof(name), "%s", head ? "" : lang_name(u->sub));
    else if (!data) ls_globe_region(code, name, sizeof(name), NULL, NULL);
    if (!name[0] && !head && !strcmp(u->cc, "US") && u->sub[0]) snprintf(name, sizeof(name), "%s", us_state(u->sub));
    if (head) {
        int states = 0, on = 0, k = 0;
        for (int i = s_vis[v].u; i < s_nu && !strcmp(s_u[i].cc, u->cc); i++) { states++; on += s_u[i].inst > 0; k |= s_u[i].kinds; }
        if (lang || data) snprintf(t, sizeof(t), "%s %-17s", strcmp(s_open, u->cc) ? "+" : "-", lang ? "LANGUAGES" : "APP DATA");
        else snprintf(t, sizeof(t), "%s %s %-14.14s", strcmp(s_open, u->cc) ? "+" : "-", u->cc, name[0] ? name : "");
        tui_put_str(sf, r, r.x, y, t, at);
        snprintf(t, sizeof(t), "%d %s, %d on card", states, lang ? "languages" : data ? "packs" : "regions", on);
        tui_put_str(sf, r, r.x + 21, y, t, cur ? at : A(HUE, TUI_BLACK));
        return;
    }
    const int ind = has_subs(s_vis[v].u) ? 2 : 0;
    if (data) snprintf(t, sizeof(t), "%*s[%c] %-18.18s", ind, "", u->sel ? 'x' : ' ', one.id);
    else snprintf(t, sizeof(t), "%*s[%c] %s %-15.15s", ind, "", u->sel ? 'x' : ' ', u->sub[0] ? u->sub : strcmp(u->cc, "--") ? u->cc : "**",
                  name[0] ? name : !strcmp(u->cc, "--") ? "everywhere" : "");
    tui_put_str(sf, r, r.x, y, t, u->sel && !cur ? A(BR(TUI_CYAN), TUI_BLACK) : at);
    const int kx = r.x + r.w - 23;
    if (kx > r.x + 20 && lang) tui_put_str(sf, r, kx, y, "LANG", cur ? at : A(BR(TUI_MAGENTA), TUI_BLACK));
    else if (kx > r.x + 20 && data) tui_put_str(sf, r, kx, y, "DATA", cur ? at : A(BR(TUI_BLUE), TUI_BLACK));
    else if (kx > r.x + 20) kinds_col(sf, r, kx, y, u->kinds);
    size_text(u->bytes, sz, sizeof(sz));
    snprintf(t, sizeof(t), "%5s", sz);
    tui_put_str(sf, r, r.x + r.w - 15, y, t, cur ? at : LS_ATTR_DIM);
    const char *mark = u->upd ? "UPDATE" : u->inst == u->count ? "ON CARD" : u->inst ? "PART" : "";
    tui_put_str(sf, r, r.x + r.w - 8, y, mark, cur ? at : A(u->upd ? BR(TUI_YELLOW) : BR(TUI_GREEN), TUI_BLACK));
    if (s_per < 2) return;
    if (data) { tui_put_str(sf, r, r.x + ind + 4, y + 1, data_for(one.id), LS_ATTR_FAINT); return; }
    const int got = ls_packs_catalog_regions(s_row, u->first, u->count < 4 ? u->count : 4);
    t[0] = 0;
    for (int i = 0; i < got; i++) {
        const char *w = lang ? s_row[i].id : pack_words(s_row[i].id);
        if (i && !lang && !strcmp(w, pack_words(s_row[i - 1].id))) continue;      /* a state's second part */
        snprintf(t + strlen(t), sizeof(t) - strlen(t), "%s%s%s", i ? ", " : "", w,
                 s_row[i].installed && u->inst < u->count ? " (on card)" : "");
    }
    if (u->count > 4) snprintf(t + strlen(t), sizeof(t) - strlen(t), "+%d", u->count - 4);
    if ((u->kinds & LS_PK_LIC) && !strstr(t, "FCC"))
        snprintf(t + strlen(t), sizeof(t) - strlen(t), "  %s", LS_TEXT(t_packs_lic_for, "L: FCC licences name heard frequencies"));
    if (lang) snprintf(t + strlen(t), sizeof(t) - strlen(t), "  %s", LS_TEXT(t_packs_lang_for, "MESHTASTIC translator"));
    tui_put_str(sf, r, r.x + ind + 4, y + 1, t, LS_ATTR_FAINT);
}

/* The key to the kind letters, in their colours: "P p25  D dmr ...". */
static void legend(tui_surface *sf, tui_rect r, int y)
{
    static const char *const K[8] = { "P25", "DMR", "NXDN", "FM", "AIR", "WX", "MARINE", "LICENCE" };
    int x = r.x;
    tui_put_str(sf, r, x, y, "KINDS", LS_ATTR_FAINT);
    x += 6;
    for (int i = 0; i < 8 && x + 2 + (int)strlen(K[i]) <= r.x + r.w; i++) {
        tui_put_char(sf, r, x, y, i < 7 ? LS_HERE_GLYPH[i] : 'L', A(i < 7 ? LS_HERE_HUE[i] : BR(TUI_MAGENTA), TUI_BLACK));
        tui_put_str(sf, r, x + 2, y, K[i], LS_ATTR_DIM);
        x += 2 + (int)strlen(K[i]) + 1;
        if (i == 3 && r.w < 44) break;      /* narrow: the first four, the busy ones */
    }
}

/* What ENTER does to the row chosen: a country with states unfolds, a pack is marked. */
static void mark_key(tui_surface *sf, tui_rect *r)
{
    if (!s_nu || s_cur >= s_nvis) return;
    const unit_t *u = &s_u[s_vis[s_cur].u];
    ls_open_key(sf, r, s_vis[s_cur].head ? strcmp(s_open, u->cc) ? "OPEN" : "CLOSE" : u->sel ? "UNMARK" : "MARK", TUI_CYAN);
}
static void carried(void)
{
    const int was = s_cur;
    if (!ls_slide_list(&s_ldrag, s_list, s_per, &s_first, s_nvis, s_rows, &s_cur)) return;
    s_lfree = true;
    if (s_cur != was) aim();
}

static void tree(tui_surface *sf, tui_rect r, const ls_packs_status_t *st)
{
    mark_key(sf, &r);
    if (s_nu && r.h >= 8) {
        legend(sf, r, r.y);
        r.y++; r.h--;
    }
    s_list = r;
    if (!s_nu) {
        int y = r.y + 1;
        tui_put_str(sf, r, r.x, y++, LS_TEXT(t_packs_nolist, "No list of packs on the card yet."), A(BR(HUE), TUI_BLACK));
        tui_put_str(sf, r, r.x, y++, LS_TEXT(t_packs_nolist2, "REFRESH fetches it over Wi-Fi (about 60 KB)."), LS_ATTR_DIM);
        tui_put_str(sf, r, r.x, y++, ls_fit(r.w, LS_TEXT(t_packs_nolist3, "Or copy catalog.txt and packs from the desktop"), "Or copy catalog.txt and packs from a PC"), LS_ATTR_DIM);
        tui_put_str(sf, r, r.x, y++, LS_TEXT(t_packs_nolist4, "to /lakeshark/packs on the card."), LS_ATTR_DIM);
        if (st->state == LS_PACKS_NO_WIFI)
            tui_put_str(sf, r, r.x, y + 1, LS_TEXT(t_packs_nowifi_s, "No Wi-Fi now: join one in LINK."), A(BR(TUI_RED), TUI_BLACK));
        return;
    }
    s_per = ls_tui_compact() || r.h < 10 ? 1 : 2;
    s_rows = r.h / s_per;
    if (s_rows > 0) carried();
    if (!s_lfree) {
        if (s_cur < s_first) s_first = s_cur;
        if (s_cur >= s_first + s_rows) s_first = s_cur - s_rows + 1;
    }
    if (s_first > s_nvis - s_rows) s_first = s_nvis - s_rows;
    if (s_first < 0) s_first = 0;
    for (int k = 0; k < s_rows && s_first + k < s_nvis; k++) row(sf, r, r.y + k * s_per, s_first + k, s_first + k == s_cur);
    if (s_nvis > s_rows) {
        char t[16];
        snprintf(t, sizeof(t), "%d/%d", s_cur + 1, s_nvis);
        tui_put_str(sf, r, r.x + r.w - (int)strlen(t), r.y + r.h - 1, t, LS_ATTR_FAINT);
    }
}

/* The words status() puts on its second line, for the window's status bar. */
static const char *say(const ls_packs_status_t *st, char *t, size_t n)
{
    if (st->state == LS_PACKS_FETCHING || (!s_say[0] && st->state != LS_PACKS_NO_WIFI && st->state != LS_PACKS_FAILED)) {
        ls_packs_status_text(t, n);
        return t;
    }
    if (st->state == LS_PACKS_NO_WIFI) return LS_TEXT(t_packs_nowifi, "No Wi-Fi: join one in LINK (w), or copy packs from the desktop");
    if (st->state == LS_PACKS_FAILED) return LS_TEXT(t_packs_failed, "A download failed; it tries again in 10 min");
    return s_say;
}

static void globe_in(tui_surface *sf, tui_rect r)
{
    s_globe = r;
    char code[8] = "";
    (void)ls_globe_load(OUTLINES);
    if (!s_near && ls_globe_has_shapes()) { s_near = true; aim(); }
    if (s_cur < s_nvis && !s_vis[s_cur].head) code_of(&s_u[s_vis[s_cur].u], code);
    ls_globe_draw(sf, s_globe, fill, NULL, code[0] ? code : NULL, LS_GLOBE_PACKS);
}

/* A desk window: a menu bar (Packs, View) and one toolbar of raised
   buttons (BACK is the title bar's close and Esc); the globe on black glass
   once there is a list to show on it, what is on the card in a group box,
   the packs in a white well under a header, the news in the status bar.
   With no list yet the well says so in two lines, and nothing else is
   drawn: no empty globe. */
#if LS_TUI_HAS_COMPACT
enum { PC_INSTALL = 1, PC_REMOVE, PC_UPDATE, PC_REFRESH, PC_AREA, PC_RADIUS, PC_ZIN, PC_ZOUT, PC_MARK, PC_GLOBE };
static EXT_RAM_BSS_ATTR ls_dui_appbar_t s_dbar;
static EXT_RAM_BSS_ATTR ls_dui_hits_t s_dhits;
static bool s_desk, s_no_globe;
static int s_dn[3];                         /* marked to install, marked to remove, updates */
static const char *s_dkm;

static void desk_menu(ls_dui_menu_t *m, int which)
{
    char t[44];
    if (which == 0) {
        snprintf(t, sizeof(t), "Install the marked packs (%d)", s_dn[0]);
        ls_dui_menu_item(m, t, "I", PC_INSTALL, s_dn[0] ? 0 : LS_DUI_OFF);
        snprintf(t, sizeof(t), "Remove the marked packs (%d)", s_dn[1]);
        ls_dui_menu_item(m, t, "X", PC_REMOVE, s_dn[1] ? 0 : LS_DUI_OFF);
        snprintf(t, sizeof(t), "Update all (%d)", s_dn[2]);
        ls_dui_menu_item(m, t, "U", PC_UPDATE, s_dn[2] ? 0 : LS_DUI_OFF);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Mark or unmark the row", "Space", PC_MARK, s_nvis ? 0 : LS_DUI_OFF);
        ls_dui_menu_item(m, "Install my area by GPS", "A", PC_AREA, 0);
        snprintf(t, sizeof(t), "Radius: %s", s_dkm ? s_dkm : "");
        ls_dui_menu_item(m, t, "K", PC_RADIUS, 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Refresh the list", "R", PC_REFRESH, 0);
    } else {
        ls_dui_menu_item(m, "Globe", NULL, PC_GLOBE, s_no_globe ? 0 : LS_DUI_CHECK);
        ls_dui_menu_item(m, "Zoom in", "+", PC_ZIN, s_no_globe ? LS_DUI_OFF : 0);
        ls_dui_menu_item(m, "Zoom out", "-", PC_ZOUT, s_no_globe ? LS_DUI_OFF : 0);
    }
}

/* The list's column titles, where row() puts its columns. */
static void list_head(tui_surface *sf, tui_rect r)
{
    const uint8_t at = ls_ink(LS_INK_KEY, A(TUI_BLACK, TUI_WHITE));
    tui_fill(sf, tui_rect_make(r.x - 1, r.y, r.w + 2, 1), ' ', at);
    tui_put_str(sf, r, r.x + 4, r.y, "Region", at);
    if (r.w - 23 > 20) tui_put_str(sf, r, r.x + r.w - 23, r.y, "Kinds", at);
    tui_put_str(sf, r, r.x + r.w - 15, r.y, " Size", at);
    tui_put_str(sf, r, r.x + r.w - 8, r.y, "State", at);
}

static void draw_desk(tui_surface *sf, tui_rect a, const ls_packs_status_t *st, const char *km, bool wide)
{
    s_desk = true;
    s_dkm = km;
    s_dhits.n = 0;
    s_zin = s_zout = tui_rect_make(0, 0, 0, 0);
    tui_fill(sf, a, ' ', A(TUI_WHITE, TUI_BLACK));
    static const char *const TITLES[] = { "Packs", "View" };
    ls_dui_appbar_draw(sf, tui_rect_make(a.x, a.y, a.w, 1), &s_dbar, TITLES, 2, HUE, desk_menu);
    /* The toolbar and the shadow under its buttons: two rows. */
    const tui_rect tb = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, 1);
    char l0[24], l1[24], l2[24], l5[24];
    snprintf(l0, sizeof(l0), "&Install %d", s_dn[0]);
    snprintf(l1, sizeof(l1), "Remove %d", s_dn[1]);
    snprintf(l2, sizeof(l2), "&Update %d", s_dn[2]);
    snprintf(l5, sizeof(l5), "Radius %s", km);
    int x = tb.x;
    x += ls_dui_tbtn(sf, tb, x, l0, PC_INSTALL, LS_DUI_B_BASE | (s_dn[0] ? 0 : LS_DUI_B_OFF), &s_dhits);
    x += ls_dui_tbtn(sf, tb, x, l1, PC_REMOVE, LS_DUI_B_BASE | (s_dn[1] ? 0 : LS_DUI_B_OFF), &s_dhits);
    x += ls_dui_tbtn(sf, tb, x, l2, PC_UPDATE, LS_DUI_B_BASE | (s_dn[2] ? 0 : LS_DUI_B_OFF), &s_dhits);
    x += ls_dui_tsep(sf, tb, x);
    x += ls_dui_tbtn(sf, tb, x, "&Refresh", PC_REFRESH, LS_DUI_B_BASE, &s_dhits);
    x += ls_dui_tsep(sf, tb, x);
    x += ls_dui_tbtn(sf, tb, x, "My &area", PC_AREA, LS_DUI_B_BASE | (st->state == LS_PACKS_FETCHING ? LS_DUI_B_OFF : 0), &s_dhits);
    x += ls_dui_tbtn(sf, tb, x, l5, PC_RADIUS, LS_DUI_B_BASE, &s_dhits);
    const tui_rect body = tui_rect_make(a.x + 1, a.y + 3, a.w - 2, a.h - 4);
    char t[80];
    ls_tui_status_set(say(st, t, sizeof(t)), NULL);
    const int gh = 4;
    const bool globe = wide && s_nu && !s_no_globe;
    tui_rect list = body;
    if (globe) {
        const int lw = body.w * 2 / 5;
        const tui_rect g = ls_dui_glass(sf, tui_rect_make(body.x, body.y, lw, body.h - gh));
        globe_in(sf, g);
        const tui_rect c = ls_dui_group(sf, tui_rect_make(body.x, body.y + body.h - gh, lw, gh), "On card");
        status(sf, tui_rect_make(c.x + 1, c.y, c.w - 2, 2), st);
        list = tui_rect_make(body.x + lw + 1, body.y, body.w - lw - 1, body.h);
    } else {
        s_globe = tui_rect_make(body.x, body.y, 0, 0);
        const tui_rect c = ls_dui_group(sf, tui_rect_make(body.x, body.y, body.w, gh), "On card");
        status(sf, tui_rect_make(c.x + 1, c.y, c.w - 2, 2), st);
        list = tui_rect_make(body.x, body.y + gh, body.w, body.h - gh);
    }
    const tui_rect in = ls_dui_well(sf, list, NULL);
    if (!s_nu) {
        s_list = in;
        ls_dui_empty(sf, in, LS_TEXT(t_packs_nolist, "No list of packs on the card yet."),
                     st->state == LS_PACKS_NO_WIFI ? LS_TEXT(t_packs_nowifi_s, "No Wi-Fi now: join one in LINK.")
                                                   : "Refresh fetches it over Wi-Fi, or copy catalog.txt to /lakeshark/packs.");
        return;
    }
    list_head(sf, tui_rect_make(in.x + 1, in.y, in.w - 2, 1));
    tree(sf, tui_rect_make(in.x + 1, in.y + 1, in.w - 2, in.h - 1), st);
}
#endif /* LS_TUI_HAS_COMPACT */
static void globe_drag(void)
{
    /* A finger that went down on the globe (not on its zoom keys) turns it. */
    int sc, sr, fc, fr;
    if (s_globe.h > 0 && ls_tui_touch_held(&sc, &sr, &fc, &fr)) {
        if (!s_gd.held && tui_rect_contains(s_globe, sc, sr) && !tui_rect_contains(s_zin, sc, sr) &&
            !tui_rect_contains(s_zout, sc, sr)) {
            s_gd.held = true; s_gd.moved = false;
            ls_globe_view(&s_gd.lat0, &s_gd.lon0, NULL);
        }
        if (s_gd.held && (fc != sc || fr != sr)) {
            s_gd.moved = true;
            ls_globe_drag(s_gd.lat0, s_gd.lon0, fc - sc, fr - sr);
        }
    } else {
        if (s_gd.held && s_gd.moved) s_gd.lift_us = esp_timer_get_time();
        s_gd.held = s_gd.moved = false;
    }
}

/* The globe and the one key that gets what is around here; every pack as a
   list on the second page. Marked places turn the keys into theirs. */
static int s_sq_page;
static tui_rect s_sq_key[2], s_sq_tab[2];
static char s_sq_do[2];
static void sq_foot(tui_surface *sf, tui_rect a, int i, int count, char what, const char *label, const char *value, uint8_t hue)
{
    s_sq_do[i] = what;
    s_sq_key[i] = sq_footer_key(sf, a, i, count, label, value, hue, false);
}
/* What is in it, in words, each kind in the colour HERE gives it. */
static void sq_kinds(tui_surface *sf, tui_rect r, int x, int y, uint16_t kinds)
{
    for (int i = 0; i < LS_PK_COUNT; i++) {
        if (!(kinds & (1u << i))) continue;
        const char *k = ls_pack_kind_name(i);
        if (x + (int)strlen(k) > r.x + r.w) return;
        tui_put_str(sf, r, x, y, k, A(LS_HERE_HUE[i], TUI_BLACK));
        x += (int)strlen(k) + 1;
    }
    if (kinds & LS_PK_LIC && x + 3 <= r.x + r.w) tui_put_str(sf, r, x, y, "FCC", SQ_BRIGHT(TUI_MAGENTA));
}
static void sq_unit(tui_surface *sf, tui_rect r, int y, int v, bool list)
{
    const unit_t *u = &s_u[s_vis[v].u];
    const bool head = s_vis[v].head, lang = is_lang(u), data = is_data(u);
    char code[8], name[32] = "", t[64], sz[12];
    ls_pack_region_t one;
    code_of(u, code);
    if (head) code[2] = 0;
    if (data && !head && ls_packs_catalog_regions(&one, u->first, 1) > 0) snprintf(name, sizeof(name), "%s", one.id);
    else if (lang || data) snprintf(name, sizeof(name), "%s", head ? lang ? "LANGUAGES" : "APP DATA" : lang_name(u->sub));
    else {
        ls_globe_region(code, name, sizeof(name), NULL, NULL);
        if (!name[0] && !head && !strcmp(u->cc, "US") && u->sub[0]) snprintf(name, sizeof(name), "%s", us_state(u->sub));
        if (!name[0] && (head || !u->sub[0])) snprintf(name, sizeof(name), "%s", country(u->cc));
        if (!name[0]) snprintf(name, sizeof(name), "%s", !strcmp(u->cc, "--") ? "everywhere" : code);
    }
    int states = 1, on = u->inst > 0;
    uint32_t bytes = u->bytes;
    if (head) {
        states = on = 0; bytes = 0;
        for (int i = s_vis[v].u; i < s_nu && !strcmp(s_u[i].cc, u->cc); i++) { states++; on += s_u[i].inst > 0; bytes += s_u[i].bytes; }
    }
    const int x = r.x + (!list ? 0 : head || !u->sub[0] || data || lang ? 2 : 4), end = r.x + r.w - (list ? 2 : 0);
    if (list && head) tui_put_char(sf, r, r.x, y, strcmp(s_open, u->cc) ? '+' : '-', SQ_BRIGHT(HUE));
    else if (list && u->sel) for (int i = 0; i < 2; i++) tui_put_char(sf, r, r.x, y + i, '|', SQ_BRIGHT(TUI_CYAN));
    tui_put_str(sf, r, x, y, name, SQ_BRIGHT(u->sel && !head ? TUI_CYAN : head ? HUE : TUI_WHITE));
    size_text(bytes, sz, sizeof(sz));
    if (head) snprintf(t, sizeof(t), "%d of %d on card", on, states);
    else if (u->sel) snprintf(t, sizeof(t), "MARKED");
    else snprintf(t, sizeof(t), "%s", u->upd ? "UPDATE" : u->inst == u->count ? "ON CARD" : u->inst ? "PART OF IT" : "");
    tui_put_str(sf, r, end - (int)strlen(t), y, t, SQ_BRIGHT(u->sel && !head ? TUI_CYAN : u->upd && !head ? TUI_YELLOW : TUI_GREEN));
    if (head) snprintf(t, sizeof(t), lang ? "for the MESHTASTIC translator" : data ? "files the apps read" : "%d places", states);
    else if (data) snprintf(t, sizeof(t), "%s", data_for(one.id));
    else if (lang) snprintf(t, sizeof(t), "%s to and from English", u->sub);
    else { t[0] = 0; sq_kinds(sf, tui_rect_make(x, y + 1, end - x - 7, 1), x, y + 1, u->kinds); }
    tui_put_str(sf, tui_rect_make(x, y + 1, end - x - 7, 1), x, y + 1, t, LS_ATTR_DIM);
    tui_put_str(sf, r, end - (int)strlen(sz), y + 1, sz, LS_ATTR_DIM);
}
static void draw_square(tui_surface *sf, tui_rect a, const ls_packs_status_t *st, const ls_btn_t *bar)
{
    static const char *const TAB[2] = {"GLOBE", "LIST"};
    char t[96], b[16];
    const int gs = ls_globe_load(OUTLINES);
    const bool shapes = gs == LS_GLOBE_READY || ls_globe_has_shapes(), list = s_nu && (s_sq_page || !(shapes || gs == LS_GLOBE_LOADING));
    const bool gone = sq_no_wifi_module(), off = !gone && st->state == LS_PACKS_NO_WIFI, busy = st->state == LS_PACKS_FETCHING;
    const int keys = a.y + a.h - 4;
    memset(s_sq_key, 0, sizeof(s_sq_key));
    s_zin = s_zout = s_list = s_globe = tui_rect_make(0, 0, 0, 0);
    ls_btn_bar_raised_slot(sf, tui_rect_make(a.x, a.y, a.w, 0), bar, 4, -1, LS_BTN_SLOT_SCREEN);
    size_text(s_used, b, sizeof(b));
    if (st->updatable) snprintf(t, sizeof(t), "%u to update", st->updatable);
    else snprintf(t, sizeof(t), "%u on card, %sB", st->installed, b);
    /* the globe is a page once the card has the outlines MAP brings */
    memset(s_sq_tab, 0, sizeof(s_sq_tab));
    const int th = shapes || gs == LS_GLOBE_LOADING ? SQ_TAB_ROWS : 1;
    if (th == SQ_TAB_ROWS) sq_tabs(sf, a, TAB, 2, s_sq_page, t, s_sq_tab);
    else sq_rule(sf, tui_rect_make(a.x + 1, a.y, a.w - 2, 1), a.y, "PACKS", t, HUE);

    /* the line over the keys: bytes that arrive, or why none can */
    const tui_rect in = tui_rect_make(a.x + 2, a.y, a.w - 4, a.h);
    const int ly = keys - 1;
    if (busy && st->total) {
        char c[12];
        size_text(st->got, b, sizeof(b)); size_text(st->total, c, sizeof(c));
        snprintf(t, sizeof(t), "%s of %s", b, c);
        const int w = in.w - (int)strlen(t) - 2, f = (int)((uint64_t)st->got * w / st->total);
        for (int x = 0; x < w; x++) tui_put_char(sf, in, in.x + x, ly, x < f ? '=' : '.', x < f ? SQ_BRIGHT(TUI_GREEN) : LS_ATTR_FAINT);
        tui_put_str(sf, in, in.x + in.w - (int)strlen(t), ly, t, SQ_BRIGHT(TUI_GREEN));
    } else {
        uint8_t hue = TUI_YELLOW;
        if (gone) snprintf(t, sizeof(t), s_nu ? "NO WI-FI ADD-ON" : "NO WI-FI ADD-ON, packs come on a card");
        else if (off) snprintf(t, sizeof(t), "NO WI-FI");
        else if (st->state == LS_PACKS_FAILED) snprintf(t, sizeof(t), "a download failed, next try in 10 min");
        else { snprintf(t, sizeof(t), "%s", s_say); hue = TUI_CYAN; }
        tui_put_str(sf, in, in.x, ly, t, SQ_BRIGHT(hue));
    }

    const int nm = marked(false), nr = marked(true);
    double la, lo;
    int end = keys - 1;
    if (busy) {
        if (st->m) snprintf(t, sizeof(t), "%u of %u", st->n, st->m); else snprintf(t, sizeof(t), "the list");
        sq_foot(sf, a, 0, 1, 0, "GETTING", t, TUI_GREEN);
    } else if (nm || nr) {
        snprintf(t, sizeof(t), nm == 1 ? "%d pack" : "%d packs", nm);
        if (nm && !gone) sq_foot(sf, a, 0, 2, off ? 'w' : 'i', off ? "WI-FI" : "GET THESE", off ? "join a network" : t, off ? TUI_YELLOW : TUI_GREEN);
        else if (nm) sq_foot(sf, a, 0, nr ? 2 : 1, 'c', "UNMARK", t, TUI_CYAN);
        snprintf(t, sizeof(t), nr == 1 ? "%d pack" : "%d packs", nr);
        if (nr) sq_foot(sf, a, 1, nm ? 2 : 1, 'x', "REMOVE", t, TUI_RED);
        else if (!gone) sq_foot(sf, a, 1, 2, 'c', "UNMARK", "all of them", TUI_CYAN);
    } else if (off && link_app() >= 0) sq_foot(sf, a, 0, 1, 'w', "WI-FI", "join a network", TUI_YELLOW);
    else if (gone) end = a.y + a.h - 1;
    else if (!s_nu) sq_foot(sf, a, 0, 1, 'r', "GET THE LIST", "60 KB of names", TUI_GREEN);
    else if (st->updatable) {
        snprintf(t, sizeof(t), st->updatable == 1 ? "%u pack" : "%u packs", st->updatable);
        sq_foot(sf, a, 0, 2, 'u', "UPDATE", t, TUI_YELLOW);
        sq_foot(sf, a, 1, 2, 'a', "MY AREA", radius_text(b, sizeof(b)), TUI_GREEN);
    } else if (ls_location_here(&la, &lo) == LS_LOC_SRC_NONE) {      /* no radius round nowhere */
        if (th == SQ_TAB_ROWS) sq_foot(sf, a, 0, 1, 'p', list ? "THE GLOBE" : "THE LIST", "tap a place to mark it", TUI_GREEN);
        else end = a.y + a.h - 1;
    } else {
        snprintf(t, sizeof(t), "within %s", radius_text(b, sizeof(b)));
        sq_foot(sf, a, 0, 2, 'a', "GET MY AREA", t, TUI_GREEN);
        sq_foot(sf, a, 1, 2, 'k', "RADIUS", radius_text(b, sizeof(b)), TUI_CYAN);
    }
    if (gone) {     /* nothing under it: the line goes to the foot */
        if (end > keys) { tui_fill(sf, tui_rect_make(in.x, ly, in.w, 1), ' ', TUI_DEFAULT_ATTR);
            tui_put_str(sf, in, in.x + (in.w - (s_nu ? 15 : 37)) / 2, end - 1, s_nu ? "NO WI-FI ADD-ON" : "NO WI-FI ADD-ON, packs come on a card", SQ_BRIGHT(TUI_YELLOW)); end -= 1; }
    }

    if (list) {
        tui_rect l = tui_rect_make(a.x, a.y + th, a.w, end - a.y - th);
        mark_key(sf, &l);
        s_list = tui_rect_make(a.x + 1, l.y, a.w - 2, l.h / 2 * 2);
        s_per = 2;
        s_rows = s_list.h / 2;
        carried();
        if (!s_lfree) {
            if (s_cur < s_first) s_first = s_cur;
            if (s_cur >= s_first + s_rows) s_first = s_cur - s_rows + 1;
        }
        if (s_first > s_nvis - s_rows) s_first = s_nvis - s_rows;
        if (s_first < 0) s_first = 0;
        for (int k = 0; k < s_rows && s_first + k < s_nvis; k++) sq_unit(sf, s_list, s_list.y + k * 2, s_first + k, true);
        sq_place(sf, s_list, s_first, s_nvis, s_rows, HUE);
        return;
    }
    const int gh = end - a.y - th - (s_nu ? 3 : 1);
    s_globe = tui_rect_make(a.x + 1, a.y + th, a.w - 2, gh);
    s_zin = tui_rect_make(a.x + a.w - 7, a.y + th + 1, 6, 3);
    s_zout = tui_rect_make(a.x + a.w - 7, a.y + th + 4, 6, 3);
    globe_drag();
    char code[8] = "";
    if (s_cur < s_nvis && !s_vis[s_cur].head) code_of(&s_u[s_vis[s_cur].u], code);
    ls_globe_draw(sf, s_globe, fill, NULL, code[0] ? code : NULL, LS_GLOBE_PACKS);
    if (shapes) {
        for (int z = 0; z < 2; z++) {
            const tui_rect r = z ? s_zout : s_zin;
            sq_key(sf, a, r, z ? "-" : "+", NULL, TUI_CYAN, false);
        }
    } else { s_zin = s_zout = tui_rect_make(0, 0, 0, 0); }
    if (!s_nu) tui_put_str(sf, a, a.x + (a.w - 26) / 2, end - 1, "no list of packs here yet", SQ_INK(TUI_WHITE));
    else if (s_cur < s_nvis) sq_unit(sf, in, end - 3, s_cur, false);
}

/* A tall or a wide glass with no list yet: the globe as large as the shape
   lets it be, what the packs are about, and the one key. */
static tui_rect s_first_key;
static char s_first_do;
static void first_page(tui_surface *sf, tui_rect a, const ls_packs_status_t *st, bool wide)
{
    const bool gone = sq_no_wifi_module(), off = !gone && st->state == LS_PACKS_NO_WIFI, busy = st->state == LS_PACKS_FETCHING;
    s_zin = s_zout = s_list = tui_rect_make(0, 0, 0, 0);
    const int kh = wide ? 9 : a.h >= 44 ? 9 : 7;
    tui_rect r;
    if (wide) {
        s_globe = tui_rect_make(a.x, a.y, a.w / 2, a.h);
        r = tui_rect_make(a.x + a.w / 2 + 2, a.y + 1, a.w - a.w / 2 - 3, a.h - 2);
        tui_rect hole;
        if (ls_tui_cutout(&hole) && hole.x > r.x && hole.x < r.x + r.w) r.w = hole.x - 1 - r.x;
    } else {
        s_globe = tui_rect_make(a.x, a.y, a.w, a.h - kh - 7);
        r = tui_rect_make(a.x + 1, a.y + s_globe.h, a.w - 2, a.h - s_globe.h);
    }
    globe_drag();
    globe_in(sf, s_globe);

    /* The kinds a pack can hold, in the marks and colours they have on MAP and in HERE. */
    static const char *const K[7] = { "P25", "DMR", "NXDN", "FM", "AIR", "WEATHER", "MARINE" };
    int y = r.y;
    if (wide) {
        for (int i = 0; i < 7 && y < r.y + r.h - kh - 5; i++, y++) {
            tui_put_char(sf, r, r.x + 1, y, LS_HERE_GLYPH[i], A(LS_HERE_HUE[i], TUI_BLACK));
            tui_put_str(sf, r, r.x + 4, y, K[i], A(LS_HERE_HUE[i], TUI_BLACK));
        }
    } else {
        int x = r.x;
        for (int i = 0; i < 7; i++) {
            const int w = 2 + (int)strlen(K[i]);
            if (x + w > r.x + r.w) { x = r.x; y++; }
            tui_put_char(sf, r, x, y, LS_HERE_GLYPH[i], A(LS_HERE_HUE[i], TUI_BLACK));
            tui_put_str(sf, r, x + 2, y, K[i], A(LS_HERE_HUE[i], TUI_BLACK));
            x += w + 2;
        }
    }

    s_first_key = tui_rect_make(r.x, r.y + r.h - kh, r.w, kh);
    s_first_do = busy || gone ? 0 : off ? 'w' : 'r';
    char t[64], b[16], c[16];
    size_text(s_used, b, sizeof(b));
    snprintf(t, sizeof(t), "ON CARD %u pack%s  %sB", st->installed, st->installed == 1 ? "" : "s", b);
    tui_put_str(sf, r, r.x, s_first_key.y - 3, t, ls_ink(LS_INK_STRONG, A(BR(TUI_WHITE), TUI_BLACK)));
    const char *say = gone ? "No Wi-Fi add-on: packs come on a card" : st->state == LS_PACKS_FAILED ? LS_TEXT(t_packs_failed, "A download failed; it tries again in 10 min")
                    : s_say[0] ? s_say : off ? "Not on a Wi-Fi network" : "No list of packs on the card yet";
    if (!busy)
        tui_put_str(sf, r, r.x, s_first_key.y - 2, ls_fit(r.w, say, "No list yet"),
                    A(gone || off || st->state == LS_PACKS_FAILED ? BR(TUI_YELLOW) : TUI_WHITE, TUI_BLACK));
    if (gone) { s_first_key = tui_rect_make(0, 0, 0, 0); return; }
    const uint8_t hue = off ? TUI_YELLOW : TUI_GREEN;
    const char *word = busy ? "GETTING" : off ? "WI-FI" : "GET THE LIST", *under = off ? "join a network" : "about 60 KB";
    ls_fill_dither(sf, s_first_key, busy ? LS_DITHER_MEDIUM : LS_DITHER_LIGHT, hue);
    ls_panel_box(sf, s_first_key, NULL, hue);
    const int w = ls_calls_big_width(word), my = s_first_key.y + (kh - 5) / 2;
    tui_fill(sf, tui_rect_make(s_first_key.x + (s_first_key.w - w) / 2 - 1, my, w + 2, 5), ' ', A(TUI_WHITE, TUI_BLACK));
    ls_calls_big_text(sf, s_first_key, s_first_key.x + (s_first_key.w - w) / 2, my, word, A(BR(TUI_WHITE), TUI_BLACK));
    if (busy) {
        size_text(st->got, b, sizeof(b)); size_text(st->total, c, sizeof(c));
        if (st->total) snprintf(t, sizeof(t), "%sB of %sB", b, c);
        else snprintf(t, sizeof(t), "%sB", b);
        if (st->total) ls_meter_ascii(sf, r, r.x, s_first_key.y - 2, r.w, (float)st->got / (float)st->total, TUI_YELLOW);
        under = t;
    }
    tui_put_str(sf, s_first_key, s_first_key.x + (s_first_key.w - (int)strlen(under)) / 2, my + 4, under, A(BR(hue), TUI_BLACK));
}

static void draw(tui_surface *sf, tui_rect a)
{
    ls_packs_status_t st;
    ls_packs_status(&st);
    if (s_ncat != ls_packs_catalog_regions(NULL, 0, 0) || s_inst != st.installed || s_upd != st.updatable) {
        build();
        s_inst = st.installed; s_upd = st.updatable;
    }
    if (ls_tui_is_square()) nearest();
    visible();
    s_wkey = tui_rect_make(0, 0, 0, 0);
    /* Open on the region the board is in, its country unfolded. */
    if (s_find_here && s_nu) {
        ls_location_t l;
        ls_location_get(&l);
        s_find_here = false;
        if (l.region[0]) {
            snprintf(s_open, sizeof(s_open), "%.2s", l.region);
            visible();
            for (int v = 0; v < s_nvis; v++) {
                const unit_t *u = &s_u[s_vis[v].u];
                if (!s_vis[v].head && !strncmp(u->cc, l.region, 2) && (!u->sub[0] || !strcmp(u->sub, l.region + 3))) { s_cur = v; break; }
            }
            s_first = s_cur - 2;
            if (s_first < 0) s_first = 0;
            aim();
        }
    }
    const bool compact = ls_tui_compact(), wide = a.w > a.h * 2 && a.w >= 90;
    const int nm = marked(false), nr = marked(true), nu = total_upd();
    char vi[8], vr[8], vu[8], km[12];
    snprintf(vi, sizeof(vi), "%d", nm); snprintf(vr, sizeof(vr), "%d", nr); snprintf(vu, sizeof(vu), "%d", nu);
    ls_dist_text(km, sizeof(km), reach_km() * 1000.0);
    const ls_btn_t bar[4] = {
        { "INSTALL", vi, 'i', nm > 0, !nm, false },
        { "REMOVE", vr, 'x', false, !nr, false },
        { "UPDATE", vu, 'u', nu > 0, !nu, nu > 0 },
        { "REFRESH", NULL, 'r', false, false, false },
    };
    if (ls_tui_is_square()) { draw_square(sf, a, &st, bar); return; }
#if LS_TUI_HAS_COMPACT
    s_desk = false;
    if (compact) {
        s_dn[0] = nm; s_dn[1] = nr; s_dn[2] = nu;
        draw_desk(sf, a, &st, km, wide);
        ls_dui_appbar_popup(sf, a, &s_dbar);
        return;
    }
#endif
    s_first_key = tui_rect_make(0, 0, 0, 0);
    if (!s_nu && a.w >= 44 && a.h >= 20) {
        ls_btn_bar_raised_slot(sf, tui_rect_make(a.x, a.y, a.w, 0), NULL, 0, -1, LS_BTN_SLOT_SCREEN);
        ls_btn_bar_raised_slot(sf, tui_rect_make(a.x, a.y, a.w, 0), NULL, 0, -1, LS_BTN_SLOT_QUICK);
        first_page(sf, a, &st, wide);
        return;
    }
    const int bh = compact ? 1 : ls_btn_raised_height(a, 4);
    ls_btn_bar_raised_slot(sf, tui_rect_make(a.x, a.y + a.h - bh, a.w, bh), bar, 4, -1, LS_BTN_SLOT_SCREEN);
    const tui_rect body = tui_rect_make(a.x, a.y, a.w, a.h - bh - 1);
    tui_rect left = body, right = body;
    if (wide) {
        /* before there is a list the globe has the whole left half, and what to
           do about it stands on the right */
        left.w = body.w * (s_nu ? 2 : 1) / (s_nu ? 5 : 2); right.x = left.x + left.w + 1; right.w = body.w - left.w - 1;
        tui_rect hole;                   /* a landscape camera hole at the edge: the tree stops short of it */
        if (ls_tui_cutout(&hole) && hole.x > right.x && hole.x < right.x + right.w) right.w = hole.x - 1 - right.x;
    }
    /* The globe in the wide column a window has too; stacked windows keep the rows for the list. */
    const bool lone = wide && !compact && !s_nu;
    const int gh = lone ? left.h : wide ? left.h - (compact ? 4 : 8) : compact ? 0 : !s_nu && body.h >= 44 ? body.h - 18 : body.h >= 56 ? 18 : body.h >= 40 ? 12 : 0;
    s_globe = tui_rect_make(left.x, left.y, left.w, gh > 0 ? gh : 0);
    /* zoom keys on the globe's top edge, right: a finger's width each, the
       row under them takes the touch too */
    s_zin = s_zout = tui_rect_make(0, 0, 0, 0);
    const int zx = s_globe.x + s_globe.w - 12;
    if (gh > 0 && s_globe.w >= 16) {
        s_zin = tui_rect_make(zx, s_globe.y, 5, 2);
        s_zout = tui_rect_make(zx + 6, s_globe.y, 5, 2);
    }
    globe_drag();
    if (gh > 0) {
        globe_in(sf, s_globe);
        if (s_zin.w) {
            const uint8_t kc = ls_ink(LS_INK_KEY, A(TUI_BLACK, TUI_WHITE));
            tui_put_str(sf, s_globe, zx, s_globe.y, "  +  ", kc);
            tui_put_str(sf, s_globe, zx + 6, s_globe.y, "  -  ", kc);
            tui_put_str(sf, s_globe, zx, s_globe.y + 1, "     ", kc);
            tui_put_str(sf, s_globe, zx + 6, s_globe.y + 1, "     ", kc);
        }
    }
    if (lone) left = tui_rect_make(right.x + 1, right.y + 1, right.w - 2, right.h - 1);
    int y = left.y + (gh > 0 && !lone ? gh : 0);
    status(sf, tui_rect_make(left.x, y, left.w, 2), &st);
    y += 2;
    const ls_btn_t mine[2] = {
        { "INSTALL MY AREA", LS_TEXT(t_packs_around, "by GPS"), 'a', false, st.state == LS_PACKS_FETCHING, false },
        { "RADIUS", km, 'k', false, false, false },
    };
    const int mh = compact ? 1 : 3;
    tui_rect mr = tui_rect_make(left.x, y, left.w, mh);
    ls_btn_bar_raised_slot(sf, mr, mine, 2, -1, LS_BTN_SLOT_QUICK);
    y += mh;
    if (!compact && !st.installed) {
        tui_put_str(sf, tui_rect_make(left.x, y, left.w, 1), left.x, y,
                    ls_fit(left.w, LS_TEXT(t_packs_users, "P25, FM and FREQS read these in HERE: near you"), "HERE in P25, FM and FREQS reads these"), LS_ATTR_DIM);
        y++;
    }
    y += 1;
    if (!wide) right = tui_rect_make(body.x, y, body.w, body.y + body.h - y);
    if (lone) right = tui_rect_make(left.x, y + 2, left.w, body.y + body.h - y - 2);
    tui_hline(sf, a, right.x, right.y - 1, right.w, '-', ls_ink(LS_INK_RULE, LS_ATTR_FAINT));
    tree(sf, right, &st);
}

/* ---------------------------------------------------------------- input -- */

static void toggle(int v)
{
    if (v < 0 || v >= s_nvis) return;
    if (s_vis[v].head) {
        const char *cc = s_u[s_vis[v].u].cc;
        if (strcmp(s_open, cc)) snprintf(s_open, sizeof(s_open), "%s", cc);
        else s_open[0] = 0;
    } else s_u[s_vis[v].u].sel ^= 1;
    s_say[0] = 0;
    ls_globe_refill();
}

static void zoom(bool in)
{
    float la, lo, z;
    ls_globe_view(&la, &lo, &z);
    ls_globe_target(la, lo, in ? z * 1.6f : z / 1.6f);
}

static void move(int d)
{
    s_lfree = false;
    s_cur += d;
    if (s_cur < 0) s_cur = 0;
    if (s_cur >= s_nvis) s_cur = s_nvis ? s_nvis - 1 : 0;
    aim();
}

static void button(int b)
{
    if (b == 0) act(0);
    else if (b == 1) act(1);
    else if (b == 2) act(2);
    else if (b == 3) { ls_packs_refresh_catalog(); snprintf(s_say, sizeof(s_say), "%s", LS_TEXT(t_packs_asked, "asked for the list")); }
    else if (b == 4) back();
}

#if LS_TUI_HAS_COMPACT
static void desk_run(int c)
{
    switch (c) {
    case PC_INSTALL: button(0); break;
    case PC_REMOVE: button(1); break;
    case PC_UPDATE: button(2); break;
    case PC_REFRESH: button(3); break;
    case PC_AREA: area(); break;
    case PC_RADIUS: s_km_i = (s_km_i + 1) % 4; break;
    case PC_ZIN: zoom(true); break;
    case PC_ZOUT: zoom(false); break;
    case PC_MARK: toggle(s_cur); break;
    case PC_GLOBE: s_no_globe = !s_no_globe; break;
    default: break;
    }
}
#endif

static bool key(ls_tk_t k, char ch)
{
#if LS_TUI_HAS_COMPACT
    if (s_desk) {
        const int r = ls_dui_appbar_key(&s_dbar, k, ch);
        if (r >= 0) { desk_run(r); return true; }
        if (r == LS_DUI_NONE) return true;
    }
#endif
    if (k == LS_TK_WHEEL_UP || k == LS_TK_UP) { move(-1); return true; }
    if (k == LS_TK_WHEEL_DOWN || k == LS_TK_DOWN) { move(1); return true; }
    if (k == LS_TK_PGUP || k == LS_TK_PGDN) { move(k == LS_TK_PGUP ? -s_rows : s_rows); return true; }
    if (k == LS_TK_ENTER || (k == LS_TK_CHAR && ch == ' ')) { toggle(s_cur); return true; }
    if (k == LS_TK_ESC || k == LS_TK_BACKSPACE) { back(); return true; }
    if (k != LS_TK_CHAR) return false;
    if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
    const char *p = strchr("ixurb", ch);
    if (p) { button((int)(p - "ixurb")); return true; }
    if (ch == 'a') { area(); return true; }
    if (ch == 'k') { s_km_i = (s_km_i + 1) % 4; return true; }
    if (ch == 'w') { open_link(); return true; }
    if (ch == '+' || ch == '=' || ch == '-') { zoom(ch != '-'); return true; }
    return false;
}

static bool touch(int col, int row)
{
#if LS_TUI_HAS_COMPACT
    if (s_desk) {
        int r = ls_dui_appbar_tap(&s_dbar, col, row);
        if (r == LS_DUI_PASS) r = ls_dui_hits_at(&s_dhits, col, row);
        if (r >= 0) { desk_run(r); return true; }
        if (r == LS_DUI_NONE) return true;
    }
#endif
    if (ls_open_key_hit(col, row)) return key(LS_TK_ENTER, 0);
    if (ls_tui_is_square()) {
        for (int i = 0; i < 2; i++) if (tui_rect_contains(s_sq_key[i], col, row)) {
            if (s_sq_do[i] == 'c') { for (int u = 0; u < s_nu; u++) s_u[u].sel = 0; ls_globe_refill(); }
            else if (s_sq_do[i] == 'p') s_sq_page = !s_sq_page;
            else if (s_sq_do[i]) (void)key(LS_TK_CHAR, s_sq_do[i]);
            return true;
        }
        const int tab = sq_tab_hit(s_sq_tab, 2, col, row);
        if (tab >= 0) { s_sq_page = tab; return true; }
    }
    if (s_wkey.w && tui_rect_contains(s_wkey, col, row)) { open_link(); return true; }
    if (tui_rect_contains(s_first_key, col, row)) { if (s_first_do) (void)key(LS_TK_CHAR, s_first_do); return true; }
    int b = ls_btn_hit_slot(col, row, LS_BTN_SLOT_SCREEN);
    if (b >= 0) { if (ls_btn_enabled(LS_BTN_SLOT_SCREEN, b)) button(b); return true; }
    b = ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK);
    if (b == 0) { area(); return true; }
    if (b == 1) { s_km_i = (s_km_i + 1) % 4; return true; }
    if (tui_rect_contains(s_zin, col, row) || tui_rect_contains(s_zout, col, row)) {
        zoom(tui_rect_contains(s_zin, col, row));
        return true;
    }
    if (tui_rect_contains(s_list, col, row) && s_nvis) {
        if (ls_slide_pick_tap_is_lift(&s_ldrag)) return true;     /* the end of a scroll, not a pick */
        const int v = s_first + (row - s_list.y) / (s_per ? s_per : 1);
        if (v < s_nvis) { s_cur = v; toggle(v); aim(); }
        return true;
    }
    char code[8];
    /* the lift of a finger that turned the globe */
    if (s_gd.moved || (s_gd.lift_us && esp_timer_get_time() - s_gd.lift_us < 250000)) return true;
    if (s_globe.h > 0 && tui_rect_contains(s_globe, col, row) && ls_globe_hit(col, row, code, NULL, NULL) >= 0) {
        /* A state marks itself; a country without states too; a country
           with states unfolds them. */
        const bool st = code[2] == '-';
        snprintf(s_open, sizeof(s_open), "%.2s", code);
        visible();
        for (int v = 0; v < s_nvis; v++) {
            const unit_t *u = &s_u[s_vis[v].u];
            if (strncmp(u->cc, code, 2) || (st && (s_vis[v].head || strcmp(u->sub, code + 3)))) continue;
            s_cur = v;
            if (!s_vis[v].head) toggle(v);
            break;
        }
    }
    return true;
}

/* Sideways changes the page; on the globe the same finger turns it. */
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy;
    if (!dx) return false;
    if (s_globe.h > 0 && tui_rect_contains(s_globe, col, row)) return true;
    if (s_nu) s_sq_page = dx < 0;
    return true;
}

static void enter(void)
{
    double la, lo;
    s_sq_page = 0;
    s_say[0] = 0;
    s_ncat = -1;
    s_find_here = true;
    s_lfree = false;
    const bool here = ls_location_here(&la, &lo) != LS_LOC_SRC_NONE;
    s_near = ls_globe_has_shapes();
    if (s_near && here) ls_globe_target((float)la, (float)lo, 3.0f);
    /* No borders yet, so nothing to look at closely: the whole of it. */
    else if (!s_near) ls_globe_target(here && fabs(la) < 40 ? (float)la : 25.0f, here ? (float)lo : -95.0f, 1.0f);
}

const ls_tui_screen_t ls_scr_packs = {
    .name  = "PACKS",
    .hint  = "UP/DOWN move  SPACE mark  I install  X remove  U update  A my area  K radius  R refresh  +/- zoom",
    .enter = enter,
    .draw  = draw,
    .key   = key,
    .touch = touch,
    .swipe = swipe,
    .wheel = true,
};
