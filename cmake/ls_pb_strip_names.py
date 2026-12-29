"""Copy a protobuf-c generated .pb-c.c with its reflection names blank.

protobuf-c keeps the name of every message, field and enum value in its
descriptors. Packing and unpacking go by number; the names serve only the
by-name lookups and the unpack error macro, which esp_hosted builds empty.
Every string literal outside preprocessor lines becomes "", so the linker
keeps one empty string in place of ~40 KB of names. One enum value table can
keep its value names (the second literal on each line, the C name, still goes):
esp_hosted's rpc_core.c logs RpcId names. The tables sorted by name go too:
protobuf-c takes NULL for them, as in a file generated for CODE_SIZE.
Private field and number-range arrays can share identical initializers.
The exported descriptors still identify their original message or enum types.
With --compact-ids, the host timeout logger reads the same RpcId names from
a table that shares the suffixes across request and response names.

A fourth argument is a pattern of messages the build has no code for (Rpc's
req_, resp_ and event_ fields of that name). The Rpc table is what kept their
descriptions in the image. One that arrives all the same is an unknown field,
which protobuf-c skips.

    python ls_pb_strip_names.py <in.pb-c.c> <out.pb-c.c> <keep_values_array> [<unused messages> [--compact-ids]]
"""
import os
import re
import sys

LITERAL = re.compile(r'"(?:[^"\\\n]|\\.)*"')


TABLE = re.compile(r'^static const (ProtobufC(?:FieldDescriptor|IntRange)) '
                   r'(\w+)\[([^\]]+)\] =\n(\{\n.*?^\});\n', re.S | re.M)
OFFSET = re.compile(r'offsetof\(\w+,\s*\w+\)')


def without_name_tables(text):
    """static const unsigned X__field_indices_by_name[] = {...}; becomes a #define X__field_indices_by_name NULL"""
    return re.subn(r'^static const (?:unsigned|ProtobufCEnumValueIndex) (\w+)\[[^\]]*\] =\s*\{.*?^\};\n',
                   lambda m: '#define %s NULL\n' % m[1] if m[1].endswith('_by_name') else m[0], text, flags=re.S | re.M)


def share_tables(text):
    """Reuse private arrays only when their field offsets also agree."""
    tables = {}

    def share(table):
        kind, name, size, body = table.groups()
        initializer = re.sub(r'/\*[^\n]*?\*/', '', body)
        offsets = OFFSET.findall(initializer)
        shape = ''.join(OFFSET.sub('offsetof', initializer).split())
        key = kind, size, shape
        if key not in tables:
            tables[key] = name, offsets
            return table[0]
        first, first_offsets = tables[key]
        comparisons = [f'{a} == {b}' for a, b in zip(offsets, first_offsets) if a != b]
        if not comparisons:
            return f'#define {name} {first}\n'
        # The structure layout is decided by the target compiler. Both arrays
        # are available during compilation and only the selected one is used.
        fallback = f'{name}_unshared'
        test = ' && \\\n    '.join(comparisons)
        return (f'static const {kind} {fallback}[{size}] =\n{body};\n'
                f'#define {name} \\\n    ({test} \\\n        ? {first} : {fallback})\n')

    return TABLE.sub(share, text)


def compact_rpc_ids(text):
    """Give the logger an ID lookup without making it pull in enum reflection."""
    values = re.search(r'^static const ProtobufCEnumValue rpc_id__enum_values_by_number\[(\d+)\] =\n'
                       r'\{\n(.*?)^\};', text, re.S | re.M)
    rows = re.compile(r'^  \{ "([A-Za-z0-9_]+)", "", (\d+) \},\n', re.M)
    entries = rows.findall(values[2]) if values else []
    ids = [int(id_) for _, id_ in entries]
    if not entries or len(entries) != int(values[1]) or ids != sorted(set(ids)) or ids[-1] > 0xffff:
        sys.exit('unexpected generated RpcId names or numeric values')

    prefixes = ('', 'Req_', 'Resp_', 'Event_')
    offsets = {}
    blob_size = 0
    codes = []
    for name, _ in entries:
        prefix = next((i for i in range(1, len(prefixes)) if name.startswith(prefixes[i])), 0)
        suffix = name[len(prefixes[prefix]):]
        if suffix not in offsets:
            offsets[suffix] = blob_size
            blob_size += len(suffix) + 1
        codes.append((offsets[suffix] << 2) | prefix)
    if blob_size > 0x4000:
        sys.exit('RpcId diagnostic names exceed the compact table')

    # protobuf-c reads and writes enum fields as integers. Once the logger no
    # longer uses the reflection descriptor this field need not anchor it.
    text, n = re.subn(r'(offsetof\(Rpc, msg_id\),\n    )&rpc_id__descriptor,',
                      r'\g<1>NULL,', text)
    if n != 1:
        sys.exit('expected one Rpc.msg_id field with the RpcId descriptor')

    names = ''.join(f'    "{suffix}\\0"\n' for suffix in offsets)
    table = ''.join(f'    {{ {id_}, {code} }},\n' for id_, code in zip(ids, codes))
    longest = max(len(name) for name, _ in entries) + 1
    text += f'''
#include <stdio.h>

static const char ls_rpc_names[] =
{names};
static const struct {{ uint16_t id, name; }} ls_rpc_ids[] = {{
{table}}};

_Static_assert(LS_HOSTED_COMPACT_RPC_NAMES >= {longest}, "RpcId diagnostic buffer is too small");

const char *ls_hosted_rpc_id_name(int id, char out[static LS_HOSTED_COMPACT_RPC_NAMES])
{{
    static const char *const prefixes[] = {{ "", "Req_", "Resp_", "Event_" }};
    unsigned lo = 0, hi = sizeof(ls_rpc_ids) / sizeof(ls_rpc_ids[0]);
    while (lo < hi) {{
        unsigned mid = lo + (hi - lo) / 2;
        if (id < ls_rpc_ids[mid].id) {{
            hi = mid;
        }} else if (id > ls_rpc_ids[mid].id) {{
            lo = mid + 1;
        }} else {{
            unsigned name = ls_rpc_ids[mid].name;
            snprintf(out, LS_HOSTED_COMPACT_RPC_NAMES, "%s%s",
                     prefixes[name & 3u], ls_rpc_names + (name >> 2));
            return out;
        }}
    }}
    return "UNKNOWN";
}}
'''
    return text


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


def main(src, dst, keep, unused='', mode=''):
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
    if mode == '--compact-ids':
        text = compact_rpc_ids(text)
    elif mode:
        sys.exit(f'unknown name-table option: {mode}')
    text = share_tables(text)
    if os.path.exists(dst):
        with open(dst, encoding='utf-8') as f:
            if f.read() == text:
                return
    with open(dst, 'w', encoding='utf-8', newline='') as f:
        f.write(text)


if __name__ == '__main__':
    main(*sys.argv[1:])
