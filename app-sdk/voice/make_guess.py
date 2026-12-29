"""make_guess.py oov_small_en_us.npz OUT.lsg : the letters-to-sounds net of sanoTTS (GPL-3.0-or-later) as one int8 file
for speech_guess.c."""
import json
import struct
import sys

import numpy as np

from make_words import SIGNS, clean


def main(src, dst):
    z = np.load(src, allow_pickle=False)
    meta = json.loads(str(z['meta_json']))
    if (meta['d_model'], meta['ffn_dim'], meta['num_heads'], meta['position_offset']) != (64, 128, 1, 2):
        sys.exit('another shape of net')
    out = []

    def put(b):
        out.append(b + bytes(-len(b) % 4))

    def vec(name):
        put(z[name].astype('<f4').tobytes())

    def mat(w, bias=None):
        w = w.astype('f8')
        s = np.maximum(np.abs(w).max(1), 1e-12) / 127
        put(np.rint(w / s[:, None]).astype('i1').tobytes())
        put(s.astype('<f4').tobytes())
        put((np.zeros(len(w)) if bias is None else bias).astype('<f4').tobytes())

    def att(p, ln):
        for n in 'qkv':
            mat(z[f'{p}.{n}_proj.weight'], z[f'{p}.{n}_proj.bias'])
        mat(z[f'{p}.out_proj.weight'], z[f'{p}.out_proj.bias'])
        vec(ln + '.weight')
        vec(ln + '.bias')

    def layer(p, cross):
        att(p + '.self_attn', p + '.self_attn_layer_norm')
        if cross:
            att(p + '.encoder_attn', p + '.encoder_attn_layer_norm')
        for n in ('fc1', 'fc2'):
            mat(z[f'{p}.{n}.weight'], z[f'{p}.{n}.bias'])
        vec(p + '.final_layer_norm.weight')
        vec(p + '.final_layer_norm.bias')

    letters, sounds = bytearray(128), bytearray(64)
    for i, c in enumerate(meta['grapheme_chars']):
        if i > 3:
            letters[ord(c)] = i
    for i, c in enumerate(meta['phoneme_chars']):
        if i > 3:
            sounds[i] = SIGNS[clean(c)]
    emb = z['model.shared.weight']
    mat(emb, z['final_logits_bias'][0])
    mat(z['model.encoder.embed_positions.weight'][2:])
    mat(z['model.decoder.embed_positions.weight'][2:])
    for p in ('encoder', 'decoder'):
        vec(f'model.{p}.layernorm_embedding.weight')
        vec(f'model.{p}.layernorm_embedding.bias')
    layer('model.encoder.layers.0', False)
    layer('model.decoder.layers.0', True)
    body = bytes(letters) + bytes(sounds) + b''.join(out)
    with open(dst, 'wb') as f:
        f.write(struct.pack('<4s3I', b'LSGS', 1, 16 + len(body), len(emb)) + body)
    print(dst, 16 + len(body), 'bytes')


if __name__ == '__main__':
    main(*sys.argv[1:])
