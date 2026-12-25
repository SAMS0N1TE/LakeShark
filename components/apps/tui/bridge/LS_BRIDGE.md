# LS_BRIDGE: MESH's BRIDGE between a Meshtastic channel and a MeshCore channel

Phase 5 of the mesh plan. The board relays text between one MESHTASTIC
channel and one MeshCore channel that the user paired, both ways, tagged so
people can see it came through a bridge. It is off at every boot and stays
off until the user pairs a channel and arms it.

## Using it

- MESH > OPTIONS > BRIDGE: pick MESHTASTIC CHANNEL and MESHCORE CHANNEL,
  PAIR, then BRIDGE to arm. RELAYED, DROPPED and RATE LIMITED show both
  directions.
- The BRIDGE app (also MESH > OPTIONS > BRIDGE > LINES AND AIR TIME) shows both
  ends, the pairs between them, the last hour of air time each way against
  its budget, and every line offered with what became of it. A arms, T and C
  pick the channels, P pairs.
- Console: `bridge`, `bridge pair <MT ch> <MC ch>`, `bridge unpair ...`,
  `bridge arm`, `bridge off`. Up to four pairs.
- The MESH screen shows `BRIDGE ON  relayed N  dropped N  limited N` (top
  bar in landscape, under HEARD / SENT in portrait) while a pair exists.

## The rules and where each one is kept

| Rule (plan, Phase 5) | Where |
|---|---|
| Off by default, its own arm, never persisted | `lsb_t.armed` lives in RAM only; the module is not preloaded; nothing is saved. Pairs are RAM only too. |
| Needs TX armed on both networks | `lsb_arm` refuses without MeshCore TX (`ls_mesh_get_stats`: running and tx_enabled) and without MESHTASTIC able to send (`ls_inbox_tx`, from the app's take). Losing either one later disarms (`lsb_link`), and it stays off until armed again. |
| Explicit channel pairing only | `lsb_paired`: a line crosses only on a paired channel, one to one (a channel is in one pair at most). |
| Never DMs | `lsb_offer` skips `dm`, and the board's own lines (`mine`). |
| Loop prevention: hash of sender, text and time window | `lsb_hash(net, sender, text)`, remembered 10 minutes (`seen_ms`), 64 entries. |
| Never relay text that carries the tag | `lsb_tagged` finds `[MC name] ` or `[MT name] ` at the start, or after a `name: ` prefix up to 32 characters (how a MeshCore line from another bridge reads). Such a line is dropped, and its inner sender and text are remembered so the original is not sent a second time if it arrives later. |
| Tags `[MC alice] text` and `[MT bob] text` | `lsb_tag`: names cut to 12 bytes on a UTF-8 boundary, `[` and `]` in names become `(` and `)`, text cut with `...` to the other network's room. |
| Rate limit per direction | A token bucket per destination: 3 at once, one more every 20 s. |
| Respect duty cycle and region rules (`mt_scan.c` region profiles) | Airtime of each relay from Meshtastic's time-on-air rule (`mt_scan_airtime_ms`), charged to the destination over a sliding window of 61 one-minute buckets (always at least the last hour). The budget is half of the region's duty cycle (`duty_share_pct` 50). The duty is the strictest of every Meshtastic region profile that covers the transmit frequency (`mt_region_duty_at_khz`): a frequency alone cannot tell KR (100 %) from TH (10 %), so the bridge takes 10 % there. |
| A visible counter of relayed, dropped, rate limited | MESH screen line and OPTIONS rows; `bridge` on the console adds the duty budget and tokens. |

MeshCore's own transmit budget (the Dispatcher's) and the MESHTASTIC app's
own TRANSMIT setting and power still apply on top of all of this: the
bridge only asks.

## Why two bridges in range do not storm

Every line a bridge sends carries a tag, and no bridge ever sends a line
that carries a tag. So a line crosses at most one bridge, once: with N
bridges that hear the same line, the other network sees it at most N
times, and nothing heard after that is relayed again. The seen hash also
stops a repeated copy of the same frame (mesh flooding) inside 10 minutes,
and a bridge that hears another bridge's relay first does not send the
original at all. Host tests run two bridges, then three with crossed pairs,
with every frame heard three times, and check that each bridge relays each
line at most once and the air goes quiet.

## Which lines go

The glue (`ls_bridge_glue.c`) reads the board's one inbox (`ls_inbox`),
eight newest lines at a time, on the notice poll that already runs
`ls_inbox_mesh_poll`. A line is offered only if it:

- entered the inbox after the arm (a watermark taken when arming),
- is a heard line (state IN), not the board's own and not a DM,
- was heard in the last 2 minutes by its own time (`unix`): MeshCore history
  that the inbox re-adds after a reload is older and stays.

Out: MeshCore through `ls_mesh_send_text_on(chan, text)`; a refused send
gives its token and airtime back and counts as dropped. MESHTASTIC through
the inbox outbox (`ls_inbox_queue`), which the app takes and sends as a
reply.

## How MESHTASTIC says it can send

`lap_msg_out_t` had a reserved byte after `chan`. It is now `tx`: the app
sets it before `lap_msg_take`, 1 while its TRANSMIT is on and it holds a
radio. MESHTASTIC 1.8 sets it. An older app leaves it 0, so the bridge sees
MESHTASTIC as unable to send and will not arm: the safe side. Older
firmware ignores the byte. No API version change.

## Radios (Phase 2 and Phase 3)

The bridge uses public calls only: `ls_mesh_*` for MeshCore and the inbox
for MESHTASTIC. It does not touch `ls_lora` or the lease code.

- One LoRa radio (every board today): MeshCore and MESHTASTIC cannot both
  hold it, so one of the two cannot send and BRIDGE refuses to arm
  ("MESHTASTIC has no radio with TX on" or "MeshCore TX is off").
- Tier A, dual LR (`LS_DUALMESH.md`): MESHTASTIC
  on radio A, MeshCore on radio B. Both can send, so the bridge arms. The
  bridge needs no change for it: MeshCore's settings come from
  `ls_mesh_get_radio`, MESHTASTIC's from `ls_lora_cfg()`, which is the
  socket radio, where `LS_RADIOS.md` keeps MESHTASTIC.
- Tier C, time share: MESHTASTIC listens only, so the bridge does not arm.
- Tier B, the T-Beam node: not built yet.

Asked of the radio work, not done here: if MESHTASTIC ever runs on a radio
other than radio 0, the glue should read its settings from
`ls_radio_lora(ls_radio_for_job(LS_RADIO_JOB_MESHTASTIC))` instead of
`ls_lora_cfg()`. Only the airtime estimate uses them.

## Where the code is

- `ls_bridge.c/.h`: the pure core (pairing, tags, seen hash, token
  buckets, duty window, counters). No board calls.
- `ls_bridge_region.c/.h`: Meshtastic's region table and time-on-air rule,
  compiled from `app-sdk/apps/meshtastic/mt_region.c` under `lsb_` names so
  the simulator, which also links the app, has one copy of each name.
- `ls_bridge_glue.c`, `ls_bridge_run.h`: the board side (inbox in, MeshCore
  and the outbox out, arm checks, console).
- `ls_bridge_menu.c`: the BRIDGE option list. MESH > OPTIONS has one row
  that opens it, with BACK to MESH OPTIONS, so the rows cost the image
  nothing.
- Module `bridge` in `components/apps/modules/modules.json`; stubs in
  `ls_mod_stubs.c`. Nothing of it loads until the console verb or the
  BRIDGE menu asks for it, and the tick does nothing before that.
- `app-sdk/apps/meshtastic/mt_region.c/.h`: the region table and airtime
  rule moved out of `mt_proto.c` and `mt_scan.c` unchanged, plus
  `mt_region_duty_at_khz`.
- MESH: `scr_mesh.c` (tick, counter line, the BRIDGE row).

## Tests

- `bench/tests/test_ls_bridge.c` (CTest `test_ls_bridge`): off until armed,
  pairing and DMs, tags and UTF-8 cuts, tagged lines, the seen window, two
  bridges in range, three bridges with crossed pairs, a 1000-line flood
  against the rate limit, the EU_868 duty over three hours checked against
  an independent rolling hour, refunds, counters.
- `bench/tests/test_ls_bridge_run.c` (CTest `test_ls_bridge_run`): the glue
  on the real inbox with fake MeshCore and a fake MESHTASTIC take loop: arm
  checks, both directions tagged, history and old lines, DMs and own lines,
  other bridges' relays, TX loss disarms, a failed MeshCore send, a flood
  through the inbox, the console verb.
- `bench/tests/test_bridge_ui.py` (CTest `test_bridge_ui`, on
  `LSSIM_BRIDGE=1 lssim mesh`): no line while nothing is paired, both
  directions relayed tagged and another bridge's relay dropped, the counter
  in landscape and portrait, the BRIDGE row, its list at 48 columns, BACK.

## Limits

- A relay to MESHTASTIC counts as relayed when it is queued. If the app
  then fails to send it (radio busy), the counter is not corrected.
- N bridges that hear the same line put N copies on the other network.
- Pairs are not saved: pair again after a restart.

## What is actually proven

| Status | Claim | How |
|---|---|---|
| proven | Two and three bridges in range relay each line at most once each and go quiet | `test_ls_bridge` |
| proven | A 1000-line flood holds at 3 plus one per 20 s per direction; the other direction is unaffected | `test_ls_bridge` |
| proven | EU_868 relays at SF12 never pass 5 % airtime in any rolling hour | `test_ls_bridge` |
| proven | Tagging, tag detection, pairing, DM and own-line skips | `test_ls_bridge`, `test_ls_bridge_run` |
| proven | Inbox in, MeshCore and MESHTASTIC outbox out; arm and disarm on each network's TX | `test_ls_bridge_run` |
| proven | The MESH screen counter in landscape and portrait, OPTIONS > BRIDGE and BACK | `test_bridge_ui` |
| proven | t-display-p4 builds at 4,714,352 B (+1,648 vs 2f5e9f43b, 4,240 B free); the bridge module is 12,080 B; ramgate +496 vs 2cabc7cee (+160 vs 2f5e9f43b), 21.6 KB free | `bench/build.ps1`, `size_gate.ps1` PASS, `ramgate.py` PASS |
| proven | With the follow-up fixes (5d10ec8a9) the build is 4,714,896 B (+2,192 vs 2f5e9f43b, 3,696 B free); ramgate +496 vs 2cabc7cee; MESHTASTIC 1.8 is 151,320 B | `bench/build.ps1`, `size_gate.ps1` PASS, `ramgate.py` PASS, `lsdk.py build` |
| proven | Bridge, inbox, LAP, mesh, MESHTASTIC and chrome tests | 70/70 in `ctest`; 14/14 under the sanitizer (`verify.ps1 -Level host -Sanitize`, VERIFY OK) |
| unproven | A relay between two real networks through the board | needs two radios (Tier A dual LR or Tier B node) |
| unproven | Two bridges in range on the air | needs two boards with two radios each |
| unproven | MESHTASTIC 1.8 reporting TX through `lap_msg_take` on a board | not flashed |
