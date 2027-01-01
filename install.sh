#!/bin/sh
# Builds and installs `perf` for the current user. Run again to update.
#   ./install.sh              build and install
#   ./install.sh --uninstall  remove everything, including the root recorder
set -eu
repo=$(cd "$(dirname "$0")" && pwd)
work=${MACPERF_BUILD:-$HOME/.cache/macperf}
share="$HOME/.local/share/macperf"
bin="$HOME/.local/bin"

if [ "${1:-}" = --uninstall ]; then
    rm -rf "$share" "$bin/perf" "$work" "$HOME/.cache/macperf-symbols"
    [ ! -e /Library/macperf ] || osascript -e 'do shell script "rm -rf /Library/macperf /etc/sudoers.d/macperf" with prompt "Remove the perf root recorder" with administrator privileges'
    echo "perf removed"
    exit 0
fi

[ "$(uname -s)-$(uname -m)" = Darwin-arm64 ] || { echo "needs an Apple Silicon Mac" >&2; exit 1; }
command -v brew >/dev/null || { echo "needs Homebrew" >&2; exit 1; }

"$repo/build.sh"
rm -rf "$share"; mkdir -p "$share/src" "$share/share/doc/perf-tip" "$bin"
install -m 755 "$work/out/perf" "$share/perf"
install -m 755 "$repo/perf-mac" "$share/perf-mac"
install -m 644 "$repo/port/syscalls.tbl" "$share/syscalls.tbl"
install -m 644 "$work/linux/tools/perf/Documentation/tips.txt" "$share/share/doc/perf-tip/tips.txt"
for f in convert.py Makefile rec.c count.h images.c; do install -m 644 "$repo/src/$f" "$share/src/$f"; done
for f in rec images.dylib; do install -m 755 "$repo/src/$f" "$share/src/$f"; done
ln -sf "$share/perf" "$bin/perf"

# the root recorder is only reinstalled (password) when it actually changed
if cmp -s "$repo/src/rec" /Library/macperf/rec && cmp -s "$repo/src/images.dylib" /Library/macperf/images.dylib; then
    echo "root recorder already up to date"
else
    "$share/perf-mac" install
fi
case ":$PATH:" in *":$bin:"*) ;; *) echo "add $bin to your PATH" ;; esac
echo "installed: $bin/perf"
