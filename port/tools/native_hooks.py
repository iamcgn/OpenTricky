#!/usr/bin/env python3
"""Route translated functions to their hand-written versions in
src/native_fast.c: inserts `if (native_XXXXXXXX()) return;` as the first
statement of each listed function in the translated chunks. Run again after
the chunks are regenerated; a chunk that already has the call is left alone.

    python native_hooks.py <gen dir>
"""
import os, re, sys

NATIVE = ['000FB8C0']

# First statement of a function, which then runs as usual: (function, statement, declaration)
ENTRY = [
    ('000AD4A0', 'native_tick_begin();', 'extern void native_tick_begin(void);'),     # race tick
    ('000AB610', 'native_render_begin();', 'extern void native_render_begin(void);'), # race render
]

# Inside a function, right after a label: (function, label, statement, declaration)
SPLICES = [
    ('001033D0', 'loc_00103585',
     'if (native_1033D0_loop(eax, ecx, edi)) goto loc_0010364E;',
     'extern int native_1033D0_loop(uint32_t src, uint32_t dst, uint32_t end);'),
    ('001033D0', 'loc_0010364E', 'native_1033D0_check();', 'extern void native_1033D0_check(void);'),
]

def main():
    gen = sys.argv[1]
    left = set(NATIVE)
    done = set()
    for fn in sorted(os.listdir(gen)):
        if not re.match(r'recomp_\d{4}\.c$', fn):
            continue
        p = os.path.join(gen, fn)
        with open(p, encoding='utf-8', newline='') as f:
            s = f.read()
        t = s
        for va in NATIVE:
            m = re.search(r'^void sub_%s\(void\)(\r?\n)\{\r?\n' % va, t, re.M)
            if not m:
                continue
            left.discard(va)
            nl = m.group(1)
            call = '    if (native_%s()) return; /* native_hooks */%s' % (va, nl)
            if t[m.end():].startswith(call):
                continue
            t = (t[:m.start()] + 'extern int native_%s(void); /* native_hooks */%s' % (va, nl) +
                 t[m.start():m.end()] + call + t[m.end():])
        for va, stmt, decl in ENTRY:
            m = re.search(r'^void sub_%s\(void\)(\r?\n)\{\r?\n' % va, t, re.M)
            if not m:
                continue
            nl = m.group(1)
            done.add((va, 'entry'))
            line = '    ' + stmt + ' /* native_hooks */' + nl
            if line in t[m.end():m.end() + 400]:
                continue
            t = t[:m.start()] + decl + ' /* native_hooks */' + nl + t[m.start():m.end()] + line + t[m.end():]
        for va, label, stmt, decl in SPLICES:
            m = re.search(r'^void sub_%s\(void\)(\r?\n)\{\r?\n' % va, t, re.M)
            if not m:
                continue
            nl = m.group(1)
            end = t.index(nl + '}' + nl, m.end())
            k = t.find(nl + label + ': ;' + nl, m.end(), end)
            if k < 0:
                sys.exit('native_hooks: %s not in sub_%s' % (label, va))
            k += len(nl + label + ': ;' + nl)
            line = '    ' + stmt + ' /* native_hooks */' + nl
            done.add((va, label))
            if t[k:].startswith(line):
                continue
            t = t[:k] + line + t[k:]
            t = t[:m.start()] + decl + ' /* native_hooks */' + nl + t[m.start():]
        if t != s:
            with open(p, 'w', encoding='utf-8', newline='') as f:
                f.write(t)
            print('native_hooks: patched', fn)
    for va, _, _ in ENTRY:
        if (va, 'entry') not in done:
            left.add(va + ':entry')
    for va, label, _, _ in SPLICES:
        if (va, label) not in done:
            left.add(va + ':' + label)
    if left:
        sys.exit('native_hooks: not found: ' + ', '.join(sorted(left)))

main()
