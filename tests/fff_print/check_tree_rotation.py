"""Run with Python 3 and the path to the Bambu Studio CLI executable. Slice only."""
import argparse
import math
from pathlib import Path
import re
import subprocess
import tempfile
from zipfile import ZipFile, ZIP_DEFLATED

FIXTURE = Path(__file__).resolve().parents[1] / "data/tree_support/flared_wedge.3mf"


def rotate(project, degrees):
    # Only the build transform changes. All vertices and settings are identical.
    c, s = math.cos(math.radians(degrees)), math.sin(math.radians(degrees))
    transform = f'{c} {s} 0 {-s} {c} 0 0 0 1 128 128 0'.encode()
    with ZipFile(FIXTURE) as src, ZipFile(project, 'w', ZIP_DEFLATED) as dst:
        for key in src.namelist():
            data = src.read(key)
            if key == '3D/3dmodel.model':
                data, count = re.subn(rb'(<item [^>]*transform=")[^"]+',
                                      lambda m: m[1] + transform, data)
                if count != 1:
                    raise ValueError('Expected a single build item')
            dst.writestr(key, data)


def support_top(gcode):
    support = False
    z = None
    top = 0.0
    with gcode.open(encoding='utf-8') as stream:
        for line in stream:
            if line.startswith('; Z_HEIGHT:'):
                z = float(line.split()[-1])
                support = False
            elif line.startswith('; FEATURE:'):
                support = line.startswith('; FEATURE: Support')
            elif support and line.startswith(('G1 X', 'G2 X', 'G3 X')):
                extrusion = re.search(r' E([.0-9]+)', line)
                if extrusion and float(extrusion[1]) > 0:
                    top = max(top, z)
    if z is None or abs(z - 18.0) > 0.21 or top <= 0:
        raise ValueError('Expected an 18 mm wedge with support extrusion')
    return top


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('slicer', type=Path)
    args = parser.parse_args()
    heights = []
    with tempfile.TemporaryDirectory() as tmp:
        for degrees in [0, 30, 45, 90]:
            folder = Path(tmp) / str(degrees)
            folder.mkdir()
            project = folder / 'wedge.3mf'
            rotate(project, degrees)
            subprocess.run([str(args.slicer.resolve()), '--slice', '1', '--outputdir',
                            str(folder), str(project)], check=True)
            top = support_top(folder / 'plate_1.gcode')
            print(f'{degrees:2d} deg: last support extrusion at {top:.2f} mm')
            heights.append(top)
    # Compare vertical reach, not branch lengths or paths affected by the grid.
    if max(heights) - min(heights) > 1.0:
        raise SystemExit('FAIL: support height varies by more than 1 mm')
    print('PASS: support heights agree within 1 mm')


if __name__ == '__main__':
    main()
