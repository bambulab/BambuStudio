#!/usr/bin/env python3
"""Compile the actual occlusion block with the project's polygon engine.

This checks the filtering change, not the full slicer or the printer firmware.
Run from the repository root with:
    python3 scripts/check_covered_part_paint.py . /tmp/bambu-covered-paint-check
Requires Python 3, g++, and the source tree's Eigen headers.
"""
import argparse
import os
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("repo", type=Path, help="BambuStudio source checkout")
parser.add_argument("output", type=Path, help="Directory for the temporary C++ test and executable")
args = parser.parse_args()
repo = args.repo.resolve()
output = args.output.resolve()
output.mkdir(parents=True, exist_ok=True)
relative = "src/libslic3r/MultiMaterialSegmentation.cpp"
source = (repo / relative).read_text()
start = source.index("        auto apply_occlusion =")
end = source.index("\n    }\n", start)
actual_block = source[start:end]

prefix = r'''
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>
#include "clipper/clipper.hpp"
using Polygons = ClipperLib::Paths;
using ExPolygons = ClipperLib::Paths;
using Layers = std::vector<Polygons>;
Polygons boolean_op(const Polygons &a, const Polygons &b, ClipperLib::ClipType op) {
    ClipperLib::Clipper c;
    c.AddPaths(a, ClipperLib::ptSubject, true);
    c.AddPaths(b, ClipperLib::ptClip, true);
    Polygons out;
    c.Execute(op, out, ClipperLib::pftNonZero, ClipperLib::pftNonZero);
    return out;
}
Polygons diff(const Polygons &a, const Polygons &b) {
    return boolean_op(a, b, ClipperLib::ctDifference);
}
Polygons box(int x0, int y0, int x1, int y1) {
    return {{{x0,y0}, {x1,y0}, {x1,y1}, {x0,y1}}};
}
double area(const Polygons &p) {
    double result = 0;
    for (const auto &path : p) result += ClipperLib::Area(path);
    return std::abs(result);
}
struct PartLimitedPaintProjection {
    size_t color_idx;
    const std::vector<ExPolygons> *part_slices;
    Layers top, bottom;
};
Polygons run(const Layers &input_expolygons, const Layers &own_slices,
             const Polygons &paint, bool limit, bool is_top) {
    const size_t n = input_expolygons.size(), num_extruders = 2;
    const std::vector<int> layers(n); // also lets the upstream lambda compile
    std::vector<Layers> top_raw(num_extruders, Layers(n)), bottom_raw(num_extruders, Layers(n));
    std::vector<PartLimitedPaintProjection> part_limited_projections;
    if (limit) {
        part_limited_projections.push_back({1, &own_slices, Layers(n), Layers(n)});
        (is_top ? part_limited_projections[0].top : part_limited_projections[0].bottom)[1] = paint;
    } else {
        (is_top ? top_raw[1] : bottom_raw[1])[1] = paint;
    }
'''
suffix = r'''
    if (limit) return (is_top ? part_limited_projections[0].top : part_limited_projections[0].bottom)[1];
    return (is_top ? top_raw[1] : bottom_raw[1])[1];
}
int checks = 0;
void expect(const Polygons &p, double expected, const char *label) {
    if (std::abs(area(p) - expected) > 0.01)
        throw std::runtime_error(std::string(label) + ": expected area " +
            std::to_string(expected) + ", got " + std::to_string(area(p)));
    ++checks;
    std::cout << "PASS: " << label << '\n';
}
int main() {
    try {
        const Polygons solid = box(0,0,100,100);
        const Polygons hole = box(30,30,70,70);
        const Polygons ring = diff(box(10,10,90,90), hole);
        const Layers own{solid, solid, {}, {}};
        const Layers covered{solid, solid, solid, solid};
        expect(run(own, own, ring, true, true), 4800, "uncovered ring remains");
        auto white = run(covered, own, ring, true, true);
        expect(white, 4800, "ring remains beneath another part");
        expect(boolean_op(white, hole, ClipperLib::ctIntersection), 0, "ring hole remains empty");
        expect(run(covered, own, ring, false, true), 0, "whole-object mode unchanged");
        expect(run(covered, covered, ring, true, true), 0, "same-part self-occlusion retained");
        Layers partial = own;
        partial[2] = box(0,0,50,100);
        expect(run(covered, partial, ring, true, true), 2400, "partial same-part cover clips half");
        const Layers bottom_part{{}, solid, solid, {}};
        expect(run(covered, bottom_part, ring, true, false), 4800, "painted underside beneath another part remains");
        expect(run(covered, bottom_part, ring, false, false), 0, "legacy underside occlusion unchanged");
        expect(run(covered, covered, ring, true, false), 0, "underside self-occlusion retained");
        const Layers truncated{solid, solid};
        expect(run(covered, truncated, ring, true, true), 4800, "short part slice array is handled");
        std::cout << checks << " polygon filtering checks passed.\n";
    } catch (const std::exception &e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
'''
test_source = output / "clear_layer_filter_check.cpp"
binary = output / "clear_layer_filter_check"
test_source.write_text(prefix + actual_block + suffix)
subprocess.run([
    os.environ.get("BAMBU_CHECK_CXX", "/usr/bin/g++"), "-std=c++17", "-O0", "-g0",
    "-I" + str(repo / "src"), "-I" + str(repo / "src/eigen"),
    str(test_source), str(repo / "src/clipper/clipper.cpp"), "-o", str(binary)
], check=True)
subprocess.run([str(binary)], check=True)
