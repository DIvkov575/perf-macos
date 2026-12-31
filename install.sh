#!/bin/sh
# Installs `perf` for the current user. Run again to update.
#   ./install.sh              build and install
#   ./install.sh --uninstall  remove everything, including the root recorder
set -eu
src=$(cd "$(dirname "$0")" && pwd)
share="$HOME/.local/share/macperf"
bin="$HOME/.local/bin"

admin() {  # run one root command through the macOS password dialog
    osascript -e "do shell script \"$1\" with prompt \"$2\" with administrator privileges"
}

if [ "${1:-}" = --uninstall ]; then
    rm -rf "$share" "$bin/perf"
    [ ! -e /Library/macperf ] || admin "rm -rf /Library/macperf /etc/sudoers.d/macperf" "Remove perf's root recorder"
    echo "perf removed"
    exit 0
fi

[ "$(uname -s)-$(uname -m)" = Darwin-arm64 ] || { echo "needs an Apple Silicon Mac" >&2; exit 1; }
command -v clang >/dev/null || { echo "needs clang: xcode-select --install" >&2; exit 1; }
command -v python3 >/dev/null || { echo "needs python3" >&2; exit 1; }
command -v docker >/dev/null || echo "note: 'perf report' and 'perf annotate' need Docker"

make -s -B -C "$src/src" all
mkdir -p "$share/src" "$bin"
install -m 755 "$src/perf" "$share/perf"
install -m 644 "$src/Dockerfile" "$share/Dockerfile"
for f in convert.py Makefile pstat.c rec.c images.c; do install -m 644 "$src/src/$f" "$share/src/$f"; done
for f in pstat rec images.dylib; do install -m 755 "$src/src/$f" "$share/src/$f"; done
ln -sf "$share/perf" "$bin/perf"

# the root recorder is only reinstalled (password) when it actually changed
if cmp -s "$src/src/rec" /Library/macperf/rec && cmp -s "$src/src/images.dylib" /Library/macperf/images.dylib; then
    echo "root recorder already up to date"
else
    "$bin/perf" install
fi
case ":$PATH:" in *":$bin:"*) ;; *) echo "add $bin to your PATH" ;; esac
echo "installed: $bin/perf"
