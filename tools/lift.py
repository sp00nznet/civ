#!/usr/bin/env python3
"""
lift.py - lift Sid Meier's Civilization (DOS, 1991) to C.

    py tools/lift.py [FOLDER]      # FOLDER holds CIV.EXE and its drivers; default game/

  1. unpack      CIV.EXE's root is EXEPACKed (pcrecomp tools/drm/unexepack.py);
                 its 23 Microsoft overlays are made resident (place_overlays);
                 the graphics and sound drivers become segments of their own.
  2. discover    recursive descent from the entry point, following calls by
                 decoding them, plus stored code pointers, plus whatever a
                 previous run logged as a dispatch miss.
  3. lift        pcrecomp lift16.Lifter, one C function per entry point. A
                 function is the closure of everything reachable from its entry
                 without a call, so shared tails are simply lifted twice.
  4. emit        work/civ/gen/: chunked C, prototypes, segment constants, and
                 the address -> function table indirect calls go through.

From the Stunts recomp's lifter. The output is generated from the retail binary
and is never committed.
"""
import filecmp
import json
import re
import shutil
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Where the program image goes in guest memory. DOS would put the PSP wherever
# the last TSR ended; this is a clean machine, so it goes low, and the game gets
# everything from just above the image to A000 for its heap. Baked into the
# lifted C (relocated segment immediates), so the runtime must agree:
# src/dos.c LOAD_SEG.
PSP_SEG = 0x0100
LOAD_SEG = PSP_SEG + 0x10

NL = chr(10)
CHUNK = 30          # functions per generated .c file: MSVC is slow on huge TUs


def _pcrecomp_home():
    """PCRECOMP_HOME, else a sibling checkout -- never one person's drive."""
    env = os.environ.get('PCRECOMP_HOME')
    cands = [env] if env else []
    for up in (os.path.dirname(ROOT), os.path.dirname(os.path.dirname(ROOT))):
        cands += [os.path.join(up, n) for n in ('pcrecomp', 'pcrecomp-main')]
    for c in cands:
        if c and os.path.isfile(os.path.join(c, 'tools', 'lift', 'codeblob16.py')):
            return os.path.abspath(c)
    sys.exit('cannot find the pcrecomp toolkit; set PCRECOMP_HOME to a checkout of\n'
             '  https://github.com/sp00nznet/pcrecomp')


PCR = _pcrecomp_home()
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
for sub in ('disasm', 'lift', 'drm'):
    sys.path.insert(0, os.path.join(PCR, 'tools', sub))
import decode16                     # noqa: E402
decode16.WRAP_NEAR_TARGETS = True   # IP arithmetic wraps inside the segment
decode16.EMU87_INTS = True          # Borland emulator INT 34h-3Dh are x87 ops (BuildTables, CalcProjection)
from decode16 import Decoder, OpType  # noqa: E402
import lift16                       # noqa: E402
from lift16 import Lifter           # noqa: E402
import codeblob16                   # noqa: E402
import unexepack                    # noqa: E402

TERMINATORS = {'ret', 'retf', 'iret', 'hlt'}
JCC = {'jo', 'jno', 'jb', 'jae', 'je', 'jne', 'jbe', 'ja', 'js', 'jns', 'jp',
       'jnp', 'jl', 'jge', 'jle', 'jg', 'loop', 'loopz', 'loopnz', 'jcxz'}


# Borland VROOMM overlays (an `FBOV` block after the load image) are made
# resident by pcrecomp tools/drm/vroomm.py: every overlay gets a fixed home in
# upper memory nothing else uses (C000-DFFF, F100-FFEF, and the monochrome text
# area B000-B7FF), and its INT 3Fh entries become far jumps.
OVL_REGIONS = [(0xC000, 0xE000), (0xF100, 0xFFFF), (0xB000, 0xB800)]   # runtime paragraphs [start, end)


def place_overlays(im, raw, end):
    placed = vroomm.place(im.img, im.relocs, raw, end, LOAD_SEG, OVL_REGIONS)
    print(f'  overlays: {len(placed)} placed resident, {sum(p[2] for p in placed)} bytes, '
          f'{sum(p[3] for p in placed)} entries')
    return placed


CURSOR_SLOTS, CURSOR_CALL = (0x75F, 0xB00), 0x724     # Image.cursor_slot
OVL_LINK = 0x2389        # the paragraph all 23 overlays are linked at (one at a time, in DOS)


def place_overlays(im, raw, end):
    """Microsoft overlays (LINK's parenthesised modules): after the root, each
    overlay is its own MZ block, one code segment linked at OVL_LINK, and the
    root and the overlays call into them with `int 3Fh / db overlay / dw offset`
    -- five bytes, the size of a far call. Give every overlay its own home in
    upper memory, relocate it there, and make each of those calls a plain far
    call. The overlay manager then never runs."""
    homes, blocks = {}, []
    regions = [list(r) for r in OVL_REGIONS]
    p = end
    while raw[p:p + 2] == b'MZ':
        h = struct.unpack_from('<14H', raw, p)
        size = h[2] * 512 - ((512 - h[1]) if h[1] else 0)
        blocks.append((h[13], raw[p + h[4] * 16:p + size],
                       [struct.unpack_from('<HH', raw, p + h[12] + 4 * i) for i in range(h[3])]))
        p += (size + 511) // 512 * 512
    for num, code, rel in sorted(blocks, key=lambda b: -len(b[1])):
        paras = (len(code) + 15) // 16
        r = next(r for r in regions if r[1] - r[0] >= paras)
        seg = r[0] - LOAD_SEG
        r[0] += paras
        if len(im.img) < (seg + paras) * 16:
            im.img.extend(bytes((seg + paras) * 16 - len(im.img)))
        im.img[seg * 16:seg * 16 + len(code)] = code
        for o, s in rel:
            assert s == OVL_LINK, f'overlay {num}: relocation in segment {s:04X}'
            im.relocs.append((o, seg))
        homes[num] = (seg, len(code))
    n = 0
    spans = [(0, OVL_LINK * 16)] + [(s * 16, s * 16 + l) for s, l in homes.values()]
    for lo, hi in spans:
        p = im.img.find(b'\xcd\x3f', lo, hi)
        while p >= 0:
            num, off = im.img[p + 2], struct.unpack_from('<H', im.img, p + 3)[0]
            # the target must open a function: some overlay routines have no
            # frame, so ask only that the byte before it ended one
            if num in homes and off < homes[num][1] and (
                    off == 0 or im.img[homes[num][0] * 16 + off - 1] in (0xCB, 0x90, 0xC3, 0x00)):
                im.img[p:p + 5] = b'\x9a' + struct.pack('<HH', off, homes[num][0])
                im.relocs.append(((p + 3) & 15, (p + 3) >> 4))
                n += 1
            else:
                print(f'  overlays: CD 3F at {p:05X} is not a call ({num}:{off:04X})')
            p = im.img.find(b'\xcd\x3f', p + 2, hi)
    print(f'  overlays: {len(homes)} placed resident, {sum(l for _, l in homes.values())} bytes, {n} calls')
    return [(-1 << 24, s, l, 0) for s, l in homes.values()]


# The loadable drivers (INT 21h/4B03h): MZ files with a table of near entry
# points at 32h, their count at 30h. The game copies the table into its own
# jump slots. Each is lifted from its file as a segment of its own; the host
# binds that segment when the game loads the file (src/dos.c).
DRIVERS = ['MISC.EXE', 'MGRAPHIC.EXE', 'EGRAPHIC.EXE', 'TGRAPHIC.EXE',
           'NSOUND.CVL', 'ISOUND.CVL', 'TSOUND.CVL', 'ASOUND.CVL', 'RSOUND.CVL']


def load_drivers(im, folder):
    out = []
    for k, name in enumerate(DRIVERS):
        raw = open(os.path.join(folder, name), 'rb').read()
        h = struct.unpack_from('<14H', raw, 0)
        code = raw[h[4] * 16:h[2] * 512 - ((512 - h[1]) if h[1] else 0)]
        b = codeblob16.Blob(0, codeblob16.VIRT_BASE + 0x1000 * k, code + bytes(0x10000 - len(code)))
        cseg, dseg, _, _, count = struct.unpack_from('<5H', code, 0x28)
        assert cseg == 0, name
        b.entries = {struct.unpack_from('<H', code, 0x32 + 2 * i)[0] for i in range(count)}
        b.name, b.code_end = name, dseg * 16           # its data follows its code
        for i in range(h[3]):
            o, s = struct.unpack_from('<HH', raw, h[12] + 4 * i)
            im.blob_relocs.add(b.virt * 16 + s * 16 + o)
        im.blobs[b.virt] = b
        out.append(b)
    return out


class Image:
    def __init__(self, path):
        whole = open(path, 'rb').read()
        h = struct.unpack_from('<14H', whole, 0)
        root = h[2] * 512 - ((512 - h[1]) if h[1] else 0)
        raw = unexepack.unpack(whole[:root])                 # the root is EXEPACKed, the overlays are not
        self.exe = raw
        h = struct.unpack_from('<14H', raw, 0)
        self.hdr = h[4] * 16
        end = h[2] * 512 - ((512 - h[1]) if h[1] else 0)     # the load image; what follows is not loaded
        self.img = bytearray(raw[self.hdr:end])
        self.ss, self.sp, self.ip, self.cs = h[7], h[8], h[10], h[11]
        self.relocs = [struct.unpack_from('<HH', raw, h[12] + 4 * i) for i in range(h[3])]
        self.blob_relocs = set()
        self.overlays = place_overlays(self, whole, (root + 511) // 512 * 512)
        # Linear positions of the relocated words, and what is stored there.
        self.reloc_at = {s * 16 + o for o, s in self.relocs}
        # MSC crt0, with the overlay manager's: push ds / mov ax, DGROUP / mov ds, ax
        e = self.cs * 16 + self.ip
        assert self.img[e:e + 2] == b'\x1e\xb8', 'not the MSC crt0 entry'
        self.dgroup = struct.unpack_from('<H', self.img, e + 2)[0]
        self._dec = {}
        self.blobs = {}                       # virtual cs -> codeblob16.Blob

    def code(self, cs):
        """What a linear index into cs's code reads: the image, or a blob's."""
        b = self.blobs.get(cs)
        return b.image() if b else self.img

    def cursor_slot(self, ip):
        """Some driver slots (0000:075F, 7 bytes each) are `call 0724 / dd driver
        routine` instead of a jump: the helper takes its return address as the
        address of that pointer, and redraws the mouse cursor around the call."""
        d = self.img
        return (CURSOR_SLOTS[0] <= ip < CURSOR_SLOTS[1] and d[ip] == 0xE8 and d[ip + 3:ip + 7] == bytes(4)
                and (ip + 3 + struct.unpack_from('<h', d, ip + 1)[0]) == CURSOR_CALL)

    def decode(self, cs, ip):
        for back in (0, 1):
            if cs == 0 and self.cursor_slot(ip - back):       # push the pointer's address; jump, as nothing returns here
                j = decode16.Instruction()
                j.address, j.offset, j.length, j.raw = ip, ip, 1, bytes(1)
                j.mnemonic = 'jmp' if back else 'push'
                j.op1 = (decode16.Operand(type=OpType.REL16, disp=CURSOR_CALL, size=2) if back
                         else decode16.Operand(type=OpType.IMM16, disp=ip + 3, size=2))
                return j
        d = self._dec.get(cs)
        if d is None:
            b = self.blobs.get(cs)
            src = b.data[:b.code_end] if b else self.img[cs * 16:cs * 16 + 0x10000]
            d = self._dec[cs] = Decoder(src, cs * 16)
        d.pos = ip
        try:
            ins = d.decode_one()
        except (IndexError, KeyError):
            return None
        o = ins.op1 if ins is not None else None
        if o is not None and o.type == OpType.FAR:
            if cs in self.blobs and ins.offset + ins.length - 2 in self.blob_relocs:
                o.far_seg += cs                     # a far call inside a driver
            elif ins.raw[-5:] == b'\xea\0\0\0\0' and ins.offset + 3 not in self.reloc_at:
                # `jmp far 0:0`: a slot the driver loader fills in (0000:0B62).
                # Jump through its operand as it stands in memory.
                ins.op1 = decode16.Operand(type=OpType.MEM, disp=(ip + 1) & 0xFFFF, size=4, seg='cs')
        return ins


def jump_table(img, fn, ins):
    """Arms of a Borland switch, `jmp word cs:[bx+disp]`, as IPs.

    Dense:  cmp bx, N / ja default / shl bx,1 / jmp cs:[bx+table]
    Sparse: mov cx, N / mov bx, values / ... loop ... / jmp cs:[bx+N*2]
            (the arm offsets follow the N case values; N*4 when they are dwords)
    The bound comes from the code in front of the jump; without one the table
    is not trusted, and the jump goes to the runtime dispatcher instead.
    """
    o = ins.op1
    if not (o and o.type == OpType.MEM and o.base == 'bx' and not o.index
            and o.seg == 'cs'):
        return None
    prev = [fn[a] for a in sorted(fn) if ins.address - 48 <= a < ins.address]
    bound = bx_imm = cx_imm = None
    for j in prev[-16:]:
        if not (j.op1 and j.op1.type == OpType.REG16 and j.op2
                and j.op2.type in (OpType.IMM8, OpType.IMM16)):
            continue
        reg = repr(j.op1)
        if j.mnemonic == 'cmp':
            bound = (j.op2.disp & 0xFFFF) + 1
        elif j.mnemonic == 'mov' and reg == 'bx':
            bx_imm = j.op2.disp & 0xFFFF
        elif j.mnemonic == 'mov' and reg == 'cx':
            cx_imm = j.op2.disp & 0xFFFF
    # Sparse: the arms follow the case values -- one word per case for a
    # 16-bit switch, two (low words, then high words) for a 32-bit one.
    if bx_imm is not None and cx_imm and (o.disp & 0xFFFF) in (cx_imm * 2, cx_imm * 4):
        bound, start = cx_imm, (bx_imm + o.disp) & 0xFFFF
    else:
        start = o.disp & 0xFFFF
    if not bound or bound > 0x1000:
        return None
    base = ins.offset - ins.address               # cs * 16
    return [struct.unpack_from('<H', img, base + ((start + 2 * k) & 0xFFFF))[0]
            for k in range(bound)]


def discover(im, extra):
    """{linear entry: cs}, {linear entry: {ip: Instruction}}, {entry: {jmp ip: arms}}"""
    entries = {}
    work = []

    def add(cs, ip):
        lin = cs * 16 + ip
        ovl = getattr(im, 'overlays', ())
        # An overlay stub's header and entry table are data, except the (patched)
        # entries themselves -- which win: a one-entry stub's entry can share its
        # bytes with the next stub's header (1C6B:0020 is 1C6D's first five).
        entry = any(s + 0x20 <= lin < s + 0x20 + 5 * n and (lin - s - 0x20) % 5 == 0 for s, _, _, n in ovl)
        if not entry and any(s - 0x20 <= lin < s + 0x20 + 5 * n for s, _, _, n in ovl):
            return
        if cs in im.blobs:
            pass
        elif lin >= im.dgroup * 16 and not any(s * 16 <= lin < s * 16 + n    # code ends where DGROUP
                                             for _, s, n, _ in getattr(im, 'overlays', ())):  # begins, but for overlays
            return
        if lin not in entries:
            entries[lin] = cs
            work.append(lin)

    def driver_table(cs, fn, ins):
        """A sound driver's `jmp/call word cs:[bx+T]`: tune and voice tables of
        near pointers. `and bx, 6` in front bounds it; otherwise it runs up to
        the first routine it names that lies beyond it, or a word that is not code."""
        o, b = ins.op1, im.blobs[cs]
        if not (o and o.type == OpType.MEM and o.seg == 'cs' and o.base):
            return
        t = o.disp & 0xFFFF
        end = b.code_end
        for a in fn:
            j = fn[a]
            if ins.address - 8 <= a < ins.address and j.mnemonic == 'and' and j.op2.type in (OpType.IMM8, OpType.IMM16):
                end = t + (j.op2.disp & 0xFF) + 2
        p = t
        while p + 2 <= end:
            v = b.data[p] | b.data[p + 1] << 8
            if not (0 < v < b.code_end):
                break
            if v > t:
                end = min(end, v)
            add(cs, v)
            p += 2

    add(im.cs, im.ip)
    # Recovered pointers wait until everything reachable by calls has been
    # walked: a call states its target's CS, a stored pointer only implies one,
    # and the first CS an address is reached with is the one it keeps.
    pending = sorted(extra)

    bodies, tables, bad = {}, {}, []
    codesegs = set()
    while work or pending:
        if not work:
            for cs, ip in pending:
                add(cs, ip)
            pending = []
            continue
        lin = work.pop()
        cs = entries[lin]
        codesegs.add(cs)
        fn, tbl = {}, {}
        todo = [lin - cs * 16]
        while todo:
            ip = todo.pop()
            if ip in fn:
                continue
            ins = im.decode(cs, ip)
            if ins is None or ins.mnemonic == 'db':
                bad.append((cs, ip, lin))
                continue
            fn[ip] = ins
            m, o = ins.mnemonic, ins.op1
            nxt = (ip + ins.length) & 0xFFFF
            if m == 'jmp far' and o is not None and o.type == OpType.FAR:
                add(o.far_seg, o.disp)                # an overlay stub entry, among others
                continue
            if m in TERMINATORS or m == 'jmp far':
                continue
            if m == 'jmp':
                if o.type in (OpType.REL8, OpType.REL16):
                    todo.append(o.disp & 0xFFFF)
                elif o.type == OpType.FAR:
                    add(o.far_seg, o.disp)
                else:
                    arms = jump_table(im.code(cs), fn, ins)
                    if cs in im.blobs:
                        driver_table(cs, fn, ins)
                    if arms:
                        tbl[ip] = arms
                        todo.extend(arms)
                continue
            if m in JCC:
                todo.append(o.disp & 0xFFFF)
            elif m == 'call' and o and o.type == OpType.REL16:
                add(cs, o.disp & 0xFFFF)
            elif m == 'call' and o and o.type == OpType.FAR:
                add(o.far_seg, o.disp)
            elif m == 'call' and cs in im.blobs:
                driver_table(cs, fn, ins)
            todo.append(nxt)
        bodies[lin] = fn
        tables[lin] = tbl
    return entries, bodies, tables, codesegs, bad


# How a function in this program starts, when something stores a pointer to
# it rather than calling it: a Borland frame, `enter`, or the register saves
# that open an interrupt handler or a hand-written asm routine.
# The first group is distinctive enough to make a segment code on its own;
# the second only counts inside a segment already known to be code.
STRONG_SIGS = tuple(bytes(x) for x in (
    (0x55, 0x8B, 0xEC), (0x50, 0x53, 0x51, 0x52), (0x66, 0x56, 0x66, 0x57), (0x66, 0x60)))
ENTRY_SIGS = STRONG_SIGS + tuple(bytes(x) for x in (
    (0xC8,), (0x1E, 0x50), (0x60,), (0x1E, 0x56, 0x57), (0x56, 0x57),
    (0x1E, 0xB8)))                               # push ds / mov ax, DGROUP


def code_pointers(im, entries, bodies, codesegs, tables=False):
    """Entry points nothing calls directly, found from where their address is
    stored. Every one of these used to surface at run time as a dispatch miss:

      far, in data      a relocated code segment with its offset in front of it:
                        the actor state tables, the menu handler tables
      far, in code      a relocated code-segment immediate with the offset as a
                        neighbouring immediate -- `push seg / push off` is how
                        setvect() gets the timer, keyboard and SB handlers
      near, in code     `mov ax, offset` / `push offset` of a routine in the
                        same segment: atexit-style callbacks
      near, in DGROUP   the Borland runtime's own vectors (_INIT_ records,
                        _exitbuf and friends) into its code segment

    The near forms are only taken when the target opens like a function
    (ENTRY_SIGS); a plain immediate is far more often a number."""
    out = set()
    img = im.img

    # A near pointer can only name code in its own segment, which ends where
    # the next one begins. Without this a word that happens to point at a
    # prologue in a later segment becomes an entry with the wrong CS -- and
    # every near call and cs: read inside it resolves against that CS. (Planet
    # Strike's `push cs / call 000Fh` landed in the startup code and ran main
    # a second time.)
    known = sorted(codesegs)

    def seg_end(seg):
        for _, s, n, _ in im.overlays:
            if s == seg:
                return s * 16 + n
        later = [c for c in known if c > seg]
        return min(later[0] if later else im.dgroup, im.dgroup) * 16

    def opens_function(seg, off, sigs=ENTRY_SIGS):
        t = seg * 16 + off
        if seg in codesegs and t >= seg_end(seg):
            return False
        return t < len(img) and img[t:t + 4].startswith(sigs) and im.decode(seg, off)

    # bytes the walk decoded as instructions: a relocation there is an
    # immediate, handled below; anywhere else it is data
    covered = {ins.offset + k for body in bodies.values() for ins in body.values()
               for k in range(ins.length)}
    for p in sorted(im.reloc_at):
        seg = struct.unpack_from('<H', img, p)[0]
        if seg in codesegs and p >= 2 and p not in covered:
            off = struct.unpack_from('<H', img, p - 2)[0]
            if seg * 16 + off < seg_end(seg) and im.decode(seg, off) is not None:
                out.add((seg, off))

    for lin, body in bodies.items():
        cs = entries[lin]
        seq = [body[a] for a in sorted(body)]
        for i, ins in enumerate(seq):
            imms = [o for o in (ins.op1, ins.op2) if o is not None and o.type == OpType.IMM16]
            if ins.mnemonic not in ('mov', 'push') or not imms:
                continue
            v = imms[-1].disp & 0xFFFF
            at = ins.offset + ins.length - 2
            if at in im.reloc_at:
                if v < im.dgroup:                       # maybe a far pointer's segment half
                    for j in seq[max(0, i - 3):i + 4]:
                        for o in (j.op1, j.op2):
                            if (j is not ins and o is not None and o.type == OpType.IMM16
                                    and j.mnemonic in ('mov', 'push')):
                                off = o.disp & 0xFFFF
                                # a segment nothing calls yet must prove it is code
                                if (im.decode(v, off) is not None if v in codesegs
                                        else opens_function(v, off, STRONG_SIGS)):
                                    out.add((v, off))
            elif opens_function(cs, v):
                out.add((cs, v))

    seg0 = min(codesegs)
    for p in range(im.dgroup * 16, len(img) - 1):
        v = img[p] | img[p + 1] << 8
        if v and opens_function(seg0, v):
            out.add((seg0, v))

    # Borland's _INIT_/_EXIT_ lists: 6-byte records {type, priority, offset,
    # segment 0} the startup walks and far-calls through its own CS. The
    # zero segment carries no relocation, so the scan above cannot see them.
    # c0 ends each list with `mov di, <end>`; walk back from every such end.
    ip = 0
    for _ in range(200):
        ins = im.decode(seg0, ip)
        if ins is None:
            break
        o = ins.op2
        if ins.mnemonic == 'mov' and repr(ins.op1) == 'di' and o is not None and o.type == OpType.IMM16:
            end = im.dgroup * 16 + (o.disp & 0xFFFF)
            r = end - 6
            while r >= im.dgroup * 16 and img[r] in (0, 1, 2, 0xFF) and img[r + 4:r + 6] == bytes(2):
                off = img[r + 2] | img[r + 3] << 8
                if not im.decode(seg0, off):
                    break
                out.add((seg0, off))
                r -= 6
        ip += ins.length

    # Tables of near pointers inside a code segment, walked with lodsw/call ax
    # (the video-card probe list): runs of three or more words in bytes the
    # walk never decoded, each naming a decodable, not-yet-walked spot in the
    # same segment that the instruction before cannot fall into. Only once
    # the walk has converged -- before that, most of the image is "not
    # decoded" and data passes for tables by the thousand.
    if not tables:
        return out

    def after_exit(img, t):
        return (img[t - 1] in (0xC3, 0xCB, 0xCF) or img[t - 3] in (0xC2, 0xCA, 0xE9)
                or img[t - 2] == 0xEB)

    starts = sorted(c for c in codesegs if c not in im.blobs) + [im.dgroup]
    spans = [(cs, cs * 16, min(nxt * 16, cs * 16 + 0x10000, len(im.img) - 1), im.img)
             for cs, nxt in zip(starts, starts[1:])]
    found = []
    for cs, lo, hi, img in spans:
        p = lo
        while p < hi - 6:
            best = None
            for stride in (2, 3, 4):                  # bare words, or word + flag fields
                run, q = [], p
                while q + 1 < hi and q not in covered and q + 1 not in covered:
                    v = img[q] | img[q + 1] << 8
                    t = lo + v
                    if not (lo <= t < hi and t not in covered and not (p <= t < q + stride)
                            and after_exit(img, t) and im.decode(cs, v)):
                        break
                    run.append(v)
                    q += stride
                if len(set(run)) >= 3 and (best is None or len(run) > len(best[0])):
                    best = (run, q)
            if best:
                out.update((cs, v) for v in best[0])
                found.append((cs, p, best[0]))
                p = best[1]
            else:
                p += 1
    if os.environ.get('LIFT_SHOW_TABLES'):
        for cs, p, run in found:
            print(f'  table {cs:04X}:{p - cs * 16:04X} -> ' + ' '.join(f'{v:04X}' for v in run))
    return out


WRITES = {'mov', 'add', 'sub', 'adc', 'sbb', 'and', 'or', 'xor', 'inc', 'dec',
          'not', 'neg', 'shl', 'sal', 'shr', 'sar', 'rol', 'ror', 'pop', 'xchg'}


def smc_targets(entries, bodies):
    """Linear addresses the code writes through a constant `cs:` address --
    the self-modifying inner loops patch their own immediates this way."""
    out = set()
    for lin, body in bodies.items():
        cs = entries[lin]
        for ins in body.values():
            o = ins.op1
            if (ins.mnemonic in WRITES and o is not None and o.type in (OpType.MEM, OpType.MOFFS)
                    and o.seg == 'cs' and not o.base and not o.index):
                for k in range(o.size or 2):
                    out.add(cs * 16 + ((o.disp + k) & 0xFFFF))
                    SMC_WRITERS[cs * 16 + ((o.disp + k) & 0xFFFF)] = (lin, cs, ins.offset, repr(ins))
    return out


SMC_WRITERS = {}


def smc_operands(insts, smc, cs):
    """The self-modification lift16 has no form for, as (marker -> C) rewrites:
    a patched displacement (`jmp far cs:[x]`, x stored by the code before it)
    and a patched ALU opcode (the graphics drivers turn `mov es:[di], al` into
    xor, or, and). The operand gets a displacement of its own to be found by."""
    out = []
    for i in insts:
        o, end = i.op1, i.offset + i.length
        live = [k for k in range(i.length) if i.offset + k in smc]
        if not live or o is None or o.type not in (OpType.MEM, OpType.MOFFS):
            continue
        at = lambda k: (i.offset + k - cs * 16) & 0xFFFF
        if i.mnemonic in ('jmp far', 'call far', 'jmp', 'call') and not o.base and live == [i.length - 2, i.length - 1]:
            o.disp = at(i.length - 2)
            out.append((f'_o=0x{o.disp:X};', f'_o=mem_read16(cpu, SEG_{cs:04X}, 0x{o.disp:X});'))
        elif i.raw[:1] == b'\x26' and live == [1] and i.length == 3 and i.op2.type == OpType.REG8 and o.base == 'di':
            o.disp = 0x5000 + len(out)                  # a marker; the line is replaced
            out.append((f'cpu->di + 0x{o.disp:X}', f'    smc_alu8(cpu, mem_read8(cpu, SEG_{cs:04X}, 0x{at(1):X}), '
                        f'cpu->es, cpu->di, cpu->{i.op2!r});  /* patched opcode */'))
    return out


def load_misses(path, live=False):
    """seg:off lines, as image segments -- or as written (live) when asked."""
    out = set()
    if os.path.exists(path):
        for line in open(path):
            line = line.strip()
            if ':' in line:
                s, o = line.split(':')[:2]
                seg = int(s, 16) - (0 if live else LOAD_SEG)
                if 0 <= seg < 0x10000:
                    out.add((seg, int(o, 16)))
    return out


def load_driver_misses(work):
    """NAME:off lines: a jump into a driver that no lifted function covers."""
    p = os.path.join(work, 'driver_misses.txt')
    if not os.path.exists(p):
        return set()
    return {(n, int(o, 16)) for n, o in (l.strip().split(':') for l in open(p) if ':' in l)}


def main():
    game = 'civ'
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'game')
    exe = 'CIV.EXE'
    src = os.path.join(folder, exe)
    if not os.path.exists(src):
        sys.exit(f'{src} not found: put your own copy of Civilization (DOS, 474.01 or so) in game/, '
                 'or give its folder: py tools/lift.py FOLDER')
    work = os.path.join(ROOT, 'work', game)
    out = os.path.join(work, 'gen')
    os.makedirs(out, exist_ok=True)

    im = Image(src)
    open(os.path.join(work, 'unpacked.exe'), 'wb').write(im.exe)
    # Anything a previous run jumped to that had no lifted function. Local to
    # this checkout (work/ is never committed); see docs/lifting.md.
    # tools/<game>_seeds.txt is the same list, committed (addresses only), so
    # a fresh clone lifts what the tested build lifted without play-and-relift
    # rounds.
    live = load_misses(os.path.join(work, 'misses.txt'), live=True)
    live |= load_misses(os.path.join(ROOT, 'tools', f'{game}_seeds.txt'), live=True)
    blobs = load_drivers(im, folder)
    extra = {(seg - LOAD_SEG, off) for seg, off in live if 0 <= seg - LOAD_SEG < 0x10000}
    for b in blobs:
        extra |= {(b.virt, o) for o in b.entries}
        extra |= {(b.virt, o) for n, o in load_driver_misses(work) if n == b.name}

    # Walk from the entry point, then add the stored code pointers the walk
    # makes visible and walk again until nothing new turns up.
    fps = set()
    for final in (False, True):
        while True:
            entries, bodies, tables, codesegs, bad = discover(im, extra | fps)
            more = code_pointers(im, entries, bodies, codesegs, tables=final) - fps
            if not more:
                break
            fps |= more

    print(f'{exe}: DGROUP {im.dgroup:04X}, {len(codesegs)} code segments, '
          f'{len(entries)} functions, {sum(len(b) for b in bodies.values())} '
          f'instructions lifted, {len(fps)} stored code pointers, '
          f'{len(extra)} extra entries, {sum(len(t) for t in tables.values())} switch tables')
    if bad:
        print(f'  {len(bad)} undecodable targets, first: '
              + ', '.join(f'{c:04X}:{i:04X} (in fn_{l:05X})' for c, i, l in bad[:5]))

    names = {lin: f'fn_{lin:05X}' for lin in entries}
    lifter = Lifter(known_funcs=names, reloc_words=im.reloc_at, load_seg=LOAD_SEG)
    lifter.far_base = 0
    lifter.dispatch = True
    lifter.iret_frame = True
    lifter.x87 = True
    lifter.smc_imm = smc_targets(entries, bodies)
    # A driver's own segment words are relocated when it is loaded, so read them live.
    for b in im.blob_relocs:
        lifter.smc_imm |= {b, b + 1}
    # A sign-extended imm8 (83/6B/6A) that overlaps a cs: write is code and data
    # sharing bytes (MARIO.BIN: the far heap keeps DS in its code segment, under
    # a long decode of the runtime). lift16 cannot read those from memory, and
    # real self-modification of one is unheard of: keep the constant, say so.
    for lin, body in bodies.items():
        for ins in body.values():
            op = ins.raw.lstrip(bytes([0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65, 0x66, 0x67, 0xF2, 0xF3]))[:1]
            at = ins.offset + ins.length - 1
            if op in (b'\x83', b'\x6b', b'\x6a') and at in lifter.smc_imm:
                lifter.smc_imm.discard(at)
                print(f'  smc: imm8 at {at:05X} overlaps a cs: write ({SMC_WRITERS.get(at, ("?",))[-1]}); kept constant')
    print(f'  {len(lifter.smc_imm)} self-modified code bytes')
    lift16.DIV0_FN = 'recomp_div0'

    # The drivers' text routines drop their own return address and leave through
    # their caller's exit when there is nothing to draw: near routines (they end
    # in `ret`, or `jmp si` with the return address in si) that can also reach
    # the caller's `retf`. A call to one returns at once if the stack comes back
    # above where it was.
    leavers = '|'.join(names[lin] for lin in entries if entries[lin] in im.blobs
                       and any(i.mnemonic == 'retf' for i in bodies[lin].values())
                       and any(i.mnemonic == 'ret' or i.mnemonic == 'jmp' and repr(i.op1) == 'si'
                               for i in bodies[lin].values()))
    print('  leave through their caller: ' + leavers.replace('|', ' '))
    leave_call = re.compile(r'( +)push16\(cpu, 0xFFFF\);[^\n]*\n +(' + (leavers or '$^') + r')\(cpu\);')

    # Write into a fresh directory, then sync() it over the real one.
    final, out = out, out + '.new'
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)

    order = sorted(entries)
    unhandled = {}
    files = []
    for ci in range(0, len(order), CHUNK):
        chunk = order[ci:ci + CHUNK]
        path = os.path.join(out, f'recomp_{ci // CHUNK:03d}.c')
        files.append(path)
        with open(path, 'w') as f:
            f.write('/* generated by tools/lift.py from your own copy of the game -- do not commit */\n')
            f.write('#include "lifted.h"\n\n')
            for lin in chunk:
                cs = entries[lin]
                insts = [bodies[lin][a] for a in sorted(bodies[lin])]
                insts = _seal_fallthrough(insts)
                lift16._CODE_SEG = f'{cs:04X}'
                lifter.jump_tables = {ip: [cs * 16 + a for a in arms]
                                      for ip, arms in tables[lin].items()}
                patched = smc_operands(insts, lifter.smc_imm, cs)
                try:
                    body = lifter.lift_function(names[lin], insts,
                                                cs * 16, entry_addr=lin - cs * 16)
                except ValueError as e:
                    sys.exit(f'{names[lin]} (cs {cs:04X}): {e}; writers: ' + str([(hex(k), v) for k, v in SMC_WRITERS.items() if abs(k - int(str(e).split()[-1], 16)) < 6]))
                body = leave_call.sub(r'\1{ uint16_t _sp = cpu->sp; push16(cpu, 0xFFFF); \2(cpu); '
                                      r'if ((int16_t)(cpu->sp - _sp) > 0) return; }', body)
                for mark, c in patched:
                    assert mark in body, (names[lin], mark)
                    body = (body.replace(mark, c) if mark.startswith('_o=') else
                            '\n'.join(c if mark in l else l for l in body.split('\n')))
                for line in body.split('\n'):
                    if 'UNHANDLED' in line or 'needs dispatch' in line:
                        k = line.split('/*')[-1].strip(' */')
                        unhandled[k] = unhandled.get(k, 0) + 1
                f.write(body + '\n\n')

    # A far call lift16 could not resolve names a function that does not
    # exist (in practice: bytes decoded past a call that never returns).
    # Define each as a dispatch, which logs a miss if it is ever reached,
    # rather than let the link fail.
    strays = set()
    for path in files:
        strays |= set(re.findall(r'\b(far_[0-9A-F]{4}_[0-9A-F]{4})\(cpu\)', open(path).read()))
    if strays:
        with open(files[-1], 'a') as f:
            for n in sorted(strays):
                f.write(f'void {n}(CPU *cpu) {{ cpu->sp += 4; '
                        f'dispatch_far(cpu, 0x{n[4:8]}, 0x{n[9:13]}); }}\n')
        print(f'  {len(strays)} far calls into nothing (stubbed as dispatch)')
    # The same for a near call to nothing (res_XXXXXX: a linear address).
    near = set()
    for path in files:
        near |= set(re.findall(r'\b(resn?_[0-9A-F]{6})\(cpu\)', open(path).read()))
    near -= set(names.values())
    if near:
        with open(files[-1], 'a') as f:
            f.write('#include <stdio.h>\n')
            for n in sorted(near):
                f.write(f'void {n}(CPU *cpu) {{ cpu->sp += 2; fprintf(stderr, "[miss] near call {n}\\n"); }}\n')
        print(f'  {len(near)} near calls into nothing (stubbed, logged)')
    strays |= near

    with open(os.path.join(out, 'recomp_all.h'), 'w') as f:
        f.write('/* generated by tools/lift.py -- do not commit */\n#pragma once\n')
        for cs in sorted(codesegs):
            if cs not in im.blobs:
                f.write(f'#define SEG_{cs:04X} 0x{(cs + LOAD_SEG) & 0xFFFF:04X}\n')
        f.write(codeblob16.seg_defines(blobs))
        for lin in order:
            f.write(f'void {names[lin]}(CPU *cpu);\n')
        for n in sorted(strays):
            f.write(f'void {n}(CPU *cpu);\n')
    with open(os.path.join(out, 'recomp_dispatch.c'), 'w') as f:
        f.write('/* generated by tools/lift.py -- do not commit */\n#include "lifted.h"\n')
        f.write(f'const uint16_t g_load_seg = 0x{LOAD_SEG:04X};\n')
        f.write(f'const uint16_t g_psp_seg = 0x{PSP_SEG:04X};\n')
        f.write(f'const uint16_t g_entry_cs = 0x{im.cs:04X}, g_entry_ip = 0x{im.ip:04X};\n')
        f.write(f'const uint16_t g_entry_ss = 0x{im.ss:04X}, g_entry_sp = 0x{im.sp:04X};\n')
        f.write(f'const char g_game_id[] = "{game}";\n')
        f.write(f'const unsigned g_func_count = {len(order)};\n')
        f.write(codeblob16.c_tables(blobs))
        f.write('const char *const g_blob_name[] = {' + ', '.join(f'"{b.name}"' for b in blobs) + '};\n')
        f.write('const RecompFunc g_funcs[] = {\n')
        for lin in order:
            f.write(f'  {{0x{lin:05X}, {names[lin]}}},\n')
        f.write('};\n')
    # The load module itself, so the built exe needs only the data files: the
    # code is lifted, but the image's data -- DGROUP, the far tables -- is
    # loaded and relocated at boot exactly as DOS would.
    with open(os.path.join(out, 'image.c'), 'w') as f:
        f.write('/* generated by tools/lift.py -- do not commit */' + NL + '#include <stdint.h>' + NL)
        f.write(f'const unsigned g_image_len = {len(im.img)};' + NL)
        f.write(f'const unsigned g_nrelocs = {len(im.relocs)};' + NL)
        f.write('const uint16_t g_relocs[][2] = {' + NL)
        f.write(','.join(f'{{0x{o:X},0x{s:X}}}' for o, s in im.relocs) + NL)
        f.write('};' + NL + 'const uint8_t g_image[] = {' + NL)
        for i in range(0, len(im.img), 32):
            f.write(','.join(str(b) for b in im.img[i:i + 32]) + ',' + NL)
        f.write('};' + NL)
    json.dump({'game': game, 'dgroup': im.dgroup, 'functions': len(order),
               'codesegs': sorted(codesegs), 'unhandled': unhandled},
              open(os.path.join(work, 'lift.json'), 'w'), indent=1)
    if unhandled:
        print(f'  unhandled instruction forms: {sum(unhandled.values())} '
              f'({len(unhandled)} kinds), first: {list(unhandled)[:6]}')
    changed = sync(out, final)
    print(f'  -> {final} ({len(files)} files, {changed} changed)')


def sync(src, dst):
    """Move src's files over dst's, touching only those whose contents
    differ, and drop dst's files src does not have. An unchanged lift then
    leaves every timestamp alone and the next build compiles nothing -- which
    is what lets Setup be re-run cheaply -- and a smaller lift cannot leave a
    bigger one's chunks behind for the build's glob to pick up."""
    changed = 0
    for f in os.listdir(dst):
        if not os.path.exists(os.path.join(src, f)):
            os.remove(os.path.join(dst, f))
            changed += 1
    for f in os.listdir(src):
        a, b = os.path.join(src, f), os.path.join(dst, f)
        if os.path.exists(b) and filecmp.cmp(a, b, shallow=False):
            continue
        shutil.copyfile(a, b)
        changed += 1
    shutil.rmtree(src)
    return changed


def _seal_fallthrough(insts):
    """lift16 emits instructions in list order and lets C fall from one to the
    next. If a fallthrough successor is not the next one in the list -- two
    paths decoded the same bytes at different alignments -- make the edge an
    explicit jmp so C cannot fall into the wrong instruction."""
    out = []
    for i, ins in enumerate(insts):
        out.append(ins)
        m = ins.mnemonic
        if m in TERMINATORS or m in ('jmp', 'jmp far'):
            continue
        nxt = (ins.address + ins.length) & 0xFFFF
        if i + 1 < len(insts) and insts[i + 1].address == nxt:
            continue
        j = decode16.Instruction()
        j.mnemonic, j.address, j.offset, j.length = 'jmp', -1, ins.offset, 0
        j.raw = b''
        j.op1 = decode16.Operand(type=OpType.REL16, disp=nxt, size=2)
        out.append(j)
    return out


if __name__ == '__main__':
    main()
