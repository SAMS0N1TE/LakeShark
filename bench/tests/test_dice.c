/* DICE as it ships, with a made-up clock, sensor and card: the shapes, that no
   face is favoured, holds, the counts, the pages in every size. */
#include <assert.h>
#include "../../app-sdk/apps/dice/dice.c"

static uint32_t clock_now = 1000;
static int cols = 52, rows = 70;
static uint8_t card[8192];
static int card_len, card_at;
static lap_motion_t hand;
static bool sensor;
static int words_out;
int lap_cols(void) { return cols; }
int lap_rows(void) { return rows; }
void lap_cell_px(int *w, int *h) { *w = 10; *h = 17; }
void lap_ui_face(int x, int y, int w, int h, int count, int index, const char *name,
                 const char *value, uint8_t hue, bool active)
{
    (void)value; (void)hue; (void)active;
    assert(name && *name && index >= 0 && index < count);
    assert(x >= 0 && x + w <= cols && y >= 0 && y + h <= rows);
    assert(w >= count * 3 && h >= 3);
}
uint32_t lap_millis(void) { return clock_now; }
uint32_t lap_random(void) { static uint64_t r = 88172645463325252ull; r ^= r << 13; r ^= r >> 7; r ^= r << 17; return (uint32_t)(r >> 20); }
void lap_clear(uint8_t a) { (void)a; }
void lap_put_str(int x, int y, const char *s, uint8_t a)
{
    (void)a;
    if (x < 0 || y < 0 || y >= rows || x + (int)strlen(s) > cols) { printf("%dx%d page %d: \"%s\" at %d,%d leaves the glass\n", cols, rows, page, s, x, y); words_out++; }
}
void lap_dots(int x, int y, int w, int h, const uint8_t *d) { (void)x; (void)y; assert(w == cols && h == rows && d); }
void lap_fullscreen(bool b) { (void)b; }
void lap_hold_rotation(bool b) { (void)b; }
void lap_keep_awake(bool b) { (void)b; }
int lap_swipe(void) { return 0; }
bool lap_motion(lap_motion_t *m) { *m = hand; return sensor; }
bool lap_tone(int h, int ms, int v, int w) { (void)h; (void)ms; (void)v; (void)w; return true; }
bool lap_haptic(int n) { (void)n; return true; }
bool lap_vibrate(int m, int s) { (void)m; (void)s; return true; }
bool lap_value_text(const char *k, char *o, size_t n) { (void)k; (void)o; (void)n; return false; }
int lap_file_open(const char *n, const char *m) { assert(!strcmp(n, "dice.bin")); card_at = 0; if (m[0] == 'w') card_len = 0; return m[0] == 'w' || card_len ? 1 : -1; }
int lap_file_read(int fd, void *b, size_t n) { (void)fd; int k = card_len - card_at; if (k > (int)n) k = (int)n; memcpy(b, card + card_at, (size_t)k); card_at += k; return k; }
int lap_file_write(int fd, const void *b, size_t n) { (void)fd; assert(card_at + (int)n <= (int)sizeof(card)); memcpy(card + card_at, b, n); card_at += (int)n; card_len = card_at; return (int)n; }
void lap_file_close(int fd) { (void)fd; }

static void tick(int n) { while (n--) { clock_now += 40; draw(); } }
static void until_still(void) { for (int i = 0; rolling && i < 300; i++) tick(1); assert(!rolling && have_result); }
static void set(int n, const uint8_t *kind) { book.n = (uint8_t)n; memcpy(book.kind, kind, (size_t)n); ndice = 0; tick(1); }

static void shapes(void)
{
    static const int corners[KINDS] = { 4, 8, 6, 12, 20, 12 };
    for (int k = 0; k < KINDS; k++) {
        const shape_t *s = &shape[k];
        assert(s->nv == corners[k]);
        int seen_ = 0;
        for (int i = 0; i < s->sides; i++) {
            assert(s->up[i] >= 1 && s->up[i] <= s->sides && !(seen_ >> s->up[i] & 1));
            seen_ |= 1 << s->up[i];
            for (int j = 0; j < s->sides; j++) if (dot(s->n[i], s->n[j]) < -.999f) assert(s->up[i] + s->up[j] == s->sides + 1);
        }
    }
    puts("PASS six dice: corners, every number once, opposite faces add up");
}

static void fairness(void)
{
    static const uint8_t all[MAXD] = { 0, 1, 2, 3, 4, 5 };
    set(MAXD, all);
    memset(book.count, 0, sizeof(book.count));
    for (int i = 0; i < 3000; i++) {
        clock_now += 1000;
        throw_dice(0, 0, 1);
        int k = 0;
        for (; rolling && k < 200; k++) {
            clock_now += 40;
            for (int s = 0; s < 3; s++) {
                for (int d = 0; d < ndice; d++) step(&dice[d], .04f / 3);
                for (int d = 0; d < ndice; d++) for (int e = d + 1; e < ndice; e++) collide(&dice[d], &dice[e]);
            }
            settle_check();
        }
        assert(!rolling);                   /* every throw ends, within 8 s */
        for (int d = 0; d < ndice; d++) assert(fabsf(dice[d].p.x) < WX && fabsf(dice[d].p.y) < WY && dice[d].top >= 1 && dice[d].top <= shape[d].sides);
    }
    for (int k = 0; k < KINDS; k++) {
        const lap_fair_t f = lap_fair(book.count[k], shape[k].sides);
        printf("  %s p %.3f\n", KIND_NAME[k], f.p);
        assert(f.n == 3000 && f.p > .0005f);
    }
    assert(book.nlast == LAST);
    puts("PASS 3000 throws of six dice: none leaves the tray, none favours a face");
}

static void holds(void)
{
    static const uint8_t two[2] = { 1, 5 };
    set(2, two);
    choose(B_ROLL); until_still();
    const int kept = dice[0].top;
    memset(book.count, 0, sizeof(book.count));
    clock_now += 1000;
    /* A finger on the die itself holds it, on the felt it throws. */
    int x, y;
    spot(dice[0].p, &x, &y);
    touch(x / 2, y / 3);
    assert(dice[0].held && !rolling);
    for (int i = 0; i < 20; i++) { clock_now += 1000; choose(B_ROLL); assert(rolling); until_still(); assert(dice[0].top == kept && total == kept + dice[1].top); }
    assert(lap_fair(book.count[1], 6).n == 0 && lap_fair(book.count[5], 20).n == 20);
    dice[1].held = true; clock_now += 1000; choose(B_ROLL); assert(!rolling);      /* nothing left to throw */
    dice[0].held = dice[1].held = false;
    puts("PASS a held die keeps its face and is not counted");
}

static void shaking(void)
{
    sensor = true; hand = (lap_motion_t){ .az = 1 };
    clock_now += 1000; tick(3); assert(!rolling);
    hand.ax = 1.8f; tick(1); assert(rolling && shaken);
    hand.ax = 2.4f; tick(2); hand.ax = 0; until_still();
    assert(book.last[0].g10 == 26);                     /* sqrt(2.4^2 + 1) */
    clock_now += 1000; choose(B_ROLL); until_still(); assert(!book.last[0].g10);
    sensor = false;
    puts("PASS a shake is measured, a tap claims none");
}

static void pages(void)
{
    static const int G[5][2] = { { 52, 70 }, { 118, 31 }, { 45, 28 }, { 80, 48 }, { 48, 48 } };
    static const uint8_t six[MAXD] = { 5, 5, 5, 5, 5, 3 };
    for (int g = 0; g < 5; g++) {
        cols = G[g][0]; rows = G[g][1];
        page = TRAY; set(MAXD, six); clock_now += 1000; choose(B_ROLL); until_still(); tick(8);
        for (int p = TRAY; p <= CHANCE; p++) {
            page = p; page_dirty = true; tick(2);
            assert(nbtn);
            for (int i = 0; i < nbtn; i++) {
                assert(btn[i].x >= 0 && btn[i].y >= 0 && btn[i].x + btn[i].w <= cols * 2 && btn[i].y + btn[i].h <= rows * 3 && btn[i].h >= 6 && btn[i].w >= 10);
                assert(btn[i].y >= 6 || btn[i].x + btn[i].w < cols * 2 - 20);       /* clear of the board's close key */
                for (int j = 0; j < i; j++) assert(btn[i].x >= btn[j].x + btn[j].w || btn[j].x >= btn[i].x + btn[i].w || btn[i].y >= btn[j].y + btn[j].h || btn[j].y >= btn[i].y + btn[i].h);
            }
        }
        page = TRAY; page_dirty = true;
    }
    assert(!words_out);
    /* The tray is filled and emptied by touch, one die stays. */
    choose(B_DICE); tick(1);
    for (int i = 0; i < 9; i++) choose(B_TAKE);
    assert(book.n == 1);
    for (int i = 0; i < 9; i++) choose(B_ADD + 2);
    assert(book.n == MAXD && book.kind[MAXD - 1] == 2);
    choose(B_BACK); assert(page == TRAY);
    puts("PASS every page in five sizes, keys apart and on the glass");
}

static void the_book(void)
{
    static const uint8_t mix[3] = { 0, 1, 5 };
    set(3, mix);
    assert(odds_top == 30 && odds_below(3) == 0 && odds_below(31) == 100);
    have_result = false; clock_now += 1000; choose(B_ROLL); until_still();
    const book_t was = book;
    leave(); enter(); assert(!memcmp(&was, &book, sizeof(book)));
    /* Forgetting asks once and forgets one kind only. */
    choose(B_CHANCE); choose(B_KIND + 5); choose(B_CLEAR); assert(lap_fair(book.count[5], 20).n);
    clock_now += 5000; choose(B_CLEAR); assert(lap_fair(book.count[5], 20).n);
    choose(B_CLEAR); assert(!lap_fair(book.count[5], 20).n && lap_fair(book.count[1], 6).n);
    leave();
    ((book_t *)card)->kind[0] = 77; enter(); assert(book.n == 2 && !book.throws); leave();
    enter(); card_len = 10; enter(); assert(book.n == 2 && book.kind[0] == 1); leave();
    puts("PASS the counts are kept, forgotten only when asked twice, and a damaged file starts afresh");
}

int main(void)
{
    enter(); tick(2);
    assert(book.n == 2 && !have_result);
    shapes(); fairness(); holds(); shaking(); pages(); the_book();
    return 0;
}
