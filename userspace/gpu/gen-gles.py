#!/usr/bin/env python3
"""Writes the GLES functions of libGLESv2.so.2 and the table for eglGetProcAddress.

Android's 32-bit ARM libraries take decimal numbers in integer registers (softfp), our
programs pass them in floating point registers (hardfp). Every function goes through a
C wrapper that declares the Android side as pcs("aapcs"), so the compiler converts.

gen-gles.py core gl32.h            > gles-core.c   (all core functions, exported)
gen-gles.py ext  gl32.h gl2ext.h   > gles-float.c  (only those with decimal numbers, for eglGetProcAddress)
"""
import re
import sys

mode, headers = sys.argv[1], sys.argv[2:]
proto = re.compile(r"^(?:GL_APICALL|GLAPI)\s+(.*?)\s*(?:GL_APIENTRY|APIENTRY)\s+(gl\w+)\s*\((.*?)\)\s*;", re.M | re.S)
decimal = re.compile(r"\b(GLfloat|GLclampf|GLdouble)\s+(?!\*)\w")
seen = {}
for h in headers:
    for ret, name, args in proto.findall(open(h).read()):
        seen.setdefault(name, (ret.strip(), " ".join(args.split())))

print("/* Written by gen-gles.py */\n#define GL_GLEXT_PROTOTYPES\n#include <GLES3/gl32.h>\n#include <GLES2/gl2ext.h>\n#include \"gpu.h\"\n")
table = []
for name, (ret, args) in sorted(seen.items()):
    if mode == "ext" and not decimal.search(args) and ret not in ("GLfloat",):
        continue
    names = [] if args == "void" else [re.search(r"(\w+)\s*(?:\[\w*\])?$", a).group(1) for a in args.split(",")]
    fn, vis = (name, "GPU_EXPORT ") if mode == "core" else ("float_" + name, "static ")
    call = f"p({', '.join(names)})"
    print(f"{vis}{ret} {'GL_APIENTRY ' if mode == 'core' else ''}{fn}({args})\n{{\n"
          f"\tstatic {ret} (*p)({args}) SOFTFP;\n"
          f"\tif (!p && !(p = (void *)gpu_gl_sym(\"{name}\")))\n\t\treturn{'' if ret == 'void' else ' 0'};\n"
          f"\t{'' if ret == 'void' else 'return '}{call};\n}}\n")
    table.append((name, fn))
if mode == "ext":
    print("const struct gpu_func gpu_float_funcs[] = {")
    for name, fn in table:
        print(f"\t{{ \"{name}\", (void *){fn} }},")
    print("};\nconst int gpu_float_count = sizeof(gpu_float_funcs) / sizeof(gpu_float_funcs[0]);")
