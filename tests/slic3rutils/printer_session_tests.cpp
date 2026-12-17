#include <catch2/catch.hpp>

#include "slic3r/Utils/PrinterSession.hpp"

using namespace Slic3r::PrinterSession;
using namespace std::chrono_literals;

TEST_CASE("Printer status expires fifteen seconds after the last push", "[printer_session]")
{
    const auto last = Clock::time_point{} + 24h;
    CHECK(has_fresh_push(last, last));
    CHECK(has_fresh_push(last, last + 14999ms));
    CHECK_FALSE(has_fresh_push(last, last + 15s));
    CHECK_FALSE(has_fresh_push(last, last + 1h));
    CHECK_FALSE(has_fresh_push(last, last - 1ms));
}
