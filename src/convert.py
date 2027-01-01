"""Turn recorder output into perf.data plus one AArch64 ELF per Mach-O image, so that
Linux perf can symbolize, show source lines and annotate."""
import bisect, ctypes, glob, hashlib, os, struct, subprocess, tempfile

ARM64 = 0x0100000C
CONTEXT_USER = (1 << 64) - 512
CONTEXT_KERNEL = (1 << 64) - 128
KERNEL_IP = 0xFFFF800000000000
# symbol files live here, not next to perf.data, so a recording can be moved or renamed
SYMBOLS = os.path.expanduser("~/.cache/macperf-symbols")


def shared_cache_images():
    """[(load address, path)] of every image in the dyld shared cache, read from our own mapping."""
    libc = ctypes.CDLL(None)
    size = ctypes.c_size_t()
    libc._dyld_get_shared_cache_range.restype = ctypes.c_void_p
    base = libc._dyld_get_shared_cache_range(ctypes.byref(size))
    if not base:
        return []
    mem = lambda off, n: ctypes.string_at(base + off, n)
    slide = base - struct.unpack("<Q", mem(struct.unpack("<I", mem(0x10, 4))[0], 8))[0]
    table, count = struct.unpack("<QQ", mem(0x88, 16))
    out = []
    for i in range(count):
        _, addr, _, name = struct.unpack("<16sQII", mem(table + 32 * i, 32))
        out.append((addr + slide, ctypes.string_at(base + name).decode()))
    return out


def parse_macho(read, base=0):
    """read(offset, size) -> bytes. Returns segments, sections and symtab location."""
    magic, _, _, _, ncmds, _, _, _ = struct.unpack("<8I", read(base, 32))
    if magic != 0xFEEDFACF:
        raise ValueError("not a 64-bit Mach-O")
    segs, sects, symtab, starts, off = {}, {}, None, None, base + 32
    for _ in range(ncmds):
        cmd, size = struct.unpack("<II", read(off, 8))
        data = read(off, size)
        if cmd == 0x19:
            name = data[8:24].rstrip(b"\0").decode()
            vmaddr, vmsize, fileoff, filesize = struct.unpack_from("<4Q", data, 24)
            segs[name] = (vmaddr, vmsize, fileoff, filesize)
            for i in range(struct.unpack_from("<I", data, 64)[0]):
                s = data[72 + 80 * i:152 + 80 * i]
                sname = s[:16].rstrip(b"\0").decode()
                addr, ssize, soff = struct.unpack_from("<QQI", s, 32)
                sects[name, sname] = (addr, ssize, soff)
        elif cmd == 2:
            symtab = struct.unpack_from("<4I", data, 8)
        elif cmd == 0x26:                           # LC_FUNCTION_STARTS
            starts = struct.unpack_from("<2I", data, 8)
        off += size
    return segs, sects, symtab, starts


def thin_offset(f):
    f.seek(0)
    head = f.read(8)
    if struct.unpack(">I", head[:4])[0] != 0xCAFEBABE:
        return 0
    for i in range(struct.unpack(">I", head[4:])[0]):
        f.seek(8 + 20 * i)
        cpu, _, off = struct.unpack(">III", f.read(12))
        if cpu == ARM64:
            return off
    raise ValueError("no arm64 slice")


def file_reader(path):
    f = open(path, "rb")
    start = thin_offset(f)

    def read(off, size):
        f.seek(start + off)
        return f.read(size)

    return read


def symbols(read, symtab, strx_base, sym_base, lo, hi):
    symoff, nsyms, stroff, strsize = symtab
    raw = read(sym_base + symoff, 16 * nsyms)
    strs = read(strx_base + stroff, strsize)
    out = {}
    for strx, typ, _, _, value in struct.iter_unpack("<IBBHQ", raw):
        if typ & 0xE0 or typ & 0x0E != 0x0E or not lo <= value < hi:
            continue
        name = strs[strx:strs.index(b"\0", strx)]
        if name:
            out[value] = name[1:] if name.startswith(b"_") else name
    return out


def function_starts(blob, vm):
    """The addresses where functions begin: ULEB128 deltas from the start of __TEXT."""
    out, address, value, shift = [], vm, 0, 0
    for byte in blob:
        value |= (byte & 127) << shift
        shift += 7
        if not byte & 128:
            if not value:
                break
            address += value
            out.append(address)
            value = shift = 0
    return out


def frameless_leaf(code):
    """True if the function calls nothing and never saves x29/x30: then the link register
    is its caller, and no frame record says so."""
    for (w,) in struct.iter_unpack("<I", code[:len(code) & ~3]):
        if w & 0xFC000000 == 0x94000000 or w & 0xFEFFF000 == 0xD63F0000:       # bl, blr*
            return False
        if w & 0xFE407FFF == 0xA8007BFD:                                        # stp x29, x30
            return False
    return len(code) >= 4


def load_image(path, load):
    """-> (text_vmaddr, text_size, text_bytes, {addr: name}, {elf_section: bytes}, [function starts])"""
    dwarf = {}
    if not 0x180000000 <= load < 0x300000000:
        read = file_reader(path)
        segs, sects, st, fs = parse_macho(read)
        vm, vmsize, fileoff, filesize = segs["__TEXT"]
        bounds = function_starts(read(*fs), vm) if fs else []
        text = read(fileoff, filesize)
        syms = symbols(read, st, 0, 0, vm, vm + vmsize) if st else {}
        dsym = os.path.join(path + ".dSYM", "Contents/Resources/DWARF", os.path.basename(path))
        tmp = None
        if not os.path.isfile(dsym):
            tmp = tempfile.TemporaryDirectory()
            out = os.path.join(tmp.name, "d.dSYM")
            subprocess.run(["dsymutil", path, "-o", out], capture_output=True)
            found = glob.glob(out + "/Contents/Resources/DWARF/*")
            dsym = found[0] if found else None
        if dsym:
            dread = file_reader(dsym)
            _, dsects, _, _ = parse_macho(dread)
            for (seg, name), (_, size, off) in dsects.items():
                if seg == "__DWARF":
                    elf = "." + name[2:]
                    elf = ".debug_str_offsets" if elf == ".debug_str_offs" else elf
                    dwarf[elf] = dread(off, size)
    else:
        # In the dyld shared cache, which every process (us too) maps at the same address.
        mem = lambda off, size: ctypes.string_at(off, size)
        segs, sects, st, fs = parse_macho(mem, load)
        vm, vmsize = segs["__TEXT"][:2]
        myslide = load - vm
        text = ctypes.string_at(load, vmsize)
        lv, _, lf, _ = segs["__LINKEDIT"]
        link = lv + myslide - lf
        syms = symbols(mem, st, link, link, vm, vm + vmsize)
        bounds = function_starts(mem(link + fs[0], fs[1]), vm) if fs else []
    return vm, vmsize, text, syms, dwarf, bounds


TEXT_OFF = 0x10000


def write_elf(out, vm, vmsize, text, syms, dwarf, bounds):
    addrs = sorted(syms)
    # a symbol ends where the next function begins, so unnamed functions keep no name
    ends = sorted(set(addrs) | set(bounds))
    strtab, symtab = bytearray(b"\0"), bytearray(24)
    for i, a in enumerate(addrs):
        j = bisect.bisect_right(ends, a)
        end = ends[j] if j < len(ends) else vm + vmsize
        symtab += struct.pack("<IBBHQQ", len(strtab), 0x12, 0, 1, a, end - a)
        strtab += syms[a] + b"\0"
    body = vmsize                  # left as a hole; fill_text() adds the sampled functions
    # name, type, flags, addr, data, link, info, entsize
    secs = [(".text", 1, 6, vm, body, 0, 0, 0),
            (".symtab", 2, 0, 0, bytes(symtab), 3, 1, 24),
            (".strtab", 3, 0, 0, bytes(strtab), 0, 0, 0)]
    secs += [(n, 1, 0, 0, d, 0, 0, 0) for n, d in dwarf.items()]
    names = bytearray(b"\0")
    offs = []
    for n in [s[0] for s in secs] + [".shstrtab"]:
        offs.append(len(names))
        names += n.encode() + b"\0"
    secs.append((".shstrtab", 3, 0, 0, bytes(names), 0, 0, 0))
    blob, headers, pos = bytearray(), [bytes(64)], TEXT_OFF
    for (n, typ, flags, addr, data, link, info, ent), nameoff in zip(secs, offs):
        pad = -pos % 8
        blob += bytes(pad)
        pos += pad
        headers.append(struct.pack("<IIQQQQIIQQ", nameoff, typ, flags, addr, pos, data if n == ".text" else len(data), link, info, 4 if n == ".text" else 1, ent))
        if n != ".text":
            blob += data
        pos += data if n == ".text" else len(data)
    shoff = pos + (-pos % 8)
    ident = b"\x7fELF\x02\x01\x01" + bytes(9)
    ehdr = ident + struct.pack("<HHIQQQIHHHHHH", 3, 183, 1, 0, 64, shoff, 0, 64, 56, 1, 64, len(headers), len(headers) - 1)
    phdr = struct.pack("<IIQQQQQQ", 1, 5, TEXT_OFF, vm, vm, vmsize, vmsize, 0x4000)
    with open(out, "wb") as f:
        f.write(ehdr + phdr)
        f.seek(TEXT_OFF + vmsize)                  # sparse: large apps would cost hundreds of MB each
        f.write(blob)
        f.write(bytes(shoff - pos))
        f.write(b"".join(headers))


def fill_text(elf, vm, vmsize, text, starts, hits):
    """Write the code of every function containing one of the addresses in hits."""
    with open(elf, "r+b") as f:
        for a in hits:
            i = bisect.bisect_right(starts, a)
            lo = starts[i - 1] if i else vm
            hi = starts[i] if i < len(starts) else vm + vmsize
            if hi - lo > 0x10000:                  # stripped binary: no real function bounds
                lo, hi = max(lo, a - 0x800), min(hi, a + 0x800)
            f.seek(TEXT_OFF + lo - vm)
            f.write(text[lo - vm:hi - vm])


def rec(typ, misc, body):
    return struct.pack("<IHH", typ, misc, 8 + len(body)) + body


def cstr(s):
    b = s.encode() + b"\0"
    return b + bytes(-len(b) % 8)


def cstr_field(s):
    return s.encode("utf-8", "replace")[:15].ljust(16, b"\0")


def write_perf_data(path, events, comm, maps, samples, callchain):
    """events: [(name, period, type, config)]; comm: {pid: name}; maps: [(pid, start, len, pgoff, file)];
    samples: [(event, pid, tid, time, ip, chain)]"""
    stype = (1 << 16) | 1 | 2 | 4 | (1 << 8) | ((1 << 5) if callchain else 0)
    flags = (1 << 5) | (1 << 6) | (1 << 8) | (1 << 9)

    def attr(i):
        _, period, typ, config = events[i]
        return struct.pack("<IIQQQQQIIQ", typ, 64, config, period, stype, 0, flags, 0, 0, 0)

    ids = b"".join(struct.pack("<Q", i + 1) for i in range(len(events)))
    ids_off = 104
    attrs_off = ids_off + len(ids)
    attrs = b"".join(attr(i) + struct.pack("<QQ", ids_off + 8 * i, 8) for i in range(len(events)))
    data = bytearray()
    threads = {(m[0], m[0]) for m in maps} | {(s[1], s[2] & 0xFFFFFFFF) for s in samples}
    for pid, tid in sorted(threads):
        data += rec(3, 2, struct.pack("<II", pid, tid) + cstr(comm.get(pid, "?")[:15]))
    for pid, start, size, pgoff, file in maps:
        data += rec(10, 2, struct.pack("<IIQQQIIQQII", pid, pid, start, size, pgoff, 0, 0, 0, 0, 5, 2) + cstr(file))
    for ev, pid, tid, time, ip, chain, weight, kernel in sorted(samples, key=lambda s: s[3]):
        # macOS does not say where in the kernel: one unnamed kernel address, above user frames
        if kernel:
            ip = KERNEL_IP
        body = struct.pack("<QQIIQQ", ev + 1, ip, pid, tid & 0xFFFFFFFF, time, weight)
        if callchain:
            entries = ([CONTEXT_KERNEL, KERNEL_IP] if kernel else []) + [CONTEXT_USER] + chain
            body += struct.pack("<Q%dQ" % len(entries), len(entries), *entries)
        data += rec(9, 1 if kernel else 2, body)
    data_off = attrs_off + len(attrs)
    desc = struct.pack("<II", len(events), 64)
    for i, event in enumerate(events):
        s = cstr(event[0])
        desc += attr(i) + struct.pack("<II", 1, len(s)) + s + struct.pack("<Q", i + 1)
    ncpu = os.cpu_count()
    arch = cstr("aarch64")
    feats = [(6, struct.pack("<I", len(arch)) + arch), (7, struct.pack("<II", ncpu, ncpu)), (12, desc)]
    table_off = data_off + len(data)
    pos = table_off + 16 * len(feats)
    table, blobs = b"", b""
    for _, blob in feats:
        table += struct.pack("<QQ", pos, len(blob))
        blobs += blob
        pos += len(blob)
    bits = sum(1 << f for f, _ in feats)
    header = b"PERFILE2" + struct.pack("<QQQQQQQQQQQQ", 104, 80, attrs_off, len(attrs), data_off, len(data), 0, 0, bits, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(header + ids + attrs + data + table + blobs)


def convert(workdir, outpath, events, default_comm, callchain):
    os.makedirs(SYMBOLS, exist_ok=True)
    cached = shared_cache_images()
    comm = {}
    images = {}                                   # pid -> [(load, slide, path)]
    for f in glob.glob(workdir + "/maps.*"):
        rows = {}
        for line in open(f):
            load, slide, path = line.rstrip("\n").split("\t", 2)
            rows[int(load, 16)] = (int(slide, 16), path)
        images[int(f.rsplit(".", 1)[1])] = rows
    raw = []
    period = [e[1] for e in events]                  # -F changes periods while recording
    for line in open(workdir + "/samples"):
        p = line.split()
        if p and p[0] == "P":
            period[int(p[1])] = int(p[2])
        elif len(p) >= 5:
            kernel, ev = divmod(int(p[0]), 16)
            if kernel and events[ev][0].endswith(":u"):
                continue
            raw.append((ev, int(p[1]), int(p[2]), int(p[3]), int(p[4], 16), [int(x, 16) & 0x7FFFFFFFFFFF for x in p[5:]], period[ev], kernel))
    for pid in {r[1] for r in raw}:
        rows = images.get(pid, {})
        for load, path in cached:                      # same address in every process
            rows.setdefault(load, (0, path))
        images[pid] = sorted((l, s, p) for l, (s, p) in rows.items())
        name = workdir + "/comm.%d" % pid
        comm[pid] = (open(name).read() if os.path.exists(name) else "") or default_comm
    loaded, failed, contents, hits = {}, set(), {}, {}

    def image_at(pid, addr):
        rows = images.get(pid, [])
        i = bisect.bisect_right([r[0] for r in rows], addr) - 1
        if i < 0:
            return None
        load, slide, path = rows[i]
        if path not in loaded and path not in failed:
            try:
                vm, vmsize, text, syms, dwarf, bounds = load_image(path, load)
                key = hashlib.sha1(b"2" + path.encode() + text).hexdigest()[:16]
                dest = os.path.join(SYMBOLS, key)
                os.makedirs(dest, exist_ok=True)
                elf = os.path.join(dest, os.path.basename(path))
                if not os.path.exists(elf):
                    write_elf(elf, vm, vmsize, text, syms, dwarf, bounds)
                loaded[path] = (vmsize, elf, vm, sorted(set(syms) | set(bounds)))
                contents[path] = text
            except Exception as e:
                failed.add(path)
                print("perf: no symbols for %s: %s" % (path, e))
        if path not in loaded or addr >= load + loaded[path][0]:
            return None
        return load, path

    def function(pid, addr):
        hit = image_at(pid, addr)
        if not hit:
            return None
        load, path = hit
        _, _, vm, addrs = loaded[path]
        return path, bisect.bisect_right(addrs, addr - load + vm)

    def leaf_without_frame(pid, addr):
        found = function(pid, addr)
        if not found:
            return False
        path, index = found
        _, _, vm, starts = loaded[path]
        if not 0 < index <= len(starts):
            return False
        lo = starts[index - 1]
        hi = starts[index] if index < len(starts) else vm + loaded[path][0]
        return hi - lo <= 0x10000 and frameless_leaf(contents[path][lo - vm:hi - vm])

    used, samples = set(), []
    for ev, pid, tid, time, pc, frames, weight, kernel in raw:
        if not pc:                                     # timer sample: the stack's top is the PC
            if not frames:
                continue
            pc = frames[0]
        chain = [pc]
        if len(frames) >= 2:
            # kperf layout: [pc, return addresses..., link register]. A leaf function has no
            # frame of its own, so its caller is only in the link register.
            body, lr = frames[1:-1], frames[-1]
            if lr and not kernel and (not body or lr != body[0]) and leaf_without_frame(pid, pc):
                body = [lr] + body
            chain += [a for a in body if a]
        for a in (chain if callchain else chain[:1]):
            hit = image_at(pid, a)
            if hit:
                used.add((pid,) + hit)
                hits.setdefault(hit[1], set()).add(a - hit[0] + loaded[hit[1]][2])
        samples.append((ev, pid, tid, time, pc, chain, weight, kernel))
    for path, addrs in hits.items():
        vmsize, elf, vm, _ = loaded[path]
        fill_text(elf, vm, vmsize, contents[path], loaded[path][3], addrs)
    maps = [(pid, load, loaded[path][0], TEXT_OFF, loaded[path][1]) for pid, load, path in sorted(used)]
    write_perf_data(outpath, events, comm, maps, samples, callchain)
    return len(samples)


# The tracepoints `perf sched` reads: name -> (id, [(C type, name, offset, size, signed)], print format)
_STATE = ('prev_state=%s%s ==> next_comm=%s next_pid=%d next_prio=%d", REC->prev_comm, REC->prev_pid, REC->prev_prio, '
          '(REC->prev_state & 255) ? __print_flags(REC->prev_state & 255, "|", {1, "S"}, {2, "D"}, {16, "X"}) : "R", '
          '"", REC->next_comm, REC->next_pid, REC->next_prio')
TRACEPOINTS = {
    "sched_switch": (316, [("char", "prev_comm[16]", 8, 16, 0), ("pid_t", "prev_pid", 24, 4, 1), ("int", "prev_prio", 28, 4, 1),
                           ("long", "prev_state", 32, 8, 1), ("char", "next_comm[16]", 40, 16, 0), ("pid_t", "next_pid", 56, 4, 1),
                           ("int", "next_prio", 60, 4, 1)],
                     '"prev_comm=%s prev_pid=%d prev_prio=%d ' + _STATE),
    "sched_wakeup": (318, [("char", "comm[16]", 8, 16, 0), ("pid_t", "pid", 24, 4, 1), ("int", "prio", 28, 4, 1),
                           ("int", "target_cpu", 32, 4, 1)],
                     '"comm=%s pid=%d prio=%d target_cpu=%03d", REC->comm, REC->pid, REC->prio, REC->target_cpu'),
    "sched_stat_runtime": (300, [("char", "comm[16]", 8, 16, 0), ("pid_t", "pid", 24, 4, 1), ("u64", "runtime", 32, 8, 0)],
                           '"comm=%s pid=%d runtime=%Lu [ns]", REC->comm, REC->pid, (unsigned long long)REC->runtime'),
}


def tracing_data():
    """The block Linux perf saves from tracefs so that tracepoint payloads can be decoded."""
    def block(b):
        return struct.pack("<Q", len(b)) + b

    def field(t, n, off, size, signed):
        return "\tfield:%s %s;\toffset:%d;\tsize:%d;\tsigned:%d;\n" % (t, n, off, size, signed)

    header_page = (field("u64", "timestamp", 0, 8, 0) + field("local_t", "commit", 8, 8, 1)
                   + field("int", "overwrite", 8, 1, 1) + field("char", "data", 16, 16368, 0))
    common = [("unsigned short", "common_type", 0, 2, 0), ("unsigned char", "common_flags", 2, 1, 0),
              ("unsigned char", "common_preempt_count", 3, 1, 0), ("int", "common_pid", 4, 4, 1)]
    out = b"\x17\x08\x44tracing0.6\0" + struct.pack("<BBI", 0, 8, 16384)
    out += b"header_page\0" + block(header_page.encode()) + b"header_event\0" + block(b"")
    out += struct.pack("<II", 0, 1) + b"sched\0" + struct.pack("<I", len(TRACEPOINTS))
    for name, (ident, fields, fmt) in TRACEPOINTS.items():
        text = "name: %s\nID: %d\nformat:\n" % (name, ident)
        text += "".join(field(*f) for f in common) + "\n" + "".join(field(*f) for f in fields)
        out += block((text + "\nprint fmt: %s\n" % fmt).encode())
    out += struct.pack("<IIQ", 0, 0, 0)          # no kallsyms, printk formats or saved names
    return out + bytes(-len(out) % 8)


def write_sched_data(path, records, names):
    """records: [(time, cpu, tracepoint, tid of the running thread, payload after the common fields)];
    names: {tid: (pid, comm)}"""
    order = list(TRACEPOINTS)
    stype = (1 << 16) | 2 | 4 | (1 << 7) | (1 << 8) | (1 << 10)
    flags = (1 << 5) | (1 << 6) | (1 << 8) | (1 << 9) | (1 << 18)       # 18: sample_id_all

    def attr(name):
        return struct.pack("<IIQQQQQIIQ", 2, 64, TRACEPOINTS[name][0], 1, stype, 0, flags, 0, 0, 0)

    ids = b"".join(struct.pack("<Q", i + 1) for i in range(len(order)))
    attrs = b"".join(attr(n) + struct.pack("<QQ", 104 + 8 * i, 8) for i, n in enumerate(order))
    data = bytearray()
    for tid, (pid, comm) in sorted(names.items()):
        trailer = struct.pack("<IIQIIQ", pid, tid, 1, 0, 0, 1)        # time 0 would mean "none"
        data += rec(3, 2, struct.pack("<II", pid, tid) + cstr(comm) + trailer)
    for time, cpu, name, tid, payload in records:
        raw = struct.pack("<HBBi", TRACEPOINTS[name][0], 0, 0, tid) + payload
        raw += bytes(-(len(raw) + 4) % 8)
        ident = order.index(name) + 1
        pid = names.get(tid, (tid, ""))[0]
        data += rec(9, 1, struct.pack("<QIIQIIQI", ident, pid, tid, time, cpu, 0, 1, len(raw)) + raw)
    data_off = 104 + len(ids) + len(attrs)
    desc = struct.pack("<II", len(order), 64)
    for i, name in enumerate(order):
        s = cstr("sched:" + name)
        desc += attr(name) + struct.pack("<II", 1, len(s)) + s + struct.pack("<Q", i + 1)
    ncpu, arch = os.cpu_count(), cstr("aarch64")
    feats = [(1, tracing_data()), (6, struct.pack("<I", len(arch)) + arch), (7, struct.pack("<II", ncpu, ncpu)), (12, desc)]
    pos = data_off + len(data) + 16 * len(feats)
    table, blobs = b"", b""
    for _, blob in feats:
        table += struct.pack("<QQ", pos, len(blob))
        blobs += blob
        pos += len(blob)
    bits = sum(1 << f for f, _ in feats)
    header = b"PERFILE2" + struct.pack("<QQQQQQQQQQQQ", 104, 80, 104 + len(ids), len(attrs), data_off, len(data), 0, 0, bits, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(header + ids + attrs + data + table + blobs)


def convert_sched(log, outpath, end):
    """Helper output of `rec -sched` -> perf.data. Events after `end` (ns) only serve to tell
    which unnamed threads are the idle ones. -> (number of events, buffer wrapped)"""
    names, events, idle, wrapped = {}, [], set(), False
    for line in open(log, errors="replace"):
        p = line.rstrip("\n").split(" ")
        if p[0] == "N" and len(p) >= 4:
            names[int(p[1])] = (int(p[2]), " ".join(p[3:]))
        elif p[0] == "S" and len(p) == 8:
            v = [int(x) for x in p[1:]]
            events.append(("S",) + tuple(v))
            if v[4] & 0x80:
                idle.add(v[2])
        elif p[0] == "W" and len(p) == 6:
            events.append(("W",) + tuple(int(x) for x in p[1:]))
        elif p[0] == "W" and len(p) == 2:
            wrapped = int(p[1]) > 0
    # Linux numbers: idle is 0; threads that are not ours get 900000 and up, and no name
    renumbered, threads = {}, {0: (0, "swapper")}

    def thread(ident):
        if ident in idle:
            return 0
        if ident not in renumbered:
            small = ident < 900000 and ident in names
            new = ident if small else 900000 + len(renumbered)
            renumbered[ident] = new
            threads[new] = names[ident] if ident in names else (new, "other")
        return renumbered[ident]

    events.sort(key=lambda e: e[1])
    records, started = [], {}
    for e in events:
        if e[1] > end:
            continue
        if e[0] == "S":
            _, t, cpu, prev, prev_prio, state, nxt, next_prio = e
            prev, nxt = thread(prev), thread(nxt)
            comm = lambda tid, cpu: "swapper/%d" % cpu if not tid else threads[tid][1]
            if not state & 1 or not prev:                      # XNU TH_WAIT: it blocked
                linux = 0
            else:
                linux = 16 if state & 0x10 else 2 if state & 8 else 1
            if prev and cpu in started:
                records.append((t, cpu, "sched_stat_runtime", prev,
                                cstr_field(comm(prev, cpu)) + struct.pack("<iiQ", prev, 0, t - started[cpu])))
            started[cpu] = t
            records.append((t, cpu, "sched_switch", prev,
                            cstr_field(comm(prev, cpu)) + struct.pack("<iiq", prev, prev_prio, linux)
                            + cstr_field(comm(nxt, cpu)) + struct.pack("<ii", nxt, next_prio)))
        else:
            _, t, cpu, waker, woken, prio = e
            waker, woken = thread(waker), thread(woken)
            if woken:
                records.append((t, cpu, "sched_wakeup", waker,
                                cstr_field(threads[woken][1]) + struct.pack("<iiii", woken, prio, -1, 0)))      # -1: macOS does not log the target CPU
    write_sched_data(outpath, records, {t: v for t, v in threads.items() if t})
    return len(records), wrapped
