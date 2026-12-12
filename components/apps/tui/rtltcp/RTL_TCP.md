# RTL_TCP: the board as a network SDR

SDR++, GQRX, SDRangel and anything else that speaks `rtl_tcp` can use a
T-Display P4 as a receiver over the network. The board serves I/Q on a TCP
port, the PC tunes it with the usual 5-byte commands.

Two sources, one at a time, picked before a client connects:

| Source | What the client gets |
|---|---|
| LR2021 | The LR2021 I/Q path, 125 kHz of RF, 104 MHz to 2.74 GHz. Native 125 kS/s; any other rate from 8 kS/s to 3.2 MS/s is a linear resample of the same 125 kHz, so a wider rate shows the same signal, not more spectrum. |
| RTL-SDR | The RTL-SDR on the USB host port, passed through at the real rate, gain and tuning (24 to 1766 MHz). |

## Off by default

- Nothing starts at boot and nothing about it is saved. After a reboot it is off.
- The app is a firmware module: its code is not in memory until the app or the
  console verb is used for the first time. The ring and the send buffers
  (about 311 KB of PSRAM) are taken when it is turned on and given back when it
  is turned off; the server task (6 KB stack) stays until the next reboot.
- The listening socket exists only between START and STOP (`rtltcp on`,
  `rtltcp off`). It binds every address of the board, so any machine that can
  reach the board can connect. There is no password and the screen says so, so
  use it on a network you trust and stop it when done.
- One client at a time. A second connection is accepted and closed at once and
  counted ("turned away").
- While it is on, Wi-Fi power save is switched off and the BLE head scan is
  paused (not when a head is connected); both go back as they were when it is
  turned off. The C6 co-processor shares one radio between Wi-Fi and BLE, and a
  scanning BLE stack alone held the stream to 52 to 73 kB/s with stalls of 1 to
  2.5 s, with modem sleep adding 70 to 200 ms to every round trip.
- Receive only. The rtl_tcp protocol has no transmit command and none is added.

## Screen and console

RTL_TCP sits in HOME, NETWORKS. START/STOP, SOURCE (LR2021 or RTL-SDR, changes
for the next client) and PORT (default 1234, only while off). The page shows
the address and port to give the client (`IP:PORT`), the client's address and
time connected, the source and what the client tuned, a rate bar from the
measured bytes per second, bytes sent, and the dropped-bytes count with gaps
and turned-away clients.

```
rtltcp on [port] [lr|rtl]    start; fails with the reason when there is no address
rtltcp off
rtltcp source lr|rtl         for the next client
rtltcp status                address, client, rate, drops, last note
```

Start is refused when the board has no network address yet (join Wi-Fi first,
or plug Ethernet), and with source LR2021 when the board has no LR2021. The
address shown is the board's default network interface.

## Protocol

Header: `RTL0`, tuner type (u32 big endian), gain step count (u32). The RTL-SDR
source reports tuner 5 and its real gain steps; the LR2021 source reports
tuner 0 and no steps. Commands are 1 byte plus a u32 big endian. Samples are
unsigned 8-bit interleaved I/Q, 128 is zero.

| Id | Command | LR2021 | RTL-SDR |
|---|---|---|---|
| 0x01 | frequency | 104 MHz to 2.74 GHz, outside is refused and the tuning stays | 24 to 1766 MHz |
| 0x02 | sample rate | 8 kS/s to 3.2 MS/s (resampled) | 225..300 kS/s and 0.9..3.2 MS/s, else refused |
| 0x03 | gain mode | ignored (chip AGC) | manual or auto |
| 0x04 | gain, tenths of dB | ignored | applied |
| 0x05 | ppm | ignored | applied (retunes) |
| 0x0d | gain by index | ignored | step from the dongle's gain list |
| 0x06 0x07 0x08 0x09 0x0a 0x0b 0x0c 0x0e and unknown | IF gain, test mode, AGC, direct sampling, offset, xtal, bias-T | ignored | ignored |

A refused or ignored command is counted and the last refusal is shown as a note
on the page; the connection stays up.

## Data path

LR2021: the I/Q session hands 125 kS/s IQ16 blocks to a consumer that
converts each block to unsigned 8-bit and writes it to a 256 KB ring in PSRAM
(`rtltcp_ring_t`, one writer and one reader, no locks), never blocking. The conversion follows the signal: one bit less gain at
once when a block would clip, one bit more after 200 ms with room to spare. The
server task reads the buffer, resamples to the client's rate and sends in
blocks of at least 8 KB (flushed after 30 ms), because many small writes are slow
over the C6 Wi-Fi link. A full
buffer drops the block, and the drop is counted in bytes the client would have
received. RTL-SDR: the server task reads the endpoint at its native rate and
sends; drops are the USB host ring's rejected bytes.

The core (header, command parser, per-source rules, conversion, resampler) is in
`rtltcp_core.c` with no operating system calls and is covered by
`bench/tests/test_rtltcp.c` against a recorded LR2021 capture
(`bench/fixtures/sigid_meshcore_advert_910525_sf7_bw62k5.iq16`). The sockets,
radio ownership and the screen are in `rtltcp_server.c` and `scr_rtltcp.c`.

`tools/rtl_tcp_check.py` is the PC side check: header, commands, sustained rate
and worst second, longest gap, spectrum peak, phase continuity of a steady
carrier (a dropped block shows as a jump), an FM demodulator with a WAV out, and
a second-connection probe.

## Proven

Runs on the LR2021 T-Display P4, client
`tools/rtl_tcp_check.py` on a PC on Ethernet, board on a crowded 2.4 GHz
channel at -54 dBm.

| What | Result |
|---|---|
| Protocol and conversion, host | `test_rtltcp`, 19 cases: header, command parsing across split reads, per-source command rules, I/Q to 8-bit against a recorded capture (CRC 0xb5a95727), three resample rates, the ring across its wrap |
| Header | LR2021 source: `RTL0`, tuner 0, 0 gain steps. RTL-SDR source: tuner 5, 29 gain steps |
| LR2021 tone | HackRF test tone at 433.500 MHz (amp off, VGA 0), client tuned 433.450 MHz: peak at +49,957 to +49,973 Hz, 52.6 to 53.7 dB over the median, within 30 Hz |
| LR2021 at 125 kS/s | 250,374 B/s for 30 s (100.15 percent), worst second 232,448 B, longest gap 144.6 ms |
| LR2021 at 250 kS/s | 502,352 B/s for 30 s (100.47 percent), worst second 461,472 B, longest gap 119.1 ms |
| Board drop counter | 0 bytes over 15.4 MB sent in the two runs above |
| RTL-SDR at 250 kS/s | 507,116 B/s for 20 s (101.4 percent), worst second 475,136 B, longest gap 152 ms, 262,144 B dropped |
| Ceiling over this Wi-Fi | 790 to 910 kB/s: LR2021 at 500 kS/s 845 kB/s (84 percent), at 1.024 and 2.048 MS/s 774 and 789 kB/s, RTL-SDR at 1.024 MS/s 909 kB/s. Past that the ring fills and the drops are counted |
| One client | A second connection was closed at once with no header and counted |
| Screen | `tui open rtltcp` with a client streaming shows IP:port, client and seconds, source, tuned frequency and rate, a live 0.50 MB/s bar, KB sent, bytes dropped |
| Off | `rtltcp off` closes the port, returns about 323,712 B of PSRAM and 120 B of internal RAM, resumes the BLE scan |
| Wi-Fi effect | Round trip to the board 11 ms average (2 to 18) while on, 67 to 206 ms before the power save and BLE changes |

Before those two changes the same LR2021 test gave 52 to 73 kB/s with seconds at
0 kB and the client dropped after a 2 s stall; the send timeout is now 8 s and
the LR2021 path sends in blocks of at least 8 KB, flushed after 30 ms.

## Memory

Image: the universal build is 4,716,112 B in the 4,718,592 B slot (baseline
4,717,648 B) because the same change packs the module export table (3,348 B
smaller); rtl_tcp itself adds about 1.8 KB to the image. The module file is
19,740 B in storage. Static internal RAM +160 B (bss), IRAM text +0 B. While
on: PSRAM -323,712 B (256 KB ring, 8 KB read block, 53 KB send block), internal
-120 B. The first start leaves a 6 KB PSRAM stack and about 450 B of internal RAM
(the task) until reboot. An LR2021 client also holds a 4,718,600 B PSRAM buffer
of the existing LR2021 I/Q session from connect until about 60 s after it leaves.

## Not proven

- No third-party client was run. Only `tools/rtl_tcp_check.py` has talked to the server.
- No real FM station was decoded. The RTL-SDR used receives no
  broadcast at gains up to 49.6 dB (channel power 4 to 6 dB over the median at
  best).
- Phase continuity of the tone after the send batching was not re-checked;
  before it, drops showed as phase jumps.
- Retuning an LR2021 client mid-stream, the 3.2 MS/s end of the RTL-SDR range,
  a soak longer than 70 s, a second Wi-Fi network, USB Ethernet.
