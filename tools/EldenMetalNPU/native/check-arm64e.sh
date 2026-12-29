#!/bin/bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# macOS SDK code generation only, never install these objects into the kernel collection.
set -euo pipefail
cd "$(dirname "$0")/.."
d="${1:?Pass the absolute path to the tree staged with --caps}/drivers"
p="$d/soc/power/Sm8750Power"
sdk=$(xcrun --show-sdk-path)
common=(-arch arm64e -Os -mgeneral-regs-only -Wall -Wextra -Werror -Wno-unused-parameter
        -DKERNEL -DKERNEL_EXTENSION -D__APPLE_API_PRIVATE -D__APPLE_API_UNSTABLE -nostdinc
        -isystem "$sdk/System/Library/Frameworks/Kernel.framework/Headers"
        -isystem "$(xcrun clang -print-resource-dir)/include" -I"$p"
        -I"$d"/common/{include,smmu,log,fat,mdt,scm,hid})
mkdir -p build
xcrun clang++ "${common[@]}" -std=c++17 -mkernel -fno-exceptions -fno-rtti \
    -c "$p/CdspProbe.cpp" -o build/diagnostic.o
xcrun clang "${common[@]}" -std=c11 -ffreestanding \
    -c "$d/common/scm/Sm8750Scm.c" -o build/scm.o
file build/diagnostic.o build/scm.o
nm -gU build/diagnostic.o | grep ' T _elden_cdsp_caps$'
nm -gU build/scm.o | grep ' T _Sm8750ScmCallExt$'
