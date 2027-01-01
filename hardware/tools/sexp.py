"""Minimal S-expression reader/writer for KiCad files."""
import re

_tok = re.compile(r'\s*(?:(\()|(\))|"((?:[^"\\]|\\.)*)"|([^\s()"]+))')

class Sym(str):
    """Bare (unquoted) atom."""

def parse(text):
    stack = [[]]
    pos = 0
    n = len(text)
    while pos < n:
        m = _tok.match(text, pos)
        if not m:
            if text[pos:].strip() == '':
                break
            raise ValueError('parse error at %d: %r' % (pos, text[pos:pos+40]))
        pos = m.end()
        if m.group(1):
            stack.append([])
        elif m.group(2):
            item = stack.pop()
            stack[-1].append(item)
        elif m.group(3) is not None:
            stack[-1].append(m.group(3).replace('\\"', '"').replace('\\\\', '\\'))
        else:
            stack[-1].append(Sym(m.group(4)))
    return stack[0][0] if len(stack[0]) == 1 else stack[0]

def q(s):
    return '"' + str(s).replace('\\', '\\\\').replace('"', '\\"') + '"'

def dump(x, indent=0):
    if isinstance(x, list):
        if not x:
            return '()'
        head = str(x[0]) if isinstance(x[0], str) else dump(x[0])   # a list's head is a keyword
        simple = all(not isinstance(e, list) for e in x)
        if simple:
            return '(' + ' '.join([head] + [dump(e) for e in x[1:]]) + ')'
        out = '(' + head
        for e in x[1:]:
            if isinstance(e, list):
                out += '\n' + '  ' * (indent + 1) + dump(e, indent + 1)
            else:
                out += ' ' + dump(e)
        return out + ')'
    if isinstance(x, Sym):
        return str(x)
    if isinstance(x, (int, float)):
        if isinstance(x, float):
            s = ('%.4f' % x).rstrip('0').rstrip('.')
            return s if s not in ('-0', '') else '0'
        return str(x)
    return q(x)

def find(node, key):
    return [e for e in node if isinstance(e, list) and e and e[0] == key]

def find1(node, key):
    r = find(node, key)
    return r[0] if r else None
