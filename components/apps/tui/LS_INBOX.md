# LS_INBOX: one inbox for every mesh

MESH's CHAT page lists every conversation from MeshCore and Meshtastic in
one place, newest first, each tagged with its network. A MeshCore contact
and a Meshtastic node joined by the same person link (LS_NODES.md) are one
row, and a reply to that row goes out on the network picked on the compose
line. The HOME badge and the mesh notices count both networks. One copy of
the offline translator serves MESH and the MESHTASTIC app. PARTY can put
its position shares on the meshes too.

Code: `components/apps/tui/ls_inbox.h/.c` (store, threads, unread, outbox),
`ls_inbox_mesh.c` (MeshCore feed), `ls_lap_inbox.c` (SDK calls),
`ls_inbox_console.c` (the `inbox` verb), `ls_xlate.h/.c` (translator shim), `xlate/` (the translator),
CHAT in `screens/ext/scr_mesh.c`. Host tests: `bench/tests/test_ls_inbox.c`,
`test_mt_xlate`, `test_mt_xlate_lang`.

## Messages

One ring of 64 `ls_inbox_msg_t` in PSRAM, oldest dropped first. A message
is keyed by `(net, id)`; a second put with the same key changes only its
delivery state, so sending, sent, heard, acked and failed move one line.

| field | meaning |
|---|---|
| `net` | `LS_NODE_NET_MESHCORE` or `LS_NODE_NET_MESHTASTIC` |
| `id` | MeshCore: a hash of time, direction, peer, channel and text (MeshCore renumbers its messages when it reloads its history, so its own id would duplicate them). Meshtastic: the packet id |
| `peer` | the other end of a DM in the node table's terms (MeshCore: first 8 key bytes; Meshtastic: node number), 0 on a channel |
| `chan` | channel slot of a channel message |
| `flags` | DM, MINE, SEEN |
| `state` | IN, QUEUED, SENDING, SENT, HEARD, ACKED, FAILED, WAITING (a reply waiting for the app) |
| `name`, `chan_name`, `text` | sender, channel name, the line without the "name: " prefix |
| `rssi`, `snr`, `hops`, `unix`, `lang` | as heard |

Where they come from:

- MeshCore: `ls_inbox_mesh_poll` on the UI task reads `ls_mesh_messages`
  when `ls_mesh_msg_seq` moves. Public API only; `ls_mesh` is unchanged.
  Lines already in MeshCore's ring at the first poll (its history from the
  card) come in read. A new incoming line is unread unless its thread is
  open on screen.
- Meshtastic: the MESHTASTIC app calls `lap_msg_put` for every line it adds
  (heard or sent) and again when a sent line's state changes.

RAM only. MeshCore keeps its own history on the card and the inbox refills
from it at boot; the MESHTASTIC app keeps no chat across a restart, so the
inbox has none to keep either.

## Threads

Built from the ring on each call (64 records, no second table):

- a channel thread per `(net, chan)`: MeshCore PUBLIC and its private
  slots, each Meshtastic channel by name;
- a DM thread per `(net, peer)`;
- a person: when `ls_nodes_get(net, peer)` has a same person link, the DM
  threads on both sides fold into one row, keyed by its MeshCore side. The
  row is tagged `MC+MT` even if only one side has said anything, because
  that is what the reply picker offers. Nothing is guessed: no link, two
  rows.

The list starts with ALL (every line of both networks in one feed, the
CHAT feed as it was, with the network on each line), then threads newest
first. A row shows the network tag, the name (node table name, channel
name), the unread count, the newest line and its age.

## Unread and the badge

A message is unread until its thread is opened in CHAT (or ALL is opened),
or the MESHTASTIC app shows that conversation (`lap_msg_seen`). The HOME
badge shows the inbox's unread lines plus any other message notice, so both
networks count once each. MeshCore's notice probe marks its banners as
inbox notices so `ls_notify` does not count them a second time; the
MESHTASTIC app's own banner (with its translation) stays as it is.
OPTIONS > MARK ALL READ clears the lot.

## Replies and the network picker

Opening a thread sets where a typed line goes:

| thread | goes to |
|---|---|
| ALL | as before: SEND ON, following a DM or private channel |
| MeshCore channel / DM | `ls_mesh_send_text_on` / `ls_mesh_send_dm_id`, refused while TX is disarmed, as today |
| Meshtastic channel / DM | the outbox, for the MESHTASTIC app |
| person | the network on the compose chip: `MC Ana` or `MT Ana`. A tap on the chip, `/mc` or `/mt` switches. It starts on the network of the newest line heard from that person |

Finding a conversation: in landscape the right rail is the INBOX list (two
lines a row: tag, name, unread count; age and newest line), in portrait a
one-row strip above the feed shows the open one with `n/N` and the unread
count elsewhere. TAB opens the next conversation and wraps to ALL; ESC goes
back to ALL once the draft and the private lock are gone; a tap opens a
rail row, and on the strip a tap on its left third goes back one, elsewhere
forward. LEFT/RIGHT stay the page keys (CHAT, NODES). The feed's title says
where a typed line goes: `DM Ana ON MESHTASTIC`, `ALL > PUBLIC CHANNEL`. In
a feed that mixes networks each line starts with `MC` or `MT` in its
network's colour (MeshCore cyan, Meshtastic green).

All of this appears only once the inbox holds lines of two networks. With
MeshCore alone the screen is the Phase 1 one, cell for cell: the HEARD rail
in landscape, no strip, no `ALL >`, TAB as before (checked by text dumps of
CHAT, NODES and OPTIONS in both orientations against `ls-meshnodes`).

The outbox holds 4 lines for app networks. The MESHTASTIC app takes them
with `lap_msg_take` from its poll and its service tick and sends them with
its own TX setting, then puts the sent line as usual. Until taken the line
shows WAITING; a line nobody takes for 2 minutes turns FAILED ("MESHTASTIC
is not running"). The MeshCore TX safety model is untouched: nothing here
arms anything, and a disarmed MeshCore refuses the reply as it always has.

## The shared translator

The translator (`mt_xlate.c`, `mt_xlate_lang.c` and their data, Spanish
built in, eight more languages from card files) moves from
`app-sdk/apps/meshtastic/` to `components/apps/tui/xlate/`. The app's copy
is deleted.

On a board with firmware modules (T-Display P4) it is a module, `xlate`,
in the internal app storage like WARDRIVE and PARTY, not in the app slot:

| | bytes |
|---|---|
| translator code and Spanish lexicon (RISC-V, -Os) | about 324,000 |
| its statics, in PSRAM with the module | about 37,500 |
| firmware shim + SDK calls (in the app slot) | see Size |

It is read into PSRAM the first time anything translates, by a background
task: the first caller is told "not ready" and its line is translated when
the module lands, so a MESHTASTIC service tick never waits on the card.
Builds without modules (Nano) link it into the image, where the slots are
9 MB and more.

`ls_xlate.h` is the firmware's door: detect, to English, screen
transliteration, the phrasebook, attach and detach. MESH translates
incoming lines of both networks when OPTIONS > TRANSLATE is AUTO (the
default): a dim `= ES ...` line under the original. Spanish always; another
language once it is attached. Gists are cached (48 lines, PSRAM) and nothing
is computed until the module is loaded.

The MESHTASTIC app reaches the same code through SDK API 2.14
(`lap_xlate_*`). A language the app attaches is copied into firmware PSRAM,
so it stays usable after the app closes, and MESH uses it too.

## PARTY on the meshes

PARTY > OPTIONS > RADIO > ALSO ON MESH (off by default: a mesh channel is
not the party's encrypted link, everyone on it reads the position). When on,
PARTY's position shares also go to the meshes, at most one every 5
minutes, or sooner after 500 m, sent from PARTY itself (`party_io_mesh_pos`
in `party/party_io_board.c`, so the code lives in the PARTY module) on
whichever networks are up:

- MeshCore, running with TX armed: a map share line on the SEND ON channel,
  `WPT <call> [LS1 <id> 1/1] <lat>,<lon>` (`ls_map_share.h`): LakeShark
  boards put it on MAP, other MeshCore clients read it as text.
- Meshtastic, the app taking from the outbox: a position job; the app sends
  its own position packet with its own precision setting.

ROUGH sharing sends the rounded position PARTY already uses. A network with
TX off is skipped, never armed.

## SDK API 2.14

`lap_msg_put`, `lap_msg_seen`, `lap_msg_take` and `lap_xlate_detect`,
`lap_xlate_to_en`, `lap_xlate_lang_ready`, `lap_xlate_lang_attach`,
`lap_xlate_lang_detach`, `lap_xlate_screen`, `lap_xlate_needs_screen`,
`lap_xlate_phrase`, `lap_xlate_phrase_count`, `lap_xlate_phrase_category`,
`lap_xlate_ready`, `lap_xlate_gist`, `lap_xlate_category*`,
`lap_xlate_lang_code/name/from_code` (20 calls, 447 in all).
Apps may put MESHTASTIC lines only. MESHTASTIC 1.7 needs API 2.14.

## Migration

1. Firmware with the inbox: MeshCore's history fills the inbox at boot,
   all read; nothing is stored anew.
2. MESHTASTIC 1.7 drops its translator for `lap_xlate_*` and puts its lines
   with `lap_msg_put`; it runs on API 2.14 firmware only (as 1.6 needed 2.13).
3. The module `xlate.lsm` is staged with the storage image and fetched by
   hash like the other modules; by hand it goes on with `mod put`.
4. PARTY profiles keep their size (the new byte sits in what was padding),
   so saved profiles load; ALSO ON MESH reads off on all of them.

## Console

The verb's code is in the `xlate` module (the firmware keeps a stub in
`ls_mod_stubs.c`, as PARTY's verb does), so it costs the app slot almost
nothing. `inbox` lists conversations with unread counts per network and the badge;
`inbox show <i>`, `inbox xl <i>` (with gists), `inbox xl <text>`,
`inbox read <i>|all`, `inbox send <i> [MC|MT] <text>` (the same routing as
the compose line). For testing.

## Size

T-Display P4 universal image, OTA slot 4,718,592 B:

| | image | free in the slot |
|---|---|---|
| Phase 1 (`6cd366122`) | 4,710,736 | 7,856 |
| with the inbox | 4,712,704 (+1,968) | 5,888 |

Before the moves below, the inbox, the SDK calls and the MESH changes put
the image 7,344 B over the slot (+15,200 B on Phase 1). They are paid for by
moving code out of the slot, not by deleting features:

- the translator is a module (`xlate`), and the MESHTASTIC app's copy is
  deleted: MESHTASTIC 1.7 is 151,240 B (148 KB on the card, 459 KB before);
- the `inbox` console verb lives in the `xlate` module;
- PARTY's mesh sending lives in the PARTY module;
- LOCKER becomes a module (`locker`, 17,544 B on the storage partition),
  which frees about 11 KB in the slot. Its doc page stays in the image.

Modules with the inbox: `xlate` 330,824 B, `party` 113,428 B, `locker`
17,544 B. The storage partition holds 1.35 MB of 4 MB.

Internal RAM: `bench/ramgate.py` on the T-Display reads +336 B against
`2cabc7cee`, the same as Phase 1, so the inbox adds nothing there. On the
Nano the translator is linked into the image; its statics are in PSRAM
(`EXT_RAM_BSS_ATTR`), which took 15,360 B back out of internal RAM. The
Nano ramgate still fails against its 3.0.0 baseline (`75a64fd42`) by
+37,820 B; about 600 B of that is the inbox (inbox state and the MESH
screen), the rest predates it.

## Board notes

- The `N MSG` badge and the red MeshCore TX warning share the wordmark's
  cells on the top bar. Alone each takes the slot (`MESH ARM`, `2 MSG`);
  together the warning drops `MESH ` and the count follows it (`ARM 2 MSG`,
  then `ARM 42MSG`, `ARM 42` on a narrow slot), so neither hides the other
  (`ls_tui_status_brand`).
- A Meshtastic reply is sent by the MESHTASTIC app, so it waits until the
  app runs. Switching the primary to Meshtastic (MESH OPTIONS > RADIO >
  PRIMARY MESH, or `mesh primary meshtastic`) opens MESHTASTIC; with KEEP
  RUNNING at WHEN PRIMARY it then stays in the background. MESHTASTIC 1.7.1
  checks the primary every 3 s while it runs, open or in the background,
  and starts or stops its service to match, so switching back to MeshCore
  hands the radio back without closing the app (1.7 read
  the primary only when it was opened).

## Not changed, and open

- `ls_lora` and the lease and primary code in `ls_mesh` are not touched.
  On a one-radio board only the primary mesh is on the air; the other
  network's thread keeps its lines and its replies wait (MeshCore refuses
  while it is stopped; a Meshtastic reply waits for the app).
- Open: a MeshCore message id that
  survives a history reload would let the inbox key MeshCore lines by id
  instead of a content hash.
- The Nano desktop layout of MESH (`scr_mesh_desk.c`) keeps its own list.

## What is actually proven

Boards: the SX1262 T-Display-P4 with the inbox, and the LR2021 T-Display-P4
(a 3.4.0 image, the peer). MeshCore 910.525 MHz SF7
BW62.5 and Meshtastic US MediumFast, both boards at 1 dBm.

| claim | how | result |
|---|---|---|
| MeshCore and Meshtastic lines in one CHAT list | the LR2021 board sent 2 MeshCore DMs and 1 Meshtastic DM; the SX1262 board MESH CHAT, ALL | PASS: one feed, lines tagged MC and MT, newest last |
| a linked contact is one person | the LR2021 board's MeshCore key linked to its Meshtastic node (Phase 1 table) | PASS: one thread `MC+MT @LakeShark` holds both networks' lines |
| reply goes out on the picked network: Meshtastic | chip `MT LakeShark`, typed reply | PASS: `sent` from !3a1ace67; the LR2021 board's MESHTASTIC shows it as a private DM at -47 dBm |
| reply goes out on the picked network: MeshCore | `/mc`, chip `MC LakeShark`, typed reply | PASS: `acked`; the LR2021 board's `mesh status` lists it |
| the badge counts both networks | the SX1262 board on HOME, one MeshCore DM then one Meshtastic DM | PASS: `inbox unread 2 (MC 1 MT 1)`, top bar `2 MSG` |
| translation on a MeshCore line | `inbox xl`, and the gist under the line in CHAT | PASS: `= es I am in the square, I wait for you here` |
| the translation row wraps | lssim text dump | PASS on lssim; PASS on the SX1262 board with the final image (`today` on its own row) |
| MeshCore-only screen unchanged | lssim text dumps, CHAT/NODES/OPTIONS, both orientations, against `ls-meshnodes` | PASS: identical cells |
| PARTY shares on the active networks | host test (`test_party_core`) | host only, not run on a board |
| Nano (`p4-nano-v3-dsi`) | build with -Werror | builds; not flashed |
| host tests | test_ls_inbox 15/15, test_mt_xlate 23/23, test_mt_xlate_lang 17/17, party, lap SDK and system, mesh UI tests; targeted set under the sanitizer | PASS: 20/20 under the sanitizer (`bench/verify.ps1 -Level host -Sanitize`), quality tests 61 OK |
| perf A/B on the SX1262 board | perf_probe vs the Phase 1 capture on the same board | PASS, 0 breaches: internal free 96,667 -> 95,451, DMA min 74,855 -> 73,667, PSRAM 14.84 -> 14.80 MB; MESH open with the translator loaded: internal 95,355, DMA 79,911, PSRAM 14.41 MB, 0 resets |

## Fixes proven

| claim | how | result |
|---|---|---|
| the badge and the MeshCore TX warning both show | `test_tui_chrome` case `the_unread_badge_and_the_mesh_tx_warning_share_the_wordmark`; `test_mesh_qol_ui` with `LSSIM_MESH_TX=1` | PASS on the host: `ARM 3 MSG`, and the narrow forms |
| MESHTASTIC follows a primary set elsewhere | `test_meshtastic_qol_ui`, the sim's `primary=` step with the app open and in the background | PASS on the host: the service starts on Meshtastic and stops within 3 s of MeshCore |
| a switch to Meshtastic opens MESHTASTIC | `scr_mesh.c` PRIMARY MESH and the console `mesh primary` | not run on a board: MESHTASTIC sends a node info as it loads, at its saved 17 dBm, and its settings sit two folders deep on the card, out of `sd put`'s reach, so the switch was not made |
| the warning on the board | the SX1262 board, MeshCore TX armed at 1 dBm, HOME | PASS: `MESH ARM` alone with no unread lines; the shared form needs a message from a second board |
| size | `bench/build.ps1 t-display-p4`, `size_gate.ps1`, `ramgate.py` | PASS: 4,713,248 B (+544 vs 2f5e9f43b, 5,344 B free); ramgate +336 vs 2cabc7cee, as before |
| host tests under the sanitizer | `bench/verify.ps1 -Level host -Sanitize`, chrome, mesh, MESHTASTIC, LAP, inbox, notify | PASS: 17 tests |
