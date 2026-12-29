"""Regenerate g2p/src/g2p_compact_data.h from the upstream dictionary.

The upstream table (micro/g2p/src/g2p_dict_data.h, derived from CMUdict) holds
the 10,855 common words whose CMUdict pronunciation disagrees with the
letter-to-sound rules. This keeps only the ones LakeShark says. Any word not in
the result is still spoken, through the rules.

    python make_compact.py [path/to/g2p_dict_data.h]

With no path, the pinned upstream revision is downloaded.
"""
import re
import sys
import urllib.request
from pathlib import Path

REV = "234f60faa0eb388b01cdf7e60aca232af37aefda"
URL = f"https://raw.githubusercontent.com/moonshine-ai/moonshine/{REV}/micro/g2p/src/g2p_dict_data.h"

WORDS = """
lake shark receiver ready scanning scan frequency signal lost found battery low
warning aircraft altitude feet heading north south east west traffic alert
channel digital analog radio connected disconnected recording started stopped
enabled disabled map card missing error storage full volume squelch search hold
resume weather emergency one two three four five six seven eight nine zero ten
hundred thousand point minus decimal alpha bravo charlie delta echo foxtrot golf
hotel india juliet kilo lima mike november oscar papa quebec romeo sierra tango
uniform victor whiskey xray yankee zulu the a an is are on off at to from miles
knots detected distance system device power satellite fix acquired position
unknown please check antenna no active available audio test this hello world
eight nineteen seventy seven seventeen eleven twelve thirteen fourteen fifteen
sixteen eighteen twenty thirty forty fifty sixty eighty ninety
welcome new contact questionable military commercial general aviation and more
position fix alfa juliett niner test this is the a d s b voice check
""".split()


# Read only with the clear reading on (SetClearWords), so a voice without it says
# everything as it always has. Same source, plus a few words it does not have.
CLEAR = """
a b c d e f g h i j k l m n o p q r s t u v w x y z
county city state town village road street avenue highway boulevard parkway freeway mountain river bridge island beach harbor
airport station hospital school church center building house office apartment parking entrance exit gate
police sheriff fire rescue ambulance medical medic engine ladder truck chief officer deputy trooper patrol dispatch dispatcher operations
command tactical public safety works utility transit maintenance security service services regional municipal federal government marshal
tornado severe thunderstorm thunderstorms flash flood flooding watch advisory statement special marine hurricane tropical winter blizzard snow ice
wind winds gusts gust heat freeze frost dense fog smoke dust rain hail lightning temperature humidity pressure forecast evacuate evacuation shelter
until till tonight today tomorrow morning afternoon evening night monday tuesday wednesday thursday friday saturday sunday
january february march april may june july august september october november december oh o'clock
degrees percent inches inch mile foot minute minutes second seconds hour hours day days week volts volt watts amps meters meter
kilometers kilometer celsius fahrenheit hertz bytes gigabytes megabytes number times per
message messages direct mesh node nodes network group private reply sender received sent delivered relay repeater hop hops
drone drones tracker nearby bluetooth wireless cellular tower phone modem bridge base camp runner ridge mobile portable vehicle
train trains moving stopped passing arriving departing northbound southbound eastbound westbound locomotive
squawk emergency hijack helicopter jet airplane pilot flight ground approach departure control landing takeoff climbing descending
overhead above below over under near behind between around before after during above inside outside towards away
new found lost missing nothing something anything someone everyone everything none unknown other another same different first last next previous
update updates download downloaded install installed installing failed failure finished complete completed cancelled canceled done ready waiting
critical charging charged charger power low high level voltage current battery batteries plug unplug overheating
timer alarm reminder countdown finished started stopped begins beginning begin ended ending
signal signals tone noise floor strong weak strength level band sideband upper lower carrier modulation decoder decoded decoding encrypted encryption
talkgroup talk channel channels scanner scanning monitor monitoring listening tuned tuning transmit transmitting transmission receive receiving
frequency frequencies megahertz kilohertz gigahertz decibels antenna antennas satellite satellites orbit pass rising setting horizon elevation azimuth
open close closed closing opened opening off only turn turned press pressed held wrong right left straight ahead forward back
photo camera picture video music song volume muted mute speaker microphone headphones
who what where when why how yes no maybe okay sorry thanks thank please help need want have has had does did done going come coming
gone been being were was would could should about because people person family friend friends mother father brother sister child children
water food gas fuel money work home car truck boat dinner lunch breakfast coffee
meet meeting call called calling answer answered heard hear here there their they them these those through though thought enough again against
good great little many much more most very really something also always never ever every early late later now soon
approved approximately available possible several special usually information direction location position waypoint route distance coordinates
sweep sweeps things thing left right center version test testing check checked result results score game player winner loser
""".split()

# Words the source has no entry for, and where the source is hard to follow.
EXTRA = {
    "megahertz": "m\u02c8\u025b\u0261\u0259h\u02cc\u025dts", "kilohertz": "k\u02c8\u026alo\u028ah\u02cc\u025dts",
    "gigahertz": "\u0261\u02c8\u026a\u0261\u0259h\u02cc\u025dts", "hertz": "h\u02c8\u025dts",
    "wye": "w\u02c8a\u026a", "fye": "f\u02c8a\u026a", "ay": "\u02c8e\u026a", "noah": "n\u02c8o\u028a\u0259",
    "squawk": "skw\u02c8\u0254k", "talkgroup": "t\u02c8\u0254k\u0261\u0279\u02ccup", "tooth": "t\u02c8u\u03b8",
    "waypoint": "w\u02c8e\u026ap\u02cc\u0254\u026ant", "nearby": "n\u02ccɪ\u0279b\u02c8a\u026a",
    "nautical": "n\u02c8\u0254t\u026ak\u0259l", "repeater": "\u0279\u026ap\u02c8it\u025a",
}


def main():
    if len(sys.argv) > 1:
        s = Path(sys.argv[1]).read_text()
    else:
        s = urllib.request.urlopen(URL, timeout=60).read().decode()

    body = [int(x) for x in re.search(r"kG2pBody\[\]\s*=\s*\{(.*?)\};", s, re.S).group(1).split(",") if x.strip()]
    count = int(re.search(r"kG2pNumEntries = (\d+)", s).group(1))
    entries = {}
    off = 0
    prev = ""
    for _ in range(count):
        shared, length = body[off:off + 2]
        off += 2
        key = prev[:shared] + bytes(body[off:off + length]).decode("ascii")
        off += length
        n = body[off]
        off += 1
        entries[key] = body[off:off + n]
        off += n
        prev = key

    phones = [bytes(x.encode("latin-1").decode("unicode_escape"), "latin-1").decode("utf-8")
              for x in re.findall(r'"([^"]*)"', re.search(r"kG2pPhones\[\] = \{(.*?)\};", s, re.S).group(1))]
    pack(s, entries, sorted(set(WORDS) & entries.keys()), "g2p_compact_data.h", "kG2p", True)
    for word, ipa in EXTRA.items():
        seq = []
        while ipa:
            hit = max((q for q in phones if ipa.startswith(q)), key=len)
            seq.append(phones.index(hit))
            ipa = ipa[len(hit):]
        entries[word] = seq
    clear = (set(CLEAR) & entries.keys() - set(WORDS)) | EXTRA.keys()
    pack(s, entries, sorted(clear), "g2p_clear_data.h", "kClear", False)


def pack(s, entries, selected, name, prefix, phones_too):
    out = []
    offsets = []
    prev = ""
    for i, key in enumerate(selected):
        shared = 0
        if i % 16 == 0:
            offsets.append(len(out))
        else:
            while shared < min(len(prev), len(key)) and prev[shared] == key[shared]:
                shared += 1
        suffix = key[shared:].encode()
        said = entries[key]
        out.extend([shared, len(suffix), *suffix, len(said), *said])
        prev = key

    phones_line = re.search(r"inline const char\* const kG2pPhones\[\].*?;", s).group(0)
    result = "// Derived from upstream CMUdict data by make_compact.py. Retain licenses/CMUdict.txt.\n"
    result += "#include <cstdint>\nnamespace g2p {\n"
    if phones_too:
        result += phones_line + "\ninline constexpr int kG2pNumPhones=39, kG2pBlockSize=16, "
    else:
        result += "inline constexpr int "
    result += f"{prefix}NumEntries={len(selected)}, {prefix}NumBlocks={len(offsets)};\n"
    result += f"inline constexpr uint32_t {prefix}BlockOffsets[]={{" + ",".join(map(str, offsets)) + "};\n"
    result += f"inline constexpr uint8_t {prefix}Body[]={{" + ",".join(map(str, out)) + "};\n}\n"
    (Path(__file__).parent / "g2p" / "src" / name).write_text(result, encoding="utf-8", newline="\n")
    print(f"{len(selected)} words, {len(out)} bytes: {' '.join(selected)}")


if __name__ == "__main__":
    main()
