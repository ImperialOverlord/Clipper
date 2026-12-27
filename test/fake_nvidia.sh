#!/bin/bash
# fake_nvidia.sh <dir>: the stand-in driver (test/fake_nvidia.cpp) as three DLLs in <dir>. CC=the Windows clang++ command
here="$(cd "$(dirname "$0")" && pwd)"; d=${1:-.}; mkdir -p "$d" /tmp/fk_inc
grep -oE 'G (k_[a-z0-9_]+)' "$here/../src/kernels.cu" | sed 's/^G //' | grep -v 'k_ef_$' | sort -u | sed 's/.*/K(&)/' > /tmp/fk_inc/fake_kernels.inc; grep -oE '^EF\([0-9]+' "$here/../src/kernels.cu" | sed 's/EF(\(.*\)/K(k_ef_\1)/' >> /tmp/fk_inc/fake_kernels.inc
${CC:-clang++} -I"$here/../src" -I/tmp/fk_inc -std=c++17 -O2 -mfma -Wno-everything -shared -static "$here/fake_nvidia.cpp" -o "$d/nvcuda.dll" ${LIBS} || exit 1
cp "$d/nvcuda.dll" "$d/nvcuvid.dll"; cp "$d/nvcuda.dll" "$d/nvEncodeAPI64.dll"; wc -l < /tmp/fk_inc/fake_kernels.inc
