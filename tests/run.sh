#!/bin/sh
# End-to-end checks of the installed perf. usage: tests/run.sh
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d /private/tmp/macperf-test.XXXXXX); trap 'kill $spin 2>/dev/null; rm -rf "$t"' EXIT
cd "$t" || exit 1
clang -g -O1 -dynamiclib "$here/lib.c" -o libchase.dylib -install_name "$t/libchase.dylib" || exit 1
clang -g -O1 -fno-omit-frame-pointer "$here/app.c" -L. -lchase -o app || exit 1
clang -g -O1 "$here/kids.c" -L. -lchase -o kids || exit 1
clang -g -O1 "$here/spin.c" -o spin || exit 1
clang -O2 "$here/work.c" -o work || exit 1
clang -O1 "$here/pingpong.c" -o pingpong || exit 1
clang -O1 -g "$here/syscalls.c" -o syscalls || exit 1
clang -O1 "$here/names.c" -o names && strip -x names || exit 1
clang++ -std=c++17 -g -O1 "$here/v.cpp" -o v || exit 1
fail=0
check() { name=$1; shift; if "$@" >check.log 2>&1; then echo "ok    $name"; else echo "FAIL  $name: $*" | cut -c1-200; tail -5 check.log; head -12 out 2>/dev/null; fail=1; fi; }
has() { grep -qE -- "$1" "$2"; }
report() { f=$1; shift; perf report -i "$f" --stdio --no-children "$@" 2>/dev/null; }

perf record -g -o d.data -- ./app >/dev/null 2>rec.log; report d.data > out
check "record (cycles, call graph)" has '% +app +libchase.dylib +\[\.\] chase' out
check "record: default event is cycles" sh -c 'perf evlist -i d.data | grep -qx cycles:u'
check "callers" has 'lookup_worker' out
perf record -e cache-misses,branch-misses -g -o e.data -- ./app >/dev/null 2>&1; report e.data > out
check "hardware events" has 'chase' out
perf annotate -i e.data --stdio -s chase > out 2>/dev/null
check "annotate on the load instruction" has '(100\.00|9[0-9]\.[0-9]+) : +[0-9a-f]+: +ldr' out
report e.data -g none --sort srcline > out; check "source lines" has 'lib\.c:[0-9]+' out
check "script" sh -c 'perf script -i e.data 2>/dev/null | grep -q chase'
check "interactive report and annotate" python3 "$here/tui.py" e.data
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
perf record -e cpu-clock -F 1000 -a -C 0 -o c.data -- sleep 1 >/dev/null 2>&1
n=$(perf script -i c.data -F time 2>/dev/null | wc -l)
check "record -C" test "$n" -gt 0 -a "$n" -le 1200
value() { perf stat -x , "$@" 2>&1 >/dev/null | awk -F, '/^[0-9]/ {printf "%.0f\n", $1; exit}'; }
n=$(value -p $spin -e instructions sleep 1); check "stat -p" test "$n" -gt 1000000000
perf stat -a -A -e instructions sleep 0.5 > out 2>&1; check "stat -a -A" has '^CPU1 +[0-9,]+ +instructions' out
perf stat -a -I 400 -e context-switches sleep 1 > out 2>&1; check "stat -I" test "$(grep -c context-switches out)" -ge 2
perf top -n 1 -d 1 -p $spin > out 2>&1; check "top" has 'spin' out
kill $spin

perf stat -e instructions,cache-misses -r 2 ./app > out 2>&1; check "stat -r" has '2 runs' out
rm -f truth; n=$(value -e instructions ./work); want=$(awk '{s += $3} END {printf "%.0f", s}' truth)
check "stat counts threads and children (1%)" awk "BEGIN { d = ($n - $want) / $want; exit !(d < 0.01 && d > -0.01) }"
n=$(value -e branches ./work); check "stat hardware event" test "$n" -gt 1200000000 -a "$n" -lt 1230000000
n=$(value -e r8d ./work); check "stat raw event" test "$n" -gt 1200000000
n=$(value -e L1-dcache-load-misses ./app); check "stat cache event" test "$n" -gt 10000000
perf stat -e ref-cycles ./work > out 2>&1; check "stat says what it cannot count" has 'not supported' out
# more events than counters: groups take turns and Linux scales the counts
many=instructions,branches,branch-misses,cache-misses,L1-dcache-store-misses,dTLB-load-misses,L1-icache-load-misses,iTLB-load-misses,r97,r95,r96,r8e,r8f,r90,r9a,r98,r99,r8c
rm -f truth; perf stat -x , -e $many ./work > out 2>&1; want=$(awk '{s += $3} END {printf "%.0f", s}' truth)
n=$(awk -F, '$3 == "instructions" {print $1}' out)
check "rotation: every event counted" sh -c '! grep -q "not " out && test $(grep -c . out) -ge 18'
check "rotation: instructions stay exact" awk "BEGIN { d = (${n:-0} - $want) / $want; exit !(d < 0.01 && d > -0.01) }"
n=$(awk -F, '$3 == "branches:u" {print $1}' out)
check "rotation: scaled branches (20%)" test "${n:-0}" -gt 960000000 -a "${n:-0}" -lt 1460000000

/usr/bin/top -l 0 >/dev/null 2>&1 & root=$!
perf sched record -o sc.data -- ./pingpong >/dev/null 2>&1; kill $root 2>/dev/null
perf script -i sc.data > out 2>/dev/null
n=$(grep -c 'sched_switch: prev_comm=pingpong ' out); check "sched: ping-pong switches" test "$n" -ge 3900 -a "$n" -le 4600
n=$(grep -c 'sched_wakeup: comm=pingpong ' out); check "sched: ping-pong wakeups" test "$n" -ge 3900 -a "$n" -le 4600
check "sched: other users are unnamed" sh -c '! grep -qE "comm=(top|WindowServer|launchd|kernel_task) " out'
check "sched: wakeup target CPU is not guessed" sh -c 'grep -q "target_cpu=-01" out && ! grep -qE "target_cpu=[0-9]" out'
check "sched latency" sh -c 'perf sched latency -i sc.data 2>/dev/null | grep -qE "pingpong.*ms"'
check "sched timehist" sh -c 'perf sched timehist -i sc.data 2>/dev/null | grep -q "pingpong\["'
check "sched map" sh -c 'perf sched map -i sc.data 2>/dev/null | grep -q "=> pingpong"'
check "sched replay" sh -c 'perf sched replay -i sc.data -r 1 2>/dev/null | grep -q "#1  :"'

# labels say what was counted: ":u" is user code only, no suffix includes the kernel
perf stat -x , -e instructions,branches,cycles ./syscalls > out 2>&1
check "stat: user-only events are marked :u" has ',branches:u,' out
check "stat: fixed counters are not marked" sh -c 'grep -q ",instructions," out && grep -q ",cycles," out'
perf stat -x , -e instructions,instructions:u,r8c ./syscalls > out 2>&1
all=$(awk -F, '$3 == "instructions" {print $1}' out); user=$(awk -F, '$3 == "instructions:u" {print $1}' out); raw=$(awk -F, '$3 == "r8c:u" {print $1}' out)
check "stat: kernel work is only in the unmarked count" test "${all:-0}" -gt $((${user:-0} * 20))
check "stat: same event twice gives the same count" test "${user:-1}" = "${raw:-2}"

perf record -e cpu-clock -o k.data -- ./syscalls >/dev/null 2>&1; report k.data > out
check "record: kernel time is shown as kernel" has '[5-9][0-9]\.[0-9]+% +syscalls +\[unknown\] +\[k\]' out
perf record -e cpu-clock:u -o u.data -- ./syscalls >/dev/null 2>&1; report u.data > out
check "record cpu-clock:u leaves the kernel out" sh -c 'grep -q "cpu-clock:u" out && ! grep -q "\[k\]" out'
perf record -e cycles -o y.data -- ./app >/dev/null 2>&1
check "record: hardware events are marked :u" sh -c 'perf evlist -i y.data | grep -qx cycles:u'
perf record -o n.data -- ./names >/dev/null 2>&1; report n.data --sort sym > out
check "a stripped function is not given its neighbour's name" sh -c '! grep -q "visible_neighbour" out && grep -qE "(9[0-9]|100)\.[0-9]+% +\[\.\] 0x" out'

r=$(echo hi | perf stat -e instructions sh -c 'read x; echo $x; exit 3' 2>/dev/null); rc=$?
check "stat keeps stdin and exit code" test "$rc $r" = "3 hi"

perf trace -o out sh -c 'cat /etc/hosts >/dev/null; ls /nonexistent 2>/dev/null; true'
check "trace follows children" has 'ENOENT' out
check "trace starts at the command" sh -c 'head -1 out | grep -q execve'
perf trace -s -- ./app > out 2>&1; check "trace -s" has '^ +mmap +[0-9]+' out
perf trace -o out sh -c '/usr/bin/top -l 2 >/dev/null; true'
# sh itself makes a few hundred calls; top, which runs as root, would add thousands
check "trace hides setuid children" test "$(wc -l < out)" -lt 1500
./spin & sp=$!; sleep 0.3
perf record -e branches -F 1000 -p $sp -o f.data -- sleep 3 >/dev/null 2>&1
n=$(perf script -i f.data -F time 2>/dev/null | wc -l); kill $sp
check "record -F with a hardware event (1000 Hz for 3 s)" test "$n" -gt 2200 -a "$n" -lt 4200

/usr/bin/top -l 0 >/dev/null 2>&1 & root=$!; sleep 1          # setuid root, started by us
check "record refuses a setuid process" sh -c '! perf record -p "$1" -o x.data -- sleep 1' sh $root
check "stat refuses a setuid process" sh -c '! perf stat -p "$1" -e instructions sleep 1' sh $root
kill $root 2>/dev/null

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
printf 'hello\n' > readme.txt
perf trace -o out cat "$t/readme.txt" >/dev/null 2>&1
check "trace: perf's line layout and real file paths" has '^ +[0-9]+\.[0-9]{3} \( *[0-9]+\.[0-9]{3} ms\): cat/[0-9]+ (open|openat)\(.*path: ".*readme\.txt".*\) += [0-9]+' out
perf trace -o out sh -c 'ls /nonexistent' >/dev/null 2>&1; check "trace: errors as perf prints them" has '= -1 ENOENT \(No such file or directory\)' out
check "trace: every system call has a name" sh -c '! grep -q "syscall_[0-9]" out'
perf trace -s -- ./app > out 2>&1; check "trace -s: perf's summary layout" has '^   syscall            calls  errors  total       min       avg       max       stddev$' out
perf list > out 2>&1
check "list: perf's layout" has '^  cpu-cycles OR cycles +\[Hardware event\]$' out
r=$(awk '/^cpu:$/ {f=1} f && /^  r[0-9a-f]+$/ {print $1; exit}' out)
check "list: listed raw events work in stat" perf stat -e "$r" ./work
./spin & sp=$!; sleep 0.3
perf top -a --stdio -n 2 -d 1 > out 2>&1; check "top: perf's header" has '^   PerfTop: +[0-9]+ irqs/sec  kernel: ?[0-9]+\.[0-9]%  exact:  0\.0% lost: 0/0 drop: 0/0 \[4000Hz cpu-clock\],  \(all, [0-9]+ CPUs\)$' out
check "top: sees the busy program" has '\[\.\] main' out
check "top: full screen, q quits and nothing is left running" python3 "$here/toptui.py" $sp
kill $sp
perf record -o w.data -- ./app > out 2>&1; check "record: perf's messages" has '^\[ perf record: Woken up [1-9][0-9]* times to write data \]$' out

check "unsupported option is an error" sh -c '! perf record -W -- ./app'
check "unsupported modifier is an error" sh -c '! perf record -e cycles:k -- ./app'
exit $fail
