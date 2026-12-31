"""Read KiCad 7 symbol libraries: pins (with positions) of a symbol, following extends."""
import os
from sexp import parse, find, find1, Sym

SYMDIR = '/usr/share/kicad/symbols'
_cache = {}

def lib(name, path=None):
    key = path or name
    if key not in _cache:
        p = path or os.path.join(SYMDIR, name + '.kicad_sym')
        _cache[key] = parse(open(p).read())
    return _cache[key]

def symbol(libname, name, path=None):
    L = lib(libname, path)
    for s in find(L, 'symbol'):
        if s[1] == name:
            ext = find1(s, 'extends')
            if ext:
                base = symbol(libname, ext[1], path)
                return s, base[1]
            return s, s
    raise KeyError(f'{libname}:{name}')

def pins(libname, name, path=None):
    """Return list of dict(number, name, type, x, y, rot, length, unit)."""
    top, body = symbol(libname, name, path)
    out = []
    for sub in find(body, 'symbol'):
        # sub name like NAME_U_C
        parts = sub[1].rsplit('_', 2)
        unit = int(parts[1]) if len(parts) == 3 and parts[1].isdigit() else 0
        for p in find(sub, 'pin'):
            at = find1(p, 'at'); ln = find1(p, 'length')
            nm = find1(p, 'name'); no = find1(p, 'number')
            out.append(dict(number=no[1], name=nm[1], type=str(p[1]), x=float(at[1]), y=float(at[2]),
                            rot=float(at[3]) if len(at) > 3 else 0.0, length=float(ln[1]), unit=unit,
                            hidden=Sym('hide') in p))
    return out

def prop(libname, name, key, path=None):
    top, body = symbol(libname, name, path)
    for s in (top, body):
        for p in find(s, 'property'):
            if p[1] == key:
                return p[2]
    return None
