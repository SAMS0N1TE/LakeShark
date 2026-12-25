"""Did a map test look at a map? Call seen() once with the simulator's output (lssim_map_seen.c)."""
import re


def seen(text, every=False):
    """The run drew the map and a view had something in it; every: all of them did. Returns the text."""
    runs = [tuple(map(int, m)) for m in re.findall(r'^map views: (\d+) drawn, (\d+) with something', text, re.M)]
    drawn, filled = (sum(r[i] for r in runs) for i in (0, 1))
    assert filled, f'{drawn} map views and nothing in any of them: this test proves nothing at this place'
    assert not every or filled == drawn, f'{drawn - filled} of {drawn} map views were empty'
    return text
