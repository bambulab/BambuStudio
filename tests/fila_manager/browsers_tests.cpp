#include <catch2/catch.hpp>

#include "slic3r/Utils/Browsers.hpp"

#include <algorithm>

#ifdef _WIN32
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <wx/msw/registry.h>
#endif

using namespace Slic3r::GUI;

TEST_CASE("Installed browsers are sorted and listed once", "[browsers]")
{
    const std::vector<Browser> browsers = installed_browsers();
    for (size_t i = 0; i < browsers.size(); ++i) {
        INFO(browsers[i].name << " " << browsers[i].id);
        REQUIRE_FALSE(browsers[i].name.empty());
        REQUIRE_FALSE(browsers[i].id.empty());
        if (i > 0) REQUIRE(browsers[i - 1].name < browsers[i].name);
    }
}

#ifdef _WIN32
// A browser registered for the current user, as installers do it.
struct RegisteredBrowser
{
    wxString key;

    RegisteredBrowser(const wxString& entry, const wxString& name, const wxString& command) : key("Software\\Clients\\StartMenuInternet\\" + entry)
    {
        // Don't overwrite, and later delete, a real registration.
        REQUIRE_FALSE(wxRegKey(wxRegKey::HKCU, key).Exists());
        wxRegKey browser(wxRegKey::HKCU, key);
        wxRegKey open(wxRegKey::HKCU, key + "\\shell\\open\\command");
        created = browser.Create() && browser.SetValue("", name) && open.Create() && open.SetValue("", command);
    }
    ~RegisteredBrowser() { wxRegKey(wxRegKey::HKCU, key).DeleteSelf(); }

    bool created = false;
};

TEST_CASE("Browsers are found in the Windows registry", "[browsers]")
{
    namespace fs = boost::filesystem;
    struct TempDir
    {
        fs::path path = fs::temp_directory_path() / fs::unique_path("browsers %%%%%%%%");
        TempDir() { fs::create_directories(path); }
        ~TempDir()
        {
            boost::system::error_code ec;
            fs::remove_all(path, ec);
        }
    } dir;
    const fs::path exe = dir.path / "browser.exe";
    boost::nowide::ofstream(exe.string()) << "not started by this test";
    const wxString path   = wxString::FromUTF8(exe.string());
    const wxString quoted = "\"" + path + "\"";

    const RegisteredBrowser with_quotes("BambuTestQuoted", "Bambu Test Quoted", quoted);
    const RegisteredBrowser without_quotes("BambuTestPlain", "Bambu Test Plain", path);
    const RegisteredBrowser unnamed("BambuTestUnnamed", "", quoted);
    const RegisteredBrowser removed("BambuTestRemoved", "Bambu Test Removed", "\"" + path + ".missing\"");
    const RegisteredBrowser explorer("IEXPLORE.EXE", "Bambu Test Explorer", quoted);
    for (const RegisteredBrowser* browser : {&with_quotes, &without_quotes, &unnamed, &removed, &explorer}) REQUIRE(browser->created);

    const std::vector<Browser> browsers = installed_browsers();
    auto id = [&browsers](const std::string& name) {
        auto it = std::find_if(browsers.begin(), browsers.end(), [&name](const Browser& b) { return b.name == name; });
        return it == browsers.end() ? std::string() : it->id;
    };
    REQUIRE(id("Bambu Test Quoted") == exe.string());
    REQUIRE(id("Bambu Test Plain") == exe.string());
    REQUIRE(id("BambuTestUnnamed") == exe.string());
    REQUIRE(id("Bambu Test Removed").empty());
    REQUIRE(id("Bambu Test Explorer").empty());
}
#endif
