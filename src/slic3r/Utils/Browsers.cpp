#include "Browsers.hpp"

#include <algorithm>

#ifdef _WIN32
#include <wx/filename.h>
#include <wx/msw/registry.h>
#elif defined(__APPLE__)
#include <ApplicationServices/ApplicationServices.h>
#include <sys/param.h>
#else
#include <gio/gio.h>
#endif

namespace Slic3r { namespace GUI {

#ifdef _WIN32

static std::vector<Browser> find_browsers()
{
    std::vector<Browser> browsers;
    // Where browsers register themselves for the "Default apps" settings of Windows.
    const wxString clients = "Software\\Clients\\StartMenuInternet";
    for (wxRegKey::StdKey root : {wxRegKey::HKCU, wxRegKey::HKLM}) {
        wxRegKey list(root, clients);
        if (!list.Exists() || !list.Open(wxRegKey::Read)) continue;
        wxString entry;
        long     index = 0;
        for (bool more = list.GetFirstKey(entry, index); more; more = list.GetNextKey(entry, index)) {
            // Windows still lists Internet Explorer, but it can't be used anymore.
            if (entry.IsSameAs("IEXPLORE.EXE", false)) continue;
            const wxRegKey browser(root, clients + "\\" + entry);
            const wxRegKey command(root, clients + "\\" + entry + "\\shell\\open\\command");
            if (!command.Exists()) continue;
            wxString path = command.QueryDefaultValue();
            if (path.StartsWith("\"")) path = path.Mid(1).BeforeFirst('"');
            if (!wxFileName::FileExists(path)) continue;
            wxString name = browser.QueryDefaultValue();
            if (name.empty()) name = entry;
            browsers.push_back({name.utf8_string(), path.utf8_string()});
        }
    }
    return browsers;
}

#elif defined(__APPLE__)

static std::vector<Browser> find_browsers()
{
    std::vector<Browser> browsers;
    CFURLRef   url  = CFURLCreateWithString(kCFAllocatorDefault, CFSTR("https://bambulab.com"), nullptr);
    CFArrayRef apps = LSCopyApplicationURLsForURL(url, kLSRolesViewer);
    CFRelease(url);
    if (!apps) return browsers;
    for (CFIndex i = 0; i < CFArrayGetCount(apps); ++i) {
        char buffer[MAXPATHLEN];
        if (!CFURLGetFileSystemRepresentation(static_cast<CFURLRef>(CFArrayGetValueAtIndex(apps, i)), true, reinterpret_cast<UInt8*>(buffer), sizeof(buffer)))
            continue;
        const std::string path = buffer;
        // Browsers that test tools download for themselves.
        if (path.find("/Library/Caches/") != std::string::npos) continue;
        const std::string file = path.substr(path.rfind('/') + 1);
        browsers.push_back({file.substr(0, file.rfind(".app")), path});
    }
    CFRelease(apps);
    return browsers;
}

#else

static const char* WEB_LINKS = "x-scheme-handler/https";

static std::vector<Browser> find_browsers()
{
    std::vector<Browser> browsers;
    GList* apps = g_app_info_get_all_for_type(WEB_LINKS);
    for (GList* it = apps; it; it = it->next) {
        GAppInfo* app = G_APP_INFO(it->data);
        if (const char* id = g_app_info_get_id(app)) browsers.push_back({g_app_info_get_display_name(app), id});
    }
    g_list_free_full(apps, g_object_unref);
    return browsers;
}

bool open_in_desktop_entry(const std::string& id, const std::string& url)
{
    GAppLaunchContext* context = g_app_launch_context_new();
    // The libraries of an AppImage may break the browser.
    if (g_getenv("APPIMAGE"))
        for (const char* name : {"APPIMAGE", "APPDIR", "LD_LIBRARY_PATH", "LD_PRELOAD", "UNION_PRELOAD"}) g_app_launch_context_unsetenv(context, name);

    bool   opened = false;
    GList* apps   = g_app_info_get_all_for_type(WEB_LINKS);
    for (GList* it = apps; it && !opened; it = it->next) {
        GAppInfo*   app    = G_APP_INFO(it->data);
        const char* app_id = g_app_info_get_id(app);
        if (!app_id || id != app_id) continue;
        GList* urls = g_list_append(nullptr, const_cast<char*>(url.c_str()));
        opened      = g_app_info_launch_uris(app, urls, context, nullptr);
        g_list_free(urls);
    }
    g_list_free_full(apps, g_object_unref);
    g_object_unref(context);
    return opened;
}

#endif

std::vector<Browser> installed_browsers()
{
    std::vector<Browser> browsers = find_browsers();
    std::stable_sort(browsers.begin(), browsers.end(), [](const Browser& a, const Browser& b) { return a.name < b.name; });
    // The same browser can be registered for the user and for the whole system.
    browsers.erase(std::unique(browsers.begin(), browsers.end(), [](const Browser& a, const Browser& b) { return a.name == b.name; }), browsers.end());
    return browsers;
}

}} // namespace Slic3r::GUI
