"""LakeShark Link: the terminalbay.com hub reaches a LakeShark board over
Ethernet or Wi-Fi through this small program on your computer.

The hub runs in the browser, and a browser cannot open a TCP connection. It
can open a WebSocket to this computer, so Link listens on
ws://127.0.0.1:47800 and passes the bytes on to the board's network console
(TCP 2324, 'netcon on' on the board). The hub gets the same stream it gets
over USB: console lines, and the screen's frames when it asks for them.

  python lakeshark_link.py            run it; leave the window open
  python lakeshark_link.py --find     list the boards on the network and exit

Only this computer can reach it (127.0.0.1), and only pages from
terminalbay.com (or a page on this computer, for working on the site) may
use it; add another with --allow-origin. It connects only to addresses on
your own networks unless --any-host is given. Nothing but the Python
standard library.

The protocol, hub to Link, one WebSocket per board connection:
  {"op":"hello"}                          -> {"op":"hello","name":...,"version":...}
  {"op":"find"}                           -> {"op":"found","boards":[{host,port,board,version,busy,via,id}],"version":...}
  {"op":"open","host":H,"port":P,"password":W}
                                          -> {"op":"open","ok":true,"host":IP}
                                             or {"op":"open","ok":false,"error":...}
after a good open, binary messages both ways are the console's bytes; when
the board goes, {"op":"closed","why":...} and the socket closes.
"""

import argparse
import asyncio
import base64
import hashlib
import ipaddress
import json
import socket
import struct
import sys
import time

NAME = "LakeShark Link"
VERSION = "1.0.1"
LINK_PORT = 47800
BOARD_PORT = 2324
ORIGINS = {"https://terminalbay.com", "https://www.terminalbay.com"}
LOCAL_ORIGIN_HOSTS = {"localhost", "127.0.0.1", "[::1]"}
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
MAX_MESSAGE = 1 << 20
CHUNK = 16384

OPT = argparse.Namespace(allow_origin=[], any_host=False, find_at=[], verbose=False)


def log(msg):
    print(time.strftime("%H:%M:%S ") + msg, flush=True)


# ------------------------------------------------------------------ websocket

class Closed(Exception):
    pass


class WebSocket:
    """The server end of RFC 6455, enough for one browser: text and binary
    messages, fragments, ping and close."""

    def __init__(self, reader, writer):
        self.r, self.w = reader, writer
        self.closed = False

    async def recv(self):
        """The next text (str) or binary (bytes) message. Raises Closed."""
        op, buf = None, bytearray()
        while True:
            try:
                h = await self.r.readexactly(2)
                fin, code, masked, n = h[0] & 0x80, h[0] & 0x0F, h[1] & 0x80, h[1] & 0x7F
                if n == 126:
                    n = struct.unpack(">H", await self.r.readexactly(2))[0]
                elif n == 127:
                    n = struct.unpack(">Q", await self.r.readexactly(8))[0]
                if not masked or n > MAX_MESSAGE or len(buf) + n > MAX_MESSAGE:
                    await self.close(1009 if masked else 1002)
                    raise Closed()
                mask = await self.r.readexactly(4)
                data = unmask(await self.r.readexactly(n), mask)
            except (asyncio.IncompleteReadError, ConnectionError, OSError):
                self.closed = True
                raise Closed()
            if code == 0x8:
                await self.close(1000)
                raise Closed()
            if code == 0x9:
                self._send(0xA, data)
                continue
            if code == 0xA:
                continue
            if code in (0x1, 0x2):
                op, buf = code, bytearray(data)
            elif code == 0x0 and op is not None:
                buf += data
            else:
                await self.close(1002)
                raise Closed()
            if fin:
                return buf.decode("utf-8", "replace") if op == 0x1 else bytes(buf)

    def _send(self, op, payload):
        if self.closed:
            raise Closed()
        n = len(payload)
        if n < 126:
            head = struct.pack(">BB", 0x80 | op, n)
        elif n < 65536:
            head = struct.pack(">BBH", 0x80 | op, 126, n)
        else:
            head = struct.pack(">BBQ", 0x80 | op, 127, n)
        self.w.write(head + payload)

    async def send(self, msg):
        if isinstance(msg, (dict, list)):
            msg = json.dumps(msg)
        if isinstance(msg, str):
            self._send(0x1, msg.encode())
        else:
            self._send(0x2, bytes(msg))
        try:
            await self.w.drain()
        except (ConnectionError, OSError):
            self.closed = True
            raise Closed()

    async def close(self, code=1000, why=""):
        if self.closed:
            return
        try:
            self._send(0x8, struct.pack(">H", code) + why.encode()[:120])
            await self.w.drain()
        except (Closed, ConnectionError, OSError):
            pass
        self.closed = True
        try:
            self.w.close()
        except OSError:
            pass


def unmask(data, mask):
    n = len(data)
    if not n:
        return b""
    m = int.from_bytes((mask * (n // 4 + 1))[:n], "little")
    return (int.from_bytes(data, "little") ^ m).to_bytes(n, "little")


def origin_ok(origin):
    """A browser always says where the page came from; a program on this
    computer says nothing and could reach the board itself anyway."""
    if origin is None:
        return True
    if origin in ORIGINS or origin in OPT.allow_origin:
        return True
    for scheme in ("http://", "https://"):
        if origin.startswith(scheme):
            host = origin[len(scheme):].split("/")[0]
            host = host.rsplit(":", 1)[0] if not host.endswith("]") else host
            return host in LOCAL_ORIGIN_HOSTS
    return False


def host_ok(host_header, port):
    """Against DNS rebinding: the page must have asked for this computer by name."""
    if not host_header:
        return False
    return host_header.lower() in {f"127.0.0.1:{port}", f"localhost:{port}", f"[::1]:{port}"}


async def handshake(reader, writer, port):
    """Reads the HTTP request. Returns a WebSocket, or None after answering it."""
    try:
        head = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), 10)
    except (asyncio.TimeoutError, asyncio.IncompleteReadError, asyncio.LimitOverrunError, ConnectionError, OSError):
        writer.close()
        return None
    lines = head.decode("latin-1").split("\r\n")
    hdr = {}
    for line in lines[1:]:
        if ":" in line:
            k, v = line.split(":", 1)
            hdr[k.strip().lower()] = v.strip()

    def answer(status, body):
        b = body.encode()
        writer.write(f"HTTP/1.1 {status}\r\nContent-Type: text/plain; charset=utf-8\r\n"
                     f"Content-Length: {len(b)}\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n".encode() + b)
        writer.close()

    if not host_ok(hdr.get("host"), port):
        answer("421 Misdirected Request", "wrong host\n")
        return None
    if hdr.get("upgrade", "").lower() != "websocket" or "sec-websocket-key" not in hdr:
        answer("200 OK", f"{NAME} {VERSION} is running. Open the LakeShark hub on terminalbay.com and choose WI-FI/LAN.\n")
        return None
    if not origin_ok(hdr.get("origin")):
        log(f"refused a page from {hdr.get('origin')}: only terminalbay.com may use Link (see --allow-origin)")
        answer("403 Forbidden", "this page may not use LakeShark Link\n")
        return None
    accept = base64.b64encode(hashlib.sha1((hdr["sec-websocket-key"] + WS_GUID).encode()).digest()).decode()
    writer.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  f"Sec-WebSocket-Accept: {accept}\r\n\r\n").encode())
    await writer.drain()
    return WebSocket(reader, writer)


# -------------------------------------------------------------------- boards

def address_ok(ip):
    a = ipaddress.ip_address(ip)
    return OPT.any_host or a.is_private or a.is_link_local or a.is_loopback


def local_ipv4():
    out = set()
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            out.add(info[4][0])
    except OSError:
        pass
    try:      # the address that holds the default route, which getaddrinfo can miss
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("192.0.2.1", 9))
        out.add(s.getsockname()[0])
        s.close()
    except OSError:
        pass
    return sorted(a for a in out if not a.startswith("127."))


def find_boards(wait=1.2):
    """Asks every network this computer is on: LSFIND to UDP 2324, broadcast
    from each of its addresses (so it leaves through each interface), and to
    any address given with --find-at. The boards answer LSHERE."""
    socks = []
    targets = [("255.255.255.255", BOARD_PORT)]
    for ip in local_ipv4():
        parts = ip.split(".")
        targets.append((".".join(parts[:3] + ["255"]), BOARD_PORT))
    for a in OPT.find_at:
        targets.append((a, BOARD_PORT))
    for src in [""] + local_ipv4():
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
            s.bind((src, 0))
            s.setblocking(False)
            socks.append(s)
        except OSError:
            pass
    for s in socks:
        for t in targets:
            try:
                s.sendto(b"LSFIND 1\n", t)
            except OSError:
                pass
    found = {}
    end = time.monotonic() + wait
    while time.monotonic() < end:
        for s in socks:
            try:
                data, (ip, _) = s.recvfrom(512)
            except (BlockingIOError, OSError):
                continue
            words = data.decode("utf-8", "replace").split()
            if len(words) < 2 or words[0] != "LSHERE":
                continue
            kv = dict(w.split("=", 1) for w in words[2:] if "=" in w)
            try:
                port = int(kv.get("port", BOARD_PORT))
            except ValueError:
                port = BOARD_PORT
            # via (eth, wifi, ap) and id (the board's MAC) pass through as the
            # board said them; an older board sends neither.
            found[ip] = {"host": ip, "port": port, "board": kv.get("board", "LakeShark"),
                         "version": kv.get("version", ""), "busy": kv.get("busy") == "1",
                         "via": kv.get("via", ""), "id": kv.get("id", "")}
        time.sleep(0.03)
    for s in socks:
        s.close()
    return sorted(found.values(), key=lambda b: b["host"])


async def resolve(host):
    loop = asyncio.get_running_loop()
    infos = await loop.getaddrinfo(host, None, family=socket.AF_INET, type=socket.SOCK_STREAM)
    return infos[0][4][0]


async def open_board(ws, req):
    """Signs in to the board. Returns (reader, writer, ip) or None after telling the hub why."""
    async def fail(error):
        await ws.send({"op": "open", "ok": False, "error": error})
        return None

    host = str(req.get("host", "")).strip()
    password = str(req.get("password", ""))
    try:
        port = int(req.get("port") or BOARD_PORT)
    except (TypeError, ValueError):
        return await fail("the port is a number")
    if not host or len(host) > 253 or any(c.isspace() for c in host) or not 0 < port < 65536:
        return await fail("give the board's address, like 192.168.1.50")
    if not password or "\n" in password or "\r" in password:
        return await fail("give the board's password ('netcon show' on the board)")
    try:
        ip = await asyncio.wait_for(resolve(host), 5)
    except (OSError, asyncio.TimeoutError):
        return await fail(f"could not find {host} on the network")
    if not address_ok(ip):
        return await fail(f"{ip} is not on your own network; Link only reaches boards there")
    try:
        reader, writer = await asyncio.wait_for(asyncio.open_connection(ip, port), 5)
    except (OSError, asyncio.TimeoutError):
        return await fail(f"no answer from {ip}:{port}. Is 'netcon on' set on the board, and is it on this network?")
    sock = writer.get_extra_info("socket")
    if sock is not None:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    try:
        hello = await asyncio.wait_for(reader.readline(), 5)
        if not hello.startswith(b"LakeShark console"):
            writer.close()
            return await fail(f"{ip}:{port} is not a LakeShark console (or someone else is connected)")
        writer.write(b"auth " + password.encode() + b"\n")
        await writer.drain()
        reply = (await asyncio.wait_for(reader.readline(), 8)).decode("utf-8", "replace").strip()
    except (OSError, asyncio.TimeoutError, asyncio.IncompleteReadError):
        writer.close()
        return await fail(f"{ip}:{port} stopped answering while signing in (is someone else connected?)")
    if reply != "auth: ok":
        writer.close()
        why = reply[len("auth: "):] if reply.startswith("auth: ") else (reply or "no answer")
        return await fail(why)
    await ws.send({"op": "open", "ok": True, "host": ip, "port": port})
    return reader, writer, ip


async def pump(ws, reader, writer, ip):
    why = "the page closed the connection"

    async def board_to_hub():
        nonlocal why
        try:
            while True:
                data = await reader.read(CHUNK)
                if not data:
                    why = "the board closed the connection"
                    return
                await ws.send(data)
        except (ConnectionError, OSError):
            why = "the connection to the board broke"
        except Closed:
            pass

    async def hub_to_board():
        try:
            while True:
                msg = await ws.recv()
                if isinstance(msg, str):
                    msg = msg.encode()
                writer.write(msg)
                await writer.drain()
        except (ConnectionError, OSError):
            pass
        except Closed:
            pass

    tasks = [asyncio.ensure_future(board_to_hub()), asyncio.ensure_future(hub_to_board())]
    await asyncio.wait(tasks, return_when=asyncio.FIRST_COMPLETED)
    for t in tasks:
        t.cancel()
    try:
        writer.close()
    except OSError:
        pass
    if not ws.closed:
        try:
            await ws.send({"op": "closed", "why": why})
        except Closed:
            pass
        await ws.close(1000)
    log(f"board {ip}: {why}")


async def session(reader, writer, port):
    ws = await handshake(reader, writer, port)
    if not ws:
        return
    try:
        msg = await asyncio.wait_for(ws.recv(), 30)
        req = json.loads(msg) if isinstance(msg, str) else {}
        op = req.get("op") if isinstance(req, dict) else None
        if op == "hello":
            await ws.send({"op": "hello", "name": NAME, "version": VERSION, "board_port": BOARD_PORT})
        elif op == "find":
            boards = await asyncio.to_thread(find_boards)
            log(f"find: {len(boards)} board(s)" + "".join(f" {b['host']}" for b in boards))
            await ws.send({"op": "found", "boards": boards, "version": VERSION})
        elif op == "open":
            got = await open_board(ws, req)
            if got:
                log(f"board {got[2]}: signed in, the hub is connected")
                await pump(ws, *got)
                return
        else:
            await ws.send({"op": "error", "error": "unknown request"})
        await ws.close(1000)
    except (Closed, asyncio.TimeoutError, ValueError):
        await ws.close(1000)


async def serve(port):
    server = await asyncio.start_server(lambda r, w: session(r, w, port), "127.0.0.1", port)
    log(f"{NAME} {VERSION} on ws://127.0.0.1:{port} (this computer only). "
        "Leave this window open while the hub uses the board; close it to stop.")
    async with server:
        await server.serve_forever()


def main(argv=None):
    p = argparse.ArgumentParser(prog="lakeshark-link", description=__doc__.split("\n\n")[0])
    p.add_argument("--port", type=int, default=LINK_PORT, help=f"where the hub finds Link (default {LINK_PORT})")
    p.add_argument("--allow-origin", action="append", default=[], metavar="URL",
                   help="another site allowed to use Link, like https://preview.example.com")
    p.add_argument("--any-host", action="store_true", help="also reach boards beyond your own networks")
    p.add_argument("--find", action="store_true", help="list the boards on the network and exit")
    p.add_argument("--find-at", action="append", default=[], metavar="ADDR",
                   help="also ask this address when finding (a board on another subnet)")
    p.add_argument("--version", action="version", version=f"{NAME} {VERSION}")
    args = p.parse_args(argv)
    OPT.allow_origin = [o.rstrip("/") for o in args.allow_origin]
    OPT.any_host = args.any_host
    OPT.find_at = args.find_at
    if args.find:
        boards = find_boards(2.0)
        for b in boards:
            print(f"{b['host']}:{b['port']}  {b['board']}  {b['version']}  {b['via'] or '?'}  {b['id']}" + ("  (busy)" if b["busy"] else ""))
        if not boards:
            print("no boards answered. On the board: 'netcon on'; and this computer must be on its network.")
        return 0
    try:
        asyncio.run(serve(args.port))
    except KeyboardInterrupt:
        pass
    except OSError as e:
        print(f"{NAME} could not listen on 127.0.0.1:{args.port}: {e}. Is it already running?")
        if getattr(sys, "frozen", False):
            input("Press Enter to close.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
