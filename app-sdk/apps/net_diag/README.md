# NET DIAG

A live picture of the connection, ping, traceroute, a DNS race, what is on
the network, how the internet sees the board, Wake-on-LAN and the interface,
one tab each. API 2.8, needs the NETWORK permission.

| Tab | Does |
|---|---|
| PULSE | the chain BOARD, Wi-Fi, ROUTER, WAN, INTERNET, each link coloured by health; a ping a second to the gateway and to 1.1.1.1 (TARGET changes it); the last minute of both round trips and the Wi-Fi signal in braille; avg, jitter, max, loss; a one-line verdict ("Internet down, LAN fine", "Wi-Fi weak", "All good") |
| PING | one echo request a second to the host (the gateway by default): sent, received, loss, min/avg/max and a round-trip graph; timeouts show as a red x |
| TRACE | one ping per hop with TTL 1, 2, 3 ... (three probes each, four hops in flight) until the destination answers; up to 30 hops, coloured by distance |
| DNS | a race: the board's own lookup against raw A queries (UDP 53) to the router, 1.1.1.1, 8.8.8.8 and 9.9.9.9; bars run until each answer lands, the fastest gets the medal, answers are compared, wins are counted |
| DISCOVER | mDNS browse of twelve service types plus one SSDP M-SEARCH; answers grouped by address into devices with a kind (router, printer, TV or cast, speaker, computer, home hub), a picture of it, its services and model |
| WHO AM I | on LOOKUP only: one HTTPS GET to ipinfo.io/json (public address, network, city, time zone) and an NTP query to pool.ntp.org for the board clock's offset in ms; the screen says the request goes to ipinfo.io |
| WOL | magic packet (6 x FF, the MAC 16 times) as a UDP broadcast to port 9 of the subnet's broadcast address; `To` takes `address` or `address:port` |
| INFO | Wi-Fi network and signal, address, mask, gateway, DNS server, MAC, Ethernet (not on this firmware) and the board's ARP table |

PULSE pauses its pings while a traceroute runs (the board gives an app four).
The board's clock reads in whole seconds, so the NTP offset is good to about
half a frame; the screen shows that margin.

## Keys and buttons

| Key | Button | Does |
|---|---|---|
| 1-8, TAB, LEFT/RIGHT, swipe | tab row | change tab |
| S, SPACE, ENTER | PAUSE / START / RACE / SCAN / LOOKUP / SEND / REFRESH | the tab's action |
| E, H | TARGET / HOST / NAME / MAC | type the target (or tap the target line) |
| T | CLOCK | WHO AM I: the NTP check alone |
| C | CLEAR / TO | clear the results; on WOL, the broadcast address |

## Simulator

The fixed LAN of `docs/NETDIAG.md`: 192.0.2.1, .3, .10, .23 and .42 answer,
anything outside the LAN is four hops away, `*.invalid` does not resolve.
`LAPSIM_SCRIPT` `netdown=1` and `dnsfail=1` inject failures, `httpbody=`
sets what the HTTPS lookup returns. mDNS answers with one fixture device.
UDP is real: the DNS race and the WoL packet leave the host.
