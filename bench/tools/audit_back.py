"""Inventory explicit Back handlers in the checked-out apps and their review notes."""
import argparse
from collections import defaultdict
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
SDK = "app-sdk/apps/"
UI = "components/apps/tui/screens/"
WHY = {
    "ble_explorer": "Flow run log opened from the flow list",
    "board_gamepad": "Binding editor or controller detail, plus Esc in explicit HID keyboard forwarding",
    "bughunt": "Measurement window or tag detail",
    "carrier": "Flight confirmation, help, quit confirmation, panel, ship walk, or multiplayer setup",
    "darkroom": "Open picture or a directory below the card root",
    "dice": "Post-roll result",
    "dissect": "Desktop menu, focused editor, open inspector, or burst detail",
    "lan_scan": "Selected host detail",
    "meshtastic": "Share and language overlays, selected message, conversation list, node detail, or waypoint list",
    "mix_scope": "Receiver detail opened from the overview",
    "morse": "Open decoded-message detail",
    "nfc_tags": "Tag detail or an armed confirmation",
    "notices": "Editor or code panel",
    "packet_io": "Selected packet detail",
    "pagers": "Selected sender's filtered message view",
    "pinball": "Game-over screen",
    "rflab": "Burst detail",
    "scanner_db": "Selected scanner entry",
    "sound_board": "Sound editor or detail",
    "tap": "Field editor, nested menu, or alternate tool screen",
    "tbeam_node": "Setup sheet",
    "throughput": "Test detail reached from the endpoint list",
    "track_viewer": "Open track detail",
    "labs_hunt": "Held packet or selected source inside the packet inspector",
    "labs_zigbee": "Held frame or selected source inside the frame inspector",
    "scr_adsb": "Aircraft detail, weather, or flight log",
    "scr_adsb_desk": "Search entry or a desktop detail",
    "scr_cell": "Radio options or the READS detail",
    "scr_cell_list": "READS detail or a nested cell view",
    "scr_chat": "Reply editor or active search",
    "scr_compass": "Recorded-search log inside FIND",
    "scr_diag": "Diagnostic detail or boot log",
    "scr_digi": "Selected decoder detail",
    "scr_experiments": "Experiment detail",
    "scr_files": "Active file operation, detail, or a directory below the card root",
    "scr_fm": "Frequency entry, station memory, recorded clips, or radio search picker",
    "scr_freqs": "Active text filter",
    "scr_freqs_desk": "Desk filter, dialog, or editor",
    "scr_gps": "Open QR code",
    "scr_home": "Folder, directory, crash detail, or focus within HOME",
    "scr_journal": "Journal entry or sensor detail",
    "scr_journal_desk": "Desk filter or editor",
    "scr_labs": "Selected tool, calibration, expanded compass, or packet detail",
    "scr_map": "Menu, sketch editing, or an open map instrument sheet",
    "scr_mesh": "Node inspector, chat editor, or selected record",
    "scr_mesh_desk": "Desk filter, compose editor, or detail",
    "scr_mixrf": "Card suite or a receiver detail opened from the overview",
    "scr_music": "Library opened from the player",
    "scr_notes": "Editor, saved item, places, map or note detail, or active filter",
    "scr_p25": "Keypad or active radio picker. The explicit fallback leaves all tabs.",
    "scr_p25_desk": "Desk filter or detail",
    "scr_packs": "Pack subpage or an app-directory route. The handler also exits at its root.",
    "scr_party": "Setup wizard",
    "scr_report": "Open report sheet",
    "scr_routines": "Editor or routine detail",
    "scr_settings": "Category beneath the SETTINGS directory",
    "scr_store": "Open store entry",
    "scr_subghz": "Tool opened under the SUB-GHZ menu",
    "scr_terminal": "Pending command-line text",
    "scr_tiles": "Selected card, source, transfer or map-picker detail. The handler also exits at its root.",
    "scr_tv": "Program guide or expanded playback controls",
    "scr_upins": "The handler stops the active pin test and exits",
    "scr_wardrive": "Recorded drive picker",
    "scr_xlate": "Open phrase output",
    "fm_ais_view": "Selected boat detail",
    "fm_aprs_view": "Selected station detail or expanded message text",
    "fm_same_view": "Selected alert detail",
    "fm_stations": "Station list opened from RECEIVER",
}


def git(*args, allow_empty=False):
    p = subprocess.run(["git", *args], cwd=ROOT, encoding="utf-8",
                       errors="replace", capture_output=True)
    if p.returncode and not (allow_empty and p.returncode == 1):
        raise RuntimeError(p.stderr)
    return p.stdout.splitlines()


def group(path):
    return path.split("/")[2] if path.startswith(SDK) else Path(path).stem


def handlers(revision=None):
    rows = defaultdict(list)
    for prefix, key in ((SDK, "LAP_KEY_BACK"), (UI, "LS_TK_ESC")):
        scope = f":(glob){prefix}**/*.c"
        for line in git("grep", "-nw", key, *([revision] if revision else []), "--", scope,
                        allow_empty=True):
            if revision:
                line = line.split(":", 1)[1]
            path, number, code = line.split(":", 2)
            rows[group(path)].append((path, number, code.strip()))
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", default="0c6a54fcc")
    args = parser.parse_args()
    prior, live = handlers(args.before), handlers()
    paths = git("ls-files", "app-sdk/apps", "components/apps/tui/screens")
    sdk = {group(path) for path in paths if path.startswith(SDK) and path.endswith(".c")}
    builtin = {group(path) for path in paths if path.startswith(UI) and path.endswith(".c")}
    print("# Back handler inventory\n")
    print(f"Scanned {len(sdk)} SDK app directories and {len(builtin)} built-in screen source files.")
    print("This inventory covers explicit Back handlers. Shared menus and input widgets handle Back in the router.")
    print("Handlers reached indirectly and installed third-party binaries require runtime verification.\n")
    for app in sorted(sdk | builtin):
        if app not in live and app not in prior:
            continue
        why = WHY.get(app, "Review the cited state.")
        print(f"## {app}\n")
        if app in live:
            print(why + ".\n")
            for path, number, code in live[app]:
                print(f"- `{path}:{number}` `{code}`")
        else:
            print("The explicit Back interception was removed. The shared router handles Back.")
        removed = set((path, code) for path, _, code in prior.get(app, [])) - set(
            (path, code) for path, _, code in live.get(app, [])
        )
        for path, code in sorted(removed):
            print(f"- Before, `{path}` `{code}`")
        print()
    relevant = (sdk | builtin) - set(live) - set(prior)
    print("## Files or apps without a direct Back handler\n")
    print(", ".join(sorted(relevant)) + ".")


if __name__ == "__main__":
    main()
