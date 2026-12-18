"""Run with python tests/3mf_matrix_roundtrip.py /path/to/bambu-studio."""

import math
from pathlib import Path
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile


def transforms(path):
    with zipfile.ZipFile(path) as archive:
        model = ET.fromstring(archive.read("3D/3dmodel.model"))
        config = ET.fromstring(archive.read("Metadata/model_settings.config"))

    # Object order can change on export. Match parts within each object by ID.
    result = {}
    for obj in model.findall(".//{*}object"):
        for component in obj.findall("{*}components/{*}component"):
            key = (obj.get("id"), component.get("objectid"))
            result[key] = tuple(map(float, component.get("transform").split()))
    for obj in config.findall("object"):
        for part in obj.findall("part"):
            key = (obj.get("id"), part.get("id"))
            matrix = part.find("metadata[@key='matrix']")
            result[key] += tuple(map(float, matrix.get("value").split()))
    return result


def check_roundtrip(executable):
    source = Path(__file__).resolve().parents[1] / "resources/calib/pressure_advance/auto_pa_line_single.3mf"
    expected = transforms(source)
    if not expected or any(len(values) != 12 + 16 for values in expected.values()):
        raise AssertionError("Expected component transforms and part matrices")

    with tempfile.TemporaryDirectory() as folder:
        for iteration in (1, 2):
            target = Path(folder) / f"roundtrip-{iteration}.3mf"
            subprocess.run(
                [executable, "--export-3mf", target.name, str(source)],
                cwd=folder, check=True, timeout=120,
            )
            actual = transforms(target)
            if actual.keys() != expected.keys():
                raise AssertionError("Object or part IDs changed")
            for key, values in expected.items():
                if len(actual[key]) != len(values):
                    raise AssertionError(f"Missing transform or matrix for {key}")
                for i, (a, b) in enumerate(zip(values, actual[key])):
                    if not math.isclose(a, b, rel_tol=1e-8, abs_tol=1e-14):
                        field = f"component[{i}]" if i < 12 else f"matrix[{i - 12}]"
                        raise AssertionError(f"Export {iteration}, object/part {key}, {field}: {a} -> {b}")
            source = target


if __name__ == "__main__":
    check_roundtrip(Path(sys.argv[1]).resolve())
