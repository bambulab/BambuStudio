#include <catch2/catch.hpp>

#include "slic3r/Utils/PrinterSession.hpp"

using namespace Slic3r::PrinterSession;
using namespace std::chrono_literals;

TEST_CASE("Printer status expires fifteen seconds after the last push", "[printer_session]")
{
    const auto last = Clock::time_point{} + 24h;
    CHECK_FALSE(has_fresh_push({}, Clock::time_point{} + 1s));
    CHECK(has_fresh_push(last, last));
    CHECK(has_fresh_push(last, last + 14999ms));
    CHECK_FALSE(has_fresh_push(last, last + 15s));
    CHECK_FALSE(has_fresh_push(last, last + 1h));
    CHECK_FALSE(has_fresh_push(last, last - 1ms));
}

TEST_CASE("LAN publish recovery requires a failed job and evidence of a publish error", "[printer_session]")
{
    CHECK(failed_lan_publish(BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED, false));
    CHECK(failed_lan_publish(BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED, true));
    CHECK(failed_lan_publish(-1, true));
    CHECK_FALSE(failed_lan_publish(-1, false));
    CHECK_FALSE(failed_lan_publish(BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED, false));
    CHECK_FALSE(failed_lan_publish(BAMBU_NETOWRK_ERR_PRINT_SP_ENC_FLAG_NOT_READY, false));
    CHECK_FALSE(failed_lan_publish(BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED, true));
    CHECK_FALSE(failed_lan_publish(BAMBU_NETWORK_ERR_PRINT_LP_FILE_OVER_SIZE, true));
    CHECK_FALSE(failed_lan_publish(BAMBU_NETWORK_SIGNED_ERROR, true));
    CHECK_FALSE(failed_lan_publish(BAMBU_NETOWRK_ERR_PRINT_SP_ENC_FLAG_NOT_READY, true));
    CHECK_FALSE(failed_lan_publish(BAMBU_NETWORK_ERR_CANCELED, true));
    CHECK_FALSE(failed_lan_publish(BAMBU_NETWORK_SUCCESS, true));
}
