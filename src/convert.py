"""Turn recorder output into perf.data plus one AArch64 ELF per Mach-O image, so that
Linux perf can symbolize, show source lines and annotate."""
import bisect, ctypes, glob, hashlib, os, struct, subprocess, tempfile

ARM64 = 0x0100000C
CONTEXT_USER = (1 << 64) - 512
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
    segs, sects, symtab, off = {}, {}, None, base + 32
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
        off += size
    return segs, sects, symtab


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


def load_image(path, load):
    """-> (text_vmaddr, text_size, text_bytes, {addr: name}, {elf_section: bytes})"""
    dwarf = {}
    if not 0x180000000 <= load < 0x300000000:
        read = file_reader(path)
        segs, sects, st = parse_macho(read)
        vm, vmsize, fileoff, filesize = segs["__TEXT"]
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
            _, dsects, _ = parse_macho(dread)
            for (seg, name), (_, size, off) in dsects.items():
                if seg == "__DWARF":
                    elf = "." + name[2:]
                    elf = ".debug_str_offsets" if elf == ".debug_str_offs" else elf
                    dwarf[elf] = dread(off, size)
    else:
        # In the dyld shared cache, which every process (us too) maps at the same address.
        mem = lambda off, size: ctypes.string_at(off, size)
        segs, sects, st = parse_macho(mem, load)
        vm, vmsize = segs["__TEXT"][:2]
        myslide = load - vm
        text = ctypes.string_at(load, vmsize)
        lv, _, lf, _ = segs["__LINKEDIT"]
        link = lv + myslide - lf
        syms = symbols(mem, st, link, link, vm, vm + vmsize)
    return vm, vmsize, text, syms, dwarf


TEXT_OFF = 0x10000


def write_elf(out, vm, vmsize, text, syms, dwarf):
    addrs = sorted(syms)
    strtab, symtab = bytearray(b"\0"), bytearray(24)
    for i, a in enumerate(addrs):
        end = addrs[i + 1] if i + 1 < len(addrs) else vm + vmsize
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


def fill_text(elf, vm, vmsize, text, syms, hits):
    """Write the code of every function containing one of the addresses in hits."""
    starts = sorted(syms)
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
    for ev, pid, tid, time, ip, chain, weight in sorted(samples, key=lambda s: s[3]):
        body = struct.pack("<QQIIQQ", ev + 1, ip, pid, tid & 0xFFFFFFFF, time, weight)
        if callchain:
            body += struct.pack("<QQ", len(chain) + 1, CONTEXT_USER) + struct.pack("<%dQ" % len(chain), *chain)
        data += rec(9, 2, body)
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
            raw.append((int(p[0]), int(p[1]), int(p[2]), int(p[3]), int(p[4], 16), [int(x, 16) & 0x7FFFFFFFFFFF for x in p[5:]], period[int(p[0])]))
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
                vm, vmsize, text, syms, dwarf = load_image(path, load)
                key = hashlib.sha1(path.encode() + text).hexdigest()[:16]
                dest = os.path.join(SYMBOLS, key)
                os.makedirs(dest, exist_ok=True)
                elf = os.path.join(dest, os.path.basename(path))
                if not os.path.exists(elf):
                    write_elf(elf, vm, vmsize, text, syms, dwarf)
                loaded[path] = (vmsize, elf, vm, sorted(syms))
                contents[path] = (text, syms)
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

    used, samples = set(), []
    for ev, pid, tid, time, pc, frames, weight in raw:
        if not pc:                                     # timer sample: the stack's top is the PC
            if not frames:
                continue
            pc = frames[0]
        chain = [pc]
        if len(frames) >= 2:
            # kperf layout: [pc, return addresses..., link register]. A leaf function has no
            # frame of its own, so its caller is only in the link register.
            body, lr = frames[1:-1], frames[-1]
            if lr and (not body or lr != body[0]) and function(pid, lr) not in (None, function(pid, pc)):
                body = [lr] + body
            chain += [a for a in body if a]
        for a in (chain if callchain else chain[:1]):
            hit = image_at(pid, a)
            if hit:
                used.add((pid,) + hit)
                hits.setdefault(hit[1], set()).add(a - hit[0] + loaded[hit[1]][2])
        samples.append((ev, pid, tid, time, pc, chain, weight))
    for path, addrs in hits.items():
        vmsize, elf, vm, _ = loaded[path]
        fill_text(elf, vm, vmsize, *contents[path], addrs)
    maps = [(pid, load, loaded[path][0], TEXT_OFF, loaded[path][1]) for pid, load, path in sorted(used)]
    write_perf_data(outpath, events, comm, maps, samples, callchain)
    return len(samples)
