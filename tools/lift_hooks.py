#!/usr/bin/env python3
"""Host hooks inside lifted functions (src/host/lift_hook_list.h).

Each listed address gets `RECOMP_LIFT_HOOK(lift_hook_<va>);` in front of the instruction at that address, in every
lifted body that holds it. <va> is the 1.0.116 address of the site in every lift, so one host function serves all of
them: the host defines lift_hook_<va>; it runs with the guest registers, flags and memory, may change them, and the
lifted code then carries on with that instruction. Checking a generated folder (nothing written):

    py -3 tools/lift_hooks.py [src/recomp/gen]

Regions (src/host/lift_region_list.h) replace a straight stretch of one lifted body: `RECOMP_LIFT_REGION` in front of the
first instruction calls lift_region_<va>, which returns non-zero after leaving registers, flags, x87 stack and memory as
the stretch would have, and the body then continues at the stretch's end; zero runs the lifted instructions. The stretch
must hold no call (but to _ftol's thunk, which the host function does itself, and to DECLINED_CALLS), return or jump out of
it, and its bytes must match the fingerprint listed with it. Another build's lift takes the same region through its guest
map, and its bytes must give the same fingerprint once their addresses are put back to 1.0.116's.
"""
import re
import sys
from pathlib import Path

from common import GEN_DIR, ROOT, guest_map, not_applied

HOOK_LIST = ROOT / "src" / "host" / "lift_hook_list.h"
REGION_LIST = ROOT / "src" / "host" / "lift_region_list.h"
LISTED = re.compile(r"^LIFT_HOOK\(([0-9A-F]{8})\)", re.M)
LISTED_REGION = re.compile(r"^LIFT_REGION\(([0-9A-F]{8}), ([0-9A-F]{8}), ([0-9A-F]{8})\)", re.M)

REGION_MACRO = ("#define RECOMP_LIFT_REGION(fn, label) do { uint32_t _hook_caller = g_cur_func; RECOMP_FLAGS_OUT(); "
                "RECOMP_REGS_OUT(); int _taken = fn(); RECOMP_REGS_IN(); RECOMP_FLAGS_IN(); g_cur_func = _hook_caller; "
                "if (_taken) goto label; } while (0)\n")

HOOK_MACRO = ("#define RECOMP_LIFT_HOOK(fn) do { uint32_t _hook_caller = g_cur_func; RECOMP_FLAGS_OUT(); "
              "RECOMP_REGS_OUT(); fn(); RECOMP_REGS_IN(); RECOMP_FLAGS_IN(); g_cur_func = _hook_caller; } while (0)\n")


def listed_hooks(path=HOOK_LIST):
    """The listed guest addresses, which must be ascending without repeats (an empty list is allowed)."""
    path = Path(path)
    if not path.exists():
        return []
    vas = [int(m.group(1), 16) for m in LISTED.finditer(path.read_text(encoding="utf-8"))]
    if any(a >= b for a, b in zip(vas, vas[1:])):
        sys.exit(f"{path}: the list must be sorted by address and without repeats")
    mapping = guest_map()
    skipped = not_applied("hooks")
    return vas if mapping is None else sorted(mapping[v] for v in vas if v in mapping and v not in skipped)


def fingerprint(chunks):
    """FNV-1a of the bytes of a region's instructions."""
    h = 0x811C9DC5
    for chunk in chunks:
        for byte in chunk:
            h = ((h ^ byte) * 0x01000193) & 0xFFFFFFFF
    return h


def listed_regions(path=REGION_LIST):
    """The listed regions as (start, end, fingerprint) in the active lift's addresses, ascending and not overlapping."""
    path = Path(path)
    if not path.exists():
        return []
    regions = [(int(a, 16), int(b, 16), int(c, 16)) for a, b, c in LISTED_REGION.findall(path.read_text(encoding="utf-8"))]
    if any(start >= end for start, end, _ in regions) or any(a[1] > b[0] for a, b in zip(regions, regions[1:])):
        sys.exit(f"{path}: regions must be ascending, not overlap, and end after they start")
    mapping = guest_map()
    if mapping is None:
        return regions
    missing = [f"0x{va:08X}" for start, end, _ in regions for va in (start, end) if va not in mapping]
    if missing:
        sys.exit(f"{path}: not in this lift's guest map (tools/guest_map.py --write): {', '.join(missing)}")
    return sorted((mapping[start], mapping[end], expected) for start, end, expected in regions)


FTOL_THUNK = 0x00626B92
# Calls a host function never makes: it declines whenever the stretch would reach one.
DECLINED_CALLS = (0x0050C9C0,)
# Indirect calls a host function stands for, as offsets from their region's start: it declines unless the guest's pointer
# is the function it computes. 0x0049FD3E: the camera's outcode at 0x0049FE19.
HOST_ICALLS = {0x0049FD3E: (0xDB,)}


def in_this_lift(va):
    mapping = guest_map()
    return va if mapping is None else mapping.get(va)


def canonical_bytes(insn, shift, inverse):
    """The instruction's bytes as 1.0.116 has them: `inverse` maps this lift's addresses back and `shift` is the distance
    from this lift's region to the baseline one."""
    raw = bytearray(insn.bytes)
    if not inverse:
        return bytes(raw)
    if insn.is_call:
        target = insn.get_branch_target()
        if target in inverse and len(raw) >= 5:
            raw[-4:] = ((inverse[target] - (insn.end_address + shift)) & 0xFFFFFFFF).to_bytes(4, "little")
    elif not insn.is_jump:
        at = 0
        while at + 4 <= len(raw):
            value = int.from_bytes(raw[at:at + 4], "little")
            if value in inverse:
                raw[at:at + 4] = inverse[value].to_bytes(4, "little")
                at += 4
            else:
                at += 1
    return bytes(raw)


def region_problems(insns, start, end, expected):
    """Why the stretch [start, end) of a body cannot be replaced, or []: it must be one run of instructions that falls
    through to `end`, hold no call but to _ftol's thunk, a declined one or one of HOST_ICALLS, no return or indirect jump, jump nowhere but
    inside itself or to `end`, and match the listed fingerprint."""
    run = [i for i in insns if start <= i.address < end]
    if not run or run[0].address != start:
        return [f"0x{start:08X}: no instruction starts the region"]
    problems = []
    if any(a.end_address != b.address for a, b in zip(run, run[1:])) or run[-1].end_address != end:
        problems.append(f"0x{start:08X}: the region is not one run of instructions ending at 0x{end:08X}")
    allowed = {in_this_lift(va) for va in (FTOL_THUNK, *DECLINED_CALLS)} - {None}
    stood_for = {start + offset for offset in HOST_ICALLS.get(canonical_address(start), ())}
    for i in run:
        if i.is_call and (i.get_branch_target() in allowed or (i.get_branch_target() is None and i.address in stood_for)):
            continue
        if i.is_call or i.is_ret or (i.is_jump and i.get_branch_target() is None) or i.mnemonic in ("int3", "hlt", "int"):
            problems.append(f"0x{i.address:08X}: {i.mnemonic} cannot be inside a region")
        elif i.is_jump and not start <= i.get_branch_target() <= end:
            problems.append(f"0x{i.address:08X}: jumps out of the region to 0x{i.get_branch_target():08X}")
    mapping = guest_map() or {}
    inverse, shift = {}, 0
    if mapping:
        sites = {}
        for site, mapped in mapping.items():
            sites.setdefault(mapped, []).append(site)
        inverse = {mapped: found[0] for mapped, found in sites.items() if len(found) == 1}
        shift = canonical_address(start) - start
    if fingerprint(canonical_bytes(i, shift, inverse) for i in run) != expected:
        problems.append(f"0x{start:08X}: the bytes are not the ones fingerprinted ({expected:08X})")
    return problems


def canonical_address(va):
    """The 1.0.116 address of the site that is at `va` in the active lift."""
    mapping = guest_map()
    if mapping is None:
        return va
    sites = [site for site, mapped in mapping.items() if mapped == va]
    if len(sites) != 1:
        sys.exit(f"0x{va:08X} is not the address of exactly one 1.0.116 site in this lift")
    return sites[0]


def hook_name(va):
    return f"lift_hook_{canonical_address(va):08X}"


def hook_call(va):
    return f"RECOMP_LIFT_HOOK({hook_name(va)}); /* host hook */"


def region_name(start):
    return f"lift_region_{canonical_address(start):08X}"


def region_call(start, end):
    return f"RECOMP_LIFT_REGION({region_name(start)}, L_{end:08X}); /* host region */"


def install(lifter, vas, regions=()):
    """Makes the lifter put each hook in front of its instruction. The flags the lifter tracks statically are
    forgotten there, so the instruction reads the run-time flags the hook hands back. A region is only emitted in a
    body that prepare_regions accepted; its end is forgotten like a hook's site, since a jump may arrive there."""
    hooks = set(vas)
    ends = {end for _, end, _ in regions}
    lifter._active_regions = {}
    lift_instruction = lifter.lift_instruction

    def hooked(insn):
        region_end = lifter._active_regions.get(insn.address)
        if insn.address in ends:
            lifter._flag_state = None
        if region_end is not None:
            lifter._flag_state = None
            return [region_call(insn.address, region_end)] + list(lift_instruction(insn))
        if insn.address not in hooks:
            return lift_instruction(insn)
        lifter._flag_state = None
        return [hook_call(insn.address)] + list(lift_instruction(insn))

    lifter.lift_instruction = hooked


def prepare_regions(lifter, insns, leaders, regions):
    """Called for each body before it is emitted: the regions this body holds are checked and made to have a label at
    their end. A region that is only partly in the body, or that fails its checks, stops the lift."""
    lifter._active_regions = {}
    here = {i.address for i in insns}
    for start, end, expected in regions:
        if start not in here:
            continue
        problems = region_problems(insns, start, end, expected)
        if problems:
            sys.exit("lift region rejected:\n  " + "\n  ".join(problems))
        if end not in here:
            sys.exit(f"lift region 0x{start:08X}: 0x{end:08X} is not an instruction of the body")
        lifter._active_regions[start] = end
        leaders.add(end)


def header_text(vas, regions=()):
    text = HOOK_MACRO + "".join(f"void {hook_name(va)}(void);\n" for va in vas)
    if regions:
        text += REGION_MACRO + "".join(f"int {region_name(start)}(void);\n" for start, _, _ in regions)
    return text


def hook_counts(gen_dir, vas):
    counts = {va: 0 for va in vas}
    for path in sorted(Path(gen_dir).glob("recomp_0*.c")):
        text = path.read_text(encoding="utf-8", errors="replace")
        for va in vas:
            counts[va] += text.count(hook_call(va))
    return counts


def region_counts(gen_dir, regions):
    counts = {start: 0 for start, _, _ in regions}
    for path in sorted(Path(gen_dir).glob("recomp_0*.c")):
        text = path.read_text(encoding="utf-8", errors="replace")
        for start, end, _ in regions:
            counts[start] += text.count(region_call(start, end))
    return counts


def check_folder(gen_dir):
    """Problems with the listed hooks and regions in a generated folder: each must be in at least one lifted body."""
    vas = listed_hooks()
    counts = hook_counts(gen_dir, vas)
    regions = listed_regions()
    taken = region_counts(gen_dir, regions)
    return vas, ([f"{hook_name(va)}: not in any lifted body" for va in vas if not counts[va]] +
                 [f"{region_name(start)}: not in any lifted body" for start, _, _ in regions if not taken[start]])


def main():
    gen_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else GEN_DIR
    vas, problems = check_folder(gen_dir)
    for line in problems:
        print(line)
    print(f"{len(vas)} listed, {len(problems)} missing in {gen_dir}")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
