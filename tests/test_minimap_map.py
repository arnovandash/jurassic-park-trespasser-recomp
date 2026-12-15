#!/usr/bin/env python3
"""src/host/minimap_map.inc against the retail levels (game/data), headless:
py -3 -I -m unittest discover -s tests -p "test_minimap_map.py"
"""
import math
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import minimap_bounds  # noqa: E402
import minimap_map  # noqa: E402
import scn_triggers  # noqa: E402
from minimap_map import BUILDING, GATE, LAND, ROAD, WALL, WATER  # noqa: E402

DATA = ROOT / "game" / "data"
INC = ROOT / "src" / "host" / "minimap_map.inc"
MAX_INC_BYTES = 1_500_000


def original_rotation_point(rx, ry, rz, p):
    """v3Rotate of CRotate3(X,rx) * CRotate3(Y,ry) * CRotate3(Z,rz), as GroffIO's pr3Presence builds it."""
    def q(axis, a):
        c, s = math.cos(a / 2), math.sin(a / 2)
        return (c, axis[0] * s, axis[1] * s, axis[2] * s)

    def multiply(a, b):
        ac, ax, ay, az = a
        bc, bx, by, bz = b
        return (bc * ac - bx * ax - by * ay - bz * az,
                bc * ax + ac * bx + by * az - bz * ay,
                bc * ay + ac * by + bz * ax - bx * az,
                bc * az + ac * bz + bx * ay - by * ax)

    c, sx, sy, sz = multiply(multiply(q((1, 0, 0), rx), q((0, 1, 0), ry)), q((0, 0, 1), rz))
    cc = c * c - 0.5
    x, y, z = p
    return (2 * (x * (cc + sx * sx) + y * (sx * sy - c * sz) + z * (sx * sz + c * sy)),
            2 * (x * (sx * sy + c * sz) + y * (cc + sy * sy) + z * (sy * sz - c * sx)),
            2 * (x * (sx * sz - c * sy) + y * (sy * sz + c * sx) + z * (cc + sz * sz)))


class RotationConvention(unittest.TestCase):
    def test_euler_matrix_matches_original_quaternions(self):
        angles = [(0.31, -0.73, 1.17), (-1.2, 0.4, 2.5), (0.0, 0.0, math.pi / 2), (0.7, -0.8, 0.0)]
        points = [(1.0, 2.0, 3.0), (-2.5, 0.75, 4.0), (0.0, 0.0, 0.0), (-1.0, -2.0, 0.5)]
        for rx, ry, rz in angles:
            m = scn_triggers.rotation_matrix(rx, ry, rz)
            for p in points:
                got = tuple(sum(m[i][j] * p[j] for j in range(3)) for i in range(3))
                want = original_rotation_point(rx, ry, rz, p)
                for a, b in zip(got, want):
                    self.assertAlmostEqual(a, b, places=9)

    def test_world_points_and_trigger_aabb(self):
        rx, ry, rz = 0.31, -0.73, 1.17
        obj = {"position": [10.0, -20.0, 30.0], "rotation": [rx, ry, rz], "scale": 2.0,
               "props": {"BoundVol": 1},
               "geometry": {"local_half_extents": [1.0, 2.0, 3.0]}}
        points = [(sx * 1.0, sy * 2.0, sz * 3.0) for sx in (-1, 1) for sy in (-1, 1) for sz in (-1, 1)]
        world = minimap_map.world_points(obj, points)
        for p, w in zip(points, world):
            want = original_rotation_point(rx, ry, rz, tuple(v * obj["scale"] for v in p))
            for i in range(3):
                self.assertAlmostEqual(w[i], obj["position"][i] + want[i], places=9)
        area = scn_triggers.trigger_area(obj)
        for i in range(3):
            axis = [w[i] for w in world]
            self.assertAlmostEqual(area["world_aabb_min"][i], min(axis), places=2)
            self.assertAlmostEqual(area["world_aabb_max"][i], max(axis), places=2)


def quad(cx, cy, length, width, angle=0.0):
    ux, uy = math.cos(angle), math.sin(angle)
    hl, hw = length / 2, width / 2
    return [(cx + ux * u - uy * v, cy + uy * u + ux * v) for u, v in ((-hl, -hw), (hl, -hw), (hl, hw), (-hl, hw))]


class WallMerge(unittest.TestCase):
    def test_collinear_pieces_become_one_line(self):
        pieces = [quad(x, 0, 8, 2) for x in (0, 8.5, 17, 25.5)]
        merged = minimap_map.merge_walls(pieces)
        self.assertEqual(len(merged), 1)
        self.assertAlmostEqual(max(minimap_map.rect_sides(merged[0])), 33.5, delta=0.6)

    def test_a_real_gap_stays_open(self):
        merged = minimap_map.merge_walls([quad(0, 0, 8, 2), quad(8 + 4 + 4, 0, 8, 2)])
        self.assertEqual(len(merged), 2)

    def test_pieces_that_turn_a_corner_are_not_joined(self):
        merged = minimap_map.merge_walls([quad(0, 0, 10, 2), quad(6, 6, 10, 2, math.pi / 2)])
        self.assertEqual(len(merged), 2)

    def test_distant_parallel_lines_stay_apart(self):
        self.assertEqual(len(minimap_map.merge_walls([quad(0, 0, 20, 2), quad(0, 9, 20, 2)])), 2)

    def test_touching_parallel_pieces_are_one_wall(self):
        self.assertEqual(len(minimap_map.merge_walls([quad(0, 0, 20, 2), quad(0, 2.5, 20, 2)])), 1)

    def test_a_diagonal_line_merges_too(self):
        angle = math.radians(30)
        pieces = [quad(i * 8.3 * math.cos(angle), i * 8.3 * math.sin(angle), 8, 2, angle) for i in range(5)]
        self.assertEqual(len(minimap_map.merge_walls(pieces)), 1)

    def test_a_short_piece_bridges_two_long_ones(self):
        merged = minimap_map.merge_walls([quad(0, 0, 10, 2), quad(14.5, 0, 10, 2), quad(7.2, 0, 3, 2)])
        self.assertEqual(len(merged), 1)

    def test_short_wall_lines_are_not_thinner_than_the_minimum(self):
        a, b = minimap_map.rect_sides(minimap_map.line_quad((0, 0), (1.5, 0)))
        self.assertGreaterEqual(min(a, b), minimap_map.LANDMARK_MIN_WIDTH_M - 1e-9)

    def test_merging_is_order_independent(self):
        pieces = [quad(x, 0, 8, 2) for x in (0, 8.5, 17)] + [quad(40, 5, 6, 2, 1.0)]
        self.assertEqual(sorted(minimap_map.merge_walls(pieces)), sorted(minimap_map.merge_walls(pieces[::-1])))

    def test_merged_quad_encloses_every_piece_without_extra_length(self):
        pieces = [quad(x, 0, 8, 2) for x in (0, 8.5, 17, 25.5)]
        merged = minimap_map.merge_walls(pieces)
        self.assertEqual(len(merged), 1)
        cx, cy, ux, uy, hl, hw = minimap_map.piece_frame(merged[0])
        for piece in pieces:
            for x, y in piece:
                dx, dy = x - cx, y - cy
                self.assertLessEqual(abs(dx * ux + dy * uy), hl + 0.05)
                self.assertLessEqual(abs(-dx * uy + dy * ux), hw + 0.05)
        self.assertAlmostEqual(2 * hl, 33.5, delta=0.25)
        self.assertAlmostEqual(2 * hw, 2.0, delta=0.1)

    def test_parallel_pieces_keep_both_edges(self):
        pieces = [quad(0, 0, 20, 2), quad(0, 2.5, 20, 2)]
        merged = minimap_map.merge_walls(pieces)
        self.assertEqual(len(merged), 1)
        cx, cy, ux, uy, hl, hw = minimap_map.piece_frame(merged[0])
        for piece in pieces:
            for x, y in piece:
                dx, dy = x - cx, y - cy
                self.assertLessEqual(abs(dx * ux + dy * uy), hl + 0.05)
                self.assertLessEqual(abs(-dx * uy + dy * ux), hw + 0.05)
        self.assertAlmostEqual(2 * hw, 4.5, delta=0.15)


class Classification(unittest.TestCase):
    def test_landmark_kinds(self):
        def obj(name, cls="CInstance"):
            return {"name": name, "class": cls}

        kind = minimap_map.landmark_kind
        self.assertEqual(kind(obj("FTownWall03-")), BUILDING)
        self.assertEqual(kind(obj("FHelipad-")), BUILDING)
        self.assertEqual(kind(obj("SElecFence", None)), BUILDING)
        self.assertEqual(kind(obj("SHrbrGate", None)), GATE)
        self.assertEqual(kind(obj("SHammondGateWall", None)), BUILDING)
        self.assertEqual(kind(obj("TrnObj_Street01", "CTerrainObj")), ROAD)
        self.assertEqual(kind(obj("TrnObj_SmmtCon03", "CTerrainObj")), BUILDING)
        for helper in ("FInvisWall01-", "FMonoPhysicsBBox02-", "FWaterfallBox", "NoBakersville03-"):
            self.assertIsNone(kind(obj(helper)), helper)
        for hidden in ("FOceanFloor-14", "FStopSwim-07", "FOceanFloor09", "FStopSwim24"):
            self.assertIsNone(kind(obj(hidden)), hidden)
        for natural in ("VTree01", "ARaptor", "$FPcrate", "FCanyonRock03", "SBeach_Island01"):
            self.assertIsNone(kind(obj(natural, None if natural[0] == "S" else "CInstance")), natural)
        for not_built in ("Baker", "AIDrew", "Occlusion", "$JRaptorA", "PtruckBody"):
            self.assertIsNone(kind(obj(not_built, None)), not_built)
        for terrain in ("TrnObj_Mntn", "TrnObj_MtnSide", "TrnObj_GrssSnd", "TrnObj_Base", "TrnObj_Veg"):
            self.assertIsNone(kind(obj(terrain, "CTerrainObj")), terrain)

    def test_water_sources(self):
        def obj(name, cls, **props):
            return {"name": name, "class": cls, "props": props}

        self.assertTrue(minimap_map.is_water_surface(obj("TBeachPond", "CEntityWater")))
        self.assertTrue(minimap_map.is_water_surface(obj("Ocean", "CInstance", Anim00="Ocean01t2.bmp")))
        self.assertFalse(minimap_map.is_water_surface(obj("WF", "CInstance", Anim00="TIJWF05_0000t2.BMP")))
        self.assertFalse(minimap_map.is_water_surface(obj("Pscreen", "CInstance", Anim00="Pcraydisplay0000000.bmp")))
        self.assertTrue(minimap_map.is_water_terrain(obj("TrnObj_PhilLagoonBtm01", "CTerrainObj", SoundMaterial="Terrain - Water")))
        for dry in ("TrnObj_StreamBed9", "TrnObj_IJStream12"):
            self.assertFalse(minimap_map.is_water_terrain(obj(dry, "CTerrainObj", SoundMaterial="Terrain - Dirt")), dry)
        self.assertFalse(minimap_map.is_water_terrain(obj("TrnObj_OceanSound00", "CTerrainObj", SoundMaterial="Terrain - Water2")))
        self.assertTrue(minimap_map.is_sea_tile(obj("TrnObj_Ocean3", "CTerrainObj")))
        self.assertFalse(minimap_map.is_land_object(obj("TrnObj_Ocean3", "CTerrainObj")))


class Vehicles(unittest.TestCase):
    BODIES = ("PHJeepCrshed00-00", "PHJeepCrshSuvy00-910", "PHunterJeepCrashed00-02", "PHunterJeepSuvy00-00",
              "PHunterJeep00-00", "PHjeepOpenBody00-01", "PHjeepOpenBodyHack00-00", "PHjeepSLDseatBody00-00",
              "PtruckBody00-04", "PMercedesUnimoBody00-01")
    NOT_BODIES = ("PtruckDoorL00-00", "PtruckHood00-00", "PtruckLoorR-00", "PHunterJeepDoorL-00", "PHunterJeepDoorR00-00",
                  "PHjeepOpenSeat01-00", "PHjeepOpenStWeel00-00", "PHjeepOpenwindow00-00", "PMercedesUnimoBdoor00-00",
                  "FMercTruck27-00", "FPTruck14-00", "$FPHjeepBody01-00", "PAplaneCrate00", "PHelicopter06-00",
                  "Phelicopter00-00", "SMonoRailTrack4-00", "TRocB_16InchDia-01", "PCrate00-00", "Pdoor00-00", "Pbox-00")

    def test_a_vehicle_body_is_recognised(self):
        for name in self.BODIES:
            self.assertTrue(minimap_map.VEHICLE_BODY.match(name), name)

    def test_parts_and_common_objects_are_not_vehicles(self):
        for name in self.NOT_BODIES:
            self.assertFalse(minimap_map.VEHICLE_BODY.match(name), name)

    def test_size_classes(self):
        size = minimap_map.vehicle_size
        for name in ("PtruckBody00-04", "PMercedesUnimoBody00-01"):
            self.assertEqual(size(name), minimap_map.VEHICLE_LARGE, name)
        for name in ("PHJeepCrshSuvy00-910", "PHunterJeepSuvy00-00", "PHJeepCrshed00-02"):
            self.assertEqual(size(name), minimap_map.VEHICLE_MEDIUM, name)
        for name in ("PHjeepOpenBody00-01", "PHjeepOpenBodyHack00-00", "PHjeepSLDseatBody00-00", "PHunterJeep00-00",
                     "PHunterJeepCrashed00-02"):
            self.assertEqual(size(name), minimap_map.VEHICLE_SMALL, name)

    def test_the_bodies_of_one_vehicle_give_one_marker(self):
        near = [(10.0, 10.0, 1.0, 0.0, 2), (11.5, 10.5, 0.0, 1.0, 2), (12.0, 9.0, 1.0, 0.0, 2)]
        self.assertEqual(len(minimap_map.merge_vehicles(near)), 1)

    def test_separate_vehicles_stay_separate(self):
        apart = [(0.0, 0.0, 1.0, 0.0, 0), (4.2, 0.0, 1.0, 0.0, 1), (100.0, 5.0, 0.0, 1.0, 2)]
        self.assertEqual(len(minimap_map.merge_vehicles(apart)), 3)

    def test_merging_keeps_the_first_marker(self):
        kept = minimap_map.merge_vehicles([(5.0, 5.0, 1.0, 0.0, 2), (6.0, 5.0, 0.0, 1.0, 0)])
        self.assertEqual(kept, [(5.0, 5.0, 1.0, 0.0, 2)])


@unittest.skipUnless((DATA / "be.scn").exists(), "retail level data not installed")
class MinimapMap(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.names = minimap_bounds.available_levels(DATA)
        cls.levels = []
        cls.raw = {}
        for name in cls.names:
            raw = []
            lv = minimap_map.build_level(DATA, name, None, raw)
            cls.levels.append(lv)
            cls.raw[lv["id"]] = raw
        cls.by_id = {lv["id"]: lv for lv in cls.levels}

    @staticmethod
    def rect_contains(outer, inner, tolerance=0.35):
        cx, cy, ux, uy, hl, hw = minimap_map.piece_frame(outer)
        return all(abs((x - cx) * ux + (y - cy) * uy) <= hl + tolerance and
                   abs(-(x - cx) * uy + (y - cy) * ux) <= hw + tolerance for x, y in inner)

    def kinds(self, lv):
        out = [0, 0, 0, 0]
        for kind, _ in lv["landmarks"]:
            out[kind] += 1
        return out

    def water_cells(self, lv):
        cells = set()
        for start, length, row, kind in lv["runs"]:
            if kind == WATER:
                cells.update((c, row) for c in range(start, start + length))
        return cells

    def cell(self, lv, x, y):
        b = minimap_bounds.bounds_for(DATA, lv["id"].lower())
        return (int((x - b["min_x"]) / ((b["max_x"] - b["min_x"]) / lv["cols"])),
                int((b["max_y"] - y) / ((b["max_y"] - b["min_y"]) / lv["rows"])))

    def test_every_level_has_geometry(self):
        for lv in self.levels:
            self.assertTrue(any(kind == LAND for _, _, _, kind in lv["runs"]), lv["id"])

    def test_extra_maps_are_present(self):
        for name in ("TESTSCENE", "TESTSCNNGHT", "DEMO"):
            self.assertIn(name, self.by_id)
            self.assertGreater(len(self.by_id[name]["runs"]), 0, name)

    def test_water_is_derived(self):
        for name in ("BE", "JR", "IJ", "LAB", "AS"):
            self.assertGreater(len(self.water_cells(self.by_id[name])), 0, name)
        for name in ("SUM", "AS2"):
            self.assertEqual(len(self.water_cells(self.by_id[name])), 0, name)

    def test_water_sources_are_surfaces_not_beds(self):
        for lv in self.levels:
            for name, cls, extent, level, role in lv["water_sources"]:
                self.assertNotRegex(name, r"(?i)stream|lakebed|sound", lv["id"])
                if role == "plane":
                    self.assertIn(cls, ("CInstance",), name)
                    self.assertGreater(extent, minimap_map.PLANE_M, name)
                if cls == "CTerrainObj":
                    self.assertLessEqual(extent, minimap_map.PATCH_MAX_M, name)
        be = [s for s in self.by_id["BE"]["water_sources"] if s[4] == "plane"]
        self.assertEqual([s[0] for s in be], ["Ocean-00"])
        self.assertAlmostEqual(be[0][3], 12.1, places=1)

    def test_every_water_entity_is_in_the_water_mask(self):
        for name in ("be", "jr", "ij", "lab"):
            lv = self.by_id[name.upper()]
            cells = self.water_cells(lv)
            res = minimap_map.analyse_level(DATA, name)
            entities = [o for o in res["objects"] if o["class"] == "CEntityWater"]
            self.assertTrue(entities, name)
            for o in entities:
                c, r = self.cell(lv, o["position"][0], o["position"][1])
                near = {(c + dc, r + dr) for dc in (-1, 0, 1) for dr in (-1, 0, 1)}
                self.assertTrue(near & cells, "%s %s" % (name, o["name"]))

    def test_dry_ground_is_not_water(self):
        be, jr = self.by_id["BE"], self.by_id["JR"]
        self.assertNotIn(self.cell(be, -1883.9, -831.6), self.water_cells(be))
        self.assertNotIn(self.cell(jr, -2053.8, 450.6), self.water_cells(jr))
        self.assertIn(self.cell(be, -1833.4, -986.3), self.water_cells(be))

    def test_runs_inside_mask(self):
        for lv in self.levels:
            self.assertGreater(lv["cols"], 0)
            self.assertLessEqual(lv["cols"], minimap_map.MAX_COLS)
            for start, length, row, kind in lv["runs"]:
                self.assertLess(row, lv["rows"], lv["id"])
                self.assertGreater(length, 0)
                self.assertLess(start, lv["cols"], lv["id"])
                self.assertLessEqual(start + length, lv["cols"], lv["id"])
                self.assertIn(kind, (LAND, WATER))

    def test_size_limits(self):
        self.assertLessEqual(INC.stat().st_size, MAX_INC_BYTES)
        for lv in self.levels:
            self.assertLessEqual(len(lv["runs"]), 3500, lv["id"])
            self.assertLessEqual(len(lv["landmarks"]), 900, lv["id"])

    def test_landmarks_are_real_footprints_inside_the_level(self):
        for lv in self.levels:
            b = minimap_bounds.bounds_for(DATA, lv["id"].lower())
            for kind, q in lv["landmarks"]:
                self.assertEqual(len(q), 4)
                for x, y in q:
                    self.assertTrue(math.isfinite(x) and math.isfinite(y), lv["id"])
                    self.assertTrue(b["min_x"] - 250 <= x <= b["max_x"] + 250 and b["min_y"] - 250 <= y <= b["max_y"] + 250,
                                    "%s landmark outside the level" % lv["id"])
                a, c = minimap_map.rect_sides(q)
                self.assertGreaterEqual(min(a, c), minimap_map.LANDMARK_MIN_WIDTH_M - 0.25, lv["id"])
                if kind == WALL:
                    self.assertLessEqual(min(a, c), minimap_map.WALL_MAX_WIDTH_M + 0.5, lv["id"])
                if kind == GATE:
                    self.assertLessEqual(max(a, c), minimap_map.GATE_MAX_M + 0.5, lv["id"])

    def test_every_raw_landmark_piece_is_preserved(self):
        for lv in self.levels:
            raw = self.raw[lv["id"]]
            final = lv["landmarks"]
            exact = {(kind, tuple((round(x, 1), round(y, 1)) for x, y in q)) for kind, q in final}
            raw_other = [(name, kind, q) for name, kind, q in raw if kind != WALL]
            raw_walls = [(name, kind, q) for name, kind, q in raw if kind == WALL]
            for name, kind, q in raw_other:
                key = (kind, tuple((round(x, 1), round(y, 1)) for x, y in q))
                self.assertIn(key, exact, "%s: %s lost" % (lv["id"], name))
            for name, _kind, q in raw_walls:
                self.assertTrue(any(self.rect_contains(outer, q) for _kind, outer in final),
                                "%s: wall %s lost" % (lv["id"], name))
            for kind, q in final:
                key = (kind, tuple((round(x, 1), round(y, 1)) for x, y in q))
                if key in exact and any((k, tuple((round(x, 1), round(y, 1)) for x, y in p)) == key
                                        for _n, k, p in raw_other):
                    continue
                self.assertTrue(any(self.rect_contains(q, piece) for _n, _k, piece in raw_walls),
                                "%s: landmark %s has no raw source" % (lv["id"], key))

    def test_summit_wall_consolidation_is_geometric(self):
        lv = self.by_id["SUM"]
        raw_walls = [(name, q) for name, kind, q in self.raw["SUM"] if kind == WALL]
        fences = [(name, q) for name, q in raw_walls if "ElectricFence" in name or "ElecFence" in name]
        self.assertGreater(len(fences), 100)
        groups = []
        for kind, outer in lv["landmarks"]:
            members = [q for _name, q in fences if self.rect_contains(outer, q)]
            if members:
                groups.append((kind, minimap_map.rect_sides(outer), members, outer))
        self.assertEqual(len(groups), 5)
        self.assertTrue(all(kind == WALL for kind, _sides, _m, _q in groups))
        lengths = sorted(max(sides) for _k, sides, _m, _q in groups)
        for got, want in zip(lengths, (25.7, 25.7, 25.8, 35.5, 51.5)):
            self.assertAlmostEqual(got, want, delta=0.25)
        self.assertEqual(sum(len(m) for _k, _s, m, _q in groups), len(fences))
        for kind, sides, members, outer in groups:
            self.assertGreaterEqual(len(members), 25)
            self.assertLessEqual(min(sides), minimap_map.WALL_MAX_WIDTH_M + 0.5)
            cx, cy, ux, uy, hl, hw = minimap_map.piece_frame(outer)
            self.assertAlmostEqual(max(sides), 2 * hl, delta=0.05)
            self.assertAlmostEqual(min(sides), 2 * hw, delta=0.05)

    def test_no_giant_false_squares(self):
        for lv in self.levels:
            for kind, q in lv["landmarks"]:
                a, c = minimap_map.rect_sides(q)
                if kind in (BUILDING, GATE):
                    self.assertLessEqual(min(a, c), 45.0, "%s: a %s %.0f x %.0f m block" % (lv["id"], kind, a, c))
                    self.assertLessEqual(a * c, 4200.0, "%s: a %.0f x %.0f m block" % (lv["id"], a, c))

    def test_walls_are_merged_into_lines(self):
        sum_walls = [max(minimap_map.rect_sides(q)) for k, q in self.by_id["SUM"]["landmarks"] if k == WALL]
        self.assertGreaterEqual(max(sum_walls), 40.0)
        it_walls = [max(minimap_map.rect_sides(q)) for k, q in self.by_id["IT"]["landmarks"] if k == WALL]
        self.assertGreaterEqual(sum(it_walls) / len(it_walls), 9.0)
        self.assertGreaterEqual(max(it_walls), 100.0)

    def test_buildings_and_gates_are_kept(self):
        it = self.kinds(self.by_id["IT"])
        self.assertGreaterEqual(it[BUILDING], 100)
        self.assertGreaterEqual(it[WALL], 150)
        self.assertGreaterEqual(it[ROAD], 100)
        self.assertGreaterEqual(it[GATE], 5)
        self.assertGreaterEqual(self.kinds(self.by_id["LAB"])[GATE], 10)
        self.assertGreaterEqual(sum(self.kinds(self.by_id["LAB"])[:2]), 150)

    def test_summit_has_structures(self):
        sum_kinds = self.kinds(self.by_id["SUM"])
        self.assertGreaterEqual(sum_kinds[BUILDING], 15)
        self.assertGreaterEqual(sum_kinds[WALL], 30)
        self.assertGreaterEqual(len(self.by_id["SUM"]["landmarks"]), 50)

    def test_deterministic(self):
        for name in ("be", "sum", "testscene"):
            again = minimap_map.build_level(DATA, name)
            first = self.by_id[name.upper()]
            self.assertEqual(first["runs"], again["runs"], name)
            self.assertEqual(first["landmarks"], again["landmarks"], name)

    def test_vehicles_are_the_retail_ones(self):
        counts = {lv["id"]: len(lv["vehicles"]) for lv in self.levels}
        self.assertGreaterEqual(counts["IJ"], 10)
        self.assertGreaterEqual(counts["BE"], 3)
        self.assertGreaterEqual(counts["AS"], 5)
        self.assertGreaterEqual(counts["JR"], 3)
        self.assertEqual(counts["SUM"], 0)
        for lv in self.levels:
            b = minimap_bounds.bounds_for(DATA, lv["id"].lower())
            for x, y, ax, ay, size in lv["vehicles"]:
                self.assertIn(size, (0, 1, 2))
                self.assertTrue(b["min_x"] <= x <= b["max_x"] and b["min_y"] <= y <= b["max_y"], (lv["id"], x, y))
                self.assertAlmostEqual(math.hypot(ax, ay), 1.0, delta=0.01)
            for i, a in enumerate(lv["vehicles"]):
                for other in lv["vehicles"][i + 1:]:
                    self.assertGreaterEqual(math.hypot(a[0] - other[0], a[1] - other[1]), minimap_map.VEHICLE_MERGE_M)

    def test_a_vehicle_is_not_a_landmark(self):
        for lv in self.levels:
            for x, y, _ax, _ay, _size in lv["vehicles"]:
                for kind, q in lv["landmarks"]:
                    if kind in (BUILDING, GATE):
                        cx, cy = sum(p[0] for p in q) / 4, sum(p[1] for p in q) / 4
                        self.assertGreater(math.hypot(x - cx, y - cy), 1.0, (lv["id"], x, y))

    @unittest.skipIf(sys.version_info < (3, 10), "math.hypot rounds differently before Python 3.10, which moves ties of the wall merge: the committed file comes from the project's Python")
    def test_committed_file_matches_a_fresh_generation(self):
        original = minimap_map.OUT
        with tempfile.TemporaryDirectory() as folder:
            temp = Path(folder) / "minimap_map.inc"
            minimap_map.OUT = temp
            try:
                minimap_map.emit(self.levels)
                self.assertEqual(temp.read_bytes().replace(b"\r\n", b"\n"), INC.read_bytes().replace(b"\r\n", b"\n"))
            finally:
                minimap_map.OUT = original


@unittest.skipUnless((DATA / "be-130.pid").exists(), "retail level data not installed")
class PidMaterials(unittest.TestCase):
    """The PID directory format rules: iBumpMap is a flag, not the pixel format field."""

    @staticmethod
    def read_pid(path):
        raw = path.read_bytes()
        version, bump_bits, first, count, pal_offset, pal_count = struct.unpack_from("<6I", raw, 0)
        palettes = []
        at = 32
        for _ in range(pal_count):
            length, entries, _hash = struct.unpack_from("<3I", raw, at)
            palettes.append(entries)
            at += length
        entries = []
        for i in range(count):
            size, offset, width, height, pitch, depth, _colour, transparent, bump, _occlusion, palette, _pad, lo, hi = \
                struct.unpack_from("<14I", raw, first + i * 56)
            entries.append({"size": size, "offset": offset, "width": width, "height": height, "pitch": pitch,
                            "depth": depth, "transparent": transparent, "bump": bump, "palette": palette,
                            "hash": (hi << 32) | lo})
        return {"version": version, "bump_bits": bump_bits, "entries": entries, "palettes": palettes,
                "pal_offset": pal_offset, "pal_count": pal_count}

    def test_retail_pid_format_matrix(self):
        self.assertEqual(self.read_pid(DATA / "be-130.pid")["bump_bits"], 16)
        expected = {"be": (7864, 3212, 52, 3264, 4594, 6, {64: 3264}),
                    "ij": (15224, 8294, 88, 8382, 6837, 5, {64: 8382})}
        for stem, (count, bump16, bump1, bump_pal, depth8, direct4444, palette_sizes) in expected.items():
            pid = self.read_pid(DATA / (stem + "-130.pid"))
            entries = pid["entries"]
            self.assertEqual(len(entries), count, stem)
            self.assertEqual(pid["bump_bits"], 16, stem)
            self.assertTrue(all(e["size"] == 56 for e in entries), stem)
            self.assertTrue(all(e["depth"] in (8, 16) for e in entries), stem)
            self.assertEqual(sum(e["bump"] == 16 for e in entries), bump16, stem)
            self.assertEqual(sum(e["bump"] == 1 for e in entries), bump1, stem)
            self.assertEqual(sum(e["depth"] == 16 and e["bump"] != 0 for e in entries), bump_pal, stem)
            self.assertEqual(sum(e["depth"] == 8 for e in entries), depth8, stem)
            self.assertEqual(sum(e["depth"] == 16 and e["bump"] == 0 for e in entries), direct4444, stem)
            sizes = {}
            for e in entries:
                if e["depth"] == 16 and e["bump"] != 0:
                    self.assertNotEqual(e["palette"], 0xFFFFFFFF, stem)
                    self.assertLess(e["palette"], len(pid["palettes"]), stem)
                    self.assertIn(e["bump"], (1, 16), stem)
                    sizes[pid["palettes"][e["palette"]]] = sizes.get(pid["palettes"][e["palette"]], 0) + 1
                if e["depth"] == 16 and e["bump"] == 0:
                    self.assertEqual(e["palette"], 0xFFFFFFFF, stem)
                if e["depth"] == 8:
                    self.assertEqual(e["bump"], 0, stem)
                    self.assertLess(e["palette"], len(pid["palettes"]), stem)
            self.assertEqual(sizes, palette_sizes, stem)

    def test_all_installed_pids_follow_the_directory_rules(self):
        files = sorted(DATA.glob("*-130.pid"))
        self.assertGreaterEqual(len(files), 2)
        for path in files:
            pid = self.read_pid(path)
            entries = pid["entries"]
            self.assertEqual(pid["version"], 304, path.name)
            self.assertEqual(pid["bump_bits"], 16, path.name)
            self.assertTrue(all(e["size"] == 56 for e in entries), path.name)
            self.assertTrue(all(e["depth"] in (8, 16) for e in entries), path.name)
            self.assertTrue(all(e["bump"] in (0, 1, 16) for e in entries), path.name)
            self.assertEqual(sum(e["depth"] == 8 and e["bump"] != 0 for e in entries), 0, path.name)
            self.assertEqual(sum(e["depth"] == 16 and e["bump"] != 0 and e["palette"] == 0xFFFFFFFF for e in entries), 0,
                             path.name)
            self.assertEqual(sum(e["depth"] == 16 and e["bump"] == 0 and e["palette"] != 0xFFFFFFFF for e in entries), 0,
                             path.name)
            for e in entries:
                self.assertLessEqual(e["width"] * e["height"], 2048 * 2048, path.name)
                if e["palette"] != 0xFFFFFFFF:
                    self.assertLess(e["palette"], len(pid["palettes"]), path.name)
                    self.assertGreaterEqual(e["pitch"], e["width"] * ((e["depth"] + 7) // 8), path.name)


if __name__ == "__main__":
    unittest.main()
