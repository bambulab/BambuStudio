import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from zipfile import ZipFile

PROFILES = Path(__file__).resolve().parents[2] / "resources/profiles/BBL"
CLI_VALIDATE_ERROR = -51
CLI_SLICING_ERROR = -100
NOZZLES = [
    "--load-filaments", "body.json;detail.json",
    "--filament-map-mode", "Manual", "--filament-map", "2,1",
    "--filament-diameter-map", "0.4;0.2",
    "--extruder-nozzle-count", "1,1", "--extruder-nozzle-volume-type", "Standard,Standard",
    "--extruder-nozzle-diameter", "0.2,0.4",
]


def flatten_preset(kind, name):
    data = json.loads((PROFILES / kind / (name + ".json")).read_text(encoding="utf-8"))
    base = flatten_preset(kind, data.pop("inherits")) if "inherits" in data else {}
    for include in data.pop("include", []):
        base.update(flatten_preset(kind, include))
    return {**base, **data}


def box(path, width, height):
    with path.open("w") as obj:
        for z in (0, height):
            for y in (0, width):
                for x in (0, width):
                    print("v", x, y, z, file=obj)
        for a, b, c, d in [(1, 3, 4, 2), (5, 6, 8, 7), (1, 2, 6, 5),
                           (3, 7, 8, 4), (1, 5, 7, 3), (2, 4, 8, 6)]:
            print("f", a, b, c, file=obj)
            print("f", a, c, d, file=obj)


def plate(heights, body_height=23.1, pairs=10, z_range=(22.5, 23.5)):
    parts = []
    for i in range(pairs):
        for name, filament, inset, z in [("body", 1, 0, 0), ("detail", 2, 2, body_height)]:
            parts.append(dict(path=name + ".obj", count=1, filaments=[filament],
                              pos_x=[80 + 18 * (i % 5) + inset], pos_y=[120 + 18 * (i // 5) + inset],
                              pos_z=[z], assemble_index=[1 + i % len(heights)]))
    params = []
    for index, height in enumerate(heights, 1):
        top = dict(min_z=z_range[0], max_z=z_range[1], range_params=dict(layer_height=height))
        params.append(dict(assemble_index=index, height_ranges=[top]))
    return dict(plate_name="Tower", need_arrange=False, objects=parts, assembled_params=params)


def relative_e_depositions(gcode):
    tool = height = role = x = y = z = None
    for line in gcode.splitlines():
        if line.startswith("; LAYER_HEIGHT:"):
            height = float(line.split()[-1])
        elif line.startswith("; FEATURE:"):
            role = line.split(": ", 1)[1]
        elif line in ("; CHANGE_LAYER", "; WIPE_TOWER_END"):
            role = None
        elif re.match(r"^T[01]\b", line):
            tool = int(line[1])
        elif line.startswith(("G0 ", "G1 ", "G2 ", "G3 ")):
            args = {k: float(v) for k, v in re.findall(r"\b([XYZE])(-?[\d.]+)", line.partition(";")[0])}
            old = x, y
            x, y, z = args.get("X", x), args.get("Y", y), args.get("Z", z)
            if role in ("Prime tower", "Outer wall") and args.get("E", 0) > 0 and (x, y) != old:
                yield role, tool, z, height


class MixedNozzleTower(unittest.TestCase):
    def slice_project(self, heights, *, pairs=10, body_height=23.1, detail_height=0.4,
                      z_range=(22.5, 23.5), detection=False, expected_error=None):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        work = Path(tmp.name)

        def run(*args):
            return subprocess.run([slicer, "--datadir", "data", "--outputdir", work, *args], cwd=work,
                                  env=dict(os.environ, TMPDIR=str(work), HOME=str(work), CFFIXED_USER_HOME=str(work)),
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

        box(work / "body.obj", 10, body_height)
        box(work / "detail.obj", 6, detail_height)
        process = flatten_preset("process", "0.20mm Standard @BBL H2D")
        process.update(layer_height="0.2", initial_layer_print_height="0.2",
                       enable_prime_tower="1", enable_wrapping_detection=str(int(detection)))
        files = {
            "machine": flatten_preset("machine", "Bambu Lab H2D 0.4 nozzle"),
            "process": process,
            "body": flatten_preset("filament", "Bambu ABS @BBL H2D"),
            "detail": flatten_preset("filament", "Bambu ABS @BBL H2D 0.2 nozzle"),
            "assembly": dict(plates=[plate(heights, body_height, pairs, z_range)]),
        }
        for name, data in files.items():
            (work / (name + ".json")).write_text(json.dumps(data), encoding="utf-8")

        project = work / "project.3mf"
        create = run("--load-settings", "machine.json;process.json", *NOZZLES,
                     "--multi-nozzle-diameter-mode", "--curr-bed-type", "Textured PEI Plate",
                     "--filament-colour", "#FFFFFF;#000000", "--flush-volumes-matrix", "0,280,280,0,0,280,280,0",
                     "--load-assemble-list", "assembly.json", "--export-3mf", project.name)
        self.assertEqual(create.returncode, 0, create.stdout)
        output = work / "sliced.3mf"
        result = run(*NOZZLES, "--slice", "1", "--export-3mf", output.name, project.name)
        if result.returncode:
            self.assertFalse(output.exists())
            self.assertFalse(list(work.glob("*.gcode")))
            code = json.loads((work / "result.json").read_text())["return_code"]
            self.assertEqual(code, expected_error, result.stdout)
            if expected_error == CLI_VALIDATE_ERROR:
                self.assertIn("same variable layer height", result.stdout)
            elif expected_error == CLI_SLICING_ERROR:
                self.assertIn("prime tower", result.stdout.lower())
                self.assertIn("0.080", result.stdout)
                self.assertIn(f"{float(heights[0]) / 2:.3f}", result.stdout)
            return

        with ZipFile(output) as archive:
            gcode = archive.read("Metadata/plate_1.gcode").decode()
        self.assertIn("; filament_map = 2,1", gcode)
        self.assertIn("; filament_diameter_map = 0.4;0.2", gcode)
        self.assertIn("; nozzle_diameter = 0.2,0.4", gcode)
        self.assertIn("; use_relative_e_distances = 1", gcode)
        self.assertIn("; enable_wrapping_detection = " + str(int(detection)), gcode)
        if detection:
            self.assert_probe_visits(gcode)
        tower = set()
        walls = set()
        for role, tool, z, height in relative_e_depositions(gcode):
            if role == "Prime tower":
                low, high = [(0.08, 0.28), (0.04, 0.14)][tool]
                self.assertTrue(low - 1e-4 <= height <= high + 1e-4,
                                f"T{tool} at Z{z} deposits {height} mm outside {low}..{high} mm")
                tower.add((tool, z, round(height, 3)))
            else:
                walls.add((tool, z))
        self.assertIsNone(expected_error, "Unexpectedly exported a sliced project")
        self.assertTrue(tower)
        return tower, walls

    def assert_probe_visits(self, gcode):
        probes = []
        for index, layer in enumerate(gcode.split("; CHANGE_LAYER")[1:]):
            self.assertEqual(layer.count("M1002 judge_flag g39_forced_detection_flag"), 1, f"Detection on layer {index}")
            probe = re.search(r"(?m)^\s*G39\b", layer)
            if probe:
                probes.append(index)
                first = next(relative_e_depositions(layer[probe.end():]), None)
                self.assertIsNotNone(first, f"No extrusion after probing on layer {index}")
                self.assertEqual(first[0], "Prime tower")
        self.assertEqual(probes, [3, 10, 19])

    def test_nozzle_minimum_on_fine_grid(self):
        options = dict(pairs=1, body_height=3.1, z_range=(1.5, 3.5), detection=True)
        self.slice_project(["0.158"], expected_error=CLI_SLICING_ERROR, **options)
        tower, _ = self.slice_project(["0.160"], **options)
        self.assertIn((0, 1.58, 0.08), tower)
        levels = sorted({z for tool, z, _ in tower if tool == 0 and z >= 1.5})
        self.assertEqual(levels[0], 1.5)
        for lower, upper in zip(levels, levels[1:]):
            self.assertAlmostEqual(upper - lower, 0.08, places=4)

    def check_top_range(self, detection):
        tower, walls = self.slice_project(["0.08"], detection=detection)
        self.assertTrue({(0, 22.54), (0, 22.62), (0, 22.70), (1, 23.5)} <= walls)
        self.assertEqual({tool for tool, z, _ in tower if z > 22.5}, {0, 1})
        levels = sorted({0.0} | {z for _, z, _ in tower})
        if detection:
            # Whole tower layers merge together. Ramming can add a second flow height at the same Z.
            steps = {z: round(z - below, 3) for below, z in zip(levels, levels[1:])}
            for tool, z, _ in tower:
                self.assertIn((tool, z, steps[z]), tower)
        else:
            for tool, z, height in tower:
                self.assertIn(round(z - height, 3), levels,
                              f"T{tool} tower slab at Z{z} has no layer below it")
        self.assertEqual((tower, walls), self.slice_project(["0.08"] * 10, detection=detection))

    def test_clumping_detection_keeps_probe_visits_and_merges_thin_layers(self):
        self.check_top_range(detection=True)

    def test_identical_modifiers_have_the_same_schedule_as_one_assembly(self):
        self.check_top_range(detection=False)

    def test_incompatible_modifiers_are_still_rejected(self):
        self.slice_project(["0.12"] + ["0.08"] * 9, expected_error=CLI_VALIDATE_ERROR)

    def test_shorter_schedule_cannot_hide_conflicting_final_layers(self):
        self.slice_project(["0.20", "0.08", "0.12"], pairs=3, body_height=1.4, detail_height=0.635,
                           z_range=(2.0, 2.1), expected_error=CLI_VALIDATE_ERROR)


if __name__ == "__main__":
    slicer = Path(sys.argv.pop(1)).resolve()
    unittest.main()
