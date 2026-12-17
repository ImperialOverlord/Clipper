# Builds src/kernels.hipfb from src/kernels.cu: the same kernels as the NVIDIA PTX, compiled for AMD Radeon GPUs (HIP code
# objects, one per GPU generation, in one clang offload bundle). Embedded in the exe (blend.h, .incbin) and loaded by the AMD
# driver's HIP runtime (amdhip64_*.dll) - no ROCm / HIP SDK needed, here or on the user's PC. Needs clang 18+ with AMDGPU.
import subprocess, sys, os
here = os.path.dirname(os.path.abspath(__file__)); src = os.path.join(here, 'src')
# RDNA1, RDNA2 (incl. Ryzen 6000/7000 iGPUs), RDNA3, RDNA3.5 (Ryzen AI iGPUs), RDNA4 - what HIP on Windows runs on
ARCHS = ['gfx1010', 'gfx1011', 'gfx1012', 'gfx1030', 'gfx1031', 'gfx1032', 'gfx1034', 'gfx1035', 'gfx1036',
         'gfx1100', 'gfx1101', 'gfx1102', 'gfx1103', 'gfx1150', 'gfx1151', 'gfx1200', 'gfx1201']
clang = os.environ.get('CLANG', 'clang++-18')
cmd = [clang, '-x', 'hip', '-nogpuinc', '-nogpulib', '--cuda-device-only', '-O3', '-mcode-object-version=5', '-c', 'kernels.cu', '-o', 'kernels.hipfb']
cmd += ['--offload-arch=' + a for a in ARCHS]
r = subprocess.run(cmd, cwd=src, capture_output=True, text=True)
if r.returncode: sys.exit(r.stderr)
print('kernels.hipfb: %d bytes, %d GPU generations' % (os.path.getsize(os.path.join(src, 'kernels.hipfb')), len(ARCHS)))
