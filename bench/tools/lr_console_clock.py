"""Sample the P4 uptime clock through an already-open, exclusively owned serial port."""
import re
import time


def clock_probe(port, cookie, *, timeout=2.0, wait_for_echo=False):
    if type(cookie) is not int or not 0 <= cookie <= 0xffffffff:
        raise ValueError("expected a uint32 clock request ID")
    token = f"{cookie:08x}".encode("ascii")
    command = b"date mono " + token
    reply = re.compile(rb"(?:^|[\r\n])(?:lakeshark> *)?(M" + token + rb"=(\d{1,19}))\r?\n")
    sent = time.perf_counter_ns()
    if port.write(command) != len(command):
        raise OSError("short clock command write")
    port.flush()
    echo_seen = False
    if wait_for_echo:
        # Allow the line editor to receive and echo the command before the
        # timed terminator. Always submit it even if echo is disabled.
        echoed = bytearray()
        until = time.monotonic() + min(.15, timeout)
        while time.monotonic() < until and len(echoed) < 16384:
            echoed.extend(port.read(min(port.in_waiting or 1, 1024)))
            if command in echoed:
                echo_seen = True
                break
    commit = time.perf_counter_ns()
    if port.write(b"\r") != 1:
        raise OSError("short clock terminator write")
    buffer = bytearray()
    chunks = []
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and len(buffer) < 16384:
        data = port.read(min(port.in_waiting or 1, 1024))
        received = time.perf_counter_ns()
        if not data:
            continue
        buffer.extend(data)
        chunks.append((len(buffer), received))
        match = reply.search(buffer)
        if match:
            first = next(stamp for end, stamp in chunks if end > match.start(1))
            result = dict(id=cookie, sampled_us=int(match[2]), sent_ns=sent, commit_ns=commit,
                        first_ns=first, line_ns=received)
            if wait_for_echo:
                result["echo_seen"] = echo_seen
            return result
    raise TimeoutError(f"no matching clock receipt for {cookie:08x}")
