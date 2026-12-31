#!/bin/sh
# Builds the real Linux perf (v6.12) as a native macOS binary, plus the recorder.
set -eu
repo=$(cd "$(dirname "$0")" && pwd)
work=${MACPERF_BUILD:-$HOME/.cache/macperf}
rev=adc218676eef25575469234709c2d87185ca223a
brew=$(brew --prefix)

missing=
for f in make coreutils gnu-sed bison flex libelf s-lang binutils llvm; do
    [ -d "$brew/opt/$f" ] || missing="$missing $f"
done
[ -z "$missing" ] || HOMEBREW_NO_AUTO_UPDATE=1 brew install $missing

mkdir -p "$work"
if [ ! -d "$work/linux/.git" ]; then
    git clone -q --depth 1 -b v6.12 --filter=blob:none --no-checkout https://github.com/torvalds/linux.git "$work/linux"
fi
git -C "$work/linux" sparse-checkout set tools scripts include/uapi arch/arm64/include arch/arm64/tools
git -C "$work/linux" checkout -q -f "$rev"
git -C "$work/linux" clean -qfdx
python3 "$repo/port/patch.py" "$work/linux" "$repo/port"

# <asm/*.h> for the kernel headers: forward to the generic ones
asm="$work/asm-shim/asm"; rm -rf "$work/asm-shim"; mkdir -p "$asm"
for f in "$work"/linux/include/uapi/asm-generic/*.h; do
    n=$(basename "$f"); echo "#include <asm-generic/$n>" > "$asm/$n"
done
echo '#include <linux/byteorder/little_endian.h>' > "$asm/byteorder.h"

L="$work/linux"; C="$repo/port/compat"; O="$work/out"
# perf's makefiles give C++ no hook for extra flags, so port/cc appends these
export MACPERF_CXXFLAGS="-I$C -I$work/asm-shim -idirafter $L/tools/include/uapi -idirafter $L/tools/arch/arm64/include/uapi -idirafter $L/include/uapi -Wno-error"
rm -rf "$O"; mkdir -p "$O"
PATH="$brew/opt/make/libexec/gnubin:$brew/opt/coreutils/libexec/gnubin:$brew/opt/gnu-sed/libexec/gnubin:$brew/opt/bison/bin:$brew/opt/flex/bin:$PATH" \
make -C "$L/tools/perf" -j10 O="$O" ARCH=arm64 prefix="$HOME/.local/share/macperf" \
    CC="$repo/port/cc" HOSTCC="$repo/port/cc" CXX="$repo/port/cxx" HOSTCXX="$repo/port/cxx" LD="$repo/port/ld-r" AR="$brew/opt/llvm/bin/llvm-ar" WERROR=0 \
    NO_LIBPERL=1 NO_LIBPYTHON=1 NO_LIBTRACEEVENT=1 NO_JEVENTS=1 NO_LIBBPF=1 NO_AUXTRACE=1 NO_LIBUNWIND=1 \
    NO_LIBDW=1 NO_LIBDW_DWARF_UNWIND=1 NO_LIBNUMA=1 NO_LIBAUDIT=1 NO_LIBCAP=1 NO_BACKTRACE=1 NO_LIBCRYPTO=1 \
    NO_LIBZSTD=1 NO_LZMA=1 NO_LIBCAPSTONE=1 NO_LIBPFM4=1 NO_LIBDEBUGINFOD=1 NO_SDT=1 NO_LIBBIONIC=1 NO_LIBLLVM=1 \
    EXTRA_CFLAGS="-D_FORTIFY_SOURCE=0 -include $C/pre.h -I$C -I$work/asm-shim -I$brew/opt/libelf/include -I$brew/opt/libelf/include/libelf -I$brew/opt/s-lang/include -idirafter $L/tools/include/uapi -idirafter $L/tools/arch/arm64/include/uapi -idirafter $L/include/uapi -Wno-error -Wno-macro-redefined -Wno-deprecated-declarations -ferror-limit=0" \
    LDFLAGS="-L$brew/opt/libelf/lib -L$brew/opt/s-lang/lib" > "$work/build.log" 2>&1 || {
        grep -E 'error:|\*\*\*|Undefined' "$work/build.log" | head -30 >&2
        echo "build failed, see $work/build.log" >&2; exit 1; }

make -s -B -C "$repo/src" all
echo "built $O/perf"
