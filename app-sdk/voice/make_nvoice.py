"""make_nvoice.py FOLDER OUT.nv : one int8 file for nvoice.c from a sanoTTS voice folder (front_*.bin,
nano_q8_meta.h, dsp_decoder.npz). Matrices become int8 with one scale per row; the rest stays float32."""
import os
import re
import sys

import numpy as np


def pad16(b):
    return b + bytes(-len(b) % 16)


def pack(folder, float_check=False):
    p = lambda n: os.path.join(folder, n)
    with open(p("nano_q8_meta.h")) as f:
        m = {k: int(v) for k, v in re.findall(r"#define (\w+) (-?\d+)\s", f.read())}
    is_float = m.get("NANO_WEIGHT_FORMAT", 0) == 1
    with open(p("front_f32.bin" if is_float else "front_q8.bin"), "rb") as f:
        blob = f.read()
    z = np.load(p("dsp_decoder.npz"), allow_pickle=False)
    if int(z["noise_fft"]) != 512 or not int(z["minphase"]) or not int(z["mp_noclamp"]) or z["bands"].tolist() != [40, 24]:
        sys.exit("a kind of decoder nvoice.c does not have")
    out = []

    def f32(a):
        out.append(pad16(np.ascontiguousarray(a, "<f4").tobytes()))

    def mat(w, bias):
        """w [rows, in, taps] -> int8 [rows, taps, in padded to 16]"""
        w = np.asarray(w, "f8").transpose(0, 2, 1)
        s = np.maximum(np.abs(w).max((1, 2)), 1e-12) / 127
        q = np.clip(np.rint(w / s[:, None, None]), -127, 127).astype("i1")
        q = np.pad(q, ((0, 0), (0, 0), (0, -q.shape[2] % 16)))
        out.append(pad16(q.tobytes()))
        f32(s)
        f32(bias)

    def ff(name, n):
        return np.frombuffer(blob, "<f4", n, m[f"NOFF_{name}_F32"])

    def fm(name, rows, cols, taps=1):
        n16, off = m[f"NANO_{name}_N16"], m[f"NOFF_{name}_W8"]
        if is_float:
            w = np.frombuffer(blob, "<f4", rows * n16, off).reshape(rows, n16)
        else:
            w = np.frombuffer(blob, "i1", rows * n16, off).reshape(rows, n16) * np.frombuffer(blob, "<f4", rows, m[f"NOFF_{name}_SCALE"])[:, None]
        mat(w[:, :cols * taps].reshape(rows, cols, taps), np.frombuffer(blob, "<f4", rows, m[f"NOFF_{name}_BIAS"]))

    def res(name, n, h, k):
        for i in range(n):
            fm(f"{name}{i}_C0", h, h, k)
            fm(f"{name}{i}_C1", h, h, k)
            f32(ff(f"{name}{i}_SCALE", 1))

    voc, dh, ah = m["NANO_VOCAB"], m["NANO_DUR_HIDDEN"], m["NANO_AC_HIDDEN"]
    dk, ak = m["NANO_DUR_KERNEL"], m["NANO_AC_KERNEL"]
    f32(ff("DUR_EMB", voc * dh))
    fm("DUR_PROJ", dh, dh + 3)
    res("DUR_B", m["NANO_DUR_DEPTH"], dh, dk)
    fm("DUR_OUT", 1, dh)
    f32(ff("AC_EMB", voc * ah))
    fm("AC_TPROJ", ah, ah + 2)
    res("AC_TB", m["NANO_AC_TOKEN_DEPTH"], ah, ak)
    fm("AC_FPROJ", ah, ah + 3)
    res("AC_FB", m["NANO_AC_DEPTH"], ah, ak)
    fm("AC_OUT", 100, ah)
    c, blocks = z["inp_w"].shape[0], (len(z["pads"]) - 2) // 2
    if z["pads"].tolist() != [1, 1] + [3, 1] * blocks:
        sys.exit("a decoder with other edges")
    mat(z["inp_w"], z["inp_b"])
    for i in range(blocks):
        b = lambda n: z[f"b{i}_{n}"]
        f32(b("dw_w")[:, 0].T)
        for n in ("dw_b", "n_w", "n_b"):
            f32(b(n))
        mat(b("p1_w")[:, :, None], b("p1_b"))
        mat(b("p2_w")[:, :, None], b("p2_b"))
        f32(b("gamma"))
    f32(z["norm_w"])
    f32(z["norm_b"])
    mat(z["head_w"][:, :, None], z["head_b"])
    f32(z["theta"])
    body = b"".join(out)
    head = np.zeros(20, "<u4")
    head[:16] = [0x564E534C, 1, 80 + len(body), m.get("NANO_LOCAL_FEATURES", 0), voc, dh, dk, m["NANO_DUR_DEPTH"], m["NANO_DUR_MAX_TOKENS"],
                 m["NANO_DUR_MAX_DURATION"], ah, ak, m["NANO_AC_TOKEN_DEPTH"], m["NANO_AC_DEPTH"], c, blocks]
    return head.tobytes() + body


if __name__ == "__main__":
    data = pack(sys.argv[1])
    with open(sys.argv[2], "wb") as f:
        f.write(data)
    print(sys.argv[2], len(data), "bytes")
