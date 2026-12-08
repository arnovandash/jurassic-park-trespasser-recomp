#!/usr/bin/env python3
"""tools/lift_hooks.py, headless: py -3 -m unittest discover -s tests -p "test_lift_hooks.py" """
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

import lift_hooks  # noqa: E402


class Insn:
    def __init__(self, address):
        self.address = address


class Op:
    def __init__(self, address, size, mnemonic="mov", target=None, raw=bytes([0x90])):
        self.address = address
        self.size = size
        self.mnemonic = mnemonic
        self.bytes = raw * size
        self.is_call = mnemonic == "call"
        self.is_ret = mnemonic == "ret"
        self.is_cond_jump = mnemonic == "jne"
        self.is_uncond_jump = mnemonic == "jmp"
        self.is_jump = self.is_cond_jump or self.is_uncond_jump
        self._target = target

    @property
    def end_address(self):
        return self.address + self.size

    def get_branch_target(self):
        return self._target


def loop_body():
    return [Op(0x1000, 3), Op(0x1003, 3), Op(0x1006, 2, "jne", target=0x1003), Op(0x1008, 2)]


def loop_fingerprint(insns, start=0x1000, end=0x1008):
    return lift_hooks.fingerprint(i.bytes for i in insns if start <= i.address < end)


class Lifter:
    def __init__(self):
        self._flag_state = "cmp"

    def lift_instruction(self, insn):
        return [f"/* 0x{insn.address:08X}: nop */"]


class LiftHooks(unittest.TestCase):
    def test_project_list(self):
        vas = lift_hooks.listed_hooks()
        self.assertEqual(vas, sorted(set(vas)))
        self.assertTrue(all(0x00401000 <= va < 0x0063B000 for va in vas))

    def test_list_must_be_sorted_and_unique(self):
        with tempfile.TemporaryDirectory() as d:
            for text in ("LIFT_HOOK(00402000)\nLIFT_HOOK(00401000)\n", "LIFT_HOOK(00401000)\nLIFT_HOOK(00401000)\n"):
                path = Path(d) / "list.h"
                path.write_text(text, encoding="utf-8")
                with self.assertRaises(SystemExit):
                    lift_hooks.listed_hooks(path)
            path.write_text("", encoding="utf-8")
            self.assertEqual(lift_hooks.listed_hooks(path), [])

    def test_hook_goes_in_front_of_its_instruction_only(self):
        lifter = Lifter()
        lift_hooks.install(lifter, [0x00401005])
        self.assertEqual(lifter.lift_instruction(Insn(0x00401000)), ["/* 0x00401000: nop */"])
        self.assertEqual(lifter._flag_state, "cmp")
        self.assertEqual(lifter.lift_instruction(Insn(0x00401005)),
                         ["RECOMP_LIFT_HOOK(lift_hook_00401005); /* host hook */", "/* 0x00401005: nop */"])
        self.assertIsNone(lifter._flag_state)

    def test_header_declares_each_hook(self):
        text = lift_hooks.header_text([0x00401005, 0x00402000])
        self.assertIn("#define RECOMP_LIFT_HOOK(fn)", text)
        self.assertIn("void lift_hook_00401005(void);\n", text)
        self.assertIn("void lift_hook_00402000(void);\n", text)

    def test_counts_every_copy(self):
        with tempfile.TemporaryDirectory() as d:
            call = lift_hooks.hook_call(0x00401005)
            Path(d, "recomp_0000.c").write_text(f"{call}\n{call}\n", encoding="utf-8")
            Path(d, "recomp_0001.c").write_text("\n", encoding="utf-8")
            self.assertEqual(lift_hooks.hook_counts(d, [0x00401005, 0x00402000]), {0x00401005: 2, 0x00402000: 0})


class LiftRegions(unittest.TestCase):
    def test_closed_loop_with_the_listed_bytes_is_accepted(self):
        insns = loop_body()
        self.assertEqual(lift_hooks.region_problems(insns, 0x1000, 0x1008, loop_fingerprint(insns)), [])

    def test_rejects_what_cannot_be_replaced(self):
        for bad, text in ((Op(0x1003, 3, "call", target=0x2000), "call"), (Op(0x1003, 3, "ret"), "ret"),
                          (Op(0x1003, 3, "jmp", target=None), "jmp"), (Op(0x1003, 3, "jmp", target=0x3000), "jumps out")):
            insns = loop_body()
            insns[1] = bad
            problems = lift_hooks.region_problems(insns, 0x1000, 0x1008, loop_fingerprint(insns))
            self.assertTrue(any(text in p for p in problems), (text, problems))

    def test_only_the_ftol_thunk_may_be_called(self):
        insns = loop_body()
        insns[1] = Op(0x1003, 3, "call", target=lift_hooks.FTOL_THUNK)
        self.assertEqual(lift_hooks.region_problems(insns, 0x1000, 0x1008, loop_fingerprint(insns)), [])
        insns[1] = Op(0x1003, 3, "call", target=None)
        self.assertTrue(lift_hooks.region_problems(insns, 0x1000, 0x1008, loop_fingerprint(insns)))

    def test_a_call_the_host_declines_before_may_be_inside(self):
        insns = loop_body()
        insns[1] = Op(0x1003, 3, "call", target=lift_hooks.DECLINED_CALLS[0])
        self.assertEqual(lift_hooks.region_problems(insns, 0x1000, 0x1008, loop_fingerprint(insns)), [])

    def test_an_indirect_call_the_host_stands_for_is_allowed_only_at_its_offset(self):
        insns = loop_body()
        insns[1] = Op(0x1003, 3, "call", target=None)
        fingerprint = loop_fingerprint(insns)
        with mock.patch.dict(lift_hooks.HOST_ICALLS, {0x1000: (3,)}):
            self.assertEqual(lift_hooks.region_problems(insns, 0x1000, 0x1008, fingerprint), [])
        with mock.patch.dict(lift_hooks.HOST_ICALLS, {0x1000: (4,)}):
            self.assertTrue(lift_hooks.region_problems(insns, 0x1000, 0x1008, fingerprint))
        self.assertEqual(lift_hooks.HOST_ICALLS[0x0049FD3E], (0x0049FE19 - 0x0049FD3E,))

    def test_another_builds_addresses_give_the_baseline_fingerprint(self):
        op = Op(0x2000, 6)
        op.bytes = b"\x8b\x0d" + (0x00736994).to_bytes(4, "little")
        canonical = lift_hooks.canonical_bytes(op, -0x1000, {0x00736994: 0x00732874})
        self.assertEqual(canonical, b"\x8b\x0d" + (0x00732874).to_bytes(4, "little"))
        self.assertEqual(lift_hooks.canonical_bytes(op, 0, {}), op.bytes)

    def test_rejects_a_gap_a_wrong_end_and_other_bytes(self):
        insns = loop_body()
        insns[1] = Op(0x1004, 2)
        self.assertTrue(lift_hooks.region_problems(insns, 0x1000, 0x1008, loop_fingerprint(insns)))
        insns = loop_body()
        self.assertTrue(lift_hooks.region_problems(insns, 0x1000, 0x1007, loop_fingerprint(insns, end=0x1007)))
        self.assertTrue(lift_hooks.region_problems(insns, 0x1000, 0x1008, loop_fingerprint(insns) ^ 1))
        self.assertTrue(lift_hooks.region_problems(insns, 0x0FFE, 0x1008, loop_fingerprint(insns)))

    def test_fingerprint_is_fnv1a(self):
        self.assertEqual(lift_hooks.fingerprint([b""]), 0x811C9DC5)
        self.assertEqual(lift_hooks.fingerprint([b"a"]), 0xE40C292C)

    def test_prepared_body_gets_the_region_and_a_label_at_its_end(self):
        insns, leaders = loop_body(), {0x1000}
        regions = [(0x1000, 0x1008, loop_fingerprint(insns))]
        lifter = Lifter()
        lift_hooks.install(lifter, [], regions)
        lift_hooks.prepare_regions(lifter, insns, leaders, regions)
        self.assertIn(0x1008, leaders)
        lines = lifter.lift_instruction(insns[0])
        self.assertEqual(lines[0], "RECOMP_LIFT_REGION(lift_region_00001000, L_00001008); /* host region */")
        self.assertEqual(lines[1:], ["/* 0x00001000: nop */"])
        self.assertIsNone(lifter._flag_state)
        self.assertEqual(lifter.lift_instruction(insns[1]), ["/* 0x00001003: nop */"])

    def test_a_body_without_the_region_emits_none(self):
        insns, leaders = [Op(0x2000, 3), Op(0x2003, 2)], {0x2000}
        lifter = Lifter()
        regions = [(0x1000, 0x1008, 1)]
        lift_hooks.install(lifter, [], regions)
        lift_hooks.prepare_regions(lifter, insns, leaders, regions)
        self.assertEqual(leaders, {0x2000})
        self.assertEqual(lifter.lift_instruction(insns[0]), ["/* 0x00002000: nop */"])

    def test_an_unprepared_body_after_a_prepared_one_emits_none(self):
        insns = loop_body()
        regions = [(0x1000, 0x1008, loop_fingerprint(insns))]
        lifter = Lifter()
        lift_hooks.install(lifter, [], regions)
        lift_hooks.prepare_regions(lifter, insns, {0x1000}, regions)
        lift_hooks.prepare_regions(lifter, [Op(0x2000, 3)], {0x2000}, regions)
        self.assertEqual(lifter.lift_instruction(insns[0]), ["/* 0x00001000: nop */"])

    def test_a_rejected_region_stops_the_lift(self):
        insns = loop_body()
        lifter = Lifter()
        regions = [(0x1000, 0x1008, loop_fingerprint(insns) ^ 1)]
        lift_hooks.install(lifter, [], regions)
        with self.assertRaises(SystemExit):
            lift_hooks.prepare_regions(lifter, insns, {0x1000}, regions)

    def test_header_declares_each_region(self):
        text = lift_hooks.header_text([], [(0x1000, 0x1008, 1)])
        self.assertIn("#define RECOMP_LIFT_REGION(fn, label)", text)
        self.assertIn("if (_taken) goto label;", text)
        self.assertIn("int lift_region_00001000(void);\n", text)
        self.assertNotIn("RECOMP_LIFT_REGION", lift_hooks.header_text([0x00401005], []))

    def test_list_is_parsed_and_checked(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "regions.h"
            path.write_text("/* LIFT_REGION(no) */\nLIFT_REGION(00401000, 00401010, 0000ABCD)\n"
                            "LIFT_REGION(00401010, 00401020, 00000001)\n", encoding="utf-8")
            self.assertEqual(lift_hooks.listed_regions(path), [(0x401000, 0x401010, 0xABCD), (0x401010, 0x401020, 1)])
            for text in ("LIFT_REGION(00401010, 00401000, 00000001)\n",
                         "LIFT_REGION(00401000, 00401010, 00000001)\nLIFT_REGION(00401008, 00401020, 00000001)\n",
                         "LIFT_REGION(00402000, 00402010, 00000001)\nLIFT_REGION(00401000, 00401010, 00000001)\n"):
                path.write_text(text, encoding="utf-8")
                with self.assertRaises(SystemExit):
                    lift_hooks.listed_regions(path)

    def test_project_list_matches_the_game_regions(self):
        regions = lift_hooks.listed_regions()
        self.assertTrue(all(0x00401000 <= a < b < 0x0063B000 for a, b, _ in regions))

    def test_region_counts_find_the_call_in_a_body(self):
        with tempfile.TemporaryDirectory() as d:
            Path(d, "recomp_0000.c").write_text("\n", encoding="utf-8")
            start, end = 0x0053A6C9, 0x0053A712
            self.assertEqual(lift_hooks.region_counts(d, [(start, end, 0)]), {start: 0})
            Path(d, "recomp_0001.c").write_text(lift_hooks.region_call(start, end) + "\n", encoding="utf-8")
            self.assertEqual(lift_hooks.region_counts(d, [(start, end, 0)]), {start: 1})


if __name__ == "__main__":
    unittest.main()
