#!/usr/bin/env python3
"""kernels.cu + interp_core.h + interp_lite.h -> src/kernels_cl.h: the same GPU kernels as OpenCL C 2.0 / 3.0, for AMD and Intel.

One source for every graphics card: nothing here changes what is worked out. The C++ in those files is close to C on purpose; what differs is
rewritten here: overloads and default arguments, the few templates (written out for true and false), references to small structs (copies),
64-bit types, address spaces of the kernels' own arguments, atomics, and where a thread is in the grid.
Pointers inside structs and lists are plain 64-bit numbers there already; Clipper's OpenCL memory is shared virtual memory, where such a number is
the address on the card. Multiply and add are never fused (FP_CONTRACT OFF), so the results are the CPU engine's, bit for bit.
usage: gen_cl.py [--check]   (needs clang; --check also has clang compile the result as OpenCL C)"""
import re, struct, subprocess, sys, os, zlib
here = os.path.dirname(os.path.abspath(__file__)); src = os.path.join(here, '..', 'src')
pre = subprocess.run(['clang', '-E', '-P', '-x', 'c++', '-DIC_CL=1', '-D__CUDA__=1', '-D__CUDA_ARCH__=520', '-I' + src, os.path.join(src, 'kernels.cu')], capture_output=True, text=True)
if pre.returncode: sys.exit(pre.stderr[:3000])
t = pre.stdout
t = re.sub(r'__device__\s+__attribute__\(\(always_inline\)\)', '__device__', t)
t = re.sub(r'__attribute__\(\((always_inline|noinline)\)\)', '', t)
t = t.replace('__attribute__((device))', 'ICFN').replace('__device__', 'ICFN').replace('__attribute__((global))', '__global__')

# ---- top-level pieces: (text up to and with ; or a closing brace)
def pieces(s):
    out, i, n = [], 0, len(s)
    while i < n:
        while i < n and s[i].isspace(): i += 1
        if i >= n: break
        j, d = i, 0
        while j < n:
            c = s[j]
            if c in '{(': d += 1
            elif c in '})':
                d -= 1
                if c == '}' and d == 0:
                    k = j + 1
                    while k < n and s[k].isspace(): k += 1
                    if k < n and s[k] == ';': j = k
                    break
            elif c == ';' and d == 0: break
            j += 1
        out.append(s[i:j + 1]); i = j + 1
    return out
ps = pieces(re.sub(r'extern\s+"C"\s*\{\s*__attribute__\(\(constant\)\)\s*int ic_g_sharp = 0;\s*\}', '', t))

funcs, kernels, structs, consts = [], [], [], []
for p in ps:
    if 'ICFN int gx()' in p or 'ICFN int gy()' in p or 'ic_atom_' in p.split('{')[0]: continue
    if re.match(r'(typedef )?struct\b', p): structs.append(p); continue
    if p.startswith('typedef'): structs.append(p); continue
    if re.match(r'(extern "C"\s+)?__global__ void', p) or '__global__ void' in p.split('(')[0]: kernels.append(p); continue
    if 'ICFN' in p.split('{')[0]: funcs.append(p); continue
    # (host only: an inline function without the device mark)

def split_args(a):
    r, d, cur = [], 0, ''
    for c in a:
        if c in '([{': d += 1
        if c in ')]}': d -= 1
        if c == ',' and d == 0: r.append(cur.strip()); cur = ''
        else: cur += c
    if cur.strip(): r.append(cur.strip())
    return r

def c_types(s):
    s = re.sub(r'\bunsigned long long\b', 'ulong', s); s = re.sub(r'\blong long\b', 'long', s)
    s = re.sub(r'(?<=[0-9a-fA-FxX])[uU][lL][lL]\b', 'ul', s); s = re.sub(r'(?<=[0-9])[lL][lL]\b', 'l', s)
    s = s.replace('nullptr', '0').replace('__builtin_floorf', 'floor').replace('__builtin_sqrtf', 'sqrt')
    s = re.sub(r'const (ic_\w+)\s*&\s*(\w+)', r'const \1 \2', s)                     # small structs: copies
    # an address kept as a number: on the card, always global memory
    s = re.sub(r'\((const )?(ic_u8|short|float|int|unsigned|signed char)\s*\*\)\s*((?:\w+->|\w+\.)\w+)', r'(\1__global \2*)\3', s)
    return s

ov = {}                                                                            # overloads and default arguments
def head(f):
    m = re.search(r'(\w+)\s*\(', f); i = m.end(); d = 1; j = i
    while d: d += {'(': 1, ')': -1}.get(f[j], 0); j += 1
    return m.group(1), f[:m.start(1)], f[i:j - 1], f[j:]

out_f = []
insts = {}
def emit(name, ret, args, body):
    a = split_args(args); plain, dflt = [], []
    for x in a:
        m = re.match(r'(.*?)\s*=\s*([^=]+)$', x)
        if m: plain.append(m.group(1)); dflt.append(m.group(2))
        else:
            assert not dflt, name; plain.append(x)
    ov.setdefault(name, []).append((ret, plain, dflt, body))
tmpl = {}
for f in funcs:
    m = re.match(r'template\s*<bool (\w+)>\s*(.*)$', f, re.S)
    if m:
        name, ret, args, body = head(m.group(2)); tmpl[name] = 1
        for v, k in (('false', '_0'), ('true', '_1')):
            emit(name + k, ret, re.sub(r'\b%s\b' % m.group(1), v, args), re.sub(r'\b%s\b' % m.group(1), v, body))
    else: emit(*[head(f)[k] for k in (0, 1, 2, 3)])
def untmpl(s):
    for n in tmpl: s = re.sub(r'\b%s\s*<\s*(true|false)\s*>' % n, lambda m: n + ('_1' if m.group(1) == 'true' else '_0'), s)
    return s

lines = []; protos = []
for name, l in ov.items():
    over = len(l) > 1 or any(d for _, _, d, _ in l)
    for ret, plain, dflt, body in l:
        r = ret.replace('ICFN', '').replace('inline', '').replace('static', '').strip(); q = 'OV ' if over else ''
        sig = 'FN %s%s %s(%s)' % (q, r, name, ', '.join(plain))
        protos.append(c_types(sig) + ';')
        lines.append(c_types(untmpl(sig + ' ' + body.strip())))
        for k in range(len(dflt), 0, -1):                                          # fewer arguments: the rest as said
            few = plain[:len(plain) - k]; names = [re.search(r'(\w+)(\[\d*\])*$', x).group(1) for x in few]
            s2 = 'FN OV %s %s(%s)' % (r, name, ', '.join(few))
            vals = [('(%s)(%s)' % (re.sub(r'\s*\w+$', '', x), d)) for x, d in zip(plain[len(plain) - k:], dflt[len(dflt) - k:])]
            protos.append(c_types(s2) + ';')
            lines.append(c_types('%s { %s%s(%s); }' % (s2, '' if r == 'void' else 'return ', name, ', '.join(names + vals))))

st = []
for s in structs:
    s = s.strip()
    m = re.match(r'struct\s+(\w+)\s*\{', s)
    if m: st.append('typedef struct %s %s;\n%s' % (m.group(1), m.group(1), c_types(s)))
    elif 'typedef' in s and not re.search(r'__|size_t', s): st.append(c_types(s))

kern, table = [], []
for k in kernels:
    k = re.sub(r'^.*?__global__\s+void', 'void', k, flags=re.S); name, ret, args, body = head(k); a = split_args(args); sig, kinds = [], ''
    for x in a:
        x = c_types(x)
        if '*' in x: sig.append('__global ' + x); kinds += 'P'
        else:
            ty = re.sub(r'\s*\w+$', '', x).strip(); sig.append(x)
            kinds += {'int': 'i', 'unsigned': 'i', 'float': 'i', 'ic_curpair': 'c', 'ic_rect2': 'r', 'ic_hold': 'h'}[ty]
    kern.append('#if defined(K_ALL) || defined(K_%s)\n__kernel void %s(%s) %s\n#endif' % (name, name, ', '.join(sig), c_types(untmpl(body.strip()))))
    table.append((name, kinds))

text = '''#pragma OPENCL FP_CONTRACT OFF
#define FN inline
#define OV __attribute__((overloadable))
__global int ic_g_sharp = 0;
#define gx() ((int)get_global_id(0))
#define gy() ((int)get_global_id(1))
#define ic_atom_inc(p) atomic_inc((volatile __global uint*)to_global(p))
#define ic_atom_min(p, v) ((void)atomic_min((volatile __global uint*)to_global(p), (v)))
#define ic_atom_max(p, v) ((void)atomic_max((volatile __global uint*)to_global(p), (v)))
#ifdef IC_SHARP
#define ic_g_sharp IC_SHARP
#endif
''' + '\n'.join(st) + '\n' + '\n'.join(protos) + '\n' + '\n'.join(lines) + '''
#if defined(K_ALL) || defined(K_k_set_sharp)
__kernel void k_set_sharp(int v) { ic_g_sharp = v; }
#endif
''' + '\n'.join(kern) + '\n'
text = re.sub(r'[ \t]+', ' ', text)
text = '\n'.join(l for l in text.split('\n') if l.strip())
open('/tmp/kernels.cl', 'w').write(text)
co = zlib.compressobj(9, zlib.DEFLATED, -15); z = struct.pack('<II', len(text), zlib.crc32(text.encode())) + co.compress(text.encode()) + co.flush()   # (as unpack.h opens it)
with open(os.path.join(src, 'kernels_cl.h'), 'w') as f:                             # deflated, its size first
    f.write('// made by tools/gen_cl.py from kernels.cu, interp_core.h and interp_lite.h - change those, not this\n#pragma once\n')
    f.write('static const char* const kClKernels[][2] = {%s};\n' % ', '.join('{"%s", "%s"}' % k for k in table))
    f.write('static const unsigned kClSize = %d;\nstatic const unsigned char kClZ[] = {\n' % len(text))
    for i in range(0, len(z), 32): f.write(','.join(str(b) for b in z[i:i + 32]) + ',\n')
    f.write('};\nstatic std::string clSource() { std::vector<uint8_t> v = unpack(kClZ, sizeof kClZ); return v.size() > kClSize ? std::string(v.begin(), v.begin() + kClSize) : std::string(); }\n')
if '--check' in sys.argv:
    for std in ('CL2.0', 'CL3.0'):
        ext = ['-Xclang', '-cl-ext=+__opencl_c_generic_address_space,+__opencl_c_program_scope_global_variables'] if std == 'CL3.0' else []
        r = subprocess.run(['clang', '-x', 'cl', '-cl-std=' + std, '-target', 'spir64', '-fsyntax-only', '-DK_ALL', '-Xclang', '-finclude-default-header', '-Wno-everything'] + ext + ['/tmp/kernels.cl'], capture_output=True, text=True)
        e = [x for x in r.stderr.split('\n') if 'error' in x]; print(std, 'ok' if not e else '%d errors' % len(e)); print('\n'.join(x[:260] for x in e[:25]))
print(len(text), 'bytes,', len(kern), 'kernels,', len(lines), 'functions')
