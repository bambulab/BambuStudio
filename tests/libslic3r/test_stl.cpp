#include <catch2/catch.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/Format/STL.hpp"

using namespace Slic3r;

static inline std::string stl_path(const char* path)
{
	return std::string(TEST_DATA_DIR) + "/test_stl/" + path;
}

SCENARIO("Reading an STL file", "[stl]") {
	GIVEN("umlauts in the path of a binary STL file, Czech characters in the file name") {
        WHEN("STL file is read") {
			Slic3r::Model model;
			THEN("load should succeed") {
                REQUIRE(Slic3r::load_stl(stl_path("Geräte/20mmbox-čřšřěá.stl").c_str(), &model));
				REQUIRE(is_approx(model.objects.front()->volumes.front()->mesh().size(), Vec3d(20, 20, 20)));
            }
        }
    }
	GIVEN("in ASCII format") {
		WHEN("line endings LF") {
			Slic3r::Model model;
			THEN("load should succeed") {
				REQUIRE(Slic3r::load_stl(stl_path("ASCII/20mmbox-LF.stl").c_str(), &model));
				REQUIRE(is_approx(model.objects.front()->volumes.front()->mesh().size(), Vec3d(20, 20, 20)));
			}
		}
		WHEN("line endings CRLF") {
			Slic3r::Model model;
			THEN("load should succeed") {
				REQUIRE(Slic3r::load_stl(stl_path("ASCII/20mmbox-CRLF.stl").c_str(), &model));
				REQUIRE(is_approx(model.objects.front()->volumes.front()->mesh().size(), Vec3d(20, 20, 20)));
			}
		}
#if 0
		// ASCII STLs ending with just carriage returns are not supported. These were used by the old Macs, while the Unix based MacOS uses LFs as any other Unix.
		WHEN("line endings CR") {
			Slic3r::Model model;
			THEN("load should succeed") {
				REQUIRE(Slic3r::load_stl(stl_path("ASCII/20mmbox-CR.stl").c_str(), &model));
				REQUIRE(is_approx(model.objects.front()->volumes.front()->mesh().size(), Vec3d(20, 20, 20)));
			}
		}

#endif
		WHEN("nonstandard STL file (text after ending tags, invalid normals, for example infinities)") {
			Slic3r::Model model;
			THEN("load should succeed") {
				REQUIRE(Slic3r::load_stl(stl_path("ASCII/20mmbox-nonstandard.stl").c_str(), &model));
				REQUIRE(is_approx(model.objects.front()->volumes.front()->mesh().size(), Vec3d(20, 20, 20)));
			}
		}
	}
}

// Inputs the STL fuzzer (tests/fuzz) found. Loading them may fail, but must not crash or run into
// undefined behavior, which the sanitizer builds turn into a crash.
TEST_CASE("Broken STL files load without crashing", "[stl]")
{
	auto check_repaired_to_nothing = [](const char *file) {
		const std::string path = stl_path(file);
		// Without repair the facet is there, so the file was found and read.
		TriangleMesh raw;
		REQUIRE(raw.ReadSTLFile(path.c_str(), false));
		REQUIRE(raw.facets_count() == 1);
		TriangleMesh repaired;
		REQUIRE(repaired.ReadSTLFile(path.c_str(), true));
		REQUIRE(repaired.empty());
		// A model is not given an empty object.
		Slic3r::Model model;
		REQUIRE_FALSE(Slic3r::load_stl(path.c_str(), &model));
		REQUIRE(model.objects.empty());
	};
	auto check_two_facets_left = [](const char *file) {
		Slic3r::Model model;
		REQUIRE(Slic3r::load_stl(stl_path(file).c_str(), &model));
		REQUIRE(model.objects.front()->volumes.front()->mesh().facets_count() == 2);
	};

	SECTION("repair removes every facet") {
		// Volume was computed from facet 0 of an empty mesh.
		check_repaired_to_nothing("broken/all-facets-removed.stl");
	}
	SECTION("every facet is degenerate") {
		// The edge hash table for 0 facets was sized for the largest mesh, about 13 GB.
		check_repaired_to_nothing("broken/all-facets-degenerate.stl");
	}
	SECTION("the first facet is degenerate") {
		// It leaves a shortest edge of 0, which was used as the grid spacing for joining nearby edges.
		check_two_facets_left("broken/first-facet-degenerate.stl");
	}
	SECTION("a vertex far from the rest") {
		// Its cell in the grid for joining nearby edges did not fit an int.
		check_two_facets_left("broken/far-vertex.stl");
	}
}
