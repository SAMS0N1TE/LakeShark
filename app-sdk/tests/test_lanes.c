/* lap_lanes: what was heard when, and the difference between quiet and not listened. */
#include "lakeshark_app.h"
#include "lap_lanes.h"
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

static char page[4][100];
void lap_put_cell(int x, int y, int16_t ch, uint8_t attr) { (void)attr; page[y][x] = (char)ch; }
void lap_put_str(int x, int y, const char *s, uint8_t attr) { (void)attr; memcpy(&page[y][x], s, strlen(s)); }
static const char *lane(const lap_lane_t *l, int w, uint32_t now, int span)
{
    memset(page[0], ' ', 100);
    lap_lane_draw(l, 0, 0, w, now, span, 7);
    page[0][w] = 0;
    return page[0];
}

int main(void)
{
    int bad = 0, a, b;
    static lap_lane_t l;
    lap_lane_clear(&l);
    CHECK(strspn(lane(&l, 90, 0, LAP_LANE_15MIN), " ") == 90);
    /* five minutes listened, heard in the third; then two minutes away; then heard now */
    for (uint32_t t = 0; t < 300; t++) {
        lap_lane_look(&l, t * 1000);
        if (t >= 120 && t < 180) lap_lane_hit(&l, t * 1000, 3);
    }
    lap_lane_hit(&l, 425000, 1);
    const char *p = lane(&l, 90, 425000, LAP_LANE_15MIN);
    CHECK(p[89] == '-' && strspn(p + 77, " ") == 12);                       /* now, and the two minutes away */
    CHECK(strspn(p + 65, ".") == 12 && strspn(p + 59, "#") == 6 && strspn(p + 47, ".") == 12 && strspn(p, " ") == 47);
    lap_lane_share(&l, 425000, LAP_LANE_15MIN, &a, &b);
    CHECK(a == 31 * 100 / 90 && b == 7 * 100 / 31);
    p = lane(&l, 30, 425000, LAP_LANE_15MIN);                               /* narrower: nothing heard is lost */
    CHECK(p[29] == '-' && strchr(p, '#') != NULL);
    p = lane(&l, 90, 425000, LAP_LANE_8H);
    CHECK(p[89] == '-' && p[88] == '#' && p[87] == ' ');
    p = lane(&l, 90, 425000 + 880000, LAP_LANE_15MIN);                      /* nearly out of the window */
    CHECK(p[1] == '-' && strspn(p + 2, " ") == 88);
    lap_lane_look(&l, 425000 + 2000000);                                    /* long gone */
    p = lane(&l, 90, 425000 + 2000000, LAP_LANE_15MIN);
    CHECK(p[89] == '.' && strspn(p, " ") == 89);
    for (int i = 0; i < 500; i++) lap_lane_hit(&l, 2425000, 200);           /* never runs over */
    CHECK(lane(&l, 90, 2425000, LAP_LANE_15MIN)[89] == '#');
    memset(page, ' ', sizeof(page));                                        /* marks only where something was heard */
    lap_lane_mark(&l, 0, 1, 90, 2425000, LAP_LANE_15MIN, '!', 7);
    CHECK(page[1][89] == '!' && strspn(page[1], " ") == 89);
    memset(page, ' ', sizeof(page));
    lap_lane_axis(0, 1, 40, LAP_LANE_8H, 7);
    CHECK(!memcmp(page[1], "-8h-", 4) && !memcmp(page[1] + 37, "now", 3));
    printf("%d bad\n", bad);
    return bad;
}
