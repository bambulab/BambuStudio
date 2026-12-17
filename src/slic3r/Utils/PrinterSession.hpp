#ifndef slic3r_PrinterSession_hpp_
#define slic3r_PrinterSession_hpp_

#include <chrono>

namespace Slic3r {
namespace PrinterSession {

using Clock = std::chrono::steady_clock;

inline bool has_fresh_push(Clock::time_point last_push, Clock::time_point now)
{
    return now >= last_push && now - last_push < std::chrono::seconds(15);
}

} // namespace PrinterSession
} // namespace Slic3r

#endif
