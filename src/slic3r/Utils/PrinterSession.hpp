#ifndef slic3r_PrinterSession_hpp_
#define slic3r_PrinterSession_hpp_

#include <chrono>
#include "bambu_networking.hpp"

namespace Slic3r {
namespace PrinterSession {

using Clock = std::chrono::steady_clock;

inline bool has_fresh_push(Clock::time_point last_push, Clock::time_point now)
{
    return last_push != Clock::time_point{} && now >= last_push && now - last_push < std::chrono::seconds(15);
}

// Accept a publish error from the progress callback if the final result is
// generic. Never hide a more specific upload, authorization or cancellation result.
inline bool failed_lan_publish(int result, bool publish_error_reported)
{
    if (result >= 0 || result == BAMBU_NETWORK_ERR_CANCELED || result == BAMBU_NETWORK_SIGNED_ERROR ||
        result == BAMBU_NETOWRK_ERR_PRINT_SP_ENC_FLAG_NOT_READY || result == BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED ||
        result == BAMBU_NETWORK_ERR_PRINT_LP_FILE_OVER_SIZE)
        return false;

    return result == BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED || publish_error_reported;
}

} // namespace PrinterSession
} // namespace Slic3r

#endif
