#!/usr/bin/env python3
"""Every guest section the frame metrics sample (fm_sample_sections) has a commit site in a source the 64-bit host builds,
so a timer cannot read 0.00 ms because only the x86 path fed it. Headless:
py -3 -m unittest discover -s tests -p "test_perf_counters.py" -v
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SITE = re.compile(r"perf_section_(?:end|commit)\(\s*(PS_\w+)")
SAMPLED = re.compile(r"d\[(PS_\w+)\]")


def text(path):
    return (ROOT / path).read_text(encoding="utf-8", errors="replace")


def sampled_sections():
    body = text("src/host/frame_metrics.c")
    start = body.index("void fm_sample_sections")
    return set(SAMPLED.findall(body[start:body.index("static void frame_into", start)])) - {"PS_COUNT"}


def x64_sources():
    cmake = text("cmake/JptLinux.cmake")
    return {p for p in re.findall(r"(src/[\w/]+\.c)", cmake)} | {"src/linux/" + n for n in re.findall(r"\b(linux_\w+\.c)\b", cmake)}


class PerfCounterTests(unittest.TestCase):
    def test_sampled_sections_have_x64_sites(self):
        sources = x64_sources()
        fed = set()
        for path in (ROOT / "src").rglob("*.c"):
            rel = path.relative_to(ROOT).as_posix()
            if rel in sources:
                fed.update(SITE.findall(path.read_text(encoding="utf-8", errors="replace")))
        sampled = sampled_sections()
        self.assertTrue({"PS_CPU_POLYGONS", "PS_RASTER_LOCK", "PS_AI", "PS_TERRAIN_UPDATE"} <= sampled, sampled)
        self.assertEqual(sorted(sampled - fed), [], "sections sampled but never committed by an x64 source")

    def test_draw_polygon_is_timed_once_per_call(self):
        body = text("src/linux/linux_d3d_guest.c")
        start = body.index("static void draw_polygon")
        draw = body[start:body.index("static void raster_lock", start)]
        self.assertEqual(draw.count("perf_section_commit(PS_CPU_POLYGONS"), 1)
        self.assertLess(draw.index("perf_section_begin()"), draw.index("texhw_lit_begin"))
        lock = body[body.index("static void raster_lock"):]
        self.assertEqual(lock[:lock.index("\n}\n")].count("perf_section_commit(PS_RASTER_LOCK"), 1)

    def test_deep_telemetry_is_wired(self):
        screen = text("src/linux/linux_screen.c")
        self.assertIn("lx_spine_import_profile_enable(fm_deep())", screen)
        self.assertIn("lx_spine_import_profile_frame(gameplay)", screen)
        self.assertIn("lx_spine_log_import_profile()", text("src/linux/linux_boot.c"))
        spine = text("src/linux/linux_spine.c")
        self.assertEqual(spine.count("import_cost_add(va, end - begin)"), 2, "both import paths feed the profile")
        renderer = text("src/host/ddraw/d3d11_renderer.c")
        for stage in ("SCENE", "WATER", "COMPOSE", "AO"):
            self.assertEqual(renderer.count("frame_gpu_mark(FM_GPU_%s)" % stage), 1, stage)
        self.assertIn("fm_gpu_stage_sample(stage[i])", renderer)
        for vulkan in ("src/linux/linux_vulkan.c", "src/host/ddraw/vk_win_renderer.c"):
            self.assertIn("fm_gpu_stage_sample_sums(", text(vulkan), vulkan)
        d3d = text("src/linux/linux_d3d.c")
        self.assertIn("log_draw_chain();", d3d)
        self.assertIn("resource worker balance", d3d)
        target = text("src/linux/linux_d3d_target.c")
        self.assertEqual(target.count("chain_done(t0, t1, t2)"), 3, "the three draw routes end the timed chain")
        self.assertIn("gpu_polygons_summary();", text("src/linux/linux_d3d_guest.c"))
        self.assertIn("fm_format_gpu_stages(&s, line, sizeof line)", text("src/host/frame_metrics.c"))


if __name__ == "__main__":
    unittest.main()
