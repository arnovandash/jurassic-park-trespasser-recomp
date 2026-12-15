#!/usr/bin/env python3
"""Development only: Unicorn runs the game's own x86 water, occlusion, polygon-submission, span, polygon sort, geometry functions and
lift regions from the cases
`water_tests --export FILE` writes, and compares what they leave with the lifted code, which that run compared byte for
byte with the host kernels. Needs unicorn; reads the game image, writes nothing."""
import argparse
import struct
import sys

from guest_map import read_pe
from unicorn import UC_ARCH_X86, UC_HOOK_CODE, UC_MODE_32, Uc, UcError
from unicorn import x86_const as X

KINDS = {0: ("water_rows", 0x0060E3F0), 1: ("water_wave_step", 0x00638670), 2: ("occlusion_test", 0x00630D90),
         3: ("polygon_submit", 0x00559240), 4: ("span_plain", 0x0063DC60), 5: ("span_keyed", 0x0063DA50),
         6: ("span_lit_keyed", 0x0063F360), 7: ("span_lit", 0x0063F5E0), 8: ("span_bump", 0x00640FE0),
         9: ("render_bounds", 0x0053A4A0), 10: ("polygon_sort", 0x0052B250), 11: ("polygon_insertion_sort", 0x0052B340),
         12: ("polygon_unguarded_insertion", 0x0052B3B0), 18: ("mesh_points", 0x0048F760)}
# Lift regions run from their first instruction to the address after them: (name, start, end).
REGIONS = {13: ("fog_vertices_gouraud", 0x0055C933, 0x0055CA83), 14: ("fog_vertices_flat", 0x0055CAC4, 0x0055CC0D),
           15: ("fog_vertices_material", 0x0055904E, 0x00559195), 16: ("fog_vertices", 0x0055DB7A, 0x0055DCB4),
           17: ("lit_vertices", 0x0055B931, 0x0055C17B), 19: ("terrain_vertices", 0x0049FD3E, 0x0049FE4B)}
CASE_SECONDS = 5
CASE_INSTRUCTIONS = 1_000_000
IMAGE, WINDOW_END, FAKE, SCRATCH, SENTINEL = 0x00400000, 0x00810000, 0x7E000000, 0x7E001000, 0xDEAD0000
STACK = 0x0080E000  # the test's guest stack ends at 0x0080F000
SET_RENDER_STATE, DRAW_PRIMITIVE, SET_STAGE_STATE, FTOL = FAKE + 0x58, FAKE + 0x70, FAKE + 0xA0, FAKE + 0x100
MATERIAL_TABLE = 0x0050C9C0
FLAGS = 0x8C5  # OF SF ZF PF CF
REGS = (X.UC_X86_REG_EAX, X.UC_X86_REG_ECX, X.UC_X86_REG_EDX, X.UC_X86_REG_EBX, X.UC_X86_REG_ESP,
        X.UC_X86_REG_EBP, X.UC_X86_REG_ESI, X.UC_X86_REG_EDI)
REG_NAMES = ("eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi")


def ftol_code():
    """msvcrt's _ftol: fistp with the rounding forced toward zero, the result in edx:eax."""
    def mem(offset):
        return struct.pack("<I", SCRATCH + offset)
    return (b"\xd9\x3d" + mem(0) + b"\x66\xa1" + mem(0) + b"\x66\x0d\x00\x0c" + b"\x66\xa3" + mem(2) +
            b"\xd9\x2d" + mem(2) + b"\xdf\x3d" + mem(8) + b"\xd9\x2d" + mem(0) + b"\xa1" + mem(8) +
            b"\x8b\x15" + mem(12) + b"\xc3")


class Machine:
    def __init__(self, image):
        data, base, _, sections = read_pe(image, initialized_only=True)
        if base != IMAGE:
            raise SystemExit(f"{image}: unexpected image base")
        self.uc = uc = Uc(UC_ARCH_X86, UC_MODE_32)
        uc.mem_map(IMAGE, WINDOW_END - IMAGE)
        for _, address, length, raw in sections:
            if length:
                if address < IMAGE or address + length > WINDOW_END or raw + length > len(data):
                    raise ValueError(f"{image}: invalid initialized section at {address:#x}")
                uc.mem_write(address, data[raw:raw + length])
        uc.mem_map(FAKE, 0x2000)
        uc.mem_write(FTOL, ftol_code())
        self.log_at = self.log_end = 0
        for address, hook in ((SET_RENDER_STATE, self.set_render_state), (DRAW_PRIMITIVE, self.draw_primitive),
                              (SET_STAGE_STATE, self.set_stage_state), (MATERIAL_TABLE, self.material_table)):
            uc.hook_add(UC_HOOK_CODE, hook, begin=address, end=address)

    def get32(self, va):
        return struct.unpack("<I", self.uc.mem_read(va, 4))[0]

    def put32(self, va, value):
        self.uc.mem_write(va, struct.pack("<I", value & 0xFFFFFFFF))

    def log32(self, value):
        if self.log_at + 4 <= self.log_end:
            self.put32(self.log_at, value)
            self.log_at += 4

    def log_call(self, kind, args):
        self.log32(kind)
        for register in REGS:
            self.log32(self.uc.reg_read(register))
        self.log32(self.uc.reg_read(X.UC_X86_REG_EFLAGS) & FLAGS)
        for _ in range(4):
            self.log32(0)
        esp = self.uc.reg_read(X.UC_X86_REG_ESP)
        for i in range(args):
            self.log32(self.get32(esp + 4 + 4 * i))

    def leave(self, args):
        esp = self.uc.reg_read(X.UC_X86_REG_ESP)
        self.uc.reg_write(X.UC_X86_REG_EIP, self.get32(esp))
        self.uc.reg_write(X.UC_X86_REG_ESP, esp + 4 + 4 * args)

    def method(self, kind, args):
        self.uc.reg_write(X.UC_X86_REG_EAX, (0x5EED0000 ^ (kind << 8) ^ self.log_at) & 0xFFFFFFFF)
        self.uc.reg_write(X.UC_X86_REG_ECX, 0xC0C00000 ^ self.log_at)
        self.uc.reg_write(X.UC_X86_REG_EDX, 0xD0D00000 ^ self.log_at)
        self.leave(args)

    def set_render_state(self, *_):
        self.log_call(1, 3)
        self.method(1, 3)

    def set_stage_state(self, *_):
        self.log_call(2, 4)
        self.method(2, 4)

    def draw_primitive(self, *_):
        esp = self.uc.reg_read(X.UC_X86_REG_ESP)
        vertices, count = self.get32(esp + 16), self.get32(esp + 20)
        self.log_call(3, 6)
        for i in range(min(count * 8, 256 * 8)):
            self.log32(self.get32(vertices + i * 4))
        self.method(3, 6)

    def material_table(self, *_):
        owner = self.uc.reg_read(X.UC_X86_REG_ECX)
        self.log_call(4, 0)
        if not self.get32(owner + 0x54):
            self.put32(owner + 0x54, 0x7A000000 | (self.log_at & 0xFFFF))
        self.uc.reg_write(X.UC_X86_REG_EAX, self.get32(owner + 0x54))
        self.leave(0)

    def run(self, va, regs, cw, until=SENTINEL, count=50_000_000):
        uc = self.uc
        for register, value in zip(REGS, regs):
            uc.reg_write(register, value)
        uc.reg_write(X.UC_X86_REG_EFLAGS, 0x202)
        uc.reg_write(X.UC_X86_REG_FPCW, cw)
        uc.reg_write(X.UC_X86_REG_FPSW, 0)
        uc.reg_write(X.UC_X86_REG_FPTAG, 0xFFFF)
        uc.emu_start(va, until, timeout=CASE_SECONDS * 1_000_000, count=count)
        if uc.reg_read(X.UC_X86_REG_EIP) != until:
            raise UcError(0)
        return ([uc.reg_read(r) for r in REGS], uc.reg_read(X.UC_X86_REG_EFLAGS) & FLAGS,
                uc.reg_read(X.UC_X86_REG_FPTAG))


def cases(path):
    with open(path, "rb") as f:
        magic, low, high = struct.unpack("<3I", f.read(12))
        if magic != 0x4B54504A:
            raise SystemExit(f"{path}: not a kernel case file")
        initial = bytearray(high - low)

        def apply(target):
            while True:
                offset, length = struct.unpack("<2I", f.read(8))
                if not length:
                    return
                target[offset:offset + length] = f.read(length)

        while True:
            head = f.read(96)
            if not head:
                return
            words = struct.unpack("<24I", head)
            if words[0] != 0x45534143:
                raise SystemExit(f"{path}: damaged case")
            apply(initial)
            final = bytearray(initial)
            apply(final)
            yield low, words, bytes(initial), bytes(final)


def differences(low, words, expected, actual):
    dead_low, dead_high = words[11], words[12]
    out = []
    if expected == actual:
        return out
    for offset in range(0, len(expected), 4):
        a, b = expected[offset:offset + 4], actual[offset:offset + 4]
        if a == b or dead_low <= low + offset < dead_high:
            continue
        # A return address: the lifted model pushes a marker where the CPU pushes the caller.
        if struct.unpack("<I", a)[0] == SENTINEL and IMAGE <= struct.unpack("<I", b)[0] < low:
            continue
        out.append(f"[{low + offset:08X}] lifted {a.hex()} x86 {b.hex()}")
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("cases", help="the file water_tests --export wrote")
    ap.add_argument("image", help="the English 1.0.116 image (game/versions/en-116/guest.img)")
    ap.add_argument("--control-word", type=lambda text: int(text, 16),
                    help="run the cases of this rounding mode under this x87 control word")
    args = ap.parse_args()
    machine = Machine(args.image)
    tally, shown = {}, 0
    for low, words, initial, final in cases(args.cases):
        outside = False
        kind, regs, cw = words[1], words[2:10], words[10]
        if args.control_word is not None:
            # The lifted run converted to integers with its case's rounding mode: only that mode compares.
            if (cw ^ args.control_word) & 0x0C00:
                continue
            cw = args.control_word
        until, count = SENTINEL, 50_000_000
        if kind in REGIONS:
            (name, va, until), count = REGIONS[kind], CASE_INSTRUCTIONS
        else:
            name, va = KINDS[kind]
        machine.uc.mem_write(low, initial)
        machine.log_at, machine.log_end = words[22], words[23]
        try:
            got_regs, got_flags, tag = machine.run(va, regs, cw, until, count)
        except UcError as error:
            found = [f"emulation failed at {machine.uc.reg_read(X.UC_X86_REG_EIP):08X}: {error}"]
        else:
            found = [f"{n} lifted {e:08X} x86 {g:08X}" for n, e, g in zip(REG_NAMES, words[13:21], got_regs) if e != g]
            if words[21] & FLAGS != got_flags:
                found.append(f"flags lifted {words[21] & FLAGS:03X} x86 {got_flags:03X}")
            if tag != 0xFFFF:
                found.append(f"x87 stack not empty (tag {tag:04X})")
            memory = differences(low, words, final, bytes(machine.uc.mem_read(low, len(final))))
            outside = any(int(m[1:9], 16) < STACK for m in memory)
            found += memory[:4]
        total = tally.setdefault((name, cw), [0, 0, 0])
        total[0] += 1
        total[2] += outside
        if found:
            total[1] += 1
            if shown < 12:
                shown += 1
                print(f"differs: {name}, control word {cw:04X}: " + "; ".join(found[:6]))
    for (name, cw), (total, bad, outside) in sorted(tally.items()):
        print(f"{name}, control word {cw:04X}: {total - bad} of {total} cases identical to the x86 original"
              + (f", {outside} differ outside the stack" if bad else ""))
    # 0x027F is the precision and rounding the lifted model reproduces (doubles, round to nearest).
    failed = sum(bad for (_, cw), (_, bad, _) in tally.items() if cw == 0x027F)
    if not tally:
        raise SystemExit("no cases")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
