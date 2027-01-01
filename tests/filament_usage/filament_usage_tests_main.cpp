#include "catch_main.hpp"

#include "slic3r/GUI/FilamentUsage.hpp"

using namespace Slic3r::GUI;
using nlohmann::json;

namespace {

constexpr const char* DEV = "printer-1";

int64_t utc(const char* iso) { return FilamentLedger::parse_utc(iso); }

// One entry of the cloud "user tasks" reply, with the fields the ledger reads.
json task(int id, const char* start, const char* end, int status, double grams, int estimate)
{
    json detail = {{"ams", 255},       {"amsId", 0},           {"slotId", 0}, {"filamentType", "PLA"}, {"targetFilamentType", ""},
                   {"sourceColor", "00AE42FF"}, {"targetColor", "FFFFFFFF"}, {"weight", grams}};
    return {{"id", id},
            {"deviceId", DEV},
            {"deviceName", "A2L"},
            {"title", "print " + std::to_string(id)},
            {"status", status},
            {"startTime", start},
            {"endTime", end},
            {"costTime", estimate},
            {"weight", grams},
            {"amsMapping", json::array({-1})},
            {"amsMapping2", json::array({{{"amsId", 255}, {"slotId", 0}}})},
            {"amsDetailMapping", json::array({detail})}};
}

json reply(std::vector<json> tasks) { return {{"total", tasks.size()}, {"hits", tasks}}; }

SpoolRecord spool(const char* name, double grams, int64_t since, double price = 0)
{
    SpoolRecord s;
    s.name      = name;
    s.material  = "PLA";
    s.price     = price;
    s.weighings = {{since, grams}};
    return s;
}

// Three finished prints of 10, 20 and 30 g on three days.
FilamentLedger three_prints()
{
    FilamentLedger l;
    l.merge_cloud_tasks(reply({task(3, "2026-12-03T10:00:00Z", "2026-12-03T11:00:00Z", 2, 30, 3600),
                               task(2, "2026-12-02T10:00:00Z", "2026-12-02T11:00:00Z", 2, 20, 3600),
                               task(1, "2026-12-01T10:00:00Z", "2026-12-01T11:00:00Z", 2, 10, 3600)}));
    return l;
}

} // namespace

TEST_CASE("Cloud times are read as UTC", "[FilamentUsage]")
{
    REQUIRE(utc("1971-01-01T00:00:00Z") == 31536000);
    REQUIRE(utc("2026-12-15T14:50:20Z") == 1797346220);
    REQUIRE(utc("0001-01-01T00:00:00Z") == 0);
    REQUIRE(utc("") == 0);
}

TEST_CASE("Merging the same history twice does not count it twice", "[FilamentUsage]")
{
    FilamentLedger l  = three_prints();
    const json     r  = reply({task(3, "2026-12-03T10:00:00Z", "2026-12-03T11:00:00Z", 2, 30, 3600)});
    REQUIRE(l.merge_cloud_tasks(r) == 0);
    REQUIRE(l.prints().size() == 3);
    REQUIRE(l.totals().grams == Approx(60));
    REQUIRE(l.prints().front().uses.front().slot == "ext:255");
    REQUIRE(l.prints().front().uses.front().color == "#FFFFFF");
}

TEST_CASE("Unfinished prints count only for the part that was printed", "[FilamentUsage]")
{
    FilamentLedger l;
    l.merge_cloud_tasks(reply({task(4, "2026-12-04T10:00:00Z", "2026-12-04T10:15:00Z", 3, 40, 3600),
                               task(5, "2026-12-05T10:00:00Z", "2026-12-05T10:30:00Z", 4, 40, 3600),
                               task(6, "2026-12-06T10:00:00Z", "", 1, 40, 3600)}));
    REQUIRE(l.find_print("4")->grams() == Approx(10));
    REQUIRE(l.find_print("5")->grams() == Approx(20));
    REQUIRE(l.find_print("6")->grams() == Approx(0));
    REQUIRE(l.totals().unfinished_grams == Approx(30));

    // Status 4 is also what a print that has just finished reports for a while.
    REQUIRE_FALSE(l.is_settled("5", utc("2026-12-05T11:00:00Z")));
    REQUIRE(l.is_settled("5", utc("2026-12-07T11:00:00Z")));
    l.merge_cloud_tasks(reply({task(5, "2026-12-05T10:00:00Z", "2026-12-05T10:30:00Z", 2, 40, 3600)}));
    REQUIRE(l.find_print("5")->grams() == Approx(40));
}

TEST_CASE("AMS slots are resolved through amsMapping2", "[FilamentUsage]")
{
    json t                        = task(7, "2026-12-07T10:00:00Z", "2026-12-07T11:00:00Z", 2, 10, 3600);
    t["amsMapping"]               = {-1, 6};
    t["amsMapping2"]              = {{{"amsId", 255}, {"slotId", 255}}, {{"amsId", 1}, {"slotId", 2}}};
    t["amsDetailMapping"][0]["ams"] = 6;
    FilamentLedger l;
    l.merge_cloud_tasks(reply({t}));
    REQUIRE(l.prints().front().uses.front().slot == "ams:1:2");
}

TEST_CASE("Prints belong to the spool that was loaded when they started", "[FilamentUsage]")
{
    FilamentLedger l = three_prints();
    const auto     a = l.add_spool(spool("A", 1000, utc("2026-12-01T00:00:00Z"), 20));
    const auto     b = l.add_spool(spool("B", 500, utc("2026-12-03T00:00:00Z")));
    l.load_spool(DEV, "ext:255", a, utc("2026-12-01T00:00:00Z"));
    l.load_spool(DEV, "ext:255", b, utc("2026-12-03T00:00:00Z"));

    REQUIRE(l.remaining_grams(*l.find_spool(a)) == Approx(970));
    REQUIRE(l.remaining_grams(*l.find_spool(b)) == Approx(470));
    REQUIRE(l.spool_totals(a).cost == Approx(0.6));

    std::string dev_id, slot;
    REQUIRE_FALSE(l.current_slot(a, dev_id, slot));
    REQUIRE(l.current_slot(b, dev_id, slot));

    SECTION("a spool picked by hand wins")
    {
        l.find_print("3")->uses[0].spool_id = a;
        REQUIRE(l.spool_totals(a).grams == Approx(60));
        REQUIRE(l.spool_totals(b).grams == Approx(0));
    }
    SECTION("moving a spool empties its old slot")
    {
        l.load_spool(DEV, "ams:0:1", b, utc("2026-12-04T00:00:00Z"));
        l.merge_cloud_tasks(reply({task(8, "2026-12-05T10:00:00Z", "2026-12-05T11:00:00Z", 2, 5, 3600)}));
        REQUIRE(l.spool_of(*l.find_print("8"), l.find_print("8")->uses[0]) == nullptr);
    }
    SECTION("the prints of a removed spool do not go to the one before it")
    {
        l.remove_spool(b);
        REQUIRE(l.spool_of(*l.find_print("3"), l.find_print("3")->uses[0]) == nullptr);
        REQUIRE(l.spool_totals(a).grams == Approx(30));
    }
}

TEST_CASE("Loading the spool that is already in the slot keeps one entry", "[FilamentUsage]")
{
    FilamentLedger l = three_prints();
    const auto     a = l.add_spool(spool("A", 1000, utc("2026-12-04T00:00:00Z")));
    l.load_spool(DEV, "ext:255", a, utc("2026-12-04T00:00:00Z"));
    l.load_spool(DEV, "ext:255", a, utc("2026-12-01T00:00:00Z"));
    l.load_spool(DEV, "ext:255", a, utc("2026-12-05T00:00:00Z"));
    REQUIRE(l.loads().size() == 1);
    REQUIRE(l.spool_totals(a).prints == 3);

    const auto  b = l.add_spool(spool("B", 1000, utc("2026-12-03T00:00:00Z")));
    std::string dev_id, slot;
    l.load_spool(DEV, "ext:255", b, utc("2026-12-03T00:00:00Z"));
    REQUIRE(l.current_slot(b, dev_id, slot));
}

TEST_CASE("Weighing a spool restarts its count", "[FilamentUsage]")
{
    FilamentLedger l = three_prints();
    const auto     a = l.add_spool(spool("A", 1000, utc("2026-12-01T00:00:00Z")));
    l.load_spool(DEV, "ext:255", a, utc("2026-12-01T00:00:00Z"));
    l.weigh_spool(a, utc("2026-12-02T12:00:00Z"), 900);
    REQUIRE(l.remaining_grams(*l.find_spool(a)) == Approx(870));
    REQUIRE(l.spool_totals(a).grams == Approx(60));
}

TEST_CASE("A weight entered during a print still counts that print", "[FilamentUsage]")
{
    // As the cloud reports it: cancelled after 34 s while it runs, finished later.
    const json     running  = task(9, "2026-12-15T14:50:20Z", "2026-12-15T14:50:54Z", 4, 54, 10290);
    const json     finished = task(9, "2026-12-15T14:50:00Z", "2026-12-15T17:30:00Z", 2, 54, 10290);
    const int64_t  weighed  = utc("2026-12-15T16:10:00Z"); // half way
    FilamentLedger l;
    const auto     a = l.add_spool(spool("A", 1000, utc("2026-12-10T00:00:00Z")));
    l.load_spool(DEV, "ext:255", a, utc("2026-12-10T00:00:00Z"));
    l.merge_cloud_tasks(reply({running}));
    REQUIRE(l.running_print(a, weighed) == l.find_print("9"));

    auto left_at_the_end = [&](int mode) {
        l.weigh_spool(a, weighed, 728, mode);
        REQUIRE(l.remaining_grams(*l.find_spool(a)) == Approx(728));
        FilamentLedger copy;
        copy.from_json(json::parse(l.to_json().dump()));
        copy.merge_cloud_tasks(reply({finished}));
        REQUIRE(copy.running_print(a, weighed) == nullptr);
        return copy.remaining_grams(*copy.find_spool(a));
    };
    SECTION("on a scale, only the rest of it") { REQUIRE(left_at_the_end(SpoolWeighing::Prorate) == Approx(701)); }
    SECTION("all of it") { REQUIRE(left_at_the_end(SpoolWeighing::Subtract) == Approx(674)); }
    SECTION("nothing when the weight has it already") { REQUIRE(left_at_the_end(SpoolWeighing::Included) == Approx(728)); }
}

TEST_CASE("Only a recent unfinished print can be running", "[FilamentUsage]")
{
    FilamentLedger l;
    const auto     a = l.add_spool(spool("A", 1000, utc("2026-12-01T00:00:00Z")));
    l.load_spool(DEV, "ext:255", a, utc("2026-12-01T00:00:00Z"));
    REQUIRE(l.running_print(a, utc("2026-12-01T00:00:00Z")) == nullptr);
    l.merge_cloud_tasks(reply({task(1, "2026-12-01T10:00:00Z", "", 1, 10, 3600)}));
    REQUIRE(l.running_print(a, utc("2026-12-01T10:30:00Z")) != nullptr);
    REQUIRE(l.running_print("spool-99", utc("2026-12-01T10:30:00Z")) == nullptr);

    // A newer print on the same spool means that the older one is over.
    l.merge_cloud_tasks(reply({task(2, "2026-12-02T10:00:00Z", "2026-12-02T10:05:00Z", 4, 10, 3600)}));
    REQUIRE(l.running_print(a, utc("2026-12-02T10:30:00Z")) == l.find_print("2"));
    REQUIRE(l.running_print(a, utc("2026-12-02T12:00:00Z")) == nullptr);
}

TEST_CASE("A measured print weight replaces the sliced one and survives a refresh", "[FilamentUsage]")
{
    FilamentLedger l                      = three_prints();
    l.find_print("3")->measured_grams = 28;
    l.merge_cloud_tasks(reply({task(3, "2026-12-03T10:00:00Z", "2026-12-03T11:00:00Z", 2, 30, 3600)}));
    REQUIRE(l.find_print("3")->grams() == Approx(28));
}

TEST_CASE("The ledger survives a round trip and rejects a damaged file", "[FilamentUsage]")
{
    FilamentLedger l = three_prints();
    const auto     a = l.add_spool(spool("A", 1000, utc("2026-12-01T00:00:00Z"), 20));
    l.load_spool(DEV, "ext:255", a, utc("2026-12-01T00:00:00Z"));
    const json saved = l.to_json();

    FilamentLedger copy;
    copy.from_json(json::parse(saved.dump()));
    REQUIRE(copy.to_json() == saved);
    REQUIRE_THROWS(copy.from_json(json{{"other", 1}}));
    REQUIRE(copy.to_json() == saved);
}

TEST_CASE("CSV export quotes titles and defuses formulas", "[FilamentUsage]")
{
    FilamentLedger l            = three_prints();
    l.find_print("1")->title = "=cmd(\"x\"),y";
    REQUIRE(l.to_csv().find("\"'=cmd(\"\"x\"\"),y\"") != std::string::npos);
}
