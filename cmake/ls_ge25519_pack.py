"""Copy libssh's ge25519.c with its base point table one byte a limb.

The table is 425 points whose limbs are all below 256, kept as 32-bit words:
108,800 bytes of flash of which three quarters are zero. The copy holds the
same numbers as bytes and widens an entry when choose_t reads it. choose_t
still reads all five candidates every time, so its timing does not depend on
the key.

    python ls_ge25519_pack.py <ge25519.c> <out.c>
"""
import os
import re
import sys

TABLE = 'static const ge25519_aff ge25519_base_multiples_affine[425] = {'
PACKED = '''/* one byte a limb; see cmake/ls_ge25519_pack.py */
typedef struct { struct { unsigned char v[32]; } x, y; } ls_ge_bytes;
static ge25519_aff *ls_ge_at(ge25519_aff *t, const ls_ge_bytes *b)
{
    for (int i = 0; i < 32; i++) { t->x.v[i] = b->x.v[i]; t->y.v[i] = b->y.v[i]; }
    return t;
}
static const ls_ge_bytes ge25519_base_multiples_affine[425] = {'''


def main(src, dst):
    with open(src, encoding='utf-8') as f:
        s = f.read()
    if s.count(TABLE) != 1:
        raise SystemExit('ls_ge25519_pack: the table is not where it was in %s' % src)
    s = s.replace(TABLE, PACKED)
    s, first = re.subn(r'\*t = ge25519_base_multiples_affine\[5 \* pos \+ 0\];',
                       'ge25519_aff e;\n\n    ls_ge_at(t, &ge25519_base_multiples_affine[5 * pos + 0]);', s)
    s, rest = re.subn(r'cmov_aff\(t, &ge25519_base_multiples_affine\[5 \* pos \+ ([1-4])\],',
                      r'cmov_aff(t, ls_ge_at(&e, &ge25519_base_multiples_affine[5 * pos + \1]),', s)
    if (first, rest) != (1, 4) or s.count('ge25519_base_multiples_affine[') != 6:
        raise SystemExit('ls_ge25519_pack: choose_t changed in %s' % src)
    s = s.replace('#include "ge25519_base.data"',
                  '#include "%s/ge25519_base.data"' % os.path.dirname(os.path.abspath(src)).replace('\\', '/'))
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    try:
        with open(dst, encoding='utf-8') as f:
            if f.read() == s:
                return
    except OSError:
        pass
    with open(dst, 'w', encoding='utf-8', newline='\n') as f:
        f.write(s)


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
