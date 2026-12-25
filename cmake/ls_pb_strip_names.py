"""Copy a protobuf-c generated .pb-c.c with its reflection names blank.

protobuf-c keeps the name of every message, field and enum value in its
descriptors. Packing and unpacking go by number; the names serve only the
by-name lookups and the unpack error macro, which esp_hosted builds empty.
Every string literal outside preprocessor lines becomes "", so the linker
keeps one empty string in place of ~40 KB of names. One enum value table can
keep its value names (the second literal on each line, the C name, still goes):
esp_hosted's rpc_core.c logs RpcId names. The tables sorted by name go too:
protobuf-c takes NULL for them, as in a file generated for CODE_SIZE.

A fourth argument is a pattern of messages the build has no code for (Rpc's
req_, resp_ and event_ fields of that name). The Rpc table is what kept their
descriptions in the image. One that arrives all the same is an unknown field,
which protobuf-c skips.

    python ls_pb_strip_names.py <in.pb-c.c> <out.pb-c.c> <keep_values_array> [<unused messages>]
"""
import os
import re
import sys

LITERAL = re.compile(r'"(?:[^"\\\n]|\\.)*"')


def without_name_tables(text):
    """static const unsigned X__field_indices_by_name[] = {...}; becomes a #define X__field_indices_by_name NULL"""
    return re.subn(r'^static const (?:unsigned|ProtobufCEnumValueIndex) (\w+)\[[^\]]*\] =\s*\{.*?^\};\n',
                   lambda m: '#define %s NULL\n' % m[1] if m[1].endswith('_by_name') else m[0], text, flags=re.S | re.M)


def without_messages(text, unused):
    """The Rpc message without the fields whose name matches; the ranges of numbers are made anew."""
    m = re.search(r'^static const ProtobufCFieldDescriptor rpc__field_descriptors\[(\d+)\] =\n\{\n(.*?)^\};\n', text, re.S | re.M)
    g = re.search(r'^static const ProtobufCIntRange rpc__number_ranges\[(\d+) \+ 1\] =\n\{\n.*?^\};\n', text, re.S | re.M)
    fields = re.findall(r'^  \{\n.*?^  \},\n', m[2], re.S | re.M) if m else []
    if not g or len(fields) != int(m[1]) or ''.join(fields) != m[2]:
        sys.exit('the Rpc message is not written the way this script knows')
    drop = re.compile(r'(?:req|resp|event)_(?:%s)' % unused)
    left = [f for f in fields if not drop.fullmatch(re.search(r'offsetof\(Rpc, (\w+)\),\n    (?:&|NULL)', f)[1])]
    numbers = [int(re.match(r'  \{\n    "[^"]*",\n    (\d+),', f)[1]) for f in left]
    ranges = [(n, i) for i, n in enumerate(numbers) if not i or numbers[i - 1] + 1 != n]
    if numbers != sorted(set(numbers)) or len(left) == len(fields):
        sys.exit('no message left out, or the numbers are out of order')
    table = ''.join('  { %d, %d },\n' % r for r in ranges) + '  { 0, %d }\n' % len(left)
    text = text.replace(g[0], 'static const ProtobufCIntRange rpc__number_ranges[%d + 1] =\n{\n%s};\n' % (len(ranges), table))
    text = text.replace(m[0], 'static const ProtobufCFieldDescriptor rpc__field_descriptors[%d] =\n{\n%s};\n' % (len(left), ''.join(left)))
    text, n = re.subn(r'(  sizeof\(Rpc\),\n  )%s(,\n  rpc__field_descriptors,\n  rpc__field_indices_by_name,\n  )%s(,  rpc__number_ranges,\n)' % (m[1], g[1]),
                      lambda x: '%s%d%s%d%s' % (x[1], len(left), x[2], len(ranges), x[3]), text)
    if n != 1:
        sys.exit('the description of the Rpc message was not found')
    return text


def main(src, dst, keep, unused=''):
    with open(src, encoding='utf-8') as f:
        lines = f.read().splitlines(keepends=True)
    start = re.compile(r'^static const ProtobufCEnumValue %s\[' % re.escape(keep))
    out, in_keep, found, blanked, kept = [], False, False, 0, 0
    for line in lines:
        if line.lstrip().startswith('#'):
            out.append(line)
            continue
        if start.match(line):
            in_keep = found = True
        if in_keep:
            hits = list(LITERAL.finditer(line))
            if hits:
                kept += 1
                for m in reversed(hits[1:]):
                    line = line[:m.start()] + '""' + line[m.end():]
                    blanked += 1
            if line.startswith('};'):
                in_keep = False
        else:
            line, n = LITERAL.subn('""', line)
            blanked += n
        out.append(line)
    if not found or kept < 10 or blanked < 1000:
        sys.exit(f'{src}: expected {keep} and generated names (kept {kept}, blanked {blanked})')
    os.makedirs(os.path.dirname(os.path.abspath(dst)), exist_ok=True)
    text, tables = without_name_tables(''.join(out))
    if tables < 100:
        sys.exit(f'{src}: expected tables sorted by name, found {tables}')
    if unused:
        text = without_messages(text, unused)
    if os.path.exists(dst):
        with open(dst, encoding='utf-8') as f:
            if f.read() == text:
                return
    with open(dst, 'w', encoding='utf-8', newline='') as f:
        f.write(text)


if __name__ == '__main__':
    main(*sys.argv[1:5])
