#pragma once

#include <string>
#include <vector>

namespace Slic3r { namespace GUI {

struct Browser
{
    std::string name;
    std::string id; // the application's path, or on Linux its desktop entry such as "firefox.desktop"
};

// The web browsers the system knows about, sorted by name. Empty when it can't tell, such as in a sandbox.
std::vector<Browser> installed_browsers();

#if !defined(_WIN32) && !defined(__APPLE__)
// Returns false when there is no such browser.
bool open_in_desktop_entry(const std::string& id, const std::string& url);
#endif

}} // namespace Slic3r::GUI
