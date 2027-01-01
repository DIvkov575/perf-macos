"""Drive `perf report` in a terminal: open the top function and annotate it."""
import fcntl, os, pty, re, select, signal, struct, sys, termios, time

pid, fd = pty.fork()
if pid == 0:
    fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", 32, 120, 0, 0))
    os.environ["TERM"] = "xterm-256color"
    os.execvp("perf", ["perf", "report", "-i", sys.argv[1], "--no-children"])


def screen(seconds):
    out, end = b"", time.time() + seconds
    while time.time() < end:
        if select.select([fd], [], [], 0.2)[0]:
            try:
                out += os.read(fd, 65536)
            except OSError:
                break
    return re.sub(rb"\x1b\[[0-9;?]*[a-zA-Z]|\x1b[()][0B]|\x1b[=>]", b" ", out).decode("utf8", "replace")


menu = screen(8)
os.write(fd, b"\r")                    # two events: pick the first one
first = screen(5)
os.write(fd, b"a")
second = screen(6)
os.kill(pid, signal.SIGKILL)
sys.exit(0 if "cache-misses" in menu and "chase" in first and "ldr" in second else 1)
