"""Install a node app over USB: python nap_put.py COMx FOBS.nap [MORE.nap ...]

Opens the port with DTR and RTS low so the node does not reset, sends
`app put NAME`, the file's lines and a single ".", and prints the node's
answer. Needs pyserial. Stop any radio job first: the card shares the
radio's bus."""
import pathlib, sys, time
import serial


def answer(s, want, secs=3.0):
    b, end = b"", time.time() + secs
    while time.time() < end:
        b += s.read(4096)
        for line in b.decode(errors="replace").splitlines():
            if line.startswith(want) or line.startswith("ER app"):
                return line
    return None


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = sys.argv[1], 115200, 0.1
    s.dtr = s.rts = False
    s.open()
    time.sleep(0.3)
    s.read(1 << 20)
    for f in sys.argv[2:]:
        p = pathlib.Path(f)
        name = p.stem.upper()
        s.write(f"app put {name}\r\n".encode())
        got = answer(s, f"OK app put {name}")
        if not got or got.startswith("ER"):
            print(f"{p.name}: {got or 'no answer'}")
            continue
        for line in p.read_text(encoding="utf-8").splitlines():
            if line.strip() == ".":
                continue
            s.write((line.rstrip() + "\r\n").encode())
            time.sleep(0.05)
        s.write(b".\r\n")
        print(f"{p.name}: {answer(s, f'OK app put {name} ') or 'no answer'}")
    s.close()


if __name__ == "__main__":
    main()
