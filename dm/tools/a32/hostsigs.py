"""The host's HLE_FORCE declarations (the .c files of HOST_DIRS) as the kinds the 32-bit bridge places arguments by (dm/host/a32/a32_bridge.c).

A declaration is HLE_FORCE(_BIG)?("<64-bit name>", "<why>", <return type>, <C name>, <parameters>). Each C type becomes one letter:
  v  void (a return)                         w  a 32-bit or smaller integer (int, unsigned, uint32_t, Result, bool, uint8_t, ...)
  x  a 64-bit integer (uint64_t, int64_t)    z  a word as wide as a pointer (size_t, long, uintptr_t): 32 bits in a 32-bit guest
  f  float                                   d  double
  p  a pointer                               q  a pointer to a z (size_t *): the host writes 8 bytes
  Q  a pointer to an x (uint64_t *)          r  a pointer to a pointer (void **): the host writes 8 bytes
  .  the ... of a variadic function          ?  anything else (a struct by value, an unknown type name): the bridge refuses it
A name declared twice (#if branches) with other kinds gets '?' for its return and parameters.

Usage: python3 -m a32.hostsigs <out.h> [<dir>...]   (CMake runs it for the Android host; no dir: HOST_DIRS, so the table follows the host as it is)
"""
import re
import sys
from pathlib import Path

W = {'int', 'unsigned', 'unsigned int', 'signed', 'signed int', 'uint32_t', 'int32_t', 'Result', 'bool', '_Bool', 'char', 'signed char', 'unsigned char',
     'uint8_t', 'int8_t', 'uint16_t', 'int16_t', 'short', 'unsigned short', 'short int', 'unsigned short int'}
X = {'uint64_t', 'int64_t', 'long long', 'unsigned long long', 'long long int', 'unsigned long long int'}
Z = {'size_t', 'ssize_t', 'long', 'unsigned long', 'long int', 'unsigned long int', 'uintptr_t', 'intptr_t', 'ptrdiff_t', 'off_t'}
HEAD = re.compile(r'\bHLE_FORCE(?:_BIG)?\(\s*"([^"]+)"\s*,\s*(?:(?:"(?:[^"\\]|\\.)*"|\w+)\s*)+,')   # the why: strings and macros (WHY "...")
COMMENT = re.compile(r'//[^\n]*|/\*.*?\*/', re.S)
QUAL = re.compile(r'\b(const|volatile|struct|enum|union|restrict|__restrict)\b')


def _base(t):
    return ' '.join(QUAL.sub(' ', t).split())


# the folders whose .c files hold HLE_FORCE declarations a 32-bit game's calls may reach (relative to the repository; CMake passes the same)
HOST_DIRS = ('dm/host', 'dm/gfx', 'dm/gfx/nvn', 'dm/peanuts')
TYPEDEF_PTR = re.compile(r'typedef\s[^;{}]*?(?:\(\s*\*\s*(\w+)\s*\)\s*\([^;]*\)|\*\s*(\w+))\s*;')


def pointer_typedefs(src):
    """the names src's typedefs make pointers: of a function (typedef R (*name)(...);) or of anything (typedef T *name;)"""
    return {a or b for a, b in TYPEDEF_PTR.findall(src)}


def kind(param, ret=False, pointers=frozenset()):
    """one C parameter (with or without its name) or return type → its letter; pointers: typedef names that are pointers"""
    p = ' '.join(param.split())
    if p and _base(p).split()[0] in pointers and '*' not in p: return 'p'   # a typedef'd pointer, by value
    if p == '...': return '.'
    if ret and _base(p) == 'void': return 'v'
    if '(' in p: return 'p'                                       # a function pointer
    if re.search(r'\[[^\]]*\]\s*$', p): return 'p'                # an array parameter is a pointer
    stars = p.count('*')
    if stars:
        if stars > 1: return 'r'
        pointee = _base(p[:p.index('*')])
        return 'q' if pointee in Z else 'Q' if pointee in X else 'p'
    b = _base(p)
    words = b.split()
    if not ret and len(words) > 1 and words[-1] not in ('int', 'long', 'char', 'short', 'unsigned', 'signed'):
        b = ' '.join(words[:-1])                                  # drop the parameter's name
    if b in W: return 'w'
    if b in X: return 'x'
    if b in Z: return 'z'
    if b == 'float': return 'f'
    if b == 'double': return 'd'
    return '?'


def _split(args):
    out, depth, cur = [], 0, ''
    for c in args:
        if c in '([': depth += 1
        elif c in ')]': depth -= 1
        if c == ',' and depth == 0: out.append(cur); cur = ''
        else: cur += c
    out.append(cur)
    return [a.strip() for a in out]


def scan(dirs):
    """every HLE_FORCE declaration of the .c files of dirs → sorted [(name, return kind, parameter kinds)]"""
    seen, pointers, srcs = {}, set(), []
    for d in dirs:
        for f in sorted(Path(d).glob('*.[ch]')):
            src = COMMENT.sub(' ', f.read_text(encoding='utf-8', errors='replace'))
            pointers |= pointer_typedefs(src)
            if f.suffix == '.c': srcs.append(f.read_text(encoding='utf-8', errors='replace'))
    for src in srcs:
        for m in HEAD.finditer(src):
            i, depth, j = m.end(), 1, m.end()
            while depth and j < len(src):
                depth += {'(': 1, ')': -1}.get(src[j], 0); j += 1
            parts = _split(COMMENT.sub(' ', src[i:j - 1]))
            if len(parts) < 3: continue
            ret, params = kind(parts[0], ret=True, pointers=pointers), parts[2:]
            ps = '' if params == ['void'] or params == [''] else ''.join(kind(p, pointers=pointers) for p in params)
            name = m.group(1)
            if name in seen and seen[name] != (ret, ps): seen[name] = ('?', '?')
            else: seen.setdefault(name, (ret, ps))
    return sorted((n, r, p) for n, (r, p) in seen.items())


def c_header(sigs):
    lines = ['/* Generated by dm/tools/a32/hostsigs.py from the host\'s HLE_FORCE declarations: do not edit. */', '#pragma once',
             'typedef struct { const char *name, *ret, *params; } a32_hostsig;', 'static const a32_hostsig a32_hostsigs[] = {']
    lines += [f'    {{"{n}", "{r}", "{p}"}},' for n, r, p in sigs]
    lines += ['};', '']
    return '\n'.join(lines)


def main(argv):
    if len(argv) < 2: sys.exit(__doc__)
    root = Path(__file__).resolve().parents[3]
    text = c_header(scan(argv[2:] or [root / d for d in HOST_DIRS]))   # no folders given: HOST_DIRS of this repository
    out = Path(argv[1])
    if not out.is_file() or out.read_text() != text: out.write_text(text)


if __name__ == '__main__':
    main(sys.argv)
