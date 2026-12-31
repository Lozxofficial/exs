#!/usr/bin/env python3
"""Turn r/vm/prelude.R into r/vm/prelude.c (the R part of the base library)."""
import os, sys
here = os.path.dirname(os.path.abspath(__file__))
src = open(os.path.join(here, 'vm', 'prelude.R')).read()
out = ['// Generated from prelude.R by r/mkprelude.py. Do not edit.',
       '#include "r.h"', '', 'static const char prelude_src[] =']
for line in src.split('\n'):
    esc = line.replace('\\', '\\\\').replace('"', '\\"')
    out.append('    "%s\\n"' % esc)
out[-1] += ';'
out += ['',
        'void prelude_load(void) {',
        '    int incomplete = 0;',
        '    Obj *exprs = parse_text(prelude_src, "prelude.R", &incomplete);',
        '    if (!exprs) { out_err("R: prelude: "); out_err(parse_error_msg); out_err("\\n"); return; }',
        '    protect(exprs);',
        '    for (int64_t i = 0; i < LEN(exprs); i++) {',
        '        Obj *code = compile_expr(OBJS(exprs)[i], NULL);',
        '        protect(code);',
        '        eval_code(code, R_Base);',
        '        unprotect(1);',
        '    }',
        '    unprotect(1);',
        '}', '']
open(os.path.join(here, 'vm', 'prelude.c'), 'w').write('\n'.join(out))
