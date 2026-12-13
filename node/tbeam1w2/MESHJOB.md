# Mesh job: the P4's second mesh radio (fw 0.5.0)

This is Phase 3 Tier B of the plan. The T-Display P4 runs one mesh on its own radio. The T-Beam 1W2 node runs the
other one over BLE. The P4 keeps the mesh stack (keys, node table, routing, retries). The node only moves frames:
it reports every LoRa frame it hears and sends the frames the P4 gives it. The lines are in PROTOCOL.md, "Mesh job".

## How it works

- `mesh <preset> [MHz] [sf= bw= cr= sync= pre=]` starts the job. The presets are the Meshtastic US slots (LF MF SF LS
  MS SS LM, sync 2B) and MeshCore US (MC, 910.525 MHz, 62.5 kHz, SF 7, sync 12). The options cover other regions,
  for example `mesh MC 869.618 sf=8 cr=8` for MeshCore EU.
- Receive: the chip's LoRa modem in continuous RX, with explicit header and CRC on, and the same preamble setting
  the job sends with (`pre`: 16, or 32 for MeshCore at SF 7..8). The job polls IRQs every 10 ms.
  Each CRC-good frame goes out as `MR` plus `MD` lines (96 bytes a part, so lines fit the 240-character line
  limit and the USB driver's 256-byte ring) before the node decodes it for its own NODES and PACKETS screens. The
  header carries a CRC-16 so the P4 can tell when a part line was lost.
- Send: `mtx` parts build the frame in the command task and the last part queues it (4 deep). The radio task sends
  between receptions. It picks the LF PA from LakeShark's own table (`ls_lora_lr20xx.c`), sets SelPa, SetPaConfig,
  SetTxParams with a 48 us ramp, packet length and TX preamble, then writes the FIFO and calls SetTx. It waits about
  the airtime, polls for TX_DONE (airtime + 300 ms at most), then goes back to receive with the receive preamble. The
  board's RF switch table drives DIO8 high in LF TX, which routes the chip into the 1 W PA.
- Listen before talk: if the last IRQ poll saw a preamble with no RX_DONE or error after it, the send waits for the
  time of a preamble plus a short header, at most 3 s in all.
- Frame lines are pure C in `main/mesh_line.c`; `test/run_mesh_line_test.py` checks them on the PC (CRC, hex, every
  frame length 1..255 rebuilt from the lines the way the P4 must, send parts in and out of order, bad hex, too
  long, LoRa options, airtime).
- The send path is pure C in `main/mesh_tx.c`: the gate, the latch, link drop, the queue, listen before talk, the
  PA table and the chip command order. `node_mesh.c` only adds locking, PA reads and the lines.
  `test/run_mesh_tx_test.py` runs it against a fake LR2021 that records every command: the exact order (SelPa,
  SetPaConfig, SetTxParams, packet setup, IRQ clear, FIFO, SetTx, then back to receive), every dBm against
  LakeShark's table, no SetTx after any failed step, receive restored after a timeout or an error, locks balanced,
  a frame from `mtx` lines reaching the FIFO byte for byte, and 300k random gate events against the rules below.

## TX gate

- Off at boot, never stored in NVS, nothing in the OLED UI turns it on, and SD apps cannot (`host only`).
- `mesh arm [dBm]` comes from the BLE link or the USB console. The default and lowest is -9 dBm at the LR2021. The
  board's 1 W PA follows it, and its gain on this board is not measured yet.
- Armed over BLE: it drops when that P4 connection ends (a counter of P4 connections, so a quick reconnect does
  not keep it).
- Thermal latch: the PA thermistor (GPIO14, ADC2) is read before arming, before a send (if over 2 s old) and every
  5 s during a LoRa mesh job while armed or latched. That is the one place the node reads ADC2 while the BLE link is
  up; it was kept off the link because of a suspected ATT drop, so watch for one. At 70 C it latches off and arming
  is refused until 55 C. A latch also disarms and drops the queue. The fan is not touched: AUTO spins from 50 C.
- Band: a job at 1.5 GHz or above refuses sends (`band`). The PA table and the 1 W path are sub-GHz only.

## OLED

LORA MESH has a third mode, P4 LINK. It shows TX SAFE, TX ARMED (lit, with dBm) or TX HOT (with the PA temperature),
frames forwarded with the last RSSI and age, sends and failures, PA temperature and fan, the P4 link, the send
queue and the LoRa setup. OK there only says where arming comes from; RIGHT goes to NODES.

## Receive preamble

The LR2021 loses a LoRa frame whose preamble is much longer than its receive setting. The node
receives with the preamble it sends, and `pre=` changes both. `mesh stat` reports IRQ bits, preamble count and
preamble RSSI for a job that hears preambles and no frames.

## Not yet tested

Meshtastic sync word 2B with real Meshtastic packets, and node TX on air.
