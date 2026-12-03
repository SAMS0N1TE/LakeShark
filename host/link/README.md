# LakeShark Link

Lets the terminalbay.com hub reach a board over Ethernet or Wi-Fi.

A browser cannot open TCP, so Link runs on your computer, listens on
`ws://127.0.0.1:47800`, and passes the hub's bytes to the board's network
console. The hub gets the same stream as over USB: console lines and the
live screen.

## On the board

- `netcon on`: starts the network console on TCP 2324 and prints the address and password
- `netcon show`, `netcon pass <p>`, `netcon kick`, `netcon off`
- Off by default. One client at a time. Peers on the board's own networks only. Not encrypted.

## On the computer

- Windows: run `LakeShark-Link.exe`. Leave the window open; close it to stop.
- Linux, Mac: `python3 lakeshark-link.pyz`. Python 3.9 or newer, nothing to install.
- From source: `python3 host/link/lakeshark_link.py`
- `--find` lists the boards on the network and exits.

Then on the hub's BOARD tab: WI-FI/LAN, pick or type the board, give the password.

## Safety

- Listens on 127.0.0.1 only.
- Only pages from terminalbay.com, or a page on this computer, may use it. Add one with `--allow-origin URL`.
- Connects only to private, link-local or loopback addresses unless `--any-host`.

## Build and test

- `python host/link/build_link.py --out DIR`: `LakeShark-Link.exe` (needs PyInstaller) and `lakeshark-link.pyz`
- `node host/link/test_link.mjs <site>/theme/lakeshark-link.js [built exe or pyz]`: runs `fake_board.py`, Link and the hub's transport together; no board needed.
