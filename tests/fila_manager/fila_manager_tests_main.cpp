// STUDIO-17977 / openspec 20260506耗材管理器AMS同步渐变多拼色:
// Catch2 main entry for fila_manager unit tests.
//
// This target is intentionally lean: it links libslic3r + test_common only,
// and compiles wgtFilaManagerStore.cpp directly into the executable so the
// test never has to drag in libslic3r_gui / wxWidgets. Future fila_manager
// changes (e.g. AMS auto-sync throttle) can extend the source list and
// follow the existing TEST_CASE convention to add their own [tag] groups.

#include <catch_main.hpp>

#include "slic3r/GUI/fila_manager/wgtFilaManagerStore.h"
#include "slic3r/GUI/fila_manager/FilamentPlanner.h"
#include "slic3r/GUI/fila_manager/wgtFilaManagerCloudSync.h"
#include "slic3r/GUI/fila_manager/FilamentPlanService.h"
#include "slic3r/GUI/fila_manager/FilamentStore.h"
#include "slic3r/GUI/fila_manager/FilamentUsageCache.h"
#include "libslic3r/miniz_extension.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

using namespace Slic3r::GUI;

// Smoke test: keep at least one TEST_CASE so the binary is non-empty even
// before STUDIO-17977 Task 1 lands its [colors] cases. Verifies that the
// existing FilamentSpool serialization round-trip is wired up correctly
// through the test target (catches CMake / link-time regressions early).
TEST_CASE("FilamentSpool: default-constructed round-trip", "[fila_manager][smoke]")
{
    FilamentSpool s;
    auto j  = s.to_json();
    auto s2 = FilamentSpool::from_json(j);

    REQUIRE(s2.spool_id       == s.spool_id);
    REQUIRE(s2.color_code     == s.color_code);
    REQUIRE(s2.diameter       == Approx(s.diameter));
    REQUIRE(s2.remain_percent == s.remain_percent);
    REQUIRE(s2.status         == s.status);
}

// ---------------------------------------------------------------------------
// STUDIO-17977 / openspec 20260506耗材管理器AMS同步渐变多拼色
// FilamentSpool colors / color_type fields: JSON round-trip + invariant
// ---------------------------------------------------------------------------

TEST_CASE("FilamentSpool: from_json missing colors/color_type falls back to single color",
          "[fila_manager][colors]")
{
    nlohmann::json j;
    j["spool_id"]   = "S1";
    j["color_code"] = "#00AE42";
    // no colors / color_type fields (legacy schema)
    auto s = FilamentSpool::from_json(j);
    REQUIRE(s.color_code == "#00AE42");
    REQUIRE(s.colors.empty());
    REQUIRE(s.color_type == 2); // 2 == single colour (DevFilaColorType::CTYPE_SINGLE)
}

TEST_CASE("FilamentSpool: from_json gradient", "[fila_manager][colors]")
{
    nlohmann::json j;
    j["spool_id"]   = "S2";
    j["color_code"] = "#0066FF";
    j["colors"]     = nlohmann::json::array({"#0066FF", "#00AA88"});
    j["color_type"] = 0; // gradient
    auto s = FilamentSpool::from_json(j);
    REQUIRE(s.colors == std::vector<std::string>{"#0066FF", "#00AA88"});
    REQUIRE(s.color_type == 0);
    // invariant: when colors is non-empty, color_code must equal colors[0]
    REQUIRE(s.color_code == "#0066FF");
}

TEST_CASE("FilamentSpool: to_json round-trip preserves colors/color_type",
          "[fila_manager][colors]")
{
    FilamentSpool s;
    s.spool_id   = "S3";
    s.color_code = "#0066FF";
    s.colors     = {"#0066FF", "#00AA88", "#88FF00"};
    s.color_type = 1; // multicolor
    auto j  = s.to_json();
    auto s2 = FilamentSpool::from_json(j);
    REQUIRE(s2.colors     == s.colors);
    REQUIRE(s2.color_type == 1);
    REQUIRE(s2.color_code == "#0066FF");
}

TEST_CASE("FilamentSpool: to_json single-color spool emits empty colors[] and color_type=2",
          "[fila_manager][colors]")
{
    FilamentSpool s;
    s.spool_id   = "S4";
    s.color_code = "#00AE42";
    // colors empty, color_type defaults to 2
    auto j = s.to_json();
    REQUIRE(j.contains("colors"));
    REQUIRE(j["colors"].is_array());
    REQUIRE(j["colors"].empty());
    REQUIRE(j["color_type"] == 2);
}

// ---------------------------------------------------------------------------
// STUDIO-18340: AMS sync may refresh weight/binding fields, but user-facing
// display identity (color_code / colors / color_type) must stay local.
// ---------------------------------------------------------------------------

namespace {
    // Inline seed spool helper so we don't depend on a make_seed_spool that
    // doesn't exist yet in the test corpus.
    FilamentSpool make_seed_spool_for_colors(const std::string& sid,
                                              const std::string& tag)
    {
        FilamentSpool s;
        s.spool_id     = sid;
        s.tag_uid      = tag;
        s.filament_id  = "GFB99";
        s.color_code   = "#00AE42";
        s.color_name   = "Bambu Green";
        s.material_type= "PLA";
        s.brand        = "Bambu Lab";
        s.series       = "PLA Basic";
        s.diameter     = 1.75f;
        s.initial_weight = 1000.0f;
        s.remain_percent = 100;
        s.status         = "active";
        return s;
    }
}

TEST_CASE("Store::update_spool_if_changed: sync weight update keeps display fields frozen",
          "[fila_manager][colors][store]")
{
    using namespace Slic3r::GUI;
    wgtFilaManagerStore store;
    auto seed = make_seed_spool_for_colors("S1", "RFID_1");
    seed.spool_id = store.add_spool(seed); // store mints / accepts the id

    FilamentSpool sp = *store.get_spool(seed.spool_id);
    sp.colors        = {"#0066FF", "#00AA88"};
    sp.color_type    = 0;                 // gradient (swagger value)
    sp.net_weight    = 800.0f;            // also bump a sync-cared scalar
    sp.remain_percent = 80;

    REQUIRE(store.update_spool_if_changed(sp) == true);

    const auto* after = store.get_spool(seed.spool_id);
    REQUIRE(after != nullptr);
    CHECK(after->net_weight == 800.0f);
    CHECK(after->remain_percent == 80);
    CHECK(after->colors.empty());
    CHECK(after->color_type == 2);
    CHECK(after->color_code == "#00AE42");
}

TEST_CASE("Store::update_spool_if_changed: colors/color_type alone do not trigger sync write",
          "[fila_manager][colors][store]")
{
    using namespace Slic3r::GUI;
    wgtFilaManagerStore store;
    auto seed = make_seed_spool_for_colors("S2", "RFID_2");
    seed.spool_id = store.add_spool(seed);

    FilamentSpool sp = *store.get_spool(seed.spool_id);
    sp.color_type    = 1;                 // multicolor (swagger value)

    REQUIRE(store.update_spool_if_changed(sp) == false);
    CHECK(store.get_spool(seed.spool_id)->color_type == 2);
}

TEST_CASE("Store::update_spool_if_changed: no sync-cared field changed -> no write",
          "[fila_manager][colors][store]")
{
    using namespace Slic3r::GUI;
    wgtFilaManagerStore store;
    auto seed = make_seed_spool_for_colors("S3", "RFID_3");
    seed.spool_id = store.add_spool(seed);

    // Build sp from store snapshot - by definition all sync-cared fields equal cur.
    FilamentSpool sp = *store.get_spool(seed.spool_id);

    REQUIRE(store.update_spool_if_changed(sp) == false);
}

TEST_CASE("Store::find_by_tag_uid: all-zero placeholder is not a real RFID",
          "[fila_manager][store][rfid]")
{
    using namespace Slic3r::GUI;
    wgtFilaManagerStore store;
    auto zero = make_seed_spool_for_colors("S4", "0000000000000000");
    zero.spool_id = store.add_spool(zero);
    auto real = make_seed_spool_for_colors("S5", "D5191A1000000100");
    real.spool_id = store.add_spool(real);

    CHECK(FilamentSpool::is_valid_tag_uid("") == false);
    CHECK(FilamentSpool::is_valid_tag_uid("0000000000000000") == false);
    CHECK(FilamentSpool::is_valid_tag_uid("D5191A1000000100") == true);
    CHECK(store.find_by_tag_uid("0000000000000000") == nullptr);
    REQUIRE(store.find_by_tag_uid("D5191A1000000100") != nullptr);
    CHECK(store.find_by_tag_uid("D5191A1000000100")->spool_id == real.spool_id);
}

// ---------------------------------------------------------------------------
// STUDIO-17977 / openspec 20260506耗材管理器AMS同步渐变多拼色 - Task 7
// Persistence schema compatibility: legacy spools.json + forward-compat
// ---------------------------------------------------------------------------

TEST_CASE("FilamentSpool: loading legacy spools.json (no colors field) is non-destructive",
          "[fila_manager][colors][compat]")
{
    // 模拟 2.5.2 之前的 spool 持久化 JSON
    nlohmann::json legacy;
    legacy["spool_id"]    = "LEGACY1";
    legacy["color_code"]  = "#00AE42";
    legacy["color_name"]  = "Bambu Green";
    legacy["material_type"] = "PLA";
    // 没有 colors / color_type

    auto s = FilamentSpool::from_json(legacy);
    REQUIRE(s.color_code == "#00AE42");
    REQUIRE(s.colors.empty());
    REQUIRE(s.color_type == 2);

    // round-trip：再 to_json，单色 spool 不应引入破坏性新字段
    auto j2 = s.to_json();
    // colors 字段允许存在但为空数组，color_type=2 也允许写
    if (j2.contains("colors")) REQUIRE(j2["colors"].empty());
    REQUIRE(j2.value("color_type", 2) == 2);
}

TEST_CASE("FilamentSpool: forward-compat unknown future fields are ignored",
          "[fila_manager][colors][compat]")
{
    nlohmann::json future;
    future["spool_id"]   = "S1";
    future["color_code"] = "#00AE42";
    future["colors"]     = nlohmann::json::array({"#0066FF", "#00AA88"});
    future["color_type"] = 0;
    future["color_decoration"] = "metallic-flake"; // 未来字段
    future["nozzle_match"]     = nlohmann::json::array({"0.4", "0.2"}); // 未来字段
    REQUIRE_NOTHROW(FilamentSpool::from_json(future));
    auto s = FilamentSpool::from_json(future);
    REQUIRE(s.colors == std::vector<std::string>{"#0066FF", "#00AA88"});
    REQUIRE(s.color_type == 0);
}

// ---------------------------------------------------------------------------
// STUDIO-17977 / Task 10: ColorType bridge between swagger and
//                         FilamentColor::ColorType
//
// `wgtFilaManagerColorType.h` is the canonical helper. It pulls
// `EncodedFilament.hpp`, which transitively includes <wx/colour.h> /
// <wx/string.h>. This test target (tests/fila_manager) intentionally links
// only libslic3r + Catch2 — no wxWidgets — so blindly including the helper
// would break the entire fila_manager_tests binary (and take down the
// existing [colors] / [compat] / [cloud] / [store] cases above).
//
// The include is guarded with __has_include so that:
//   * if a future cmake change adds wx headers to this target's include
//     path, we pick up the real helper automatically and exercise the
//     enum-typed signatures end-to-end;
//   * otherwise we fall back to a mirror table test that still locks the
//     swagger ↔ FilamentColor::ColorType mapping the helper is required
//     to implement (design.md § 9.5). The mirror test MUST be kept in
//     sync with wgtFilaManagerColorType.h — both reference the same
//     swagger spec.
// ---------------------------------------------------------------------------

#if defined(__has_include) && __has_include(<wx/colour.h>)
#  define BBL_TEST_HAS_WX 1
#  include "slic3r/GUI/fila_manager/wgtFilaManagerColorType.h"
#else
#  define BBL_TEST_HAS_WX 0
#endif

#if BBL_TEST_HAS_WX

TEST_CASE("ColorType: swagger <-> FilamentColor::ColorType round-trip",
          "[fila_manager][colors][color_type_map]")
{
    using CT = Slic3r::FilamentColor::ColorType;
    // swagger 0=gradient / 1=multicolor / 2=single
    // FilamentColor::ColorType: SINGLE_CLR=0, MULTI_CLR=1, GRADIENT_CLR=2
    REQUIRE(Slic3r::GUI::to_filament_color_type(0) == CT::GRADIENT_CLR);
    REQUIRE(Slic3r::GUI::to_filament_color_type(1) == CT::MULTI_CLR);
    REQUIRE(Slic3r::GUI::to_filament_color_type(2) == CT::SINGLE_CLR);
    REQUIRE(Slic3r::GUI::to_filament_color_type(99) == CT::SINGLE_CLR); // defensive

    REQUIRE(Slic3r::GUI::from_filament_color_type(CT::GRADIENT_CLR) == 0);
    REQUIRE(Slic3r::GUI::from_filament_color_type(CT::MULTI_CLR)    == 1);
    REQUIRE(Slic3r::GUI::from_filament_color_type(CT::SINGLE_CLR)   == 2);
}

TEST_CASE("ColorType: AMS enum maps to swagger colour type",
          "[fila_manager][colors][color_type_map]")
{
    REQUIRE(Slic3r::GUI::from_ams_color_type(static_cast<Slic3r::DevFilaColorType>(0)) == 0);
    REQUIRE(Slic3r::GUI::from_ams_color_type(static_cast<Slic3r::DevFilaColorType>(1)) == 1);
    REQUIRE(Slic3r::GUI::from_ams_color_type(static_cast<Slic3r::DevFilaColorType>(2)) == 2);
}

#else // !BBL_TEST_HAS_WX — wx headers unavailable, mirror the spec table

namespace {
// Mirror of the two enum spaces. KEEP IN SYNC WITH wgtFilaManagerColorType.h
// and with EncodedFilament.hpp:75-80 / DevFilaColorType.
//
//   FilamentColor::ColorType    : SINGLE_CLR=0, MULTI_CLR=1, GRADIENT_CLR=2
//   swagger / FilamentSpool/AMS : 0=gradient,   1=multicolor, 2=single
constexpr int kFcSingle   = 0;
constexpr int kFcMulti    = 1;
constexpr int kFcGradient = 2;
constexpr int kAmsGradient = 0;
constexpr int kAmsMulti    = 1;
constexpr int kAmsSingle   = 2;

constexpr int swagger_to_fc_mirror(int spool_color_type) {
    switch (spool_color_type) {
        case 0: return kFcGradient;
        case 1: return kFcMulti;
        default: return kFcSingle;
    }
}
constexpr int fc_to_swagger_mirror(int fc_color_type) {
    switch (fc_color_type) {
        case kFcGradient: return 0;
        case kFcMulti:    return 1;
        default:          return 2;
    }
}
constexpr int ams_to_swagger_mirror(int ams_color_type) {
    switch (ams_color_type) {
        case kAmsGradient: return 0;
        case kAmsMulti:    return 1;
        default:           return 2;
    }
}
} // namespace

TEST_CASE("ColorType: swagger <-> FilamentColor::ColorType round-trip (mirror)",
          "[fila_manager][colors][color_type_map]")
{
    REQUIRE(swagger_to_fc_mirror(0)  == kFcGradient);
    REQUIRE(swagger_to_fc_mirror(1)  == kFcMulti);
    REQUIRE(swagger_to_fc_mirror(2)  == kFcSingle);
    REQUIRE(swagger_to_fc_mirror(99) == kFcSingle); // defensive

    REQUIRE(fc_to_swagger_mirror(kFcGradient) == 0);
    REQUIRE(fc_to_swagger_mirror(kFcMulti)    == 1);
    REQUIRE(fc_to_swagger_mirror(kFcSingle)   == 2);

    REQUIRE(ams_to_swagger_mirror(kAmsGradient) == 0);
    REQUIRE(ams_to_swagger_mirror(kAmsMulti)    == 1);
    REQUIRE(ams_to_swagger_mirror(kAmsSingle)   == 2);
}

#endif // BBL_TEST_HAS_WX

// ---------------------------------------------------------------------------
// STUDIO-18355: cloud round-trip invariants for filament-spool colour fields.
//
// Why mirror tests instead of exercising the real functions:
//   `wgtFilaManagerCloudSync::spool_to_cloud_update_patch` and
//   `wgtFilaManagerCloudSync::cloud_json_to_spool` live in
//   src/slic3r/GUI/fila_manager/wgtFilaManagerCloudSync.cpp, which transitively
//   includes slic3r/Utils/NetworkAgent.hpp + slic3r/GUI/GUI_App.hpp +
//   <wx/app.h>. Pulling those into this lean test target would break the
//   binary (no wx, no NetworkAgent linkage). Same trade-off as the
//   `swagger_to_fc_mirror` block above: lock the *invariants* in the test
//   corpus and KEEP IN SYNC with the production code. Both blocks use the
//   same comment convention.
//
// Invariants under test:
//   I1 (PUT side, STUDIO-18355 main fix): cloud body containing `color` ⇒
//      `colors` is non-empty AND `colors[0] == color`. Single-element
//      `colors` disagreeing with `color` is realigned to `[color]`. Multi-
//      element `colors` is left untouched (multicolor edits opt out).
//   I2 (PULL side, STUDIO-18355 defensive): the FilamentSpool produced from
//      a cloud response satisfies `colors.empty() || color_code == colors[0]`,
//      mirroring `FilamentSpool::from_json`.
// ---------------------------------------------------------------------------

namespace {

// Mirror of the relevant slice of
// `wgtFilaManagerCloudSync::spool_to_cloud_update_patch`. Only colour fields
// are reproduced — STUDIO-18355 does not touch other branches. KEEP IN SYNC
// with that function; in particular, any change to the
// "color ⇒ colors[0] == color" rule must be reflected here.
nlohmann::json mirror_spool_to_cloud_update_patch_color_subset(const nlohmann::json& p)
{
    nlohmann::json j = nlohmann::json::object();
    if (!p.is_object()) return j;
    if (p.contains("color_code") && p.at("color_code").is_string())
        j["color"] = p.at("color_code").get<std::string>();
    if (p.contains("colors") && p.at("colors").is_array())
        j["colors"] = p.at("colors");
    if (j.contains("color") && j.at("color").is_string()) {
        const std::string primary = j["color"].get<std::string>();
        const bool empty_or_missing = !j.contains("colors")
            || !j["colors"].is_array() || j["colors"].empty();
        if (empty_or_missing) {
            j["colors"] = nlohmann::json::array({primary});
        } else if (j["colors"].size() == 1 && j["colors"][0].is_string()
                   && j["colors"][0].get<std::string>() != primary) {
            j["colors"] = nlohmann::json::array({primary});
        }
    }
    return j;
}

// Mirror of the colour-relevant slice of
// `wgtFilaManagerCloudSync::cloud_json_to_spool`. KEEP IN SYNC.
struct CloudPullColourSubset {
    std::string color_code;
    std::vector<std::string> colors;
    int color_type {2};
};

CloudPullColourSubset mirror_cloud_json_to_spool_colour_subset(const nlohmann::json& j)
{
    CloudPullColourSubset s;
    if (j.contains("color") && j["color"].is_string())
        s.color_code = j["color"].get<std::string>();
    else if (j.contains("color_code") && j["color_code"].is_string())
        s.color_code = j["color_code"].get<std::string>();
    if (j.contains("colors") && j["colors"].is_array()) {
        for (const auto& hex : j["colors"]) {
            if (hex.is_string()) s.colors.push_back(hex.get<std::string>());
        }
    }
    if (j.contains("colorType") && j["colorType"].is_number())
        s.color_type = j["colorType"].get<int>();
    if (!s.colors.empty() && s.color_code != s.colors.front())
        s.color_code = s.colors.front();
    return s;
}

} // namespace

TEST_CASE("STUDIO-18355 (PUT): empty colors[] paired with new color collapses to [color]",
          "[fila_manager][colors][cloud][studio-18355]")
{
    // Single→single edit: AddEditDialog.tsx ships {color_code: <new>, colors: []}.
    // Cloud `[]string optional` would silently keep the previously-stored
    // colours[]; the patch must promote the empty array to [primary] so the
    // PUT actually overwrites the cloud row's colours.
    nlohmann::json patch = {
        {"color_code", "#0000FF"},
        {"colors",     nlohmann::json::array()},
    };
    auto body = mirror_spool_to_cloud_update_patch_color_subset(patch);
    REQUIRE(body.contains("color"));
    REQUIRE(body.at("color") == "#0000FF");
    REQUIRE(body.contains("colors"));
    REQUIRE(body.at("colors").is_array());
    REQUIRE(body.at("colors").size() == 1);
    CHECK(body.at("colors").at(0) == "#0000FF");
}

TEST_CASE("STUDIO-18355 (PUT): single-element colors[] disagreeing with color is realigned",
          "[fila_manager][colors][cloud][studio-18355]")
{
    nlohmann::json patch = {
        {"color_code", "#0000FF"},
        {"colors",     nlohmann::json::array({"#FF0000"})}, // stale primary leaked through
    };
    auto body = mirror_spool_to_cloud_update_patch_color_subset(patch);
    REQUIRE(body.at("colors").size() == 1);
    CHECK(body.at("colors").at(0) == "#0000FF");
}

TEST_CASE("STUDIO-18355 (PUT): multi-element colors[] left untouched on user-confirmed multicolor edit",
          "[fila_manager][colors][cloud][studio-18355]")
{
    // Multicolor edits intentionally let `color` (primary preview) and
    // `colors[]` carry independent semantics; do NOT collapse them.
    nlohmann::json patch = {
        {"color_code", "#0066FF"},
        {"colors",     nlohmann::json::array({"#0066FF", "#00AA88"})},
    };
    auto body = mirror_spool_to_cloud_update_patch_color_subset(patch);
    REQUIRE(body.at("colors").size() == 2);
    CHECK(body.at("colors").at(0) == "#0066FF");
    CHECK(body.at("colors").at(1) == "#00AA88");
}

TEST_CASE("STUDIO-18355 (PUT): patch without color_code does not synthesise a colors[] entry",
          "[fila_manager][colors][cloud][studio-18355]")
{
    // Editing only material/note must not implicitly touch the colour fields.
    nlohmann::json patch = {
        {"material_type", "PLA"},
        {"note",          "spare spool"},
    };
    auto body = mirror_spool_to_cloud_update_patch_color_subset(patch);
    CHECK_FALSE(body.contains("color"));
    CHECK_FALSE(body.contains("colors"));
}

TEST_CASE("STUDIO-18355 (PULL): cloud_json_to_spool snaps color_code to colors.front() when they disagree",
          "[fila_manager][colors][cloud][studio-18355]")
{
    // Defensive invariant aligned with FilamentSpool::from_json. Even if a
    // legacy or peer-written cloud row carries inconsistent {color, colors[0]},
    // the local store must end up self-consistent so SpoolColorChip can pick
    // either field and render the same hex.
    nlohmann::json cloud_resp = {
        {"id",        "S-18355"},
        {"color",     "#0000FF"},
        {"colors",    nlohmann::json::array({"#FF0000"})},
        {"colorType", 2},
    };
    auto s = mirror_cloud_json_to_spool_colour_subset(cloud_resp);
    CHECK(s.color_code == "#FF0000");
    REQUIRE(s.colors.size() == 1);
    CHECK(s.colors.front() == "#FF0000");
    CHECK(s.color_code == s.colors.front());
}

TEST_CASE("STUDIO-18355 (PULL): cloud response with empty colors keeps top-level color intact",
          "[fila_manager][colors][cloud][studio-18355]")
{
    // When the PUT-side guard above succeeds, the server eventually returns a
    // record where colours[] was overwritten to [primary] (or stayed empty for
    // genuinely uncoloured rows). Either way the invariant holds without
    // mutating color_code.
    nlohmann::json cloud_resp = {
        {"id",        "S-18355"},
        {"color",     "#0000FF"},
        {"colors",    nlohmann::json::array()},
        {"colorType", 2},
    };
    auto s = mirror_cloud_json_to_spool_colour_subset(cloud_resp);
    CHECK(s.color_code == "#0000FF");
    CHECK(s.colors.empty());
}

// ---------------------------------------------------------------------------
// Print plan: usage cache and planner
// ---------------------------------------------------------------------------

namespace {

struct PlanDir
{
    boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("fila-plan-%%%%-%%%%");
    PlanDir() { boost::filesystem::create_directories(path / "models"); }
    ~PlanDir() { boost::filesystem::remove_all(path); }

    std::string file(const std::string& name) const { return (path / "models" / name).string(); }
    std::string write(const std::string& name, const std::string& content) const
    {
        boost::nowide::ofstream(file(name)) << content;
        return file(name);
    }
    // A 3mf with the two settings files the planner reads.
    std::string write_3mf(const std::string& name, const std::string& slice_info, const std::string& model_settings) const
    {
        mz_zip_archive zip;
        mz_zip_zero_struct(&zip);
        REQUIRE(Slic3r::open_zip_writer(&zip, file(name)));
        mz_zip_writer_add_mem(&zip, "Metadata/slice_info.config", slice_info.data(), slice_info.size(), MZ_DEFAULT_COMPRESSION);
        mz_zip_writer_add_mem(&zip, "Metadata/model_settings.config", model_settings.data(), model_settings.size(), MZ_DEFAULT_COMPRESSION);
        mz_zip_writer_finalize_archive(&zip);
        REQUIRE(Slic3r::close_zip_writer(&zip));
        return file(name);
    }
};

const PlateUsage ONE_PLATE = {{1, {{"GFA00", "PLA", "#FF0000", 100.}}}};

StockSpool spool(const std::string& id, const std::string& color, double grams, bool rfid = true)
{
    return {FilamentKey::of(id, color), "PLA", "", grams, 1000., rfid, false};
}

const PlanRow& only(const std::vector<PlanRow>& rows)
{
    REQUIRE(rows.size() == 1);
    return rows.front();
}

} // namespace

TEST_CASE("Usage cache follows the content of the file", "[fila_manager][plan]")
{
    PlanDir           dir;
    const std::string cache_path = (dir.path / "usage_cache.json").string();
    const std::string a          = dir.write("a.3mf", "first");
    std::string       md5;
    {
        FilamentUsageCache cache(cache_path);
        REQUIRE(cache.known_checksum(a).empty());
        md5 = cache.checksum(a);
        REQUIRE_FALSE(md5.empty());
        cache.record(md5, {{1}, ONE_PLATE, {{1, "too close"}}});
    }

    FilamentUsageCache cache(cache_path); // survives a restart
    REQUIRE(cache.known_checksum(a) == md5);
    REQUIRE(cache.find(md5)->complete());
    REQUIRE(cache.find(md5)->warnings.at(1) == "too close");
    cache.record(md5, {{1}, ONE_PLATE, {}}); // sliced again without a problem
    REQUIRE(cache.find(md5)->warnings.empty());

    const std::string b = dir.file("b.3mf");
    boost::filesystem::rename(a, b);
    REQUIRE(cache.find(cache.checksum(b))->totals().front().grams == Approx(100.));

    dir.write("b.3mf", "edited content");
    REQUIRE(cache.known_checksum(b).empty());
    REQUIRE_FALSE(cache.find(cache.checksum(b)).has_value());
}

TEST_CASE("A file with an unsliced plate is incomplete", "[fila_manager][plan]")
{
    PlanDir           dir;
    const std::string slice_info = R"(<config><plate><metadata key="index" value="1"/>
        <filament id="1" tray_info_idx="GFA00" type="PLA" color="#ff0000" used_m="1" used_g="12.5"/></plate></config>)";
    const std::string plate1 = R"(<plate><metadata key="plater_id" value="1"/><model_instance/></plate>)";
    const std::string plate2 = R"(<plate><metadata key="plater_id" value="2"/><model_instance/></plate>)";
    const std::string empty2 = R"(<plate><metadata key="plater_id" value="2"/></plate>)";

    const auto full = FilamentUsageCache::read_sliced_3mf(dir.write_3mf("full.3mf", slice_info, "<config>" + plate1 + empty2 + "</config>"));
    REQUIRE(full->complete());
    REQUIRE(full->totals().front().color == "#FF0000");
    REQUIRE(full->totals().front().grams == Approx(12.5));

    REQUIRE_FALSE(FilamentUsageCache::read_sliced_3mf(dir.write_3mf("part.3mf", slice_info, "<config>" + plate1 + plate2 + "</config>"))->complete());
    REQUIRE_FALSE(FilamentUsageCache::read_sliced_3mf(dir.write_3mf("none.3mf", "<config/>", "<config>" + plate1 + "</config>")).has_value());
}

TEST_CASE("Plan compares need with opened and unopened spools", "[fila_manager][plan]")
{
    const std::vector<PlanDemand> demand = {{{{"GFA00", "PLA", "#FF0000", 100.}}, 10}};

    const auto enough = plan_filament(demand, {spool("GFA00", "#FF0000FF", 100), spool("GFA00", "#FF0000FF", 1000, false)}, {}, {});
    REQUIRE(only(enough).needed == Approx(1050.));
    REQUIRE(only(enough).opened == Approx(100.));
    REQUIRE(only(enough).unopened == Approx(1000.));
    REQUIRE(only(enough).spools_to_order == 0);

    const auto shortage = plan_filament(demand, {spool("GFA00", "#FF0000FF", 100)}, {}, {});
    REQUIRE(only(shortage).short_by == Approx(950.));
    REQUIRE(only(shortage).spools_to_order == 1);
}

TEST_CASE("Plan matches colors", "[fila_manager][plan]")
{
    auto need = [](const std::string& id, const std::string& color) { return std::vector<PlanDemand>{{{{id, "PLA", color, 10.}}, 1}}; };
    const std::vector<CatalogColor> catalog = load_color_catalog(std::string(TEST_DATA_DIR) + "/../../resources/profiles/BBL/filament/filaments_color_codes.json", "en");
    REQUIRE(catalog.size() > 300);

    // The official filament is ordered. A similar spool is only mentioned.
    const PlanRow black = only(plan_filament(need("GFA00", "#000000"), {spool("GFA01", "#000000", 4799)}, catalog, {}));
    REQUIRE(black.key == FilamentKey::of("GFA00", "#000000"));
    REQUIRE(black.spools_to_order == 1);
    REQUIRE(black.similar->key.filament_id == "GFA01");
    REQUIRE(black.similar->grams == Approx(4799));
    REQUIRE_FALSE(only(plan_filament(need("GFA00", "#000000"), {spool("GFA00", "#000000", 500), spool("GFA01", "#000000", 500)}, catalog, {})).similar.has_value());

    // A color that isn't official becomes the closest one of the same material.
    const PlanRow red = only(plan_filament(need("GFA00", "#FF0000"), with_official_colors({spool("GFA00", "#C12E1E", 500)}, catalog), catalog, {}));
    REQUIRE(red.key == FilamentKey::of("GFA00", "#C12E1F"));
    REQUIRE(red.color_name == "Red");
    REQUIRE(red.opened == Approx(500)); // although the AMS reported a slightly different color

    // Generic PLA becomes PLA Basic or Matte, Basic when both have the color.
    REQUIRE(only(plan_filament(need("GFL99", "#000000"), {spool("GFL99", "#000000", 500)}, catalog, {})).key.filament_id == "GFA00");
    // Materials of other makers are compared with what is owned.
    REQUIRE(only(plan_filament(need("GFX99", "#FF0000"), {spool("GFX99", "#F80505", 500)}, catalog, {})).spools_to_order == 0);
    REQUIRE(only(plan_filament(need("GFX99", "#FF0000"), {spool("GFX99", "#0000FF", 500)}, catalog, {})).key.color == "#FF0000");

    // Multi color filaments are recognized by their first color, but never stand in for a close one.
    const PlanRow rose = only(plan_filament(need("GFA05", "#FF9425"), {}, catalog, {}));
    REQUIRE(rose.color_name == "Gilded Rose");
    REQUIRE(rose.colors == std::vector<std::string>{"#FF9425", "#C16784"});
    REQUIRE(rose.color_type == 1);
    REQUIRE(only(plan_filament(need("GFA00", "#9CDBDA"), {}, catalog, {})).colors.empty());
    REQUIRE(only(plan_filament(need("GFA05", "#0047BB"), {}, catalog, {})).color_name == "Midnight Blaze / Neon City");

    // A choice made by hand wins.
    const FilamentKey matte  = FilamentKey::of("GFA01", "#000000");
    const PlanRow     forced = only(plan_filament(need("GFA00", "#000000"), {spool("GFA01", "#000000", 500)}, catalog, {{FilamentKey::of("GFA00", "#000000"), matte}}));
    REQUIRE(forced.key == matte);
    REQUIRE(forced.spools_to_order == 0);

    // Supports are matched by material only.
    const auto support = plan_filament({{{{"GFS05", "PLA-S", "#800080", 10.}}, 1}}, {spool("GFS05", "#00000000", 250)}, {}, {});
    REQUIRE(only(support).opened == Approx(250.));

    // Support for PLA/PETG stands in for Support for PLA, unless that is owned too. Other supports do not.
    const std::vector<PlanDemand> pla_support = {{{{"GFS02", "PLA-S", "#FFFFFF", 10.}}, 1}};
    REQUIRE(only(plan_filament(pla_support, {spool("GFS05", "#00000000", 250)}, {}, {})).spools_to_order == 0);
    REQUIRE(only(plan_filament(pla_support, {spool("GFS05", "#00000000", 250), spool("GFS02", "#00000000", 250)}, {}, {})).key.filament_id == "GFS02");
    REQUIRE(only(plan_filament(pla_support, {spool("GFS03", "#00000000", 250)}, {}, {})).spools_to_order == 1);
}

TEST_CASE("Plan service plans files of a folder and keeps its settings", "[fila_manager][plan]")
{
    PlanDir           dir;
    const std::string models = (dir.path / "models").string();
    const std::string path   = dir.write("a.3mf", "not sliced");
    {
        FilamentPlanService service(dir.path.string(), "", []() {});
        service.add_folder(models);
        REQUIRE(service.state({}, {})["files"][0]["status"] == "reading");
        service.wait_idle();
        REQUIRE(service.state({}, {})["files"][0]["status"] == "needs_slicing");
        REQUIRE(service.state({}, {})["missing_files"] == 0); // not planned yet
        service.set_copies(path, 2);
        REQUIRE(service.state({}, {})["missing_files"] == 1);

        service.record_plates(path, {1, 2}, ONE_PLATE);
        service.wait_idle();
        REQUIRE(service.state({}, {})["files"][0]["status"] == "incomplete");
        service.record_plates(path, {1, 2}, {{2, {{"GFA00", "PLA", "#FF0000", 50.}}}});
        service.wait_idle();
        REQUIRE(service.add_order("123"));

        // Every store code of a support leads to the same choice.
        const auto choices = service.state({spool("GFS05", "#00000000", 250)}, {{FilamentKey::of("GFS05", "#FFFFFF"), "Support", "Nature", "65102"},
                                                                                {FilamentKey::of("GFS05", "#000000"), "Support", "Black", "65103"}})["choices"];
        REQUIRE(choices.size() == 1);
        REQUIRE(choices[0]["codes"] == nlohmann::json({"65102", "65103"}));
        REQUIRE(choices[0]["owned"] == true);
    }
    FilamentPlanService  service(dir.path.string(), "", []() {});
    const nlohmann::json state = service.state({}, {});
    REQUIRE(state["files"][0]["status"] == "ready");
    REQUIRE(state["files"][0]["copies"] == 2);
    REQUIRE(state["rows"][0]["needed"].get<double>() == Approx(2 * 150 * 1.05));
    REQUIRE_FALSE(service.add_order("123"));
}

TEST_CASE("Sliced files stay in the plan library", "[fila_manager][plan]")
{
    PlanDir           dir;
    const std::string a = dir.write("a.3mf", "first"), b = dir.write("b.3mf", "second");
    auto names = [](const nlohmann::json& state) {
        std::vector<std::string> out;
        for (const auto& f : state["files"]) out.push_back(f["name"]);
        return out;
    };
    {
        FilamentPlanService service(dir.path.string(), "", []() {});
        service.record_plates(a, {1}, ONE_PLATE);
        service.record_plates(b, {1}, ONE_PLATE);
        service.wait_idle();
        nlohmann::json state = service.state({}, {});
        REQUIRE(names(state) == std::vector<std::string>{"a.3mf", "b.3mf"});
        REQUIRE(state["rows"].empty()); // nothing is planned until it is added
        service.set_copies(a, 1);
        service.set_copies(b, 1);
        REQUIRE(service.state({}, {})["rows"][0]["needed"].get<double>() == Approx(200 * 1.05));
        service.remove_file(b);
        REQUIRE(boost::filesystem::exists(b));
    }
    FilamentPlanService service(dir.path.string(), "", []() {});
    REQUIRE(names(service.state({}, {})) == std::vector<std::string>{"a.3mf"});
    service.record_plates(b, {1}, ONE_PLATE);
    service.wait_idle();
    nlohmann::json state = service.state({}, {});
    REQUIRE(names(state) == std::vector<std::string>{"a.3mf", "b.3mf"});
    REQUIRE(state["files"][1]["copies"] == 0);

    // A deleted file keeps its usage.
    boost::filesystem::remove(a);
    state = service.state({}, {});
    REQUIRE(state["files"][0]["status"] == "missing_file");
    REQUIRE(state["missing_files"] == 0);
    REQUIRE(state["rows"][0]["needed"].get<double>() == Approx(100 * 1.05));

    // An edited one loses it.
    dir.write("b.3mf", "edited content");
    service.state({}, {});
    service.wait_idle();
    state = service.state({}, {});
    REQUIRE(state["files"][1]["status"] == "needs_slicing");
    REQUIRE(state["files"][1]["usage"].empty());
}

TEST_CASE("Cloud spools are collected from all pages", "[fila_manager][cloud]")
{
    auto page = [](int first, int last, int total) {
        nlohmann::json hits = nlohmann::json::array();
        for (int id = first; id <= last; ++id) hits.push_back({{"id", id}});
        return nlohmann::json{{"total", total}, {"hits", hits}};
    };
    nlohmann::json all   = nlohmann::json::array();
    int            total = 0;
    REQUIRE(wgtFilaManagerCloudSync::append_cloud_page(all, total, page(1, 20, 35)));
    REQUIRE_FALSE(wgtFilaManagerCloudSync::append_cloud_page(all, total, page(21, 35, 35)));
    REQUIRE(all.size() == 35);

    // The same page again must not loop.
    all = nlohmann::json::array();
    REQUIRE(wgtFilaManagerCloudSync::append_cloud_page(all, total, page(1, 20, 35)));
    REQUIRE_FALSE(wgtFilaManagerCloudSync::append_cloud_page(all, total, page(1, 20, 35)));
    REQUIRE(all.size() == 20);
    REQUIRE(total == 35);
}

TEST_CASE("The store's search page leads to the product", "[fila_manager][store]")
{
    const std::string store = "https://store.bambulab.com";
    REQUIRE(store_product_url(R"(<a href="/en/products/x2d">X2D</a> <a href="/en/products/pla-matte?id=40489681846408">PLA Matte</a>)") ==
            store + "/products/pla-matte?id=40489681846408");
    // Single spools come before bundles.
    REQUIRE(store_product_url(R"("/products/pla-matte-pack-sale?id=1" "/products/pla-matte?id=2")") == store + "/products/pla-matte?id=2");
    REQUIRE(store_product_url(R"("/products/pla-matte-pack-sale?id=1")") == store + "/products/pla-matte-pack-sale?id=1");
    REQUIRE(store_product_url(R"("/products/x2d")").empty());
}

// Asks the real store, so it only runs on request.
TEST_CASE("Filaments are found in the store", "[.][store_online]")
{
    const std::string store = "https://store.bambulab.com";
    REQUIRE(find_store_page("11300") == store + "/products/pla-matte?id=40489681846408");
    REQUIRE(find_store_page("11101").rfind(store + "/products/pla-matte?id=", 0) == 0);
    REQUIRE(find_store_page("00000") == store + "/collections/bambu-lab-3d-printer-filament?q=00000");
}

// Slices real projects, so it only runs on request:
//   PLAN_STUDIO=<Studio binary> PLAN_PROJECTS=<folder with 3mf files> fila_manager_tests "[slicing]"
TEST_CASE("Plan service slices missing files", "[.][slicing]")
{
    const char* studio   = std::getenv("PLAN_STUDIO");
    const char* projects = std::getenv("PLAN_PROJECTS");
    REQUIRE(studio);
    REQUIRE(projects);

    auto statuses = [](const nlohmann::json& state) {
        std::map<std::string, std::string> out;
        for (const auto& f : state["files"]) {
            out[f["name"]] = f["status"];
            std::cout << f["name"] << " " << f["status"] << " " << f["error"] << f["warning"] << "\n";
            for (const auto& u : f["usage"]) std::cout << "    " << u["filament_id"] << " " << u["color"] << " " << u["grams"] << " g\n";
        }
        return out;
    };
    auto checksums = [projects]() {
        std::map<std::string, std::string> out;
        for (boost::filesystem::directory_iterator it(projects), end; it != end; ++it) {
            std::string name = it->path().string();
            Slic3r::bbl_calc_md5(name, out[name]);
        }
        return out;
    };
    const auto before = checksums();

    PlanDir             dir;
    FilamentPlanService service(dir.path.string(), studio, []() {});
    service.add_folder(projects);
    service.state({}, {});
    service.wait_idle();
    const nlohmann::json     unsliced = service.state({}, {});
    std::vector<std::string> paths;
    for (const auto& f : unsliced["files"]) paths.push_back(f["path"]);
    REQUIRE_FALSE(paths.empty());

    service.slice(paths);
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    const auto cancel_start = std::chrono::steady_clock::now();
    service.cancel_slicing();
    service.wait_idle();
    REQUIRE(std::chrono::steady_clock::now() - cancel_start < std::chrono::seconds(5));
    for (const auto& [name, status] : statuses(service.state({}, {}))) REQUIRE(status != "failed");

    service.slice(paths);
    service.wait_idle();
    for (const auto& [name, status] : statuses(service.state({}, {}))) REQUIRE(status == "ready");
    REQUIRE(checksums() == before);

    service.slice(paths);
    REQUIRE_FALSE(service.state({}, {})["job"]["running"].get<bool>());
}
