#!/usr/bin/env python3
"""Rewrite the translated chunks (src/recomp/gen/recomp_NNNN.c) into
register-local form (see src/recomp/recomp_reglocal.h) in another folder.

    python reglocal.py <gen dir> <out dir>
"""
import os, re, sys

DEF = re.compile(r'^void (sub_[0-9A-F]{8}(?:_lifted)?|xbe_entry_point)\(void\)\s*$')
CALL = re.compile(r'\b(sub_[0-9A-F]{8}(?:_lifted)?|hook_[A-Za-z0-9]+_[0-9A-F]{8}|xbe_entry_point)\(\)')
RET = re.compile(r'\breturn;')
HELPER = re.compile(r'\b(xbox_occl_\w+|xbox_pfifo_get_wait|fork_riderlist_note|hud_anchor_gauge|fps_cap_skip_\w+)\(')

def convert(text, name):
    out, state, nfun, inc = [], 0, 0, False   # state 0 outside, 1 saw def, 2 in body
    for line in text.split('\n'):
        body = line.rstrip('\r')
        eol = line[len(body):]
        if state == 0:
            if DEF.match(body):
                if not inc:
                    out.append('#include "../recomp_reglocal.h"' + eol)
                    inc = True
                state = 1
            elif body.startswith('#include "recomp_funcs.h"'):
                line = '#include "../gen/recomp_funcs.h"' + eol
            elif body in ('{', '}'):
                sys.exit('%s: brace outside a function' % name)
            out.append(line)
        elif state == 1:
            if body != '{':
                sys.exit('%s: no body after a definition' % name)
            out.append(line)
            out.append('    RL_ENTER;' + eol)
            state, nfun = 2, nfun + 1
        else:
            if body == '}':
                out.append('    RL_OUT;' + eol)
                out.append(line)
                state = 0
                continue
            if body == '{':
                sys.exit('%s: nested top-level brace' % name)
            body = body.replace('_icall_esp = g_esp;', '_icall_esp = esp;')
            if re.search(r'\bg_e(ax|cx|dx|sp|bx|si|di)\b', body):
                sys.exit('%s: direct global register use: %s' % (name, body.strip()[:100]))
            body = CALL.sub(r'RL_CALL(\1)', body)
            if HELPER.search(body):     # hand-written helpers that read the registers
                k = len(body) - len(body.lstrip())
                body = body[:k] + 'RL_OUT; ' + body[k:]
            body = RET.sub('RL_RET;', body)
            out.append(body + eol)
    if state:
        sys.exit('%s: unterminated function' % name)
    return '\n'.join(out), nfun

def main():
    src, dst = sys.argv[1], sys.argv[2]
    os.makedirs(dst, exist_ok=True)
    total = 0
    for fn in sorted(os.listdir(src)):
        if not fn.endswith('.c'):
            continue
        with open(os.path.join(src, fn), encoding='utf-8', newline='') as f:
            text = f.read()
        if re.match(r'recomp_\d{4}\.c$', fn):
            text, n = convert(text, fn)
            total += n
        else:
            text = text.replace('#include "recomp_funcs.h"', '#include "../gen/recomp_funcs.h"')
        out = os.path.join(dst, fn)
        old = None
        if os.path.exists(out):
            with open(out, encoding='utf-8', newline='') as f:
                old = f.read()
        if old != text:                 # keep timestamps of unchanged chunks
            with open(out, 'w', encoding='utf-8', newline='') as f:
                f.write(text)
    print('reglocal: %d functions rewritten' % total)

main()
