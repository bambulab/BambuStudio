#include <catch2/catch.hpp>

#include "slic3r/Utils/HelioDragon.hpp"

using Slic3r::HelioQuery;

TEST_CASE("Helio wiki links open the Chinese wiki only for a Chinese UI language", "[Helio][Wiki]")
{
    for (const char* language : {"zh_CN", "zh_TW", "zh_HK", "zh"})
        CHECK(HelioQuery::wiki_url("home", language) == "https://wiki.helioadditive.com/zh/home");

    for (const char* language : {"en", "en_US", "ja_JP", "de_DE", ""})
        CHECK(HelioQuery::wiki_url("home", language) == "https://wiki.helioadditive.com/en/home");

    CHECK(HelioQuery::wiki_url("fair-use-policy", "zh_CN") == "https://wiki.helioadditive.com/zh/fair-use-policy");
}
