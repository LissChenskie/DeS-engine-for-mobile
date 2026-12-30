#!/usr/bin/env bash
# check.sh <trace>: builds ds2_check and ds2_live_check for this Windows PC with the launcher's own compiler (deps/llvm, deps/xwin) and runs them.
# DES_DEPS: the folder with llvm and xwin.
set -e; export MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL="*"
here=$(cd "$(dirname "$0")" && pwd); D=${DES_DEPS:?the folder with llvm and xwin}
V=$(ls -d "$D"/xwin/VC/Tools/MSVC/*/ | tail -1); K="$D/xwin/Windows Kits/10"; I=$(ls -d "$K"/Include/*/ | tail -1); L=$(ls -d "$K"/[Ll]ib/*/ | tail -1)
CL=$(ls "$D"/llvm/*/bin/clang-cl.exe | tail -1); W() { cygpath -m "$1"; }; O=${TMPDIR:-/tmp}/ds2_check.exe
lib() { W "$(ls -d "$1"/x64 "$1"/x86_64 2>/dev/null | head -1)"; }
S=(); for f in state textures draw program; do S+=("$(W "$here/ds2_$f.c")"); done
build() { local out=$1; shift; "$CL" -nologo -O2 -W3 -Wno-unused-function -std:c11 -experimental:c11atomics "-I$(W "$V/include")" "-I$(W "$I/ucrt")" "-I$(W "$I/um")" "-I$(W "$I/shared")" \
  "$@" "${S[@]}" "-Fe$(W "$out")" "-Fo$(W "${TMPDIR:-/tmp}")/" -fuse-ld=lld -link "-libpath:$(lib "$V/lib")" "-libpath:$(lib "$L/ucrt")" "-libpath:$(lib "$L/um")"; }
build "$O" "$(W "$here/ds2_check.c")"
build "${O%.exe}_live.exe" "$(W "$here/ds2_live_check.c")" "$(W "$here/ds2_live.c")"
[ -z "$1" ] || { "$O" "$(W "$1")" || true; "${O%.exe}_live.exe" "$(W "$1")"; }
