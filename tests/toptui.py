"""Drive `perf top` on a pseudo-terminal: wait for its screen, press q, expect a clean exit."""
import fcntl, os, pty, select, struct, subprocess, sys, termios, time

master, slave = pty.openpty()
fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 120, 0, 0))
top = subprocess.Popen(["perf", "top", "-d", "1", "-p", sys.argv[1]], stdin=slave, stdout=slave, stderr=slave,
                       env=dict(os.environ, TERM="xterm-256color"), start_new_session=True)
os.close(slave)
seen, until = b"", time.time() + 20


def read():
    global seen
    if select.select([master], [], [], 0.1)[0]:
        try:
            seen += os.read(master, 65536)
        except OSError:
            pass


while time.time() < until and not (b"Overhead" in seen and b"main" in seen):
    read()
assert b"Samples: " in seen and b"of event 'cpu-clock', 4000 Hz" in seen and b"main" in seen, seen[-500:]
os.write(master, b"q")
until = time.time() + 20
while top.poll() is None and time.time() < until:
    read()
assert top.poll() == 0, top.poll()
assert subprocess.call(["pgrep", "-f", "macperf.top"], stdout=subprocess.DEVNULL) == 1, "recorder still running"
