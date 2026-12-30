#!/usr/bin/env python3
"""Turns engine/prelude.js into engine/prelude.h (a C string)."""
import os, sys
here = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'engine')
src = open(os.path.join(here, 'prelude.js'), encoding='utf-8').read()
out = ['// Generated from prelude.js by tools/gen_prelude.py. Do not edit.',
       'static const char prelude_js[] =']
for line in src.split('\n'):
    out.append('    "' + line.replace('\\', '\\\\').replace('"', '\\"') + '\\n"')
out[-1] += ';'
open(os.path.join(here, 'prelude.h'), 'w').write('\n'.join(out) + '\n')
