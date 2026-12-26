#include <catch2/catch.hpp>
#include "slic3r/GUI/FilamentShortage.hpp"

using namespace Slic3r::GUI;

TEST_CASE("AMS shortage uses measured grams and the remaining weight tolerance", "[fila_manager][shortage]")
{
    FilamentDemand demand;
    demand.add(0, 80000, 1.25);
    REQUIRE_FALSE(demand.shortage_remaining({1}, {}, 0.05));
    REQUIRE_FALSE(demand.shortage_remaining({1}, {{1, -1}}, 0.05));
    REQUIRE(demand.shortage_remaining({1}, {{1, 0}}, 0.05) == 0);
    REQUIRE(demand.shortage_remaining({1}, {{1, 94}}, 0.05) == 94);
    REQUIRE_FALSE(demand.shortage_remaining({1}, {{1, 95}}, 0.05));
    REQUIRE_FALSE(demand.shortage_remaining({1}, {{1, 100}}, 0.05));
}

TEST_CASE("Auto refill counts each filament and spool once", "[fila_manager][shortage]")
{
    FilamentDemand demand;
    demand.add(0, 400000, 1.25);
    demand.add(1, 300000, 1.0);
    demand.add(1, 300000, 1.0);
    REQUIRE(demand.grams == Approx(800));
    REQUIRE_FALSE(demand.shortage_remaining({3, 4}, {{3, 500}}, 0.05));
    REQUIRE_FALSE(demand.shortage_remaining({3, 4}, {{3, 500}, {4, 300}}, 0.05));
    REQUIRE(demand.shortage_remaining({3, 4, 4}, {{3, 500}, {4, 150}}, 0.05) == 650);
}

TEST_CASE("Shared backups are not budgeted twice", "[fila_manager][shortage]")
{
    FilamentDemands demands;
    add_filament_demand(demands, {1, 2}, 0, 180000, 1);
    add_filament_demand(demands, {3, 4}, 1, 180000, 1);
    add_filament_demand(demands, {2, 3}, 2, 0, 1);
    add_filament_demand(demands, {2, 3}, 2, 120000, std::numeric_limits<double>::infinity());
    REQUIRE(demands.size() == 2);
    add_filament_demand(demands, {2, 3}, 2, 120000, 1);
    REQUIRE(demands.size() == 1);
    const auto& [trays, demand] = *demands.begin();
    REQUIRE(demand.grams == Approx(480));
    REQUIRE(demand.filament_ids.size() == 3);
    REQUIRE(demand.shortage_remaining(trays, {{1, 100}, {2, 100}, {3, 100}, {4, 100}}, 0.05) == 400);
}

TEST_CASE("Invalid gram counts cannot overflow the warning", "[fila_manager][shortage]")
{
    FilamentDemand demand;
    demand.add(0, 80000, 1.25);
    REQUIRE_FALSE(demand.shortage_remaining({1, 2}, {{1, std::numeric_limits<int>::max()}, {2, 100}}, 0.05));
    demand.add(1, 1e16, 1.25);
    REQUIRE_FALSE(demand.shortage_remaining({1}, {{1, 100}}, 0.05));
}
