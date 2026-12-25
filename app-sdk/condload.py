"""One line GCC 14 gets wrong, refused before it reaches a board.

    n = shown ? p->n - 1 : -1;      /* shown is a bool */

GCC 14 makes this  p->n * shown - 1  while it still reads the source, at every -O, for the board and for the
simulator alike: p->n is read when shown is false too, and a NULL p restarts the board. Whether the simulator
crashes as well is luck, a later step may put the test back. It takes a condition that is 0 or 1 (a bool, a one-bit
field, x & 1), and a whole-number answer that is the other answer with + - | or ^ something. p ? ..., a > b ? ...
and if (shown) ... are compiled right.
"""
import re
from pathlib import Path

TOKEN = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|[A-Za-z_]\w*|(?:\d|\.\d)[\w.]*|->|\+\+|--|<<=|>>=|<<|>>|<=|>=|==|!=|&&|\|\||[-+*/%&|^]=|\S')
OPEN, SHUT = '([{', ')]}'


def _clean(text):
    return re.sub(r'"(?:\\.|[^"\\\n])*"|//[^\n]*|/\*.*?\*/', lambda m: m[0] if m[0][0] == '"' else re.sub(r'[^\n]', ' ', m[0]), text, flags=re.S)


def _strip(t):
    while len(t) > 1 and t[0] == '(' and t[-1] == ')':
        depth = 0
        for i, x in enumerate(t):
            depth += (x in OPEN) - (x in SHUT)
            if not depth:
                break
        if i != len(t) - 1:
            break
        t = t[1:-1]
    return t


def _top(t):
    """(index, token) of what stands outside every bracket."""
    depth = 0
    for i, x in enumerate(t):
        if x in SHUT:
            depth -= 1
        if not depth:
            yield i, x
        if x in OPEN:
            depth += 1


def bools(text):
    """Names declared bool, or one bit wide, in this text."""
    return set(re.findall(r'\b(\w+)\s*:\s*1\s*[;,]', text)) | _declared(text, 'bool|_Bool')


def _declared(text, kinds):
    names = set()
    for m in re.finditer(r'\b(?:%s)\b([^;(){}]*)' % kinds, text):
        for piece in m[1].split(','):
            n = re.fullmatch(r'\s*(?:const\s+|volatile\s+)*\**\s*(\w+)\s*(?:\[[^\]]*\]\s*)*(?:=.*)?', piece, re.S)
            if not n:
                break
            names.add(n[1])
    return names


def _zero_or_one(t, known):
    t = _strip(t)
    top = [x for _, x in _top(t)]
    if len(t) == 1 and t[0] in ('true', 'false'):
        return False
    if any(x in ('&&', '||', '==', '!=', '<', '>', '<=', '>=', '?', '!', '+', '-', '*', '/', '|', '^', '<<', '>>') for x in top):
        return False
    if '&' in top[1:]:
        i = max(i for i, x in _top(t) if x == '&')
        return _strip(t[i + 1:]) in (['1'], ['1u'], ['1U']) or (_zero_or_one(t[:i], known) and _zero_or_one(t[i + 1:], known))
    if '%' in top:
        return t[-2:] == ['%', '2']
    if t and t[-1] == ')':
        return False                                    # a call, or a cast's operand: compiled right
    while t and t[-1] == ']':
        depth = 0
        for i in range(len(t) - 1, -1, -1):
            depth += (t[i] in SHUT) - (t[i] in OPEN)
            if not depth:
                break
        t = t[:i]
    return bool(t) and t[-1] in known


def _extra(a, b):
    """What a has more than b, when a is b with + - | ^ something."""
    for i, x in _top(a):
        if not i or x not in '+-|^':
            continue
        left, right = _strip(a[:i]), _strip(a[i + 1:])
        if left == b:
            return right
        if x != '-' and right == b:
            return left
        if x == '-' and re.match(r'\d', right[0]) and ['-'] + right == b:
            return left
    return None


def _float(t, floats):
    return any(x in floats or x in ('float', 'double') or re.fullmatch(r'\d*\.\d*(e[-+]?\d+)?f?|\d+f', x) for _, x in _top(t)) or t[:3] in (['(', 'float', ')'], ['(', 'double', ')'])


def _reads(t):
    return any(x in ('->', '[') or (x == '*' and (not i or t[i - 1] in '(+-*/%&|^,?:=')) for i, x in enumerate(t))


def scan(text, known):
    """[(line, column, condition)] of the lines GCC 14 would read too much in."""
    text = _clean(text)
    floats = _declared(text, 'float|double')
    found = [(m[0], m.start()) for m in TOKEN.finditer(text)]
    t, out = [x for x, _ in found], []
    for q, x in enumerate(t):
        if x != '?':
            continue
        depth = nested = 0
        colon = end = None
        for j in range(q + 1, len(t)):
            y = t[j]
            if y in SHUT:
                depth -= 1
                if depth < 0:
                    end = j
                    break
            elif y in OPEN:
                depth += 1
            elif not depth and y == ';':
                end = j
                break
            elif not depth and y == '?':
                nested += 1
            elif not depth and y == ':':
                if nested:
                    nested -= 1
                elif colon is None:
                    colon = j
                else:
                    end = j
                    break
            elif not depth and y == ',' and colon is not None:
                end = j
                break
        if colon is None or end is None:
            continue
        a, b = _strip(t[q + 1:colon]), _strip(t[colon + 1:end])
        more = _extra(a, b) if a and b else None
        if not more or not _reads(more) or _float(b, floats):          # sums of floats are compiled right
            continue
        start, depth = q - 1, 0
        while start >= 0:
            y = t[start]
            if y in SHUT:
                depth += 1
            elif y in OPEN:
                depth -= 1
                if depth < 0:
                    break
            elif not depth and (y in (',', ';', '=', '?', ':', 'return') or re.fullmatch(r'[-+*/%&|^]=|<<=|>>=', y)):
                break
            start -= 1
        if _zero_or_one(t[start + 1:q], known):
            at = found[start + 1][1]
            out.append((text.count('\n', 0, at) + 1, at - text.rfind('\n', 0, at), ' '.join(t[start + 1:q])))
    return out


def problems(sources, headers=()):
    """What a build prints for these files, in GCC's own form; empty when there is nothing to say."""
    texts = {Path(f): Path(f).read_text(encoding='utf-8', errors='replace') for f in sources}
    known = set()
    for f in headers:
        known |= bools(_clean(Path(f).read_text(encoding='utf-8', errors='replace')))
    own = {f: bools(_clean(x)) for f, x in texts.items()}
    return ''.join('%s:%d:%d: error: GCC 14 reads what follows the ? even when "%s" is false, and a NULL pointer there restarts the board. '
                   'Use if (...), or test the pointer itself\n' % (f, line, col, what)
                   for f, x in texts.items() for line, col, what in scan(x, known | own[f]))


def app_problems(sdk, directory, sources):
    heads = [*sorted((Path(sdk) / 'include').glob('*.h')), *sorted((Path(sdk) / 'lib').glob('*.h')), *(h for h in sorted(Path(directory).rglob('*.h')) if 'build' not in h.relative_to(directory).parts)]
    return problems([*sources, *(h for h in heads if Path(directory) in h.parents)], heads)
