#!/usr/bin/env python3
'''Offline CLI printer-model identity regression check.

Example (use full, resolved profiles per the CLI documentation):
  python tests/test_cli_printer_model_id.py --studio /path/to/bambu-studio \
    --machine machine.json --process process.json --filament filament.json \
    --model test.stl --resources /path/to/resources --bed "Textured PEI Plate"

Run against a release-like build with no machine_full directory to cover #12870.
This script stages local temporary files only; it never sends a print.
'''
import argparse
import json
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET
import zipfile


def run(studio, output, *args):
    command = [str(studio), "--outputdir", str(output), *map(str, args)]
    result = subprocess.run(command, cwd=output, capture_output=True, timeout=300)
    if result.returncode:
        raise RuntimeError(f"Slicer failed ({result.returncode}): "
                           + result.stderr.decode(errors="replace")[-1000:] + "\n" + result.stdout.decode(errors="replace")[-3000:] + "\n" + ((output / "result.json").read_text(errors="replace") if (output / "result.json").exists() else ""))


def validate(sliced, expected):
    with zipfile.ZipFile(sliced) as archive:
        root = ET.fromstring(archive.read("Metadata/slice_info.config"))
        plates = root.findall("plate")
        if not plates:
            raise AssertionError("No sliced plate in archive")
        for plate in plates:
            meta = {item.attrib["key"]: item.attrib["value"]
                    for item in plate.findall("metadata")}
            actual = meta.get("printer_model_id")
            if actual != expected:
                raise AssertionError(f"{sliced.name}: expected {expected!r}, got {actual!r}")
            if meta.get("outside") == "true":
                raise AssertionError("Unexpected out-of-bounds test model")
            index = meta["index"]
            if archive.getinfo(f"Metadata/plate_{index}.gcode").file_size == 0:
                raise AssertionError("No actual G-code generated")
        print(f"PASS {sliced.name}: {expected}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("studio", "machine", "process", "filament", "model", "resources"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--bed", required=True)
    args = parser.parse_args()
    for name in ("studio", "machine", "process", "filament", "model", "resources"):
        setattr(args, name, getattr(args, name).resolve(strict=True))
    model = json.loads(args.machine.read_text(encoding="utf-8-sig"))["printer_model"]
    descriptor = args.resources / "profiles" / "BBL" / "machine" / (model + ".json")
    expected = json.loads(descriptor.read_text(encoding="utf-8-sig"))["model_id"]
    assert expected, "Factory model descriptor must have a nonempty ID"
    configs = ("--curr-bed-type", args.bed, "--load-settings",
               str(args.machine) + ";" + str(args.process),
               "--load-filaments", args.filament, "--arrange", "1")
    with tempfile.TemporaryDirectory(prefix="bbl-model-id-") as directory:
        out = Path(directory)
        # Exercise the external STL/full-profile CLI path.
        run(args.studio, out, *configs, "--slice", "1", "--min-save",
            "--export-3mf", "external.gcode.3mf", args.model)
        validate(out / "external.gcode.3mf", expected)
        # Export a full project with those settings, then slice the project
        # without machine overrides. Catch regressions where only the explicit
        # --load-settings path resolves the model ID.
        run(args.studio, out, *configs, "--slice", "1", "--export-3mf", "project.3mf", args.model)
        run(args.studio, out, "--slice", "1", "--min-save",
            "--export-3mf", "project.gcode.3mf", out / "project.3mf")
        validate(out / "project.gcode.3mf", expected)


if __name__ == "__main__":
    main()
