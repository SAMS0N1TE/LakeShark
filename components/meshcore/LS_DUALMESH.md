# Both meshes at once (Phase 3)

MeshCore and Meshtastic heard on one board at the same time. Three ways,
cheapest first:

- **Tier C, time share.** One radio alternates between the MeshCore preset
  and a Meshtastic preset, and stays on a preamble when it hears one.
  Listen only for Meshtastic. Sends are MeshCore's and go out on its preset.
- **Tier A, dual LR.** On a board with a second LoRa radio (the P4-NANO dual
  LR, radio B on `radio/lrb`), MeshCore moves to radio B when the Meshtastic
  app takes radio A. Both meshes listen all the time.
- **Tier B, node over BLE.** The LakeShark Node (T-Beam) carries one mesh
  over Bluetooth. P4 side built in the NODE app (see the end).

## Tier C: time share

### Commands

```
mesh share on [detect]     alternate MeshCore / Meshtastic (detect: symbols the
                           radio needs to raise "preamble", default 4)
mesh share mc | mt         pin one preset (baselines); "share" stays on
mesh share off             back to the MeshCore preset only
mesh share preset <name>   LongFast, MediumFast (default), MediumSlow, LongMod,
                           LongSlow, ShortFast, ShortSlow, ShortTurbo (US slots)
mesh share clear           zero the counters and the sender table
mesh share                 stats: mode, slot, plan, hop times, per net
                           on-time, frames, bad, holds, lost, new and duplicate
                           frames, and up to 8 senders
```

Off at boot, RAM only, never saved. It needs MeshCore running and a radio
that can hop in place (the SX1262 today; the LR2021 driver has no `rx_hop`
yet, so `mesh share on` refuses there).

### How it works

- `ls_lora_rx_hop(cfg)` (SX126x) reprograms frequency, modulation, packet
  and sync word from standby XOSC and goes back to receive. No calibration,
  no PA or power change. It refuses a frequency outside the calibrated band,
  an implicit header, or a different power. It is nine SPI commands of about
  0.1 ms each, but on the SX1262 T-Display-P4 a hop from the MeshCore task takes 7.4 ms on
  average (worst 9 to 28 ms). See "Open: the slow hop" below.
- `ls_lora_rx_peek()` reads the IRQ status without clearing it: preamble,
  header, end. Preamble and header are latched in the IRQ mask only, never
  on DIO1, so they do not wake the mesh task.
- `ls_tshare.c` is the pure scheduler (host tested). After 64 hops it plans
  again with the measured hop time, so the `plan` line shows what to expect.
  It plans the dwell on each preset so the worst loss of the two nets is
  equal:
  a net misses a frame when the radio is away longer than the frame's
  preamble minus twice the detect time. MeshCore's preamble is 32 symbols
  (65.5 ms), MediumFast's 16 (32.8 ms), so the radio spends ~14 ms on
  MeshCore and ~47 ms on Meshtastic per cycle.
- On a preamble it stays (up to preamble + 12 symbols); on a header it stays
  for a full 255-byte frame. A wait that times out counts as `lost` and the
  slot is not held again until the next visit.
- Frames heard on the MeshCore preset go to MeshCore as before. Frames heard
  on the Meshtastic preset never reach MeshCore: the 16-byte clear header is
  read and the sender goes into the node table (`ls_nodes`, net MESHTASTIC,
  RSSI, SNR, hops). Payloads are encrypted and not decoded here.
- A MeshCore send during the Meshtastic slot first hops back to MeshCore; if
  that fails the send is refused and MeshCore retries. While the slot is held
  on a preamble, MeshCore's `isReceiving()` says so and its send waits.
- The TX safety model is unchanged: TX off at boot, never persisted, armed
  only by the user; nothing is ever sent on a Meshtastic preset.

### Planned capture

From the plan (MeshCore vs MediumFast, 1 ms hop as designed):

| detect symbols | MeshCore dwell | Meshtastic dwell | expected capture, both nets |
|---|---|---|---|
| 3 or 4 | 13 to 18 ms | 46 to 50 ms | 100% |
| 5 | 12.3 ms | 45.1 ms | 95% |
| 6 | 14.3 ms | 47.1 ms | 86% |
| 7 | 16.4 ms | 49.2 ms | 77% |

With the 7.4 ms hop measured on the board the plan expects 71% at detect 6
and 86% at detect 4. The board did better than that, so the SX1262 raises
"preamble" in fewer symbols than planned. Detect 4 caught more on both nets
than detect 6, so 4 is the default.

### Measured on the board

The SX1262 T-Display-P4 runs the share. The LR2021 T-Display-P4
sends at 1 dBm on its internal antenna nearby: MeshCore adverts
1.6 to 3.4 s apart, and a Meshtastic MediumFast range test every 15 s.
MeshCore counts are compared with the share-off baseline (52 heard: the 50
adverts plus two of the sender's own timed adverts).

| run | MeshCore heard | MeshCore capture | Meshtastic heard | Meshtastic capture |
|---|---|---|---|---|
| baseline: `share off` / `share mt` | 52 | 100% | 16 of 16 | 100% |
| `share on 6`, first image | 42 | 81% | 32 of about 40 | 80% |
| `share on 6`, final image | 39 | 75% | 24 of 32 | 75% |
| `share on 4`, final image | 43 | 83% | 30 of 32 | 94% |

Bad frames 0 in every run. Hops on the final image: about 13,000 per run,
average 7.4 to 7.5 ms, worst 17 to 22 ms, no failed hop.

Plainly: one radio time sharing loses about 1 MeshCore frame in 6 and 1
Meshtastic frame in 16. Good enough to see who is around on both nets, not
to rely on for messages. For both nets in full, use Tier A (dual LR), or
Tier B (the node).

### Open: the slow hop

- Measured on the SX1262 T-Display-P4: avg 7.4 to 8.0 ms, worst 9 to 28 ms, no failures.
  The plan replans with this, which is why `plan` shows 857 per mille at
  detect 4 instead of 1000.
- From the console the same commands take 69 to 112 us each (`lora scan`
  profile: standby 69, tune 95, rx 112 us).
- Ruled out: BUSY tick sleeps (spinning every BUSY wait and a polled SPI
  transfer during the hop gave 8.0 ms), the antenna route (no expander write
  on a hop inside one band), registry locks (the op table calls
  `ls_lora_rx_hop` directly).
- Likely: the MeshCore task (priority 4, core 0) waits on other core 0 work
  between commands. Not proven; the next step is per-command timestamps in
  the MeshCore task. With a 1 to 1.5 ms hop the plan expects 100% at detect 4.

## Tier A: dual LR

- `radio/lrb/lrb_mesh.c` is `lrb_mesh_ops`, an `ls_radio_lora_t` over radio
  B's raw frames: LoRa packet type, frequency with the board's crystal
  correction, modulation, packet, sync word, the wide frequency tolerance
  register radio A uses for crystal modules, the LF PA and power. Receive is
  continuous; TX goes through `ls_tx_protect(LS_TX_LRB, ...)` and the radio B
  heat model; `send_done` falls back to a timeout.
- The registry gives LORA B these ops on `CONFIG_LS_LRB` builds.
- `ls_mesh_set_primary(1)` on a board with a present second LoRa radio:
  stop MeshCore, give radio A to MESHTASTIC, give radio B to MESHCORE, start
  MeshCore again if it was running (or auto listen is on). `set_primary(0)`
  moves it back and parks B. Every move stops MeshCore, so TX is disarmed
  after it. If the stop fails, nothing moves and the call returns the error.
- Without a present radio B it behaves as before: Meshtastic stops MeshCore.

The dual LR Nano image (`p4-nano-duallr`) builds with `lrb_mesh.c`; it has
not run on a board.

Not covered: radio B's other users (AIR's UAT receiver, the `lrb` console
tools, ADS-B and P25 on B) still take only `lrb_lock`, not radio 1's lease
(LS_RADIOS.md step 4), so one of them can take B from under MeshCore.

## Tier B: node over BLE (P4 side built)

The node runs a `mesh` job (node fw 0.5.0,
`node/tbeam1w2/PROTOCOL.md` "Mesh job"): frames up as `MR` +
`MD` lines, sends as `mtx` parts, TX only after the P4 sends `mesh arm`.
`pre` sets the receive preamble as well as TX; the P4 sends no `pre`, so the
node's defaults hold (16, and 32 for MeshCore at SF 7..8, which is what
LakeShark MeshCore sends). The node refuses to send at 1.5 GHz or above
(`ER mtx <seq> band`); the P4 already refuses sends on the 2.4 GHz presets. The P4 side is
all in the NODE app (`app-sdk/apps/tbeam_node`), so it costs no firmware
bytes.

- `node_mesh.c`: joins `MR` + `MD` parts, checks the length and the
  CRC-16/CCITT-FALSE, drops bad or out-of-order parts; reads `OK mesh`, `MX`,
  `MT`, `OK mtx` and `ER mtx` (an `ER mtx` counts as refused, not failed,
  as the node counts it); builds `mtx` lines under min(239, MTU - 4);
  decodes Meshtastic headers and MeshCore adverts.
- MESH tab (key 7): preset, START, STOP, the TX gate and the nodes heard.
  OPTIONS > MESH > RX STATS asks `mesh stat` and shows the `MX stat` line.
  Meshtastic senders go into the board's node table (radio `0x40`). MeshCore
  senders show only on the tab: apps may not put MeshCore nodes.
- App bridge, little endian, 16-byte header: version 1, net (1 MeshCore,
  2 Meshtastic), part, parts, seq u16, len u16, Hz u32, RSSI x10 i16,
  SNR x10 i16, then up to 176 frame bytes (two messages above 176).
  - `node.mesh.rx` (type `0x4E4D5201`): every frame heard.
  - `node.mesh.tx` (type `0x4E4D5401`, seq is the caller's ref): taken only
    from the `meshtastic` app, only while armed, only for the net the job
    runs.
  - `node.mesh.txr` (type `0x4E4D5402`, 28 bytes): version, state (2 queued,
    3 sent, 4 failed), ref u16, node seq u16, dBm, ms u32 at 8, why at 12.
- TX safety: off when the app starts, never saved, armed only by `a` on the
  MESH tab (or OPTIONS > MESH), shown as `TX ARMED` on every tab. It drops
  when the NODE screen closes, when the link ends (the node disarms itself
  too) and on a PA latch. The NODE app holds no `LAP_CAP_RADIO_TX`; the
  board's own radios are not touched.

Not done:

- MESHTASTIC does not read `node.mesh.rx` or send on `node.mesh.tx` yet.
- MeshCore frames from the node do not reach the firmware MeshCore stack,
  and MeshCore has no way to send over the node. Both need firmware bytes;
  the T-Display slot has 240 left.

## What is actually proven

| claim | how | status |
|---|---|---|
| scheduler: plan, slots, holds, lost, per-sender dedupe, presets | host `test_tshare` 14/14 | proven (host) |
| `mesh share` commands, hop refusal, replan after 64 hops, `off` lands on MeshCore, nothing sent on a Meshtastic preset | host `test_mesh_backend` 31/31, `test_mesh_backend2` 33/33 | proven (host) |
| SX126x `rx_hop` / `rx_peek` command sequences | host `test_lora_sx1262` 21/21 | proven (host) |
| the changed tests under ASan/UBSan | `verify.ps1 -Level host -Sanitize`, 9/9 | proven (host) |
| share off at boot, TX disarmed, `share off` back on 910.525 MHz | SX1262 T-Display-P4, final image | proven (board) |
| Tier C capture ratios | both T-Display-P4 boards, table above | measured (board) |
| hop takes 7.4 ms, not 1 ms | SX1262 T-Display-P4 | measured; cause unproven |
| Tier A: `lrb_mesh_ops`, MeshCore moves to B and back, a failed stop moves nothing | host `test_lrb_mesh` 6/6, `test_mesh_backend*`, `test_radios_lease` 10/10, `test_radio_release` 3/3 | proven (host) |
| Tier A image builds for the dual LR Nano | `p4-nano-duallr` build, 58% of its slot free | proven (build) |
| Tier A on a board, both meshes for an hour | not run | unproven |
| radio B's other users respect MeshCore's lease | not done | unproven |
| time share on the LR2021 (radio A) | no `rx_hop` in its driver | not supported |
| Tier B P4 side: line reader, joiner, CRC, `mtx` builder, bridge pack/join | host `test_node_mesh` 148/148, `test_node_core` 106/106 | proven (host) |
| NODE app with the MESH tab builds | `lsdk build`: 59,420 byte .lap, API 2.13 | proven (build) |
| node side: MeshCore adverts forwarded as MR+MD with good CRC; arm by=link, `ER mtx` when disarmed, `MX disarm link` on link drop | T-Beam 1W2 node, PC central (bleak, MTU 247) | proven (board, node only) |
| MESH tab: MR/MD lines joined and decoded, bad CRC counted, Meshtastic node put, arm and node disarm shown | lssim with lines injected by `blenotify` | proven (sim) |
| bridge send path, `node.mesh.tx` to `mtx` lines | lssim has no IPC fixture | unproven |
| Tier B on a board, node and P4 together; Meshtastic RX and node TX | not run | unproven |
| T-Display image fits | 4,718,352 bytes, 240 bytes free of 0x480000; ramgate +336 bytes, 21.8 KB free | proven (build) |
