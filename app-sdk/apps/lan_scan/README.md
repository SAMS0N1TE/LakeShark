# LAN SCAN

Who is on the joined network, and who is new there. API 2.8, needs the NETWORK permission.

| Step | Through | Finds |
|---|---|---|
| Subnet | `lap_net_info` | address, mask, gateway; a mask wider than /24 is scanned as the /24 around the board |
| ARP sweep | `lap_arp_probe`, `lap_arp_table` | every host that is switched on, with its MAC |
| Ping sweep | `lap_ping_*`, four at a time, 300 ms each | round trips; hosts ARP found are pinged first |
| mDNS | `lap_mdns_browse` (`_http`, `_workstation`, `_ssh`, `_smb`, `_googlecast`, `_ipp`) | host names |
| SSDP | `M-SEARCH` to 239.255.255.250:1900 with `lap_udp_*` | the `SERVER:` line of UPnP devices |
| Ports | `lap_tcp_connect` to 30 common ports, three at a time, 60 ms apart, 1.5 s timeout | open, closed (refused) or filtered (no answer) |

MAC vendors come from a small built-in OUI list (Raspberry Pi, Espressif,
TP-Link, Ubiquiti, Apple, Google, Synology, Sonos, Hue, virtual machines and
a few more). A locally administered MAC shows as `private address`.

Boards built without mDNS skip the names; the rest of the look still runs.

## What it answers

Who is new on this network. Every network has a list of its own, told by its
router's MAC address and kept on the card: who has ever been here, who is away,
and at which hours each device is here. The first three looks learn the network;
after that a device that was never seen before is NEW until you press KNOWN.

- The list: new devices first, then those that are here, then those that are
  away. The strip under each one is its day, an hour a character, over the last
  four weeks. A device that answers without telling its MAC address has no hours.
- The marked device has its card under the list where there is room: whether it
  is usual that it is here now, its week, its maker and address. On a small
  screen a tap opens it as a page.
- HERE BY THE HOUR: how many devices are here at each hour of an average day.
- The device page also has its last days and a slow scan of 30 common ports.

It looks every minute while it learns and every five minutes after that. WATCH
goes on after you leave the app and shows a notice when a new device turns up.
It is off until you switch it on. Names you give are shared with the other apps
that know devices by their address.

Without a card the list lasts as long as the app is open, and the app says so.

## Keys and buttons

| Key | Button | Does |
|---|---|---|
| S | LOOK / STOP | look now, or stop (a stopped look does not count) |
| N | NAME | give the marked device a name |
| W | WATCH | go on after leaving the app |
| X | SAVE | CSV to `apps_data/lan_scan/scan_<date>_<time>.csv` |
| UP, DOWN, ENTER | | mark a device, open its page |
| P | PORTS | on the device page: TCP port scan |
| K | KNOWN / FORGET | on the device page: it belongs here, or take it off the list |
| B | BACK | back to the list |

CSV columns: `state,name,ip,mac,maker,rtt_ms,own_name,ssdp_server,first_seen,last_seen,looks,open_ports`.

The list itself is `lap_roll` in app-sdk/lib, for your own apps.

## Simulator

lssim answers ARP, ping and the interface from a fixed LAN (192.0.2.0/24, see
`docs/NETDIAG.md`), so the list is the same on every run. The SSDP search and
the port scan use real host sockets; add `1:udpdrop=1` to `LAPSIM_SCRIPT` to
keep the M-SEARCH off your network.
