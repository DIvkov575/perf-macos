#!/bin/sh
# End-to-end checks of the installed perf. usage: tests/run.sh
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d /private/tmp/macperf-test.XXXXXX); trap 'kill $spin 2>/dev/null; rm -rf "$t"' EXIT
cd "$t" || exit 1
clang -g -O1 -dynamiclib "$here/lib.c" -o libchase.dylib -install_name "$t/libchase.dylib" || exit 1
clang -g -O1 -fno-omit-frame-pointer "$here/app.c" -L. -lchase -o app || exit 1
clang -g -O1 "$here/kids.c" -L. -lchase -o kids || exit 1
clang -g -O1 "$here/spin.c" -o spin || exit 1
clang++ -std=c++17 -g -O1 "$here/v.cpp" -o v || exit 1
fail=0
check() { name=$1; shift; if "$@" >check.log 2>&1; then echo "ok    $name"; else echo "FAIL  $name"; tail -5 check.log; fail=1; fi; }
has() { grep -qE -- "$1" "$2"; }
report() { f=$1; shift; perf report -i "$f" --stdio --no-children "$@" 2>/dev/null; }

perf record -g -o d.data -- ./app >/dev/null 2>rec.log; report d.data > out
check "record (cpu-clock, call graph)" has '% +app +libchase.dylib +\[\.\] chase' out
check "callers" has 'lookup_worker' out
perf record -e cache-misses,branch-misses -g -o e.data -- ./app >/dev/null 2>&1; report e.data > out
check "hardware events" has 'chase' out
perf annotate -i e.data --stdio -s chase > out 2>/dev/null
check "annotate on the load instruction" has '(100\.00|9[0-9]\.[0-9]+) : +[0-9a-f]+: +ldr' out
report e.data -g none --sort srcline > out; check "source lines" has 'lib\.c:[0-9]+' out
check "script" sh -c 'perf script -i e.data 2>/dev/null | grep -q chase'
check "evlist" sh -c 'perf evlist -i e.data | grep -q branch-misses'
check "diff" sh -c 'perf diff e.data d.data 2>/dev/null | grep -q chase'
mv e.data moved.data; report moved.data > out; check "moved recording keeps symbols" has 'chase' out
perf record -e cache-misses -o moved.data -- ./app >/dev/null 2>&1; check "perf.data.old rotation" test -f moved.data.old
perf record -e cache-misses -o k.data -- ./kids >/dev/null 2>&1; report k.data --sort pid > out
check "child processes" test "$(grep -c '%' out)" -ge 3
perf record -e branch-misses -o v.data -- ./v >/dev/null 2>&1; report v.data > out; check "C++ demangling" has 'std::__1::' out

./spin & spin=$!; sleep 0.5
perf record -p $spin -o p.data -- sleep 1 >/dev/null 2>&1; report p.data > out; check "record -p" has '(9[0-9]|100)\.[0-9]+% +spin +spin +\[\.\] main' out
perf record -a -o a.data -- sleep 1 >/dev/null 2>&1; report a.data > out; check "record -a" has '\] main' out
perf record -a -C 0 -o c.data -- sleep 1 >/dev/null 2>&1
check "record -C" test "$(perf script -i c.data -F time 2>/dev/null | wc -l)" -le 1100
perf stat -p $spin -- sleep 1 > out 2>&1; check "stat -p" has 'instructions' out
perf top -n 1 -d 1 -p $spin > out 2>&1; check "top" has 'spin' out
kill $spin

perf stat -e instructions,cache-misses -r 2 ./app > out 2>&1; check "stat -r with mixed events" has '2 runs' out
perf stat -x , -e instructions ./app 2>out >/dev/null; check "stat -x" has '^[0-9]+,,instructions$' out
a=$(cut -d, -f1 out); b=$(/usr/bin/time -l ./app 2>&1 | awk '/instructions retired/ {print $1}')
check "stat agrees with time -l (2%)" awk "BEGIN { d = ($a - $b) / $b; exit !(d < 0.02 && d > -0.02) }"

printf '#include <stdio.h>\nint main(){char s[9]={0}; if(scanf("%%8s",s)==1) printf("got:%%s\\n",s); return 3;}\n' > io.c
clang io.c -o io
r=$(echo hi | perf record -o s.data -- ./io 2>/dev/null); rc=$?
check "stdin, stdout and exit code" test "$rc $r" = "3 got:hi"
python3 - <<'PY' > out 2>&1
import os, signal, subprocess, time
p = subprocess.Popen(["perf", "record", "-o", "i.data", "--", "./spin"], start_new_session=True)
time.sleep(2); os.killpg(p.pid, signal.SIGINT); p.wait(30)
PY
report i.data > out; check "Ctrl-C keeps the data" has 'spin' out

check "refuses a root process (-p 1)" sh -c '! perf record -p 1 -o x.data -- sleep 1'
mkdir w; ln -s w link
check "helper refuses a linked work dir" sh -c '! sudo -n /Library/macperf/rec "$1" -F 100 -- /usr/bin/true' sh "$t/link"
check "unsupported option is an error" sh -c '! perf record -W -- ./app'
check "unsupported modifier is an error" sh -c '! perf record -e cycles:k -- ./app'
exit $fail
