#!/usr/bin/env python3
"""Check an rtl_tcp server: header, commands, sustained rate, drops, spectrum, FM.

    python tools/rtl_tcp_check.py HOST [--port 1234] --hz 433450000 --rate 125000 --seconds 10
           [--gain 296] [--agc] [--ppm 0] [--expect-offset 50000] [--tone]
           [--fm-wav out.wav] [--save raw.u8] [--second]

Reads I/Q at the asked rate, reports bytes per second against what the rate
implies (whole run, worst second, longest gap between reads), the strongest
bin of an averaged spectrum, and with --tone the phase continuity of a steady
carrier: a dropped block shows as a jump. --fm-wav demodulates wideband FM
at the centre and writes mono audio, reporting the 19 kHz stereo pilot and the
deviation. --second opens a second connection while the first streams and
says whether the server turns it away. Needs numpy.
"""
import argparse
import json
import socket
import struct
import sys
import time
import wave

import numpy as np


def send_command(sock, command, value):
    sock.sendall(struct.pack(">BI", command, value & 0xFFFFFFFF))


def read_header(sock):
    header = b""
    while len(header) < 12:
        chunk = sock.recv(12 - len(header))
        if not chunk:
            return None
        header += chunk
    return header


def spectrum(z, rate, size):
    frames = len(z) // size
    window = np.hanning(size)
    power = np.zeros(size)
    for k in range(frames):
        segment = z[k * size:(k + 1) * size]
        power += np.abs(np.fft.fftshift(np.fft.fft((segment - segment.mean()) * window))) ** 2
    db = 10 * np.log10(power / max(frames, 1) + 1e-12)
    freqs = (np.arange(size) - size // 2) * rate / size
    return freqs, db


def tone_continuity(z, rate, offset):
    n = len(z)
    t = np.arange(n) / rate
    mixed = z * np.exp(-2j * np.pi * offset * t)
    block = max(1, rate // 2000)
    usable = (n // block) * block
    smooth = mixed[:usable].reshape(-1, block).mean(axis=1)
    phase = np.unwrap(np.angle(smooth))
    x = np.arange(len(phase))
    slope, intercept = np.polyfit(x, phase, 1)
    residual = phase - (slope * x + intercept)
    steps = np.abs(np.diff(residual))
    return {
        "residual_rms_rad": float(np.sqrt(np.mean(residual ** 2))),
        "jumps_over_0.3rad": int(np.sum(steps > 0.3)),
        "worst_step_rad": float(steps.max()) if len(steps) else 0.0,
        "freq_error_hz": float(slope * 2000 / (2 * np.pi)),
        "continuous": bool(np.sqrt(np.mean(residual ** 2)) < 0.05 and np.sum(steps > 0.3) == 0),
    }


def fm_demodulate(z, rate, wav_path):
    disc = np.angle(z[1:] * np.conj(z[:-1]))
    deviation = disc * rate / (2 * np.pi)
    size = 1 << int(np.floor(np.log2(min(len(deviation), 1 << 18))))
    window = np.hanning(size)
    spec = np.abs(np.fft.rfft((deviation[:size] - deviation[:size].mean()) * window)) ** 2
    freqs = np.fft.rfftfreq(size, 1 / rate)
    pilot = None
    if rate >= 60000:
        near = (np.abs(freqs - 19000) <= 150)
        around = ((np.abs(freqs - 19000) > 1500) & (np.abs(freqs - 19000) <= 6000))
        pilot = float(10 * np.log10(spec[near].max() / (np.median(spec[around]) + 1e-12)))
    audio_cut = min(15000, rate / 2 - 1000)
    cutoff = np.fft.rfft(deviation)
    f = np.fft.rfftfreq(len(deviation), 1 / rate)
    cutoff[f > audio_cut] = 0
    audio = np.fft.irfft(cutoff, len(deviation))
    out_rate = 48000
    step = rate / out_rate
    idx = np.arange(0, len(audio) - 1, step)
    resampled = np.interp(idx, np.arange(len(audio)), audio)
    peak = np.percentile(np.abs(resampled), 99.5) + 1e-9
    pcm = np.clip(resampled / peak * 0.8, -1, 1)
    with wave.open(wav_path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(out_rate)
        w.writeframes((pcm * 32767).astype("<i2").tobytes())
    return {
        "deviation_p99_hz": float(np.percentile(np.abs(deviation), 99)),
        "audio_rms_hz": float(np.sqrt(np.mean(audio ** 2))),
        "pilot_over_floor_db": pilot,
        "wav": wav_path,
    }


def second_connection(host, port):
    try:
        s2 = socket.create_connection((host, port), timeout=3)
    except OSError as e:
        return f"refused at connect ({e})"
    s2.settimeout(3)
    try:
        data = s2.recv(12)
    except socket.timeout:
        s2.close()
        return "held open with no header (server did not turn it away)"
    except OSError as e:
        s2.close()
        return f"reset ({e})"
    s2.close()
    return "closed at once, no header" if not data else f"got {len(data)} bytes (a second stream)"


def main():
    p = argparse.ArgumentParser()
    p.add_argument("host")
    p.add_argument("--port", type=int, default=1234)
    p.add_argument("--hz", type=int, default=433450000)
    p.add_argument("--rate", type=int, default=125000)
    p.add_argument("--seconds", type=float, default=10.0)
    p.add_argument("--settle", type=float, default=1.0)
    p.add_argument("--gain", type=int)
    p.add_argument("--agc", action="store_true")
    p.add_argument("--ppm", type=int)
    p.add_argument("--expect-offset", type=float)
    p.add_argument("--tol", type=float, default=3000.0)
    p.add_argument("--band", type=float, default=0.0)
    p.add_argument("--fft", type=int, default=8192)
    p.add_argument("--tone", action="store_true")
    p.add_argument("--fm-wav")
    p.add_argument("--save")
    p.add_argument("--second", action="store_true")
    p.add_argument("--json", action="store_true")
    a = p.parse_args()

    s = socket.create_connection((a.host, a.port), timeout=8)
    header = read_header(s)
    if header is None:
        sys.exit("closed before the header: the source may be busy or missing (rtltcp status on the board)")
    magic, tuner, gains = header[:4], *struct.unpack(">II", header[4:])
    result = {"magic": magic.decode("latin1"), "tuner": tuner, "gain_steps": gains}
    if magic != b"RTL0":
        sys.exit("not an rtl_tcp server")
    send_command(s, 0x02, a.rate)
    send_command(s, 0x01, a.hz)
    if a.agc:
        send_command(s, 0x03, 0)
    elif a.gain is not None:
        send_command(s, 0x03, 1)
        send_command(s, 0x04, a.gain)
    if a.ppm is not None:
        send_command(s, 0x05, a.ppm)

    s.settimeout(5)
    end = time.monotonic() + a.settle
    while time.monotonic() < end:
        if not s.recv(262144):
            sys.exit("server closed during settle")

    if a.second:
        result["second_connection"] = second_connection(a.host, a.port)

    want = int(a.seconds * a.rate * 2)
    buf = bytearray()
    stamps = []
    t0 = time.monotonic()
    last = t0
    longest = 0.0
    ended = None
    while len(buf) < want:
        try:
            chunk = s.recv(min(262144, want - len(buf)))
        except socket.timeout:
            ended = "no data for 5 s"
            break
        if not chunk:
            ended = "server closed"
            break
        now = time.monotonic()
        longest = max(longest, now - last)
        last = now
        buf += chunk
        stamps.append((now - t0, len(buf)))
    elapsed = max(time.monotonic() - t0, 1e-3)
    s.close()
    if not buf:
        sys.exit(ended or "no data")

    per_second = []
    mark = 0
    for sec in range(1, int(elapsed) + 1):
        upto = [b for t, b in stamps if t <= sec]
        have = upto[-1] if upto else mark
        per_second.append(have - mark)
        mark = have
    bps = len(buf) / elapsed
    implied = a.rate * 2
    result.update({
        "bytes": len(buf),
        "seconds": round(elapsed, 3),
        "bytes_per_s": round(bps),
        "implied_bytes_per_s": implied,
        "percent_of_rate": round(100 * bps / implied, 2),
        "worst_second_bytes": min(per_second) if per_second else None,
        "longest_gap_ms": round(longest * 1000, 1),
        "per_second_kb": [round(v / 1000) for v in per_second],
    })
    if ended:
        result["ended_early"] = ended

    raw = np.frombuffer(bytes(buf), dtype=np.uint8)
    if a.save:
        raw.tofile(a.save)
    iq = raw.astype(np.float32) - 127.5
    z = iq[0::2] + 1j * iq[1::2]
    result["mean_i"] = round(float(iq[0::2].mean()), 2)
    result["mean_q"] = round(float(iq[1::2].mean()), 2)
    result["rms"] = round(float(np.sqrt(np.mean(np.abs(z) ** 2))), 2)
    result["clipped_percent"] = round(float(np.sum((iq <= -127.5) | (iq >= 127.5)) / iq.size * 100), 3)

    if len(z) >= 2 * a.fft:
        freqs, db = spectrum(z, a.rate, a.fft)
        half = a.band / 2 if a.band else a.rate / 2 * 0.9
        inside = np.abs(freqs) <= half
        i = int(np.argmax(np.where(inside, db, -np.inf)))
        snr = float(db[i] - np.median(db[inside]))
        result["peak_offset_hz"] = round(float(freqs[i]))
        result["peak_mhz"] = round((a.hz + float(freqs[i])) / 1e6, 6)
        result["peak_over_median_db"] = round(snr, 1)
        if a.expect_offset is not None:
            result["expect_offset_ok"] = bool(abs(freqs[i] - a.expect_offset) <= a.tol and snr > 15)
        if a.tone:
            result["tone"] = tone_continuity(z, a.rate, float(freqs[i]))
    if a.fm_wav:
        result["fm"] = fm_demodulate(z, a.rate, a.fm_wav)

    if a.json:
        print(json.dumps(result))
    else:
        for key, value in result.items():
            print(f"{key}: {value}")
    if a.expect_offset is not None and not result.get("expect_offset_ok"):
        sys.exit(1)


if __name__ == "__main__":
    main()
