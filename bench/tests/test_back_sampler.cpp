#include "ls_back_path.h"
#include "ls_slide.h"
#include "ls_pull.h"
#include "ls_touch_mailbox.h"
#undef NDEBUG
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <vector>

struct Edge { bool pressed; };
using Mailbox = ls_touch_mailbox_t<Edge, 16>;

struct Glass {
    const char *name;
    int turn, w, h;
};

static ls_back_result_t sample(ls_back_path_t &path, Glass glass, bool first,
    bool down, bool invalid, int x, int y, int64_t us)
{
    int a = x, b = y;
    if (glass.turn == 1) { a = y; b = glass.w - 1 - x; }
    if (glass.turn == 2) { a = glass.h - 1 - y; b = x; }
    ls_back_upright(glass.turn, glass.w, glass.h, &a, &b);
    return ls_back_path_sample(&path, first, down, true, invalid, a, b, us);
}

static void legacy_slide()
{
    ls_sg_ctx_t slide = {};
    slide.w = 480;
    slide.h = 480;
    slide.open = LS_SLIDE_NONE;
    slide.side_zone = 8;
    slide.extent[LS_SLIDE_LEFT] = 200;
    assert(!ls_sg_down(&slide, 24, 240, 10000));
    assert(ls_sg_down(&slide, 3, 240, 10000));
    for (int i = 1; i <= 8; i++)
        ls_sg_move(&slide, 3 + i * 10, 240, 10000 + i * 10000);
    assert(ls_sg_up(&slide, 100000) == LS_SG_OPEN);
    assert(ls_sg_down(&slide, 3, 240, 10000));
    // The old screen entered slide_finger after lift. The two queued edges
    // call down and up, and the release never reaches ls_sg_move.
    assert(ls_sg_up(&slide, 100000) == LS_SG_TAP);
    puts("Old side slide: 1/1 with moves, 0/1 with only press and release; x=24 rejected at press.");
}

static void saturated_ring()
{
    Mailbox box;
    for (int i = 0; i < 20; i++) box.push({i % 2 == 0});
    assert(box.head - box.tail == 16);
    assert(box.dropped == 4);
    box.recognize(305000, 9);
    assert(box.empty());
    assert(box.push({true}));
    const auto back = box.take_back();
    assert(back.at == 305000 && back.generation == 9);
    assert(box.take_back().at == 0);
    assert(!box.empty() && box.front().pressed);
    box.recognize(520000, 9);
    box.recognize(580000, 9);
    assert(box.take_back().at == 520000);
}

static void replay(Glass glass, int block_ms)
{
    unsigned hits = 0, false_hits = 0;
    for (int i = 0; i < 100; i++) {
        ls_back_path_t path = {};
        Mailbox box;
        const int start = i % 31, y = glass.h / 2;
        const int moves[] = {2, 5, 16, 70};   // 20 ms to 700 ms at 100 Hz
        const int count = moves[i % 4], dx = 32 + i % 41, dy = i % 2 ? dx - 1 : 0;
        const int64_t landed = 10000, unblocked = landed + 10000 * (count / 2) + block_ms * 1000;
        int64_t now = landed;
        assert(sample(path, glass, true, true, false, start, y, now) == LS_BACK_HOLD);
        for (int j = 1; j <= count; j++) {
            now += 10000;
            const int x = start + dx * j / count;
            assert(sample(path, glass, false, true, false, x, y + dy * j / count, now) == LS_BACK_HOLD);
            if (x >= start + LS_BACK_START) assert(path.forward);
        }
        now += 10000;
        if (sample(path, glass, false, false, false, start + dx, y + dy, now) == LS_BACK_ACCEPT)
            box.recognize(now, 4);
        // The consumer sees no samples during its block. Back survives until
        // whichever occurs later, release or the end of the block.
        const int64_t consumed = now > unblocked ? now : unblocked;
        const auto back = box.take_back();
        if (back.at && back.at <= consumed && back.generation == 4) hits++;
        assert(!box.take_back().at);

        for (int kind = 0; kind < 3; kind++) {
            const int near_or_interior = kind == 2 ? start : LS_BACK_EDGE + i % 30;
            const int pan_x = kind == 2 ? 3 : dx;
            const int pan_y = kind == 2 ? 70 : dy;
            path = {};
            sample(path, glass, true, true, false, near_or_interior, y, landed);
            for (int j = 1; j <= 8; j++)
                sample(path, glass, false, true, false, near_or_interior + pan_x * j / 8,
                       y + pan_y * j / 8, landed + 10000 * j);
            false_hits += sample(path, glass, false, false, false,
                near_or_interior + pan_x, y + pan_y, landed + 90000) == LS_BACK_ACCEPT;
        }
    }
    printf("%s, %d ms block: %u/100 backs, %u/300 false backs\n", glass.name, block_ms, hits, false_hits);
    assert(hits == 100 && false_hits == 0);
}

static void swell(Glass glass)
{
    const int centre = glass.h / 2;
    const auto grey = ls_back_swell(ls_back_cue(centre, glass.turn, 16, false));
    const auto yellow = ls_back_swell(ls_back_cue(centre, glass.turn, 203, true));
    assert(grey.centre == centre && grey.turn == glass.turn && !grey.lit);
    assert(yellow.lit && yellow.depth == 72 && yellow.half == 190);
    assert(ls_slide_bar_colour(TUI_YELLOW, grey.lit, false) == (TUI_BLACK | TUI_BRIGHT));
    assert(ls_slide_bar_colour(TUI_YELLOW, grey.lit, true) == TUI_WHITE);
    assert(ls_slide_bar_colour(TUI_YELLOW, yellow.lit, false) == TUI_YELLOW);
    assert(ls_slide_bar_colour(TUI_YELLOW, yellow.lit, true) == (TUI_YELLOW | TUI_BRIGHT));
    const auto centre_bar = ls_back_swell_lane(yellow, centre);
    assert(centre_bar.depth == 72 && centre_bar.bar);
    assert(ls_back_swell_ink(centre_bar, 63) == LS_BACK_INK_BAR);
    assert(ls_back_swell_ink(centre_bar, 64) == LS_BACK_INK_TIP);
    assert(ls_back_swell_ink(centre_bar, 69) == LS_BACK_INK_TIP);
    assert(ls_back_swell_ink(centre_bar, 70) == LS_BACK_INK_GROUND);
    assert(ls_back_swell_ink(ls_back_swell_lane(yellow, centre + 3), 10) == LS_BACK_INK_GROUND);
    int bars = 0;
    for (int along = centre - 6; along < centre + 6; along++)
        bars += ls_back_swell_lane(yellow, along).bar;
    assert(bars == 6);

    ls_slide_pic_t original = {};
    original.swell = 72;
    original.swell_half = 190;
    original.swell_at = centre;
    original.extent = 200;
    int previous = 0;
    for (int travel = 0; travel <= 200; travel++) {
        const auto shape = ls_back_swell(ls_back_cue(centre, glass.turn, travel, travel >= 32));
        const int peak = ls_back_swell_lane(shape, centre).depth;
        assert(peak >= previous);
        previous = peak;
        for (int along = centre - 204; along < centre + 204; along++)
            assert(ls_back_swell_lane(shape, along).depth == ls_slide_swell(&original, along, travel));
    }
    const int native_w = glass.turn ? glass.h : glass.w;
    const int native_h = glass.turn ? glass.w : glass.h;
    const int depths[] = {0, 37, 71};
    for (int in : depths) {
        int x, y;
        ls_back_native(glass.turn, native_w, native_h, in, centre, &x, &y);
        assert(x >= 0 && x < native_w && y >= 0 && y < native_h);
        ls_back_upright(glass.turn, glass.w, glass.h, &x, &y);
        assert(x == in && y == centre);
    }
}

/* Back from an app to HOME with the cue still out: HOME's frame is mostly
   black, as the cue's ground is, and none of the app may come back with it. */
static void frame_under_cue(const Glass &glass)
{
    enum { APP = 0x5AEB, HOME = 0x07FF };
    const int w = glass.turn ? glass.h : glass.w, h = glass.turn ? glass.w : glass.h;
    static uint16_t kept[LS_BACK_SWELL_SAVE][LS_BACK_SWELL_DEPTH];
    std::vector<uint16_t> px((size_t)w * h, APP), home(px.size(), 0);
    for (size_t i = 0; i < home.size(); i += 7) home[i] = HOME;
    const auto cue = [&](int travel) {
        return ls_back_paint_t{ls_back_swell(ls_back_cue(glass.h / 2, glass.turn, travel, travel >= 32)), {0, 0x8400, 0xFFE0}};
    };
    const ls_back_paint_t none = {}, small = cue(60), big = cue(160);
    int low = INT_MAX, high = 0;
    ls_back_pixels(px.data(), w, h, &small, &none, kept, true, &low, &high);
    ls_back_pixels(px.data(), w, h, &small, &big, kept, false, &low, &high);
    ls_back_pixels(px.data(), w, h, &big, &small, kept, true, &low, &high);
    assert(px != std::vector<uint16_t>(px.size(), APP) && low < high);
    ls_back_pixels(px.data(), w, h, &big, &none, kept, false, &low, &high);      /* lifted for the frame */
    assert(px == std::vector<uint16_t>(px.size(), APP));
    px = home;
    ls_back_pixels(px.data(), w, h, &big, &none, kept, true, &low, &high);
    ls_back_pixels(px.data(), w, h, &big, &small, kept, false, &low, &high);     /* it shrinks */
    ls_back_pixels(px.data(), w, h, &small, &big, kept, true, &low, &high);
    ls_back_pixels(px.data(), w, h, &small, &none, kept, false, &low, &high);
    assert(px == home);
}

int main()
{
    legacy_slide();
    saturated_ring();
    const Glass glasses[] = {
        {"M5 square", 0, 480, 480},
        {"T-Display AMOLED", 0, 568, 1232},
        {"T-Display TFT clockwise", 1, 1200, 540},
        {"T-Display TFT counterclockwise", 2, 1200, 540},
    };
    const int blocks[] = {100, 300, 1000};
    for (const auto glass : glasses) {
        swell(glass);
        frame_under_cue(glass);
        for (const auto block : blocks)
            replay(glass, block);
    }
    ls_back_path_t path = {};
    const Glass glass = glasses[0];
    sample(path, glass, true, true, false, 5, 240, 10000);
    sample(path, glass, false, true, false, 45, 240, 20000);
    assert(sample(path, glass, false, false, true, 45, 240, 30000) == LS_BACK_CANCEL);
    sample(path, glass, true, true, false, 5, 240, 40000);
    sample(path, glass, false, true, true, 45, 240, 50000);
    assert(sample(path, glass, false, false, false, 45, 240, 60000) == LS_BACK_PASS);
    /* The T-Display's wider zone: a quick thumb first seen 50 px in goes back,
       a finger at rest there is a key's, and one that scrolls is the page's. */
    const auto fine = [&](bool first, bool down, int x, int y, int64_t us) {
        return ls_back_path_zone(&path, LS_BACK_EDGE_FINE, first, down, true, false, x, y, us);
    };
    assert(fine(true, true, 50, 600, 10000) == LS_BACK_HOLD);
    assert(fine(false, true, 120, 610, 20000) == LS_BACK_HOLD);
    assert(fine(false, false, 120, 610, 30000) == LS_BACK_ACCEPT);
    assert(fine(true, true, 50, 600, 10000) == LS_BACK_HOLD);
    assert(fine(false, true, 51, 600, 200000) == LS_BACK_HOLD);
    assert(fine(false, true, 51, 600, 320000) == LS_BACK_GIVE);
    assert(fine(true, true, 50, 600, 10000) == LS_BACK_HOLD);
    assert(fine(false, true, 52, 640, 40000) == LS_BACK_GIVE);
    assert(fine(true, true, 56, 600, 10000) == LS_BACK_PASS);
    puts("20 stalled edges: 16 kept, 4 dropped. Back survived saturation and flushed pending taps.");
}
