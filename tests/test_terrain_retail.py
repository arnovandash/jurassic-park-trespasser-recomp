"""Terrain texture decisions in the four retail x86 images, under Unicorn."""
import importlib.util
import math
from pathlib import Path
import struct
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parent.parent
BASELINE = (0x49BD80, 0x492730, 0x4933E0)
PROFILES = {
    "en-116": BASELINE, "ru-116": BASELINE,
    "es-117": (0x47A850, 0x4710A0, 0x471D50),
    "ptbr-117": (0x47ABD0, 0x4713D0, 0x472090),
}


def image_path(profile):
    return ROOT / "game" / "versions" / profile / "guest.img"


class RetailTerrain(unittest.TestCase):
    def test_texture_decisions(self):
        if not importlib.util.find_spec("unicorn"):
            self.skipTest("DATA UNAVAILABLE: unicorn is not installed")
        for profile in PROFILES:
            with self.subTest(profile=profile):
                if not image_path(profile).is_file():
                    self.skipTest(f"DATA UNAVAILABLE: {profile} guest.img")
                flags = ["-I"] if sys.flags.isolated else []
                result = subprocess.run([sys.executable, *flags, "-B", __file__, "--profile", profile],
                                        capture_output=True, text=True, timeout=7)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                if not (image_path(profile).parent / "data/ij.wtd").is_file():
                    self.skipTest(f"DATA UNAVAILABLE: {profile} ij.wtd")

    def exercise(self, profile):
        sys.path.insert(0, str(ROOT / "tools"))
        from common import TARGET, sha256_of
        from kernel_unicorn import CASE_INSTRUCTIONS, FTOL, Machine, SENTINEL, STACK, UcError, X
        from unicorn import UC_QUERY_TIMEOUT

        image = image_path(profile)
        self.assertEqual(sha256_of(image), TARGET["sha256"])
        evaluate, schedule, update = PROFILES[profile]
        machine = Machine(str(image))
        uc, read, write = machine.uc, machine.get32, machine.put32
        node, manager, pages = 0x7E001100, 0x7E001200, 0x7E001300
        frame, quad, root, camera = 0x7E001480, 0x7E001500, 0x7E001600, 0x7E001700

        def callee(site):
            self.assertEqual(uc.mem_read(site, 1), b"\xe8")
            return (site + 5 + read(site + 1)) & 0xFFFFFFFF

        def run(start, end, this=node, ebx=0, ebp=0, esi=0, edi=0, edx=0):
            regs = [0, this, edx, ebx, STACK, ebp, esi, edi]
            try:
                out = machine.run(start, regs, 0x037F, until=end, count=CASE_INSTRUCTIONS)[0]
            except UcError as error:
                if uc.query(UC_QUERY_TIMEOUT):
                    raise TimeoutError(f"timeout at {start:#x}") from error
                reason = str(error) if error.errno else "instruction limit or early stop"
                self.fail(f"{start:#x} to {end:#x}: {reason} at {uc.reg_read(X.UC_X86_REG_EIP):#x}")
            self.assertFalse(uc.query(UC_QUERY_TIMEOUT), f"timeout at {start:#x}")
            self.assertEqual(uc.reg_read(X.UC_X86_REG_EIP), end)
            return out

        if profile == "en-116":
            # Retail no-CLUT terrain spans. The texture operand is supplied by the original scan converter.
            source, row = 0x7E001A00, 0x7E001B00
            write(0x6412E4, source)
            write(0x641486, source)
            write(0x6699F8, 65535)
            write(0x737EA4, 1)
            write(0x737EA8, 0)
            write(0x737EAC, 0)
            for keyed, layer, expected in ((False, (7, 8, 9, 0), (7, 8, 9, 0)),
                                           (True, (4, 0, 0, 3), (4, 8, 9, 3)),
                                           (True, (0, 0, 1, 0), (4, 8, 1, 3))):
                uc.mem_write(source, bytes(layer))
                first, stop = (0x6412D2, 0x641301) if keyed else (0x641474, 0x64149F)
                run(first, stop, this=0, esi=row + 8, edi=0xFFFFFFFC)
                self.assertEqual(struct.unpack("<4H", uc.mem_read(row, 8)), expected)

        empty = read(update + 0x35)
        self.assertEqual(empty, read(schedule + 0xD))
        self.assertEqual(callee(evaluate + 0x534), schedule)
        write(STACK, SENTINEL)
        write(read(schedule + 4), manager)
        write(read(schedule + 0x2E), manager)
        write(read(schedule + 0x49), 1)
        write(read(update + 0x110), manager)
        write(manager + 8, pages)
        write(pages + 4, 256)
        write(read(callee(schedule + 0xF1) + 2), FTOL)
        vertices = {"en-116": 0x55DB7A, "ru-116": 0x55DB7A, "es-117": 0x543C3A, "ptbr-117": 0x545B4A}[profile]
        array, polygon, ring, vertex = 0x7E001800, 0x7E001840, 0x7E001880, 0x7E0018C0
        write(frame - 8, array)
        write(array, polygon)
        write(array + 4, polygon)
        write(polygon, 3)
        write(polygon + 4, ring)
        write(ring + 8, vertex)
        write(read(vertices + 0x13), 1024)
        uc.mem_write(vertex + 4, struct.pack("<f", 0.375))
        run(vertices - 0xA9, vertices - 0x9E, ebp=frame, esi=2, edi=array)
        self.assertEqual((read(frame - 8), read(frame - 4), read(frame - 16)), (array, array, 2))
        run(vertices, vertices + 0x60, ebp=frame, ebx=2, edi=polygon)
        self.assertEqual(read(frame - 8), 384)
        run(vertices + 0x156, vertices - 0xA3, ebp=frame)
        self.assertEqual((read(frame - 8), read(frame - 4), read(frame - 16)), (384, array + 4, 1))
        # The retail square-root lookup samples the midpoint of each mantissa interval.
        table = [math.sqrt((128 + (i & 127) + 0.5) / 128 * (1 + i // 128)) for i in range(256)]
        uc.mem_write(read(schedule + 0xBB), struct.pack("<256f", *table))

        write(quad + 0x2C, node)
        write(root + 0x3C, camera)
        quality = read(callee(evaluate + 0x508) + 1)
        self.assertEqual(read(quality), 3)
        uc.mem_write(camera + 0x28, struct.pack("<f", 10.0))
        for requested, size in ((4, 8), (20, 16), (24, 32), (46, 64), (91, 128), (512, 256)):
            write(frame + 8, root)
            distance = 8.0 if requested > 32 else 12.0
            uc.mem_write(frame - 8, struct.pack("<f", distance))
            uc.mem_write(frame - 0x1C, struct.pack("<ff", requested, requested))
            run(evaluate + 0x4EB, update, ebp=frame, edi=quad)
            self.assertEqual(read(node + 4) & 255, int(distance <= 10))
            self.assertEqual((read(node + 8), read(node + 12)), (size, size))
        write(quality, 0)
        write(frame + 8, root)
        run(evaluate + 0x4EB, update, ebp=frame, edi=quad)
        self.assertEqual(read(node + 4) & 255, 0)
        self.assertEqual((read(node + 8), read(node + 12)), (64, 64))
        write(quality, 3)

        moving, reallocate, purge, static = [callee(update + i) for i in (0x46, 0x88, 0x95, 0xBB)]
        write(node, 0x101)
        write(node + 4, 1)
        write(node + 8, 32)
        write(node + 12, 32)
        write(node + 0x28, manager)
        write(node + 0x38, 32)
        write(node + 0x3C, 32)
        write(node + 0x40, empty)
        run(update, update + 0xDC)
        write(node + 0x40, manager)
        run(update, moving)
        write(node + 0x40, empty)
        write(node + 0x5C, 1)
        uc.mem_write(STACK + 4, struct.pack("<IffI", root, 32, 32, 1))
        run(schedule, purge)
        write(node + 8, 64)
        run(update, reallocate)
        write(node + 8, 16)
        write(node + 12, 16)
        run(update, purge)

        allocate = callee(update + 0x122)
        delete = callee(update + 0x3D9)
        upload = delete + 0x70
        write(node + 0x28, empty)
        write(STACK + 4, node + 0x28)
        write(STACK + 8, node + 8)
        write(STACK + 12, 0)
        run(allocate, SENTINEL, this=manager)
        self.assertEqual(read(node + 0x28), empty)
        run(delete, SENTINEL, this=manager)
        self.assertEqual(run(upload, SENTINEL, this=manager)[0] & 255, 0)
        run(update + 0xAF, static, esi=node, edi=empty)
        write(node, 0x10001)
        write(node + 4, 0xFFFF0000)
        run(static, SENTINEL)
        self.assertEqual(read(node + 4) >> 16, 0)
        write(node + 0x28, manager)
        run(update + 0xAF, callee(update + 0xCF), esi=node, edi=empty)

        # Retry a failed allocation, stopping before it invokes the page manager.
        for x, y, expected in ((64, 32, (32, 32)), (16, 32, (16, 16)), (8, 8, (8, 8))):
            write(node + 8, x)
            write(node + 12, y)
            run(update + 0x39F, update + (0x440 if x == y == 8 else 0x3D2), ebx=node)
            self.assertEqual((read(node + 8), read(node + 12)), expected)
        write(STACK + 0x18, 32)
        write(STACK + 0x1C, 32)
        self.assertEqual(callee(reallocate + 0xA0), delete)
        run(reallocate + 0x7F, reallocate + 0xA0, esi=node, edi=node + 0x28)

        render = callee(update + 0xD7)
        write(node + 0x10, quad)
        write(STACK + 4, root)
        for w, h in ((32, 64), (256, 128)):
            write(node + 0x38, w)
            write(node + 0x3C, h)
            regs = run(render, render + 0x47)
            self.assertEqual(regs[1], quad)
            self.assertEqual(uc.mem_read(regs[5] - 0x14, 4), struct.pack("<f", 1 / w))
            self.assertEqual(uc.mem_read(regs[5] - 0x0C, 4), struct.pack("<f", 1 / h))

        locked = {"en-116": 0x495292, "ru-116": 0x495292, "es-117": 0x473C12, "ptbr-117": 0x473F72}[profile]
        apply = callee(locked + 0x51)
        raster, rect, clut, pixels, table = 0x7E001900, 0x7E001940, 0x7E001A00, 0x7E001B00, STACK - 0x6000
        write(node + 0x14, quad)
        write(quad + 0x2C, manager)
        write(manager + 8, clut)
        write(STACK + 0x30, raster)
        write(STACK + 0x34, rect)
        uc.mem_write(rect, struct.pack("<4I", 1, 1, 2, 1))
        run(locked, locked + 0x4C, esi=node)
        sp = uc.reg_read(X.UC_X86_REG_ESP)
        self.assertEqual(read(sp + 8), clut)
        self.assertEqual(uc.mem_read(read(sp + 20), 16), uc.mem_read(rect, 16))
        uc.mem_write(raster + 4, struct.pack("<6I", 2, 4, 2, 16, 6, pixels))
        uc.mem_write(clut + 0x38, struct.pack("<5I", table, table, 2, 8, 13))
        uc.mem_write(table + 2 * 0x1F09, struct.pack("<H", 0xABCD))
        uc.mem_write(table + 2 * 0x0011, struct.pack("<H", 0x1234))
        uc.mem_write(pixels, struct.pack("<12H", *([0xE011, 0xFF09] * 6)))
        uc.mem_write(STACK, struct.pack("<6I", SENTINEL, raster, clut, 0, 0, rect))
        run(apply, SENTINEL)
        self.assertEqual(struct.unpack("<4H", uc.mem_read(pixels + 12, 8)), (0xE011, 0xABCD, 0x1234, 0xFF09))
        self.assertEqual(read(pixels), 0xFF09E011)
        uc.mem_write(raster + 4, struct.pack("<6I", 2, 4, 2, 16, 6, pixels))
        uc.mem_write(pixels, struct.pack("<12H", *([0xE011, 0xFF09] * 6)))
        write(STACK + 20, 0)
        run(apply, SENTINEL)
        self.assertEqual(struct.unpack("<12H", uc.mem_read(pixels, 24)), (0x1234, 0xABCD) * 2 +
                         (0xE011, 0xFF09) + (0x1234, 0xABCD) * 2 + (0xE011, 0xFF09))
        self.check_clipping(profile, machine, run, render, vertices)

    def check_ij_transition(self, profile, run, put, get, texture, project, vertices, tl):
        from kernel_unicorn import SENTINEL, STACK

        path = image_path(profile).parent / "data/ij.wtd"
        if not path.is_file():
            return
        raw = path.read_bytes()
        words = str(len(raw) // 4) + "I"
        data = struct.pack(">" + words, *struct.unpack("<" + words, raw))
        scale = struct.unpack_from("<f", data, 82)[0]
        evaluate = {"en-116": 0x49D0F0, "ru-116": 0x49D0F0, "es-117": 0x47BC00, "ptbr-117": 0x47C000}[profile]
        stop, start, end = (0x1ED, 0x339, 0x49E) if profile == "ptbr-117" else (0x75, 0x338, 0x49D)
        node, root, info, points, child = 0x807000, 0x807100, 0x807200, 0x807300, 0x807500
        camera, frustum, frame = 0x805300, 0x805800, 0x805D00
        triangle, triangles, transformed = 0x805680, 0x805E00, 0x805F00
        polygon, ring, pool = 0x805900, 0x805A00, 0x805B00
        put(root + 0x3C, "I", info)
        put(root + 0x8C, "f", scale * 4)
        put(info + 16, "fff", 1 / 2000**2, 4.5 / 1280 / (scale * 4), 9 / 1280 / (scale * 4))
        put(info + 0x34, "f", 4000)
        put(node + 8, "I", child)
        put(node + 0x10, "3I", points, points + 32, points + 64)
        put(child + 0x14, "3I", points + 96, points + 128, points + 160)
        put(camera + 0x104, "4f", 1280, 1280, -1280, 720)
        put(frustum + 0x20, "f", 1000)
        put(polygon, "II", 3, ring)
        put(ring, "3I", pool, pool + 40, pool + 80)
        # Final IJ subdivisions with opposite diagonals. Heights are in row order.
        for x, y, half, offset, width, step, diagonal, heights in (
            (224, 5152, 16, 668162, 7, 44, (0, 8), (17783, 16272, 14761, 16316, 14824, 13412, 15034, 13554, 11791)),
            (336, 5128, 4, 673371, 9, 46, (2, 6), (12215, 12431, 11903, 11862, 11791, 11865, 11817, 11810, 11802)),
        ):
            bits = int.from_bytes(data[offset // 8:offset // 8 + 6], "big")
            left = 48 - offset % 8 - width
            maximum = (bits >> left) & ((1 << width) - 1)
            wavelets = []
            for _ in range(3):
                left -= width + 1
                code = (bits >> left) & ((2 << width) - 1)
                wavelets.append((code >> 1) * (-1 if code & 1 else 1))
            self.assertEqual(maximum, max(map(abs, wavelets)))
            coarse = (sum(heights[i] for i in diagonal) + 1) // 2
            self.assertEqual(coarse + wavelets[1], heights[4])
            put(node + 0x24, "I", maximum)
            put(node + 0x30, "ii", min(heights), max(heights))
            for i, (index, wave) in enumerate(zip((0, 2, 8, 1, 4, 3), [0, 0, 0] + wavelets)):
                addr = points + i * 32
                put(addr, "HH4xIii", x + index % 3 * half, y + index // 3 * half, addr + 16, wave, -8 * heights[index])
            residuals = []
            for pose in (step - 1, step):
                ex, ey, ez = -976.95 + pose * 7.59 / 77, 810.05 - pose * 11.14 / 77, 34.81 + pose * .84 / 77
                put(info, "3f", (ex + 1024) * 4, (ey + 512) * 4, ez * 4)
                put(STACK, "II", SENTINEL, root)
                run(evaluate, evaluate + stop, this=node)
                self.assertTrue(get(node, "I")[0] & 0x800)
                self.assertEqual(get(STACK - 5, "B")[0], 0)
                run(evaluate + start, evaluate + end, ebp=STACK - 4, esi=node)
                centre = get(STACK - 4 - 0x33, "B")[0]
                self.assertEqual(centre, int(pose == step))
                # Project the diagonal and the true centre through the same retail camera.
                dx, dy = -1024 - ex, -512 - ey
                put(STACK + 0x28, "12f", -.195, .15625, 0, -.15625, -.195, 0, 0, 0, -scale / 8,
                    -.78 * dx - .625 * dy, .625 * dx - .78 * dy, -ez)
                put(STACK + 0x10, "II", triangles, frustum)
                put(STACK + 0x60, "I", triangles + 0x18)
                for i, index in enumerate((4, 4, 8)):
                    addr = points + 0x100 + 32 * i
                    height = coarse if i == 0 else heights[index]
                    put(triangle + i * 4, "I", addr)
                    put(addr, "HH4xI4xH2xi", x + index % 3 * half, y + index // 3 * half, addr + 20, i, -8 * height)
                    put(transformed + i * 16, "I", 0x40)
                run(texture + 0x20E, texture + 0x31B, ebx=transformed, edx=triangles + 0x18)
                for i in range(3):
                    put(pool + 40 * i, "3f", *get(transformed + i * 16 + 4, "3f"))
                put(STACK, "3I", SENTINEL, 3, pool)
                run(project, SENTINEL, this=camera)
                run(vertices, vertices + 0x13A, ebp=frame, ebx=2, edi=polygon)
                a, b = get(tl, "4f"), get(tl + 32, "4f")
                self.assertEqual((a[0], a[2:]), (b[0], b[2:]))
                self.assertTrue(0 < b[0] < 2560 and 0 < b[1] < 1440)
                self.assertGreater(abs(a[1] - b[1]), 4)
                depth = .625 * (dx + (x + half) / 4) - .78 * (dy + (y + half) / 4)
                expected = 720 - 1280 * (heights[4] * scale - ez) / depth
                residuals.append(((a, b)[centre][1] - expected, b[1] - expected))
            adaptive, fixed = (abs(after - before) for before, after in zip(*residuals))
            self.assertGreater(adaptive, 5)
            self.assertLess(fixed, .01)
            print(f"IJ {profile} {2018 + step}-{2019 + step} residual adaptive={adaptive:.4f}px WTD={fixed:.4f}px")

    def check_clipping(self, profile, machine, run, render, vertices):
        from kernel_unicorn import SENTINEL, STACK

        init_clip, texture, project, vertex_count = {
            "en-116": (0x6316E8, 0x49FB30, 0x5203F0, 0x732EF4),
            "ru-116": (0x6316E8, 0x49FB30, 0x5203F0, 0x732EF4),
            "es-117": (0x6328D8, 0x47E780, 0x5063C0, 0x735864),
            "ptbr-117": (0x634F58, 0x47EED0, 0x507A00, 0x737014),
        }[profile]
        uc, read, write = machine.uc, machine.get32, machine.put32

        def put(address, fmt, *values):
            uc.mem_write(address, struct.pack("<" + fmt, *values))

        def get(address, fmt):
            return struct.unpack("<" + fmt, uc.mem_read(address, struct.calcsize("<" + fmt)))

        node, quad, root, camera = 0x805000, 0x805100, 0x805200, 0x805300
        manager, pages, page, raster = 0x805500, 0x805540, 0x805580, 0x8055C0
        iterator, triangle, points, frustum = 0x805600, 0x805680, 0x805700, 0x805800
        polygon, ring, pool, frame = 0x805900, 0x805A00, 0x805B00, 0x805D00
        triangles, transformed = 0x805E00, 0x805F00
        near, k = 1 / 32, 1 / 1024
        mappings = []
        for level in ("be", "ij"):
            wtd = image_path(profile).parent / "data" / (level + ".wtd")
            if wtd.is_file():
                with wtd.open("rb") as source:
                    # The WTD stream consumes little-endian words from the most significant bit.
                    header = struct.pack(">24I", *struct.unpack("<24I", source.read(96)))
                self.assertEqual(struct.unpack_from(">H", header)[0], 1001)
                mappings.append(struct.unpack_from("<4f", header, 14 + 32))
        if not mappings:
            mappings.append((0.125, -400, 0.125, -100))
        put(node + 0x10, "II", quad, raster)
        write(quad + 0x2C, node)
        write(manager + 8, pages)
        write(pages + 0x18, pages + 0x28)
        write(pages + 0x28, page)
        write(page + 8, raster)
        write(raster + 4, 1)
        write(raster + 8, 512)
        write(iterator + 8, iterator)
        write(iterator, iterator + 4)
        write(iterator + 4, root)
        write(iterator + 0x24, triangle)
        write(triangle + 0x20, quad)
        write(camera + 0xA8, 1)
        put(camera + 0x104, "4f", 128, 160, -128, 120)
        put(camera + 0x120, "f", k)
        put(STACK + 0x28, "f", near)
        run(init_clip, init_clip + 0xEC, esi=frustum)
        self.assertEqual(get(frustum + 0x18, "f4xf"), (near, 1.0))
        write(vertex_count + 4, pool)
        write(vertex_count + 12, 8)
        write(vertex_count + 0x54, ring)
        write(vertex_count + 0x5C, 8)
        write(read(vertices + 0x71), 0x806000)
        put(read(vertices + 0xE1), "ff", 0, 0)
        write(frame - 12, polygon)
        tl = read(vertices + 7) - 8
        corners = ((584, 1024), (576, 1056), (592, 1056))
        put(triangles + 0x10, "III", 1, triangles + 0x18, triangle)
        for i, (x, y) in enumerate(corners):
            point = points + i * 32
            write(triangle + 4 * i, point)
            put(point, "HH4xI4xH", x, y, points + 0x80, i)

        # One corner behind the camera. Clipping first produces two intersections at half-edge.
        expected = ((580, 1040), (576, 1056), (592, 1056), (588, 1040))
        for eye_x, x0, size, ox, oy, w, h in ((572, 512, 128, 256, 128, 128, 64), (584, 576, 64, 0, 256, 256, 128)):
            put(quad + 0x10, "II", points + 0x60, points + 0x64)
            put(points + 0x60, "4H", x0, 1024, x0 + size, 1024)
            put(node + 0x28, "6I", manager, 0, ox, oy, w, h)
            put(STACK, "II", SENTINEL, root)
            for dx, bx, dy, by in mappings:
                put(root + 0x64, "4f", dx, bx, dy, by)
                regs = run(render, render + 0x173, this=node)
                tx, ty = size * dx / w, size * dy / h
                self.assertEqual(get(regs[5] - 0x24, "4f"),
                                 (x0 * dx + bx - tx, 1024 * dy + by - ty, size * dx + 2 * tx, size * dy + 2 * ty))
            self.assertEqual(run(texture, SENTINEL, this=iterator)[0], raster)
            put(STACK + 0x10, "II", triangles, frustum)
            put(STACK + 0x28, "12f", 1 / 512, 0, 0, 0, 1 / 256, 1 / 512, 0, -1 / 512, 1 / 256,
                -eye_x / 512, -4 - near, -2 - 1.5 * near)
            write(STACK + 0x60, triangles + 0x18)
            for i in range(3):
                write(transformed + i * 16, 0x40)
            run(texture + 0x20E, texture + 0x31B, ebx=transformed, edx=triangles + 0x18)
            mask = 0
            for i in range(3):
                mask |= read(transformed + i * 16)
                put(pool + 40 * i, "3f", *get(transformed + i * 16 + 4, "3f"))
                put(pool + 40 * i + 0x1C, "ff", *get(iterator + 0x28 + 8 * i, "ff"))
            self.assertEqual(mask & 0x20, 0x20)
            write(vertex_count, 3)
            write(vertex_count + 0x50, 3)
            put(polygon, "II", 3, ring)
            put(ring, "3I", pool, pool + 40, pool + 80)
            put(STACK, "5I", SENTINEL, polygon, 0, 1, mask)
            self.assertEqual(run(read(read(frustum) + 0x7C), SENTINEL, this=frustum)[0], 1)
            self.assertEqual((read(polygon), read(vertex_count)), (4, 5))
            put(STACK, "3I", SENTINEL, 5, pool)
            run(project, SENTINEL, this=camera)
            run(vertices, vertices + 0x13A, ebp=frame, ebx=3, edi=polygon)
            for i, (x, y) in enumerate(expected):
                sx, sy, depth, rhw, u, v = get(tl + i * 32, "4f8xff")
                forward = (y - 1024) / 256 - near
                self.assertAlmostEqual(sx, 160 + (x - eye_x) / 512 * 128 / forward, places=4)
                self.assertAlmostEqual(sy, 120 - ((y - 1024) / 512 - 1.5 * near) * 128 / forward, places=4)
                self.assertAlmostEqual(rhw, k / forward)
                self.assertAlmostEqual(depth, min(0.99, k / forward))
                self.assertEqual(x0 + size * (512 * u - ox - 1) / (w - 2), x)
                self.assertEqual(1024 + size * (oy + h - 1 - 512 * v) / (h - 2), y)
        self.check_redraw(run, put, get, vertices, polygon, tl)
        self.check_ij_transition(profile, run, put, get, texture, project, vertices, tl)
        self.check_split(profile, run, put, get, vertex_count, project, camera, vertices)

    def check_split(self, profile, run, put, get, heap, project, camera, vertices):
        from kernel_unicorn import SENTINEL, STACK

        split = {"en-116": 0x543010, "ru-116": 0x543010, "es-117": 0x528FB0, "ptbr-117": 0x52AF20}[profile]
        polygon, plane, ring, pool, out, tex = 0x805000, 0x805180, 0x805200, 0x805B00, 0x805800, 0x805900
        put(heap, "4I", 3, pool, 0, 16)
        put(heap + 0x38, "4I", 1, polygon, 0, 3)
        put(heap + 0x50, "4I", 3, ring, 0, 32)
        put(polygon, "31I", 3, ring, 0, tex, *([0] * 27))
        put(polygon + 0x71, "3BI", 1, 0, 1, 1)
        put(ring, "3I", pool, pool + 40, pool + 80)
        put(camera + 0x104, "4f", 625.5, 640, -625.5, 360)
        put(camera + 0x120, "f", 1 / 1024)
        # IJ 97061 at the estimated eye for frame 603, cut by a controlled vertical plane at x = -873 m.
        yaw, pitch = map(math.radians, (105.31051, 2.58395))
        c, s, ce, se = math.cos(yaw), math.sin(yaw), math.cos(pitch), math.sin(pitch)
        put(plane + 0x38, "5f", -c, -s * ce, s * se, 6.27647, .001)
        put(polygon + 0x38, "5f", 0, 0, 1, 0, .001)
        for i, (x, y, h) in enumerate(((600, 5064, 11791), (608, 5064, 12359), (608, 5072, 12926))):
            dx, dy, dz = x / 4 - 1024 + 879.27647, y / 4 - 512 - 753.79528, h * .0028285521548241377 - 35.12984
            forward = s * dx + c * dy
            put(pool + 40 * i, "3f", c * dx - s * dy, ce * forward + se * dz, ce * dz - se * forward)
            put(pool + 40 * i + 28, "2f", (1 + 254 * (x - 576) / 32) / 256, (1 + 254 * (5088 - y) / 32) / 256)
        put(STACK, "3I", SENTINEL, 3, pool)
        run(project, SENTINEL, this=camera)
        for i, (x, y) in enumerate(((438.99, 613.19), (449.29, 403.70), (250.12, 250.16))):
            sx, sy = get(pool + i * 40 + 12, "2f")
            self.assertAlmostEqual(sx, x, delta=.01)
            self.assertAlmostEqual(sy, y, delta=.01)
        put(STACK, "7I", SENTINEL, plane, polygon, out, out + 4, heap, 1)
        run(split, SENTINEL)
        self.assertCountEqual(get(out, "2I"), [polygon, polygon + 0x7C])
        for p, order in ((polygon, (3, 1, 2, 4)), (polygon + 0x7C, (0, 3, 4))):
            count, new_ring, texture = get(p, "2I4xI")
            self.assertNotEqual(new_ring, ring)
            self.assertEqual((count, texture), (len(order), tex))
            self.assertEqual(get(p + 0x71, "3BI"), (1, 0, 1, 1))
            self.assertEqual(get(new_ring, f"{count}I"), tuple(pool + 40 * i for i in order))
            self.check_fogged_fan(run, put, get, vertices, p, None)
        print(f"IJ {profile} split {split:#x} terrain 3 -> 4 + 3, both rings replaced")

    def check_redraw(self, run, put, get, vertices, polygon, tl):
        from kernel_unicorn import SENTINEL, STACK

        array = 0x807900
        other = polygon + 0x7C
        put(array, "2I", 2, polygon)
        put(polygon + 0x4C, "4i2f", 100, 100, 200, 200, 20, 24)
        put(other + 0x71, "B", 1)
        # One pixel of overlap with a software polygon reactivates the full terrain fan.
        for left in (200, 199):
            put(other + 0x4C, "4i2f", left, 180, 260, 280, 16, 21)
            run(vertices - 0x281, vertices - 0x267, esi=polygon)
            put(STACK, "2I", SENTINEL, array)
            run(vertices + 0x1A6, SENTINEL)
            self.assertEqual(get(polygon + 0x71, "3BI"), (int(left < 200), 0, 1, 1))
        self.assertGreater(get(polygon + 0x34, "f")[0], 0)
        self.check_fogged_fan(run, put, get, vertices, polygon, tl)

    def check_fogged_fan(self, run, put, get, vertices, polygon, tl):
        from kernel_unicorn import SENTINEL, STACK

        device = 0x807B00
        hardware, build = vertices - 0x7FCA, vertices - 0x5492
        put(device, "I", 1)
        put(STACK + 4, "I", polygon)
        run(hardware, hardware + 0x79C, this=device)
        self.assertEqual(get(device + 16, "I")[0], 0x3F8051EC)
        put(STACK, "3I", SENTINEL, polygon, 1)
        count = get(polygon, "I")[0]
        put(get(build + 0x14F, "I")[0], "BBB", 1, 0, 1)
        put(get(build + 0x1B2, "I")[0], "I", device)
        regs = run(build - 0x148, build + 0x1C7, this=device)
        frame = regs[5]
        buffer = frame - 0x28 - 32 * count
        self.assertEqual(get(frame - 0x14, "I")[0], buffer)
        args = get(regs[4], "6I")
        self.assertEqual(args, (device, 6, 0x1C4, buffer, count, 0x1C))
        self.assertNotEqual(args[3], tl)
        for i in range(count):
            if tl is None:
                ring = get(polygon + 4, "I")[0]
                vertex = get(ring + i * 4, "I")[0]
                x, y, rhw, u, v = get(vertex + 12, "3f4x2f")
                z = min(.99, rhw)
            else:
                x, y, z, rhw, u, v = get(tl + i * 32, "4f8xff")
            redraw = get(buffer + i * 32, "4f8xff")
            self.assertEqual(redraw[:2] + redraw[3:], (x, y, rhw, u, v))
            self.assertAlmostEqual(redraw[2] / z, 1.0025, places=6)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--profile":
        RetailTerrain().exercise(sys.argv[2])
    else:
        unittest.main()
