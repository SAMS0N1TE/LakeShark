/* The .lsr language: every form reads and writes back the same, mistakes are
   named by line in plain words, and no input breaks the reader. */
#include "ls_test.h"
#include "rt_lang.h"

#include <stdlib.h>

static rt_routine_t R, R2;
static rt_err_t E;
static char out[RT_FILE_MAX * 2], out2[RT_FILE_MAX * 2];

static bool same(const char *text)
{
    if (!rt_parse(text, strlen(text), &R, &E)) { ls_note("line %d: %s\n%s", E.line, E.msg, text); return false; }
    if (!rt_write(&R, out, sizeof(out))) return false;
    if (strcmp(out, text)) { ls_note("wrote:\n%s\nfrom:\n%s", out, text); return false; }
    return true;
}
static bool says(const char *text, int line, const char *part)
{
    if (rt_parse(text, strlen(text), &R, &E)) { ls_note("accepted: %s", text); return false; }
    if (E.line != line || !strstr(E.msg, part)) { ls_note("said line %d: %s", E.line, E.msg); return false; }
    return true;
}

LS_CASE(the_designs_examples_read)
{
    LS_CHECK(same("ROUTINE Home P25\nWHEN wifi seen \"HOMENET\"\nIF time between 06:00..23:30\n"
                  "DO p25 profile p25_profile_north.txt\nDO notify \"North County loaded\"\nCOOLDOWN 30m\n"));
    LS_CHECK(same("ROUTINE Downtown sweep\nWHEN gps enter downtown\nDO sweep start camera bodycam tracker\n"
                  "DO notify \"Sweep on\"\nON EXIT\nDO sweep stop\n"));
    LS_CHECK(rt_section_of(&R, 2) == 0 && rt_section_of(&R, 4) == 1);
    LS_CHECK(same("ROUTINE Something is following me\nWHEN detect tracker for 10m moving\n"
                  "DO alert \"Tracker with you for 10 min\" vibrate\nDO log tracker\n"));
    /* The two loose spellings of the design read, and are written the one way. */
    const char *loose = "routine Home\r\nwhen wifi \"HOMENET\" seen\r\nif time 06:00..23:30\r\ndo beep\r\n";
    LS_CHECK(rt_parse(loose, strlen(loose), &R, &E));
    rt_write(&R, out, sizeof(out));
    LS_CHECK(!strcmp(out, "ROUTINE Home\nWHEN wifi seen \"HOMENET\"\nIF time between 06:00..23:30\nDO beep\n"));
}

/* Every row of the table, with every optional part on and off. */
LS_CASE(every_form_round_trips)
{
    int n;
    const rt_verb_t *v = rt_verbs(&n);
    for (int i = 0; i < n; i++) for (int opts = 0; opts < 4; opts++) for (int neg = 0; neg < 2; neg++) {
        rt_stmt_t s, back;
        char a[160], b[160];
        const int kind = v[i].ctx & RT_C_WHEN ? RT_WHEN : v[i].ctx & RT_C_IF ? RT_IF : v[i].ctx & RT_C_DO ? RT_DO
                       : v[i].id == RT_V_COOLDOWN ? RT_COOLDOWN : v[i].id == RT_V_HOURS ? RT_HOURS : v[i].id == RT_V_RADIO ? RT_RADIO : RT_ENABLED;
        rt_stmt_new(&s, kind, v[i].id, i & 1);
        s.opts = (uint8_t)opts;
        s.negate = neg && kind == RT_IF;
        if (strstr(v[i].pat, "$I")) s.n[0].v = 1234;
        if (strstr(v[i].pat, "$D") || strstr(v[i].pat, "$Q")) snprintf(s.text, sizeof(s.text), "My net 5G");
        if (strstr(v[i].pat, "$N") || strstr(v[i].pat, "$A") || strstr(v[i].pat, "$F")) snprintf(s.text, sizeof(s.text), "down-town_1.txt");
        if (strstr(v[i].pat, "$V")) snprintf(s.text, sizeof(s.text), "timer/tea-1");
        const int groups = (strchr(v[i].pat, '[') != NULL) + (strchr(v[i].pat, '[') && strchr(strchr(v[i].pat, '[') + 1, '['));
        s.opts &= (uint8_t)((1 << groups) - 1);
        LS_CHECK(rt_write_clause(&s, a, sizeof(a)));
        if (!rt_parse_line(a, kind, &back, &E)) { ls_fail(__FILE__, __LINE__, "%s: %s", a, E.msg); continue; }
        LS_CHECK(back.verb == s.verb && back.opts == s.opts);
        rt_write_clause(&back, b, sizeof(b));
        if (strcmp(a, b)) ls_fail(__FILE__, __LINE__, "%s became %s", a, b);
        LS_CHECK(v[i].what[0] && strlen(v[i].what) <= 38);
    }
}

LS_CASE(notes_units_and_blank_lines_survive)
{
    LS_CHECK(same("ROUTINE Trip\n# my notes stay\n\nWHEN gps moved 2.5mi\nIF not inside home\nIF day sun sat\n"
                  "IF gps speed > 40mph\nDO log trip\nDO wait 5s\nDO var night on\nRADIO wait\nHOURS 22:00..06:00\nENABLED no\n"));
    LS_CHECK(!rt_enabled(&R));
    LS_CHECK(same("ROUTINE D\nWHEN ble gone 1A:2b:3C:4D:5E:6F for 2m\nDO run \"Other\"\n"));
    LS_CHECK(same("ROUTINE D\nWHEN ble seen tracker rssi > -70 for 30s\nIF battery above 30%\nDO beep\nELSE\nDO notify \"low\"\n"));
    /* Notepad: a mark in front, CR LF, spaces, empty lines at the end. */
    const char *np = "\xEF\xBB\xBFROUTINE  A b \r\n  WHEN   boot\t\r\nDO beep  \r\n\r\n\r\n";
    LS_CHECK(rt_parse(np, strlen(np), &R, &E) && !strcmp(R.name, "A b") && R.lines == 2);
}

LS_CASE(mistakes_are_named_by_line)
{
    LS_CHECK(says("", 0, "empty"));
    LS_CHECK(says("WHEN boot\n", 1, "first line must be"));
    LS_CHECK(says("ROUTINE A\nWHEN wfi seen \"X\"\nDO beep\n", 2, "Did you mean wifi?"));
    LS_CHECK(says("ROUTINE A\nWHEN xylophone\nDO beep\n", 2, "WHEN can start with ble, wifi, gps"));
    LS_CHECK(says("ROUTINE A\nWHEN wifi\nDO beep\n", 2, "after \"wifi\" comes seen, gone, joined"));
    LS_CHECK(says("ROUTINE A\nWHEN wifi seen HOME\nDO beep\n", 2, "put the name in quotes: \"HOME\""));
    LS_CHECK(says("ROUTINE A\nWHEN wifi seen \"HOME\nDO beep\n", 2, "opened but not closed"));
    LS_CHECK(says("ROUTINE A\nWHEN time at 25:00\nDO beep\n", 2, "a time like 07:30, not \"25:00\""));
    LS_CHECK(says("ROUTINE A\nWHEN time every 5s\nDO beep\n", 2, "1m is the shortest"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nIF battery above 300%\nDO beep\n", 3, "1% to 99%"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nDO notify Hello\n", 3, "in quotes"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nDO beep twice\n", 3, "\"twice\" at the end"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nDO mesh send \"hi\"\n", 3, "never transmit"));
    LS_CHECK(says("ROUTINE A\nWHEN key F1\nDO beep\n", 2, "yet"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nIF notify \"x\"\nDO beep\n", 3, "goes on a DO line"));
    LS_CHECK(says("ROUTINE A\nWHEN notify \"x\"\nDO beep\n", 2, "goes on a DO line"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\n", 0, "no DO"));
    LS_CHECK(says("ROUTINE A\nDO beep\n", 0, "no WHEN"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nWHEN boot\nDO beep\n", 3, "only one WHEN"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nDO beep\nON EXIT\nDO beep\n", 4, "ON EXIT won't run"));
    LS_CHECK(says("ROUTINE A\nWHEN charging\nDO beep\nON EXIT\n", 4, "needs a DO"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nDO beep\nELSE\nDO beep\n", 4, "needs an IF"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nDO beep\nIF charging\n", 4, "above the DO"));
    LS_CHECK(says("ROUTINE A\nWHEN routine \"A\" fired\nDO beep\n", 2, "can't start itself"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nDO beep\nRADIO never\n", 4, "ask, take, wait or skip"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nDO beep\nCOOLDOWN\n", 4, "a length of time"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nDO beep\nCOOLDOWN 1m\nCOOLDOWN 2m\n", 5, "twice"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nDO p25 profile ../x.txt\n", 3, "file name"));
    LS_CHECK(says("ROUTINE A\nWHEN boot\nDANCE\n", 3, "A line starts with WHEN"));
    /* The list still knows which routine it was. */
    LS_CHECK(!strcmp(R.name, "A"));
}

LS_CASE(limits_hold)
{
    char t[4096] = "ROUTINE Big\nWHEN boot\n";
    for (int i = 0; i < 8; i++) strcat(t, "DO beep\n");
    LS_CHECK(same(t));
    strcat(t, "DO beep\n");
    LS_CHECK(says(t, 11, "8 steps at most"));
    strcpy(t, "ROUTINE Big\nWHEN boot\n");
    for (int i = 0; i < 16; i++) strcat(t, "IF charging\n");
    LS_CHECK(says(t, 18, "16 lines at most"));
    memset(t, '#', sizeof(t));
    LS_CHECK(!rt_parse(t, sizeof(t), &R, &E) && strstr(E.msg, "too big"));
    LS_CHECK(says("ROUTINE abcdefghijklmnopqrstuvwxyz0123456789\nWHEN boot\nDO beep\n", 1, "too long"));
}

LS_CASE(the_editor_builds_a_whole_rule)
{
    rt_stmt_t s;
    rt_new(&R, "Park");
    rt_stmt_new(&s, RT_WHEN, RT_V_BATT_BELOW, true); LS_CHECK(rt_add(&R, &s, 0));
    LS_CHECK(!rt_check(&R, &E));
    rt_stmt_new(&s, RT_DO, RT_V_BEEP, true); LS_CHECK(rt_add(&R, &s, 1));
    rt_stmt_new(&s, RT_DO, RT_V_NOTIFY, true); LS_CHECK(rt_add(&R, &s, 0));
    LS_CHECK(!rt_check(&R, &E) && strstr(E.msg, "not finished"));
    snprintf(R.st[1].text, sizeof(R.st[1].text), "Low");
    rt_stmt_new(&s, RT_IF, RT_V_CHARGING, true); s.negate = true; LS_CHECK(rt_add(&R, &s, 0));
    rt_stmt_new(&s, RT_DO, RT_V_BEEP, true); LS_CHECK(rt_add(&R, &s, 2));
    rt_stmt_new(&s, RT_COOLDOWN, RT_V_COOLDOWN, true); LS_CHECK(rt_add(&R, &s, 0));
    LS_CHECK(rt_check(&R, &E));
    rt_write(&R, out, sizeof(out));
    LS_CHECK(!strcmp(out, "ROUTINE Park\nWHEN battery below 20%\nIF not charging\nDO notify \"Low\"\nON EXIT\nDO beep\nELSE\nDO beep\nCOOLDOWN 30m\n"));
    LS_CHECK(rt_parse(out, strlen(out), &R2, &E));
    rt_set_enabled(&R, false); LS_CHECK(!rt_enabled(&R));
    rt_set_enabled(&R, true); LS_CHECK(rt_enabled(&R));
    rt_write(&R, out2, sizeof(out2)); LS_CHECK(!strcmp(out, out2));
    rt_remove(&R, rt_find(&R, RT_ON_EXIT));
    LS_CHECK(rt_find(&R, RT_ON_EXIT) < 0 && rt_count(&R, RT_DO) == 2 && rt_check(&R, &E));
}

LS_CASE(places_read_and_write)
{
    rt_place_t p[RT_PLACES];
    const char *t = "# mine\ndowntown 26.64060 -81.87230 800m\nhome 26.70000 -81.90000 0.5mi\n";
    LS_CHECK(rt_places_parse(t, strlen(t), p, RT_PLACES, &E) == 2 && !E.line);
    rt_places_write(p, 2, out, sizeof(out));
    LS_CHECK(!strcmp(out, strchr(t, '\n') + 1));
    const char *bad = "a 1 2 800m\nb x 2 800m\nc 1 2 800m\na 3 3 800m\nd 95 2 800m\n";
    LS_CHECK(rt_places_parse(bad, strlen(bad), p, RT_PLACES, &E) == 2 && E.line == 2);
}

static uint32_t seed = 1;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }

/* What reads must write back to something that reads the same, whatever came in. */
static void check_any(const char *t, size_t n)
{
    char *copy = malloc(n ? n : 1);             /* exact size, so the sanitizer sees a read past it */
    memcpy(copy, t, n);
    const bool ok = rt_parse(copy, n, &R, &E);
    free(copy);
    if (!ok) { if (!E.msg[0] || strlen(E.msg) >= sizeof(E.msg)) ls_fail(__FILE__, __LINE__, "no words for a refusal"); return; }
    if (!rt_write(&R, out, sizeof(out))) { ls_fail(__FILE__, __LINE__, "read but not written"); return; }
    if (!rt_parse(out, strlen(out), &R2, &E)) { ls_fail(__FILE__, __LINE__, "own text refused, line %d: %s\n%s", E.line, E.msg, out); return; }
    rt_write(&R2, out2, sizeof(out2));
    if (strcmp(out, out2)) ls_fail(__FILE__, __LINE__, "text moved:\n%s\n%s", out, out2);
}

LS_CASE(fuzz)
{
    static const char *const WORD[] = { "WHEN", "IF", "DO", "ON EXIT", "ELSE", "COOLDOWN", "HOURS", "RADIO", "ENABLED", "not", "ble", "wifi",
        "seen", "gone", "joined", "gps", "enter", "exit", "moved", "speed", ">", "time", "at", "every", "between", "boot", "battery",
        "below", "above", "charging", "card", "in", "detect", "tracker", "camera", "for", "moving", "p25", "talkgroup", "emergency", "page",
        "contains", "aircraft", "within", "squawk", "mesh", "message", "routine", "fired", "\"X\"", "\"", "07:30", "22:00..06:00", "10m",
        "5km", "3.5mi", "20%", "-70", "1234", "7700", "40mph", "on", "off", "yes", "no", "ask", "notify", "alert", "vibrate", "beep", "log",
        "open", "home", "profile", "a.txt", "sweep", "start", "stop", "wait", "5s", "var", "run", "is", "app", "day", "mon", "rssi", "#", "",
        "1A:2B:3C:4D:5E:6F", "99999999999999999999", "\xff\xfe", "\t" };
    static const char *const GOOD[] = {
        "ROUTINE Home P25\nWHEN wifi seen \"HOMENET\" rssi > -80\nIF time between 06:00..23:30\nIF not day sat sun\nDO p25 profile p25_profile_north.txt\nON EXIT\nDO home\nELSE\nDO beep\nCOOLDOWN 30m\nRADIO take\n",
        "ROUTINE F\n# note\n\nWHEN detect tracker camera for 10m moving\nDO alert \"With you\" vibrate\nDO log tracker\nHOURS 08:00..20:00\nENABLED no\n" };
    char t[3000];
    int read = 0;
    for (int k = 0; k < 200000; k++) {
        size_t n = 0;
        if (k % 3 == 0) {                       /* real words in any order */
            n = (size_t)sprintf(t, "ROUTINE f\n");
            for (int i = rnd() % 40; i > 0 && n < 2000; i--)
                n += (size_t)sprintf(t + n, "%s%s", WORD[rnd() % (sizeof(WORD) / sizeof(WORD[0]))], rnd() % 4 ? " " : "\n");
        } else {                                /* a good rule, damaged */
            n = strlen(strcpy(t, GOOD[k & 1]));
            for (int i = rnd() % 6 + 1; i > 0; i--) {
                const size_t at = rnd() % n;
                switch (rnd() % 4) {
                case 0: t[at] = (char)rnd(); break;
                case 1: memmove(t + at, t + at + 1, n - at - 1); if (n > 1) n--; break;
                case 2: memmove(t + at + 1, t + at, n - at); t[at] = "\"\n #:.0"[rnd() % 7]; n++; break;
                default: if (rnd() % 8 == 0) n = at + 1; break;
                }
            }
        }
        check_any(t, n);
        read += E.line == 0 && !E.msg[0];
    }
    ls_note("%d of 200000 read", read);
    LS_CHECK(read > 1000);
    for (int k = 0; k < 20000; k++) {           /* noise, and noise as places */
        rt_place_t p[4];
        const size_t n = rnd() % 300;
        for (size_t i = 0; i < n; i++) t[i] = (char)(rnd() % 3 ? 32 + rnd() % 95 : rnd());
        check_any(t, n);
        LS_CHECK(rt_places_parse(t, n, p, 4, &E) <= 4);
    }
}

LS_CASE(every_verb_comes_apart_and_takes_its_parts_back)
{
    int count;
    const rt_verb_t *v = rt_verbs(&count);
    for (int i = 0; i < count; i++) {
        rt_stmt_t s, back;
        rt_piece_t q[RT_PIECES];
        rt_err_t err;
        char a[200], b[200];
        const int kind = v[i].ctx & RT_C_WHEN ? RT_WHEN : v[i].ctx & RT_C_IF ? RT_IF : v[i].ctx & RT_C_DO ? RT_DO
                       : v[i].id == RT_V_COOLDOWN ? RT_COOLDOWN : v[i].id == RT_V_HOURS ? RT_HOURS : v[i].id == RT_V_RADIO ? RT_RADIO : RT_ENABLED;
        rt_stmt_new(&s, kind, v[i].id, true);
        s.opts = 0xff;
        if (strstr(v[i].pat, "$F")) snprintf(s.text, sizeof(s.text), "p25_profile_a.txt");
        else snprintf(s.text, sizeof(s.text), strstr(v[i].pat, "$V") ? "timer/tea-1" : "abc");
        if (strstr(v[i].pat, "$I")) s.n[0].v = 12;
        const int n = rt_pieces(&s, q, RT_PIECES);
        rt_write_clause(&s, a, sizeof(a));
        LS_CHECK(n <= RT_PIECES);
        for (int k = 0; k < n; k++) {
            LS_CHECK_MSG(q[k].on && strstr(a, q[k].value), "%s: %s not in %s", v[i].pat, q[k].value, a);
            if (!q[k].slot) continue;
            char t[100];
            back = s;
            snprintf(t, sizeof(t), "%s", q[k].value);
            if (t[0] == '"') { memmove(t, t + 1, strlen(t)); t[strlen(t) - 1] = 0; }
            if (!rt_piece_set(&back, &q[k], t, &err)) ls_fail(__FILE__, __LINE__, "%s: %s: %s", v[i].pat, t, err.msg);
            rt_write_clause(&back, b, sizeof(b));
            LS_EQ_STR(b, a);
        }
        LS_CHECK_MSG(strlen(v[i].what) < 32, "%s: the list cuts it", v[i].what);
    }
}

LS_CASE(the_weather_mesh_and_app_lines)
{
    static const struct { int kind; const char *line, *err; } L[] = {
        { RT_WHEN, "weather alert", NULL }, { RT_WHEN, "weather alert with \"Tornado\"", NULL }, { RT_WHEN, "mesh heard \"Sam\"", NULL },
        { RT_WHEN, "aircraft within 3mi below 1500ft", NULL }, { RT_WHEN, "aircraft within 3mi of lake", NULL },
        { RT_WHEN, "aircraft within 3mi below 1500ft of lake", NULL }, { RT_IF, "pressure falls 1.5mb in 2h", NULL }, { RT_IF, "app is p25", NULL },
        { RT_WHEN, "app says timer/done", NULL }, { RT_DO, "app do timer/start", NULL },
        { RT_WHEN, "app says timer", "like timer/done" }, { RT_WHEN, "app says ../x", "only letters" }, { RT_WHEN, "app says a/b/c", "only letters" },
        { RT_WHEN, "aircraft within 3mi below 3mi", "a height above the sea" }, { RT_WHEN, "pressure falls 2in in 3h", "a pressure drop" },
        { RT_WHEN, "pressure falls 90mb in 3h", "0.5mb to 50mb" }, { RT_WHEN, "weather alert with", "words in quotes" },
        { RT_DO, "app says timer/done", "comes" } };
    for (size_t i = 0; i < sizeof(L) / sizeof(L[0]); i++) {
        rt_stmt_t s;
        char back[160];
        const bool ok = rt_parse_line(L[i].line, L[i].kind, &s, &E);
        if (!L[i].err) {
            if (!ok) { ls_fail(__FILE__, __LINE__, "%s: %s", L[i].line, E.msg); continue; }
            rt_write_clause(&s, back, sizeof(back));
            LS_EQ_STR(back, L[i].line);
        } else LS_CHECK_MSG(!ok && strstr(E.msg, L[i].err), "%s: %s", L[i].line, ok ? "read" : E.msg);
    }
    /* A window no station can fill, and a new alert rule whose words are open. */
    static rt_routine_t r;
    const char *t = "ROUTINE P\nWHEN pressure falls 2mb in 12h\nDO beep\n";
    LS_CHECK(!rt_parse(t, strlen(t), &r, &E) && E.line == 2 && strstr(E.msg, "10m to 8h"));
    t = "ROUTINE P\nWHEN weather alert\nDO beep\n";
    LS_CHECK(rt_parse(t, strlen(t), &r, &E));
    r.st[0].opts = 1;
    LS_CHECK(!rt_check(&r, &E));
}
