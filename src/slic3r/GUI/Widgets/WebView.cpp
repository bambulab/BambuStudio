#include "WebView.hpp"
#include "WebViewTraceLogger.hpp"
#include "WebViewWatcher.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/Utils/MacDarkMode.hpp"

#include <chrono>
#include <deque>
#include <memory>

#include <wx/filename.h>
#include <wx/filesys.h>

#include <wx/webviewarchivehandler.h>
#include <wx/webviewfshandler.h>
#include <wx/dynlib.h>
#include <wx/timer.h>
#include <wx/utils.h>
#if wxUSE_WEBVIEW_EDGE
#include <wx/msw/webview_edge.h>
#elif defined(__WXMAC__)
#include <wx/osx/webview_webkit.h>
#endif
#include <wx/uri.h>
#include "libslic3r/Log.hpp"
#if defined(__WIN32__) || defined(__WXMAC__)
#include "wx/private/jsscriptwrapper.h"
#endif

#ifdef __WIN32__
#include <WebView2.h>
#include <wrl/client.h>
#include <wrl/event.h>
#elif defined __linux__
#include <gtk/gtk.h>
#define WEBKIT_API
struct WebKitWebView;
#if defined(BBL_WEBKITGTK_4_1)
struct _JSCValue;
typedef struct _JSCValue JSCValue;
#else
struct WebKitJavascriptResult;
#endif
extern "C" {
#if defined(BBL_WEBKITGTK_4_1)
WEBKIT_API void
webkit_web_view_evaluate_javascript                  (WebKitWebView             *web_view,
                                                      const gchar               *script,
                                                      gssize                     length,
                                                      const gchar               *world_name,
                                                      const gchar               *source_uri,
                                                      GCancellable              *cancellable,
                                                      GAsyncReadyCallback       callback,
                                                      gpointer                  user_data);
WEBKIT_API JSCValue *
webkit_web_view_evaluate_javascript_finish           (WebKitWebView             *web_view,
                                                      GAsyncResult              *result,
                                                      GError                    **error);
#else
WEBKIT_API void
webkit_web_view_run_javascript                       (WebKitWebView             *web_view,
                                                      const gchar               *script,
                                                      GCancellable              *cancellable,
                                                      GAsyncReadyCallback       callback,
                                                      gpointer                  user_data);
WEBKIT_API WebKitJavascriptResult *
webkit_web_view_run_javascript_finish                (WebKitWebView             *web_view,
                                                      GAsyncResult              *result,
                                                      GError                    **error);
WEBKIT_API void
webkit_javascript_result_unref                       (WebKitJavascriptResult    *js_result);
#endif
}

static GOnce register_handler_once = G_ONCE_INIT;

gpointer
register_webview_handler(gpointer data)
{
    wxWebView *webView = (wxWebView *) data;

    // With WKWebView handlers need to be registered before creation
    webView->RegisterHandler(wxSharedPtr<wxWebViewHandler>(new wxWebViewArchiveHandler("wxfs")));
    // And the memory: file system
    webView->RegisterHandler(wxSharedPtr<wxWebViewHandler>(new wxWebViewFSHandler("memory")));
    return NULL;
}
#endif

// Both defined below, next to the WebViewRef that owns the watcher instances.
static Slic3r::GUI::WebViewWatcher *webview_watcher(wxWebView *webView);
static bool                         webview_alive(wxWebView *webView);
// Defined below, next to apply_devtools().
static bool devtools_enabled_from_config();

namespace {

/// Checks whether a file URL points at a missing local file.
bool local_target_missing(const wxString &url, wxString &path_out)
{
    if (!url.StartsWith("file://"))
        return false;

    wxString     clean = url;
    const size_t cut   = clean.find_first_of("?#");
    if (cut != wxString::npos)
        clean = clean.Left(cut);

    const wxFileName fn = wxFileSystem::URLToFileName(clean);
    path_out            = fn.GetFullPath();
    return !fn.FileExists();
}

} // namespace

#ifdef __WIN32__

namespace {

int64_t webview_steady_now_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

/// Probes the WebView2 user data directory for write access.
bool user_data_path_usable(const wxString &path)
{
    if (path.empty() || !wxDir::Exists(path))
        return false;

    wxLogNull      suppress_log;
    const wxString probe = path + "\\bambu_write_probe";
    wxFile         file;
    if (!file.Create(probe, true))
        return false;
    file.Close();
    wxRemoveFile(probe);
    return true;
}

void enable_default_webview2_cdp_for_internal_builds()
{
#if !BBL_RELEASE_TO_PUBLIC
    wxString existing;
    if (wxGetEnv("WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", &existing) && !existing.empty())
        return;

    wxSetEnv("WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS",
             "--remote-debugging-port=9222 --remote-allow-origins=*");
#endif
}

// Cookie name to clear and the domain substring it must belong to on logout.
constexpr wchar_t kLogoutCookieName[]   = L"token";
constexpr wchar_t kLogoutCookieDomain[] = L"bambulab";

bool domain_matches_bambulab(LPCWSTR domain)
{
    if (!domain)
        return false;
    std::wstring lower(domain);
    for (wchar_t &c : lower)
        c = towlower(c);
    return lower.find(kLogoutCookieDomain) != std::wstring::npos;
}

const char *process_failed_kind_str(COREWEBVIEW2_PROCESS_FAILED_KIND kind)
{
    switch (kind) {
    case COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED: return "BROWSER_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED: return "RENDER_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE: return "RENDER_PROCESS_UNRESPONSIVE";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_FRAME_RENDER_PROCESS_EXITED: return "FRAME_RENDER_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_UTILITY_PROCESS_EXITED: return "UTILITY_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_SANDBOX_HELPER_PROCESS_EXITED: return "SANDBOX_HELPER_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_GPU_PROCESS_EXITED: return "GPU_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_PPAPI_PLUGIN_PROCESS_EXITED: return "PPAPI_PLUGIN_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_PPAPI_BROKER_PROCESS_EXITED: return "PPAPI_BROKER_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_UNKNOWN_PROCESS_EXITED: return "UNKNOWN_PROCESS_EXITED";
    default: return "UNKNOWN_KIND";
    }
}

const char *process_failed_reason_str(COREWEBVIEW2_PROCESS_FAILED_REASON reason)
{
    switch (reason) {
    case COREWEBVIEW2_PROCESS_FAILED_REASON_UNEXPECTED: return "UNEXPECTED";
    case COREWEBVIEW2_PROCESS_FAILED_REASON_UNRESPONSIVE: return "UNRESPONSIVE";
    case COREWEBVIEW2_PROCESS_FAILED_REASON_TERMINATED: return "TERMINATED";
    case COREWEBVIEW2_PROCESS_FAILED_REASON_CRASHED: return "CRASHED";
    case COREWEBVIEW2_PROCESS_FAILED_REASON_LAUNCH_FAILED: return "LAUNCH_FAILED";
    case COREWEBVIEW2_PROCESS_FAILED_REASON_OUT_OF_MEMORY: return "OUT_OF_MEMORY";
    case COREWEBVIEW2_PROCESS_FAILED_REASON_PROFILE_DELETED: return "PROFILE_DELETED";
    default: return "UNKNOWN_REASON";
    }
}

constexpr char kEdgeRuntimeClientDll[] = "EmbeddedBrowserWebView.dll";
constexpr char kEdgeRuntimeHostExe[]   = "msedgewebview2.exe";

// Edg/ version written into the user agent until the real runtime version is
// known. Some security software blocks pages whose Edg/ version looks outdated,
// so WebViewEdge::SetUserAgent swaps it for the version actually in use.
constexpr char kEdgeUserAgentFallbackVersion[] = "107.0.1418.52";

// Version of the runtime pinned by ensure_edge_runtime_pinned(); empty when
// nothing is pinned or the version could not be taken from the directory name
// (e.g. edge_fixed).
wxString s_pinned_runtime_version;

/// True for a four-part numeric version such as "131.0.2903.86".
bool is_edge_runtime_version(const wxString &s)
{
    const wxArrayString parts = wxSplit(s, '.', '\0');
    if (parts.GetCount() != 4)
        return false;
    for (const wxString &part : parts) {
        if (part.empty() || !part.IsNumber())
            return false;
    }
    return true;
}

void log_runtime_pin(const wxString &view, const char *event,
                     const Slic3r::GUI::WebViewTraceLogger::Fields &fields,
                     Slic3r::GUI::WebViewTraceLogger::Severity severity =
                         Slic3r::GUI::WebViewTraceLogger::Severity::Info)
{
    Slic3r::GUI::WebViewTraceLogger::Emit(Slic3r::GUI::WebViewTraceLogger::Stage::L0_BACKEND,
                                          view, event, fields, severity);
}

/// Directories of every WebView2 client DLL currently mapped into the process.
/// More than one entry means the process already straddles two runtime versions.
wxArrayString loaded_edge_runtime_dirs()
{
    wxArrayString dirs;

    const wxDynamicLibraryDetailsArray modules = wxDynamicLibrary::ListLoaded();
    for (size_t i = 0; i < modules.GetCount(); ++i) {
        wxFileName fn(modules[i].GetPath());
        if (!fn.GetFullName().IsSameAs(kEdgeRuntimeClientDll, false))
            continue;

        // ...\Application\<version>\EBWebView\x64\EmbeddedBrowserWebView.dll
        // The directory the loader wants is the one holding <version>.
        fn.SetFullName(wxString());
        if (fn.GetDirCount() < 3)
            continue;
        fn.RemoveLastDir(); // x64
        fn.RemoveLastDir(); // EBWebView

        const wxString dir = fn.GetPathWithSep();
        if (dirs.Index(dir) == wxNOT_FOUND)
            dirs.Add(dir);
    }
    return dirs;
}

/// Keeps the whole process on a single WebView2 runtime version.
///
/// The loader re-resolves the version from the registry on every environment
/// creation. When Evergreen updates in the background mid-session, WebViews
/// created afterwards resolve to the new version while the running browser
/// process still owns WebView2Cache, and a user data folder must never be
/// shared across versions: those creations fail and the pages stay blank for
/// the rest of the session. Pinning the directory of the runtime already in
/// use makes the update a no-op until the next restart.
///
/// Safe by construction: every failure path leaves resolution exactly as it is
/// today. Never let this keep the application from starting.
void ensure_edge_runtime_pinned(const wxString &view)
{
    using Fields = Slic3r::GUI::WebViewTraceLogger::Fields;

    static bool     s_settled = false;
    static wxString s_pinned_dir;

    if (s_settled) {
        // Releasing a pin whose directory the updater removed is the lesser
        // evil: keeping it would fail every later creation outright.
        if (!s_pinned_dir.empty() && !wxFileName::DirExists(s_pinned_dir)) {
            wxWebViewEdge::MSWSetBrowserExecutableDir(wxString());
            s_pinned_dir.clear();
            s_pinned_runtime_version.clear();
            log_runtime_pin(view, "runtime_unpinned",
                            Fields().Add("reason", "pinned_dir_gone"),
                            Slic3r::GUI::WebViewTraceLogger::Severity::Warning);
        }
        return;
    }

    // An explicit edge_fixed next to the executable wins: it is a deliberate
    // deployment choice that already gives one version per process.
    wxFileName fixed_dir(wxStandardPaths::Get().GetExecutablePath());
    fixed_dir.SetFullName(wxString());
    fixed_dir.AppendDir("edge_fixed");
    if (fixed_dir.DirExists()) {
        wxWebViewEdge::MSWSetBrowserExecutableDir(fixed_dir.GetFullPath());
        wxLogMessage("Using fixed edge version");
        s_settled    = true;
        s_pinned_dir = fixed_dir.GetFullPath();
        log_runtime_pin(view, "runtime_pinned", Fields().Add("source", "edge_fixed"));
        return;
    }

    const wxArrayString dirs = loaded_edge_runtime_dirs();
    if (dirs.IsEmpty())
        return; // Runtime not mapped yet; a later creation retries.

    if (dirs.GetCount() > 1) {
        // Already split. Pinning now could bind new views to the version the
        // running browser process does not own, which is worse than leaving
        // the loader alone.
        s_settled = true;
        log_runtime_pin(view, "runtime_pin_skipped",
                        Fields().Add("reason", "already_split")
                            .Add("versions", static_cast<int>(dirs.GetCount())),
                        Slic3r::GUI::WebViewTraceLogger::Severity::Warning);
        return;
    }

    const wxFileName host(dirs[0], kEdgeRuntimeHostExe);
    if (!host.FileExists()) {
        s_settled = true;
        log_runtime_pin(view, "runtime_pin_skipped",
                        Fields().Add("reason", "host_exe_missing"),
                        Slic3r::GUI::WebViewTraceLogger::Severity::Warning);
        return;
    }

    wxWebViewEdge::MSWSetBrowserExecutableDir(dirs[0]);
    s_settled    = true;
    s_pinned_dir = dirs[0];

    // Log the version only. The full path carries the user name on per-user
    // runtime installs.
    const wxFileName pinned = wxFileName::DirName(dirs[0]);
    const wxString   pinned_version = pinned.GetDirCount() ? pinned.GetDirs().Last() : wxString();
    if (is_edge_runtime_version(pinned_version))
        s_pinned_runtime_version = pinned_version;
    log_runtime_pin(view, "runtime_pinned",
                    Fields().Add("source", "in_use")
                        .Add("version", pinned_version));
}

/// Version of the WebView2 runtime this process runs on, e.g. "131.0.2903.86",
/// or empty when it is not known yet.
///
/// The first WebView is created before any runtime is mapped, so nothing is
/// pinned when its user agent gets applied. By then the backend is ready and
/// the client DLL is loaded, so read the version from there without pinning.
wxString edge_runtime_version()
{
    if (!s_pinned_runtime_version.empty())
        return s_pinned_runtime_version;

    const wxArrayString dirs = loaded_edge_runtime_dirs();
    if (dirs.GetCount() != 1)
        return wxString();
    const wxFileName dir = wxFileName::DirName(dirs[0]);
    const wxString   version = dir.GetDirCount() ? dir.GetDirs().Last() : wxString();
    return is_edge_runtime_version(version) ? version : wxString();
}

} // namespace

class WebViewEdge : public wxWebViewEdge
{
public:
    ~WebViewEdge()
    {
        UnsubscribeProcessFailed();
        UnsubscribeContextMenu();
    }

    // WebView2 snapshots ICoreWebView2Settings when a top-level navigation starts
    // ("other setting changes made after NavigationStarting event do not apply until
    // the next top-level navigation", WebView2.idl). Studio pages are loaded once
    // and never navigate again, so put_AreDevToolsEnabled /
    // put_AreDefaultContextMenusEnabled alone would only take effect after a restart.
    // ContextMenuRequested is raised on every right click, so the context menu is
    // gated there against the live preference instead; default menus stay enabled
    // in the settings so the event keeps being raised.
    // F12 / Ctrl+Shift+I still follow the snapshot: intercepting them needs
    // ICoreWebView2Controller::AcceleratorKeyPressed, and wx keeps the controller private.
    void ApplyDevTools(bool enable)
    {
        EnableAccessToDevTools(enable);
        EnsureContextMenuSubscribed();
        EnableContextMenu(m_contextMenuMode == ContextMenuMode::Fallback ? enable : true);
    }

    bool SetUserAgent(const wxString &userAgent)
    {
        bool dark = userAgent.Contains("dark");
        SetColorScheme(dark ? COREWEBVIEW2_PREFERRED_COLOR_SCHEME_DARK : COREWEBVIEW2_PREFERRED_COLOR_SCHEME_LIGHT);

        ICoreWebView2 *webView2 = (ICoreWebView2 *) GetNativeBackend();
        if (webView2) {
            EnsureProcessFailedSubscribed();
            ICoreWebView2Settings *settings;
            HRESULT                hr = webView2->get_Settings(&settings);
            if (hr == S_OK) {
                ICoreWebView2Settings2 *settings2;
                hr = settings->QueryInterface(&settings2);
                if (hr == S_OK) {
                    settings2->put_UserAgent(WithRuntimeEdgeVersion(userAgent).wc_str());
                    settings2->Release();
                    ICoreWebView2Settings4 *settings4;
                    hr = settings->QueryInterface(&settings4);
                    if (hr == S_OK) {
                        settings4->put_IsGeneralAutofillEnabled(Slic3r::GUI::wxGetApp().app_config->get_bool("webview_auto_fill"));
                        settings4->Release();
                    }
                    return true;
                }
            }
            settings->Release();
            return false;
        }
        pendingUserAgent = userAgent;
        return true;
    }

    // Replaces the placeholder Edg/ version with the runtime actually in use.
    // Runs only once the backend is ready, so the runtime DLL is loaded and its
    // version can be read even for the first WebView. User agents without the
    // placeholder (e.g. a custom one from the debug dialog) pass through as is.
    static wxString WithRuntimeEdgeVersion(const wxString &userAgent)
    {
        const wxString placeholder = wxString("Edg/") + kEdgeUserAgentFallbackVersion;
        if (!userAgent.Contains(placeholder))
            return userAgent;

        const wxString version = edge_runtime_version();
        if (version.empty()) {
            static bool s_warned = false;
            if (!s_warned) {
                s_warned = true;
                BOOST_LOG_TRIVIAL(warning) << "WebView2 runtime version unknown, user agent keeps Edg/"
                                           << kEdgeUserAgentFallbackVersion;
            }
            return userAgent;
        }

        wxString result = userAgent;
        result.Replace(placeholder, "Edg/" + version);
        return result;
    }

    bool SetColorScheme(COREWEBVIEW2_PREFERRED_COLOR_SCHEME colorScheme)
    {
        ICoreWebView2 *webView2 = (ICoreWebView2 *) GetNativeBackend();
        if (webView2) {
            EnsureProcessFailedSubscribed();
            ICoreWebView2_13 * webView2_13;
            HRESULT           hr = webView2->QueryInterface(&webView2_13);
            if (hr == S_OK) {
                ICoreWebView2Profile *profile;
                hr = webView2_13->get_Profile(&profile);
                if (hr == S_OK) {
                    profile->put_PreferredColorScheme(colorScheme);
                    profile->Release();
                    return true;
                }
                webView2_13->Release();
            }
            return false;
        }
        pendingColorScheme = colorScheme;
        return true;
    }

    void DoGetClientSize(int *x, int *y) const override
    {
        auto thiz = const_cast<WebViewEdge *>(this);
        // add_ProcessFailed needs the ICoreWebView2 pointer, and GetNativeBackend()
        // only returns one once the asynchronous WebView2 setup has finished, well
        // after Create() returned. wx exposes no "backend ready" hook, so this
        // frequently called override doubles as the polling point; the pending
        // property flushes below are here for exactly the same reason.
        thiz->EnsureProcessFailedSubscribed();
        thiz->EnsureContextMenuSubscribed();
        if (!pendingUserAgent.empty()) {
            auto userAgent = std::move(thiz->pendingUserAgent);
            thiz->pendingUserAgent.clear();
            thiz->SetUserAgent(userAgent);
        }
        if (pendingColorScheme) {
            auto colorScheme = pendingColorScheme;
            thiz->pendingColorScheme = COREWEBVIEW2_PREFERRED_COLOR_SCHEME_AUTO;
            thiz->SetColorScheme(colorScheme);
        }
        wxWebViewEdge::DoGetClientSize(x, y);
    };

    // Create() only reports what it can detect synchronously. The WebView2
    // environment and controller are built asynchronously afterwards and may still
    // fail (corrupted user data dir, blocked by policy, GPU init), which wx does not
    // report anywhere: the control simply never gets a backend and stays blank.
    void StartBackendWatchdog()
    {
        m_backendWatchdog.SetOwner(this);
        Bind(wxEVT_TIMER, &WebViewEdge::OnBackendWatchdog, this, m_backendWatchdog.GetId());
        m_backendWatchdog.StartOnce(kBackendReadyTimeoutMs);
    }

private:
    // Generous on purpose: a first-ever WebView2 launch on a slow disk is slow, and
    // this only writes a log line, so erring towards a late report is harmless.
    static constexpr int kBackendReadyTimeoutMs = 30000;

    void OnBackendWatchdog(wxTimerEvent &)
    {
        if (GetNativeBackend())
            return;
        // Log only. A dialog here would fire on a merely slow machine, and the
        // synchronous Create() failure path already covers the deterministic case.
        BOOST_LOG_TRIVIAL(error)
            << GetName() << " [WebView] WebView2 backend still unavailable after "
            << (kBackendReadyTimeoutMs / 1000) << "s; this view will stay blank."
            << " Suspect the WebView2 runtime or the WebView2Cache user data dir"
            << " (permissions, disk space, corrupted profile).";
    }

    struct ProcessFailedInfo
    {
        COREWEBVIEW2_PROCESS_FAILED_KIND kind =
            COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
        COREWEBVIEW2_PROCESS_FAILED_REASON reason =
            COREWEBVIEW2_PROCESS_FAILED_REASON_UNEXPECTED;
        int      exit_code   = 0;
        int      frame_count = 0;
        wxString url;
        wxString first_frame_name;
        wxString first_frame_url;
    };

    static void ReadFailedFrames(ICoreWebView2ProcessFailedEventArgs2 *args, ProcessFailedInfo &info)
    {
        if (info.kind != COREWEBVIEW2_PROCESS_FAILED_KIND_FRAME_RENDER_PROCESS_EXITED)
            return;

        Microsoft::WRL::ComPtr<ICoreWebView2FrameInfoCollection> frames;
        Microsoft::WRL::ComPtr<ICoreWebView2FrameInfoCollectionIterator> iterator;
        if (FAILED(args->get_FrameInfosForFailedProcess(&frames)) || !frames ||
            FAILED(frames->GetIterator(&iterator)) || !iterator)
            return;

        BOOL has_current = FALSE;
        iterator->get_HasCurrent(&has_current);
        while (has_current) {
            Microsoft::WRL::ComPtr<ICoreWebView2FrameInfo> frame;
            if (SUCCEEDED(iterator->GetCurrent(&frame)) && frame) {
                ++info.frame_count;
                if (info.frame_count == 1) {
                    LPWSTR name = nullptr;
                    LPWSTR source = nullptr;
                    if (SUCCEEDED(frame->get_Name(&name)) && name) {
                        info.first_frame_name = name;
                        CoTaskMemFree(name);
                    }
                    if (SUCCEEDED(frame->get_Source(&source)) && source) {
                        info.first_frame_url = source;
                        CoTaskMemFree(source);
                    }
                }
            }

            BOOL has_next = FALSE;
            if (FAILED(iterator->MoveNext(&has_next)))
                break;
            has_current = has_next;
        }
    }

    ProcessFailedInfo ReadProcessFailedInfo(ICoreWebView2 *sender,
                                            ICoreWebView2ProcessFailedEventArgs *args) const
    {
        ProcessFailedInfo info;
        args->get_ProcessFailedKind(&info.kind);

        Microsoft::WRL::ComPtr<ICoreWebView2ProcessFailedEventArgs2> args2;
        if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(&args2))) && args2) {
            args2->get_Reason(&info.reason);
            args2->get_ExitCode(&info.exit_code);
            ReadFailedFrames(args2.Get(), info);
        }

        if (sender) {
            LPWSTR source = nullptr;
            if (SUCCEEDED(sender->get_Source(&source)) && source) {
                info.url = source;
                CoTaskMemFree(source);
            }
        }
        if (info.url.empty())
            info.url = GetCurrentURL();
        return info;
    }

    static Slic3r::GUI::WebViewWatcher::Fault ClassifyProcessFailure(
        COREWEBVIEW2_PROCESS_FAILED_KIND kind)
    {
        switch (kind) {
        case COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED:
            return Slic3r::GUI::WebViewWatcher::Fault::BrowserProcessGone;
        case COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED:
            return Slic3r::GUI::WebViewWatcher::Fault::RenderProcessGone;
        case COREWEBVIEW2_PROCESS_FAILED_KIND_FRAME_RENDER_PROCESS_EXITED:
            return Slic3r::GUI::WebViewWatcher::Fault::FrameRenderProcessGone;
        default:
            return Slic3r::GUI::WebViewWatcher::Fault::ProcessUnresponsive;
        }
    }

    HRESULT OnProcessFailed(ICoreWebView2 *sender, ICoreWebView2ProcessFailedEventArgs *args)
    {
        if (!args)
            return S_OK;

        const ProcessFailedInfo info = ReadProcessFailedInfo(sender, args);
        const auto fault = ClassifyProcessFailure(info.kind);

        Slic3r::GUI::WebViewWatcher::Decision          decision;
        Slic3r::GUI::WebViewWatcher::FaultLogDecision log_decision;
        if (Slic3r::GUI::WebViewWatcher *watcher = webview_watcher(this)) {
            decision = watcher->Decide(fault);
            log_decision = watcher->DecideFaultLog(fault, static_cast<int>(info.kind));
        }

        Slic3r::GUI::WebViewTraceLogger::Fields fields;
        fields.Add("kind", process_failed_kind_str(info.kind))
            .Add("reason", process_failed_reason_str(info.reason))
            .Add("exit", info.exit_code)
            .Add("url", Slic3r::GUI::WebViewTraceLogger::SanitizeUrl(info.url));
        if (info.frame_count > 0) {
            fields.Add("frame_count", info.frame_count)
                .Add("frame_name", Slic3r::GUI::WebViewTraceLogger::SanitizeText(info.first_frame_name, 256))
                .Add("frame_url", Slic3r::GUI::WebViewTraceLogger::SanitizeUrl(info.first_frame_url));
        }
        if (decision.delay_ms > 0)
            fields.Add("delay_ms", decision.delay_ms);
        if (log_decision.suppressed > 0)
            fields.Add("suppressed", log_decision.suppressed);

        if (log_decision.emit) {
            Slic3r::GUI::WebViewTraceLogger::Emit(
                Slic3r::GUI::WebViewTraceLogger::Stage::L3_PROCESS, GetName(), "process_failed", fields);
        }

        if (decision.action != Slic3r::GUI::WebViewWatcher::Action::None) {
            // Owner-managed (DeviceHost): the owning host recreates/reloads via the
            // recovery event.
            wxWebView *self = this;
            Slic3r::GUI::wxGetApp().CallAfter([self, decision]() {
                if (Slic3r::GUI::wxGetApp().is_closing() || !webview_alive(self))
                    return;
                if (Slic3r::GUI::WebViewWatcher *watcher = webview_watcher(self))
                    watcher->ScheduleRecovery(decision);
            });
        } else if (Slic3r::GUI::WebViewWatcher *self_watcher = webview_watcher(this);
                   self_watcher &&
                   self_watcher->Mode() == Slic3r::GUI::WebViewProtectionMode::DiagnosticsOnly &&
                   (fault == Slic3r::GUI::WebViewWatcher::Fault::RenderProcessGone ||
                    fault == Slic3r::GUI::WebViewWatcher::Fault::FrameRenderProcessGone)) {
            // No owner-side recovery consumer (home, makerworld, login, ...). A dead
            // render process can be revived by re-navigating in the base class, so the
            // view auto-rebuilds without any WebViewPanel change. A dead browser
            // process needs the owner to recreate the control and stays log-only here.
            SelfRecoverRenderer(info.url);
        }
        return S_OK;
    }

    void EnsureProcessFailedSubscribed()
    {
        if (m_processFailedSubscribed)
            return;

        ICoreWebView2 *webView2 = (ICoreWebView2 *) GetNativeBackend();
        if (!webView2)
            return;

        // Process failures must remain observable in release builds.
        using Microsoft::WRL::Callback;
        HRESULT hr = webView2->add_ProcessFailed(
            Callback<ICoreWebView2ProcessFailedEventHandler>(
                [this](ICoreWebView2 *sender, ICoreWebView2ProcessFailedEventArgs *args) {
                    return OnProcessFailed(sender, args);
                })
                .Get(),
            &m_processFailedToken);

        if (SUCCEEDED(hr))
            m_processFailedSubscribed = true;
        else
            Slic3r::GUI::WebViewTraceLogger::Emit(
                Slic3r::GUI::WebViewTraceLogger::Stage::L0_BACKEND, GetName(),
                "process_failed_subscription_failed",
                Slic3r::GUI::WebViewTraceLogger::Fields().Add(
                    "hr", wxString::Format("0x%08X", static_cast<unsigned>(hr))),
                Slic3r::GUI::WebViewTraceLogger::Severity::Warning);
    }

    void UnsubscribeProcessFailed()
    {
        if (!m_processFailedSubscribed)
            return;
        ICoreWebView2 *webView2 = (ICoreWebView2 *) GetNativeBackend();
        if (webView2)
            webView2->remove_ProcessFailed(m_processFailedToken);
        m_processFailedSubscribed = false;
    }

    enum class ContextMenuMode
    {
        Pending,  // backend not ready yet; keep default menus on so the first page can raise the event
        Live,     // ContextMenuRequested subscribed; the preference is read on every right click
        Fallback, // runtime lacks ICoreWebView2_11; settings only, applied from the next navigation
    };

    void EnsureContextMenuSubscribed()
    {
        if (m_contextMenuMode != ContextMenuMode::Pending)
            return;

        ICoreWebView2 *webView2 = (ICoreWebView2 *) GetNativeBackend();
        if (!webView2)
            return;

        HRESULT hr = E_NOINTERFACE;
        Microsoft::WRL::ComPtr<ICoreWebView2_11> webView2_11;
        if (SUCCEEDED(webView2->QueryInterface(IID_PPV_ARGS(&webView2_11))) && webView2_11) {
            using Microsoft::WRL::Callback;
            hr = webView2_11->add_ContextMenuRequested(
                Callback<ICoreWebView2ContextMenuRequestedEventHandler>(
                    [this](ICoreWebView2 *sender, ICoreWebView2ContextMenuRequestedEventArgs *args) {
                        return OnContextMenuRequested(sender, args);
                    })
                    .Get(),
                &m_contextMenuToken);
        }

        if (SUCCEEDED(hr)) {
            m_contextMenuMode = ContextMenuMode::Live;
            return;
        }

        // Old runtime: degrade to the plain setting, i.e. the pre-runtime-toggle behaviour.
        m_contextMenuMode = ContextMenuMode::Fallback;
        EnableContextMenu(devtools_enabled_from_config());
        Slic3r::GUI::WebViewTraceLogger::Emit(
            Slic3r::GUI::WebViewTraceLogger::Stage::L0_BACKEND, GetName(),
            "context_menu_subscription_failed",
            Slic3r::GUI::WebViewTraceLogger::Fields().Add(
                "hr", wxString::Format("0x%08X", static_cast<unsigned>(hr))),
            Slic3r::GUI::WebViewTraceLogger::Severity::Warning);
    }

    void UnsubscribeContextMenu()
    {
        if (m_inspectItem) {
            m_inspectItem->remove_CustomItemSelected(m_inspectSelectedToken);
            m_inspectItem.Reset();
        }
        m_inspectSeparator.Reset();

        if (m_contextMenuMode != ContextMenuMode::Live)
            return;
        Microsoft::WRL::ComPtr<ICoreWebView2_11> webView2_11;
        ICoreWebView2 *webView2 = (ICoreWebView2 *) GetNativeBackend();
        if (webView2 && SUCCEEDED(webView2->QueryInterface(IID_PPV_ARGS(&webView2_11))) && webView2_11)
            webView2_11->remove_ContextMenuRequested(m_contextMenuToken);
        m_contextMenuMode = ContextMenuMode::Pending;
    }

    HRESULT OnContextMenuRequested(ICoreWebView2 *, ICoreWebView2ContextMenuRequestedEventArgs *args)
    {
        if (!args)
            return S_OK;

        if (!devtools_enabled_from_config()) {
            // Same effect as AreDefaultContextMenusEnabled = FALSE, but read live.
            args->put_Handled(TRUE);
            return S_OK;
        }

        Microsoft::WRL::ComPtr<ICoreWebView2ContextMenuItemCollection> items;
        if (FAILED(args->get_MenuItems(&items)) || !items)
            return S_OK;

        // The page was navigated while DevTools were already on, so the built-in
        // "Inspect" entry is there and works; nothing to add.
        UINT32 count = 0;
        items->get_Count(&count);
        for (UINT32 i = 0; i < count; ++i) {
            Microsoft::WRL::ComPtr<ICoreWebView2ContextMenuItem> item;
            if (FAILED(items->GetValueAtIndex(i, &item)) || !item)
                continue;
            LPWSTR name = nullptr;
            if (SUCCEEDED(item->get_Name(&name)) && name) {
                const bool is_inspect = wcscmp(name, L"inspectElement") == 0;
                CoTaskMemFree(name);
                if (is_inspect)
                    return S_OK;
            }
        }

        // DevTools were off when this page was navigated, so the snapshot hides the
        // built-in entry. Add our own: OpenDevToolsWindow() is a host call, and
        // AreDevToolsEnabled only governs the user's context menu / shortcut entry points.
        if (!EnsureInspectItem())
            return S_OK;
        items->InsertValueAtIndex(count, m_inspectSeparator.Get());
        items->InsertValueAtIndex(count + 1, m_inspectItem.Get());
        return S_OK;
    }

    // Context menu items are environment objects and can be reused across menus, so
    // they are created once per view.
    bool EnsureInspectItem()
    {
        if (m_inspectItem)
            return true;

        ICoreWebView2 *webView2 = (ICoreWebView2 *) GetNativeBackend();
        if (!webView2)
            return false;

        Microsoft::WRL::ComPtr<ICoreWebView2_2> webView2_2;
        Microsoft::WRL::ComPtr<ICoreWebView2Environment> env;
        Microsoft::WRL::ComPtr<ICoreWebView2Environment9> env9;
        HRESULT hr = webView2->QueryInterface(IID_PPV_ARGS(&webView2_2));
        if (SUCCEEDED(hr))
            hr = webView2_2->get_Environment(&env);
        if (SUCCEEDED(hr))
            hr = env->QueryInterface(IID_PPV_ARGS(&env9));

        Microsoft::WRL::ComPtr<ICoreWebView2ContextMenuItem> separator;
        Microsoft::WRL::ComPtr<ICoreWebView2ContextMenuItem> inspect;
        if (SUCCEEDED(hr))
            hr = env9->CreateContextMenuItem(L"", nullptr, COREWEBVIEW2_CONTEXT_MENU_ITEM_KIND_SEPARATOR, &separator);
        if (SUCCEEDED(hr))
            hr = env9->CreateContextMenuItem(L"Inspect", nullptr,
                                             COREWEBVIEW2_CONTEXT_MENU_ITEM_KIND_COMMAND, &inspect);
        if (SUCCEEDED(hr)) {
            using Microsoft::WRL::Callback;
            hr = inspect->add_CustomItemSelected(
                Callback<ICoreWebView2CustomItemSelectedEventHandler>(
                    [this](ICoreWebView2ContextMenuItem *, IUnknown *) {
                        OnInspectSelected();
                        return S_OK;
                    })
                    .Get(),
                &m_inspectSelectedToken);
        }

        if (FAILED(hr)) {
            BOOST_LOG_TRIVIAL(warning) << GetName() << " [WebView] cannot create the Inspect context menu item, hr="
                                       << wxString::Format("0x%08X", static_cast<unsigned>(hr));
            return false;
        }
        m_inspectSeparator = separator;
        m_inspectItem      = inspect;
        return true;
    }

    void OnInspectSelected()
    {
        wxWebView *self = this;
        // Raised from inside the WebView2 menu handling; open DevTools afterwards.
        Slic3r::GUI::wxGetApp().CallAfter([self]() {
            if (Slic3r::GUI::wxGetApp().is_closing() || !webview_alive(self))
                return;
            ICoreWebView2 *webView2 = (ICoreWebView2 *) self->GetNativeBackend();
            if (!webView2)
                return;
            const HRESULT hr = webView2->OpenDevToolsWindow();
            if (FAILED(hr))
                BOOST_LOG_TRIVIAL(warning) << self->GetName() << " [WebView] OpenDevToolsWindow failed, hr="
                                           << wxString::Format("0x%08X", static_cast<unsigned>(hr));
            else
                BOOST_LOG_TRIVIAL(info) << self->GetName() << " [WebView] DevTools opened from context menu";
        });
    }

    // Bounded within a window so a renderer that keeps dying can't spin forever;
    // matches DeviceWebHost's 60s retry budget.
    bool AllowSelfReload()
    {
        const int64_t now = webview_steady_now_ms();
        while (!m_selfReloads.empty() && now - m_selfReloads.front() >= kSelfReloadWindowMs)
            m_selfReloads.pop_front();
        if (static_cast<int>(m_selfReloads.size()) >= kMaxSelfReloads)
            return false;
        m_selfReloads.push_back(now);
        return true;
    }

    // A dead render process leaves this control and the browser process alive, so
    // re-navigating restores the page without the owning panel's help. Used for
    // views with no owner-side recovery (DiagnosticsOnly): home, makerworld, ...
    void SelfRecoverRenderer(const wxString &url)
    {
        if (!AllowSelfReload()) {
            Slic3r::GUI::WebViewTraceLogger::Emit(
                Slic3r::GUI::WebViewTraceLogger::Stage::L3_PROCESS, GetName(),
                "self_recover_exhausted", {}, Slic3r::GUI::WebViewTraceLogger::Severity::Error);
            return;
        }
        wxWebView *self = this;
        // Navigating inside the ProcessFailed callback re-enters the backend; defer it.
        Slic3r::GUI::wxGetApp().CallAfter([self, url]() {
            if (Slic3r::GUI::wxGetApp().is_closing() || !webview_alive(self))
                return;
            if (url.empty() || url == "about:blank")
                self->Reload();          // no meaningful target; harmless fallback
            else
                self->LoadURL(url);      // Reload() is a no-op after a crash, so re-navigate
        });
    }

    wxString pendingUserAgent;
    COREWEBVIEW2_PREFERRED_COLOR_SCHEME pendingColorScheme = COREWEBVIEW2_PREFERRED_COLOR_SCHEME_AUTO;
    EventRegistrationToken m_processFailedToken{};
    bool m_processFailedSubscribed{false};
    ContextMenuMode m_contextMenuMode{ContextMenuMode::Pending};
    EventRegistrationToken m_contextMenuToken{};
    Microsoft::WRL::ComPtr<ICoreWebView2ContextMenuItem> m_inspectSeparator;
    Microsoft::WRL::ComPtr<ICoreWebView2ContextMenuItem> m_inspectItem;
    EventRegistrationToken m_inspectSelectedToken{};
    wxTimer m_backendWatchdog;

    std::deque<int64_t>      m_selfReloads;
    static constexpr int     kMaxSelfReloads     = 2;
    static constexpr int64_t kSelfReloadWindowMs = 60000;
};

#elif defined __WXOSX__

class WebViewWebKit : public wxWebViewWebKit
{
    ~WebViewWebKit() override
    {
        RemoveScriptMessageHandler("wx");
    }

    // Register the handler without a blocking wait. RunScriptSync waits in
    // a loop for evaluateJavaScript. The loop blocks the main thread when
    // the WebContent process is slow, and the app hangs (seen in Print
    // plate -> ShowModal). Async injection still registers the handler and
    // the alias for all new pages.
    bool AddScriptMessageHandler(const wxString& name) override
    {
        return wxWebViewWebKit::AddScriptMessageHandler(name, /*runScriptSync=*/false);
    }
};

#endif

class FakeWebView : public wxWebView
{
public:
    // The webview API stays a no-op, but the object still has to behave like a real
    // child window: callers add it to sizers, resize it and show it. Without an
    // actual control behind it every layout call would run on a null HWND.
    bool CreatePlaceholder(wxWindow *parent)
    {
        return wxControl::Create(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    }

private:
    virtual bool Create(wxWindow* parent, wxWindowID id, const wxString& url, const wxPoint& pos, const wxSize& size, long style, const wxString& name) override { return false; }
    virtual wxString GetCurrentTitle() const override { return wxString(); }
    virtual wxString GetCurrentURL() const override { return wxString(); }
    virtual bool IsBusy() const override { return false; }
    virtual bool IsEditable() const override { return false; }
    virtual void LoadURL(const wxString& url) override { }
    virtual void Print() override { }
    virtual void RegisterHandler(wxSharedPtr<wxWebViewHandler> handler) override { }
    virtual void Reload(wxWebViewReloadFlags flags = wxWEBVIEW_RELOAD_DEFAULT) override { }
    virtual bool RunScript(const wxString& javascript, wxString* output = NULL) const override { return false; }
    virtual void SetEditable(bool enable = true) override { }
    virtual void Stop() override { }
    virtual bool CanGoBack() const override { return false; }
    virtual bool CanGoForward() const override { return false; }
    virtual void GoBack() override { }
    virtual void GoForward() override { }
    virtual void ClearHistory() override { }
    virtual void EnableHistory(bool enable = true) override { }
    virtual wxVector<wxSharedPtr<wxWebViewHistoryItem>> GetBackwardHistory() override { return {}; }
    virtual wxVector<wxSharedPtr<wxWebViewHistoryItem>> GetForwardHistory() override { return {}; }
    virtual void LoadHistoryItem(wxSharedPtr<wxWebViewHistoryItem> item) override { }
    virtual bool CanSetZoomType(wxWebViewZoomType type) const override { return false; }
    virtual float GetZoomFactor() const override { return 0.0f; }
    virtual wxWebViewZoomType GetZoomType() const override { return wxWebViewZoomType(); }
    virtual void SetZoomFactor(float zoom) override { }
    virtual void SetZoomType(wxWebViewZoomType zoomType) override { }
    virtual bool CanUndo() const override { return false; }
    virtual bool CanRedo() const override { return false; }
    virtual void Undo() override { }
    virtual void Redo() override { }
    virtual void* GetNativeBackend() const override { return nullptr; }
    virtual void DoSetPage(const wxString& html, const wxString& baseUrl) override { }
};

wxDEFINE_EVENT(EVT_WEBVIEW_RECREATED, wxCommandEvent);

static std::vector<wxWebView*> g_webviews;
static std::vector<wxWebView*> g_delay_webviews;

class WebViewRef : public wxObjectRefData
{
public:
    WebViewRef(wxWebView *webView, Slic3r::GUI::WebViewProtectionMode mode,
               std::optional<Slic3r::GUI::WebViewWatcher::Fault> creation_fault)
        : m_webView(webView)
        , m_watcher(new Slic3r::GUI::WebViewWatcher(webView, mode))
        , m_creation_fault(creation_fault)
    {}
    ~WebViewRef() {
        auto iter = std::find(g_webviews.begin(), g_webviews.end(), m_webView);
        assert(iter != g_webviews.end());
        if (iter != g_webviews.end())
            g_webviews.erase(iter);
        // Also drop it from the delayed list so a pending flush of g_delay_webviews
        // never calls AddScriptMessageHandler() on an already-destroyed view.
        // See bambulab/BambuStudio #11004 and #10968.
        auto diter = std::find(g_delay_webviews.begin(), g_delay_webviews.end(), m_webView);
        if (diter != g_delay_webviews.end())
            g_delay_webviews.erase(diter);
    }
    wxWebView *m_webView;
    // Owned here so a pending recovery can never outlive its webview.
    std::unique_ptr<Slic3r::GUI::WebViewWatcher> m_watcher;
    std::optional<Slic3r::GUI::WebViewWatcher::Fault> m_creation_fault;
};

static Slic3r::GUI::WebViewWatcher *webview_watcher(wxWebView *webView)
{
    // Callers can hand us a webview that was already destroyed
    if (webView == nullptr || !webview_alive(webView))
        return nullptr;
    auto *ref = static_cast<WebViewRef *>(webView->GetRefData());
    return ref ? ref->m_watcher.get() : nullptr;
}

static bool webview_alive(wxWebView *webView)
{
    return std::find(g_webviews.begin(), g_webviews.end(), webView) != g_webviews.end();
}

static void log_webview(Slic3r::GUI::WebViewTraceLogger::Stage stage, const wxString &view,
                        const char *event, const Slic3r::GUI::WebViewTraceLogger::Fields &fields = {},
                        Slic3r::GUI::WebViewTraceLogger::Severity severity =
                            Slic3r::GUI::WebViewTraceLogger::Severity::Auto)
{
    Slic3r::GUI::WebViewTraceLogger::Emit(stage, view, event, fields, severity);
}

// Every embedded page (home, device, wizard, login, ...) is built through
// CreateWebView, so a backend that fails to come up turns all of them into blank
// panels at once. Say so once, instead of leaving the user with white areas and
// nothing in the UI explaining them.
static void notify_webview_backend_unavailable()
{
    static bool s_notified = false;
    if (s_notified)
        return;
    s_notified = true;

    Slic3r::GUI::wxGetApp().CallAfter([]() {
        auto &app = Slic3r::GUI::wxGetApp();
        if (app.is_closing())
            return;
#ifdef __WIN32__
        const wxString message = _L("Failed to start the embedded browser. Pages such as the home page, the device "
                                    "page and the login window will stay blank.\n\n"
                                    "Please install or repair the Microsoft Edge WebView2 Runtime, then restart "
                                    "Bambu Studio.");
#else
        const wxString message = _L("Failed to start the embedded browser. Pages such as the home page, the device "
                                    "page and the login window will stay blank.");
#endif
        Slic3r::GUI::MessageDialog dlg(nullptr, message, _L("Embedded Browser Unavailable"), wxOK | wxICON_ERROR);
        dlg.ShowModal();
    });
}

// An inert view for when the native control could not be created, so callers keep a
// valid pointer whose every call is a no-op. Without this they would go on driving a
// half-constructed control with a null backend.
static wxWebView *make_fake_webview(wxWindow *parent, const wxString &name)
{
    notify_webview_backend_unavailable();

    auto *webView = new FakeWebView;
    // Losing this silently would put us back to the HWND-less window the placeholder
    // exists to avoid, and the resulting layout damage looks nothing like its cause.
    if (!webView->CreatePlaceholder(parent))
        log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L0_BACKEND, name,
                    "placeholder_create_failed", {},
                    Slic3r::GUI::WebViewTraceLogger::Severity::Error);
    webView->SetBackgroundColour(StateColor::darkModeColorFor(*wxWHITE));
    return webView;
}

#define BAMBU_LOCK_FILE_NAME "bambu_lockfile"
wxString WebView::BuildEdgeUserDataPath()
{
#ifdef __WIN32__
    static wxString data_dir;
    if (!data_dir.empty()) { return data_dir; }

    data_dir = wxStandardPaths::Get().GetUserLocalDataDir();
    data_dir.append("\\WebView2Cache\\");

    // find a path
    for (int bambu_id = 0; bambu_id < std::numeric_limits<int>::max(); bambu_id++) {
        wxString bambu_dir = data_dir + wxString::Format("%d", bambu_id);
        if (!wxDir::Exists(bambu_dir) && !wxDir::Make(bambu_dir, 511, wxPATH_MKDIR_FULL)) { break; } /*maybe don't have access rights to create dir, break*/

        wxString bambu_lock_file = bambu_dir + "\\" BAMBU_LOCK_FILE_NAME;

        static wxFile lockFile;
        if (lockFile.Exists(bambu_lock_file)) { DeleteFileW(bambu_lock_file.wc_str()); }/*try delete previous file so that we could lock it by wxFile::write_excl*/

        wxLogNull suppress_log;
        if (lockFile.Open(bambu_lock_file, wxFile::write_excl)) {
            data_dir = bambu_dir;
            break;
        }

        if (!lockFile.Exists(bambu_lock_file)) { break; } /*maybe don't have access rights to create file, break*/
    }

    return data_dir;

#else
    return wxEmptyString;
#endif
}

void on_webview_evt(wxWebView *webview)
{
    webview->Bind(wxEVT_WEBVIEW_NAVIGATING, [webview](wxWebViewEvent &e) {
        if (e.GetURL() == "about:blank") {
            e.Skip();
            return;
        }
        if (Slic3r::GUI::WebViewWatcher *watcher = webview_watcher(webview))
            watcher->RecordNavigationStart();
        log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L2_NAVIGATION, webview->GetName(), "navigation_start",
            Slic3r::GUI::WebViewTraceLogger::Fields()
                .Add("url", Slic3r::GUI::WebViewTraceLogger::SanitizeUrl(e.GetURL())));
        e.Skip();
    });

    webview->Bind(wxEVT_WEBVIEW_LOADED, [webview](wxWebViewEvent &e) {
        if (e.GetURL() == "about:blank") {
            e.Skip();
            return;
        }
        Slic3r::GUI::WebViewTraceLogger::Fields fields;
        fields.Add("url", Slic3r::GUI::WebViewTraceLogger::SanitizeUrl(e.GetURL()));
        if (Slic3r::GUI::WebViewWatcher *watcher = webview_watcher(webview)) {
            if (const auto duration_ms = watcher->ConsumeNavigationDurationMs())
                fields.Add("duration_ms", static_cast<long long>(*duration_ms));
        }
        log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L2_NAVIGATION, webview->GetName(), "loaded", fields);
        e.Skip();
    });

    webview->Bind(wxEVT_WEBVIEW_ERROR, [webview](wxWebViewEvent &e) {
        const int  code    = static_cast<int>(e.GetInt());
        const bool offline = code == wxWEBVIEW_NAV_ERR_CONNECTION;
        Slic3r::GUI::WebViewTraceLogger::Fields fields;
        fields.Add("url", Slic3r::GUI::WebViewTraceLogger::SanitizeUrl(e.GetURL()))
            .Add("code", code)
            .Add("description", Slic3r::GUI::WebViewTraceLogger::SanitizeText(e.GetString(), 512));

        // Errors may be sub-resource failures, so keep main-frame navigation timing untouched.
        log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L2_NAVIGATION, webview->GetName(),
            "navigation_error", fields,
            offline ? Slic3r::GUI::WebViewTraceLogger::Severity::Warning
                    : Slic3r::GUI::WebViewTraceLogger::Severity::Error);
        e.Skip();
    });

}

#ifdef __WXOSX__
namespace {
// Studio pages served from the local bundle (file://, wxfs://, memory://).
// PrinterWebView / DeviceWebHost create the view with an empty url and load a
// local file later, so match them by name as well.
bool IsStudioLocalWebPage(const wxString &url, const wxString &name)
{
    wxString u = url;
    u.MakeLower();
    if (u.StartsWith("file:") || u.StartsWith("wxfs:") || u.StartsWith("memory:"))
        return true;
    return url.empty() && name == "DeivcePage";
}
} // namespace
#endif

static bool devtools_enabled_from_config()
{
    auto *cfg = Slic3r::GUI::wxGetApp().app_config;
    return cfg && cfg->get("enable_webview_devtools") == "true";
}

// Shared by CreateWebView() and ApplyDevToolsSetting() so a view created later
// and a view already on screen always end up in the same state.
static void apply_devtools(wxWebView *webView, bool enable)
{
    if (webView == nullptr)
        return;
#ifdef __WIN32__
    // WebView2 only reads these settings at the next navigation; see WebViewEdge::ApplyDevTools.
    if (auto *edge = dynamic_cast<WebViewEdge *>(webView)) {
        edge->ApplyDevTools(enable);
        return;
    }
#endif
    // Base wxWebView implements both as no-ops, so a FakeWebView (backend
    // unavailable) is safe to pass in here.
    webView->EnableContextMenu(enable);
    webView->EnableAccessToDevTools(enable);
#ifdef __WXMAC__
    // EnableAccessToDevTools only flips the legacy developerExtrasEnabled preference,
    // and it writes it to WKWebView.configuration, which is a copy - so on macOS that
    // call never reaches the live view at all. Since macOS 13.3 / Safari 16.4 the real
    // switch is setInspectable:, a live property on the view, which is also what makes
    // this togglable without a restart.
    if (WKWebView *wkWebView = (WKWebView *) webView->GetNativeBackend())
        Slic3r::GUI::WKWebView_setInspectable(wkWebView, enable);
#endif
}

wxWebView *WebView::CreateWebView(wxWindow *parent, wxString const &url, wxString const &name,
                                 Slic3r::GUI::WebViewProtectionMode mode)
{
    std::optional<Slic3r::GUI::WebViewWatcher::Fault> creation_fault;
#if wxUSE_WEBVIEW_EDGE
    // Honours $executable_path/edge_fixed first, then falls back to pinning
    // whichever runtime this process already uses.
    ensure_edge_runtime_pinned(name);

    if(!wxWebView::IsBackendAvailable(wxWebViewBackendEdge)) {
        creation_fault = Slic3r::GUI::WebViewWatcher::Fault::BackendUnavailable;
        log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L0_BACKEND, name, "backend_unavailable",
                    Slic3r::GUI::WebViewTraceLogger::Fields().Add("backend", "edge"));
    }
#endif
    auto url2  = url;
#ifdef __WIN32__
    url2.Replace("\\", "/");
#endif
    if (!url2.empty()) { url2 = wxURI(url2).BuildURI(); }
    //BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << url2.ToUTF8();

    // Without this the page renders blank and the log says nothing about why.
    wxString missing_path;
    if (local_target_missing(url2, missing_path)) {
        if (!creation_fault)
            creation_fault = Slic3r::GUI::WebViewWatcher::Fault::ResourceMissing;
        log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L1_RESOURCE, name, "local_target_missing",
                    Slic3r::GUI::WebViewTraceLogger::Fields().Add(
                        "path", Slic3r::GUI::WebViewTraceLogger::SanitizeText(missing_path)));
    }

#ifdef __WIN32__
    enable_default_webview2_cdp_for_internal_builds();

    WebViewEdge* edgeView = new WebViewEdge;
    wxWebView*   webView  = edgeView;
    const wxString user_data_path = BuildEdgeUserDataPath();
    if (!user_data_path_usable(user_data_path)) {
        if (!creation_fault)
            creation_fault = Slic3r::GUI::WebViewWatcher::Fault::UserDataPathUnusable;
        log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L1_RESOURCE, name, "user_data_path_unusable",
                    Slic3r::GUI::WebViewTraceLogger::Fields().Add(
                        "path", Slic3r::GUI::WebViewTraceLogger::SanitizeText(user_data_path)));
    }
    webView->SetUserDataPathOption(user_data_path);
#elif defined(__WXOSX__)
    wxWebView *webView = new WebViewWebKit;
    // Local Studio pages need no persistent WebKit storage, so keep them off
    // the default data store, which a second Studio instance cannot open.
    // Must run before Create(): the data store is fixed at configuration time.
    if (IsStudioLocalWebPage(url2, name))
        webView->SetNonPersistentWebsiteDataStore(true);
#else
    auto webView = wxWebView::New();
#endif
    const bool has_backend_attempt = webView != nullptr;
    if (webView) {
        on_webview_evt(webView);

        webView->SetBackgroundColour(StateColor::darkModeColorFor(*wxWHITE));

        wxString language_code = Slic3r::GUI::wxGetApp().current_language_code().BeforeFirst('_');
        language_code          = language_code.ToStdString();
#ifdef __WIN32__
        webView->SetUserAgent(wxString::Format("Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
                                               "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/107.0.0.0 Safari/537.36 Edg/%s BBL-Slicer/v%s (%s) BBL-Language/%s",
                                               kEdgeUserAgentFallbackVersion, SLIC3R_VERSION,
                                               Slic3r::GUI::wxGetApp().dark_mode() ? "dark" : "light", language_code.mb_str()));
        if (!webView->Create(parent, wxID_ANY, url2, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)) {
            creation_fault = Slic3r::GUI::WebViewWatcher::Fault::BackendUnavailable;
            log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L0_BACKEND, name, "create_failed");
            delete webView;
            edgeView = nullptr;
            webView  = make_fake_webview(parent, name);
        } else {
            // Create() only reports what it could detect synchronously; the watchdog
            // covers the asynchronous backend that never arrives.
            edgeView->StartBackendWatchdog();
        }
        // We register the wxfs:// protocol for testing purposes
        webView->RegisterHandler(wxSharedPtr<wxWebViewHandler>(new wxWebViewArchiveHandler("bbl")));
        // And the memory: file system
        webView->RegisterHandler(wxSharedPtr<wxWebViewHandler>(new wxWebViewFSHandler("memory")));
#else
#if defined __linux__
        g_once(&register_handler_once, register_webview_handler, webView);
#else
        // With WKWebView handlers need to be registered before creation
        webView->RegisterHandler(wxSharedPtr<wxWebViewHandler>(new wxWebViewArchiveHandler("wxfs")));
        // And the memory: file system
        webView->RegisterHandler(wxSharedPtr<wxWebViewHandler>(new wxWebViewFSHandler("memory")));
#endif
        if (!webView->Create(parent, wxID_ANY, url2, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)) {
            creation_fault = Slic3r::GUI::WebViewWatcher::Fault::BackendUnavailable;
            log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L0_BACKEND, name, "create_failed");
            delete webView;
            webView = make_fake_webview(parent, name);
        }
        webView->SetUserAgent(wxString::Format("Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) BBL-Slicer/v%s (%s) BBL-Language/%s",
                                               SLIC3R_VERSION, Slic3r::GUI::wxGetApp().dark_mode() ? "dark" : "light", language_code.mb_str()));
#endif
#ifdef __WXMAC__
        WKWebView * wkWebView = (WKWebView *) webView->GetNativeBackend();
        Slic3r::GUI::WKWebView_setTransparentBackground(wkWebView);
#endif
    } else {
        // FakeWebView leaves the user with a blank area, so log it as an error.
        creation_fault = Slic3r::GUI::WebViewWatcher::Fault::BackendUnavailable;
        log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L0_BACKEND, name,
                    "create_failed_fake_webview");
        webView = make_fake_webview(parent, name);
    }
    // Must run after Create(), which resets the window name. The name is
    // what identifies the page in the health logs, so set it on all
    // platforms, not only on Windows.
    if (!name.empty())
        webView->SetName(name);
    if (has_backend_attempt) {
        auto addScriptMessageHandler = [] (wxWebView *webView) {
            Slic3r::GUI::wxGetApp().set_adding_script_handler(true);

#ifdef __WXOSX__
            // On some macOS systems, calling AddScriptMessageHandler triggers an internal synchronous operation that freezes the GUI and prevents the application from returning to the main event loop.
            if (!webView->AddScriptMessageHandler("wx", false))
                log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L0_BACKEND, webView->GetName(),
                            "script_message_handler_failed", {},
                            Slic3r::GUI::WebViewTraceLogger::Severity::Warning);
#else
            if (!webView->AddScriptMessageHandler("wx"))
                log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L0_BACKEND, webView->GetName(),
                            "script_message_handler_failed", {},
                            Slic3r::GUI::WebViewTraceLogger::Severity::Warning);
#endif

            Slic3r::GUI::wxGetApp().set_adding_script_handler(false);
        };
#ifndef __WIN32__
        webView->CallAfter([webView, addScriptMessageHandler] {
            // This async callback may fire after webView has already been destroyed,
            // which would call AddScriptMessageHandler() on a dangling pointer
            // (use-after-free -> pointer-authentication crash on Apple Silicon, or a
            // long hang during startup on macOS 26.5+). g_webviews lists every live
            // view, so bail out if this one is already gone.
            // See bambulab/BambuStudio #11004 and #10968.
            if (std::find(g_webviews.begin(), g_webviews.end(), webView) == g_webviews.end())
                return;
#endif
            if (Slic3r::GUI::wxGetApp().is_adding_script_handler()) {
                g_delay_webviews.push_back(webView);
            } else {
                addScriptMessageHandler(webView);
                // AddScriptMessageHandler pumps a nested event loop (RunScriptSync ->
                // wxYieldFor). While the adding-flag is set, other webviews' deferred
                // CallAfter lambdas dispatched by that nested loop take the guarded
                // branch above and queue themselves here, so drain them now. Any webview
                // torn down while queued (e.g. a language-switch GUI rebuild) is skipped:
                // ~WebViewRef removes it from g_webviews, so the find() below filters it
                // out instead of dereferencing freed memory.
                while (!g_delay_webviews.empty()) {
                    auto wv = g_delay_webviews.front();
                    g_delay_webviews.erase(g_delay_webviews.begin());
                    if (std::find(g_webviews.begin(), g_webviews.end(), wv) == g_webviews.end()) continue;
                    addScriptMessageHandler(wv);
                }
            }
#ifndef __WIN32__
        });
#endif
        apply_devtools(webView, devtools_enabled_from_config());
    }
    webView->SetRefData(new WebViewRef(webView, mode, creation_fault));
    g_webviews.push_back(webView);
    return webView;
}

std::optional<Slic3r::GUI::WebViewWatcher::Fault> WebView::CreationFault(wxWebView *webView)
{
    if (!webView)
        return std::nullopt;
    auto *ref = static_cast<WebViewRef *>(webView->GetRefData());
    return ref ? ref->m_creation_fault : std::nullopt;
}

bool WebView::ValidateLocalTarget(wxWebView *webView, const wxString &url)
{
    wxString encoded_url = url;
#ifdef __WIN32__
    encoded_url.Replace("\\", "/");
#endif
    if (!encoded_url.empty())
        encoded_url = wxURI(encoded_url).BuildURI();

    wxString missing_path;
    if (!local_target_missing(encoded_url, missing_path))
        return true;
    log_webview(
        Slic3r::GUI::WebViewTraceLogger::Stage::L1_RESOURCE,
        webView ? webView->GetName() : wxString(), "local_target_missing",
        Slic3r::GUI::WebViewTraceLogger::Fields().Add(
            "path", Slic3r::GUI::WebViewTraceLogger::SanitizeText(missing_path)));
    return false;
}

void WebView::LoadUrl(wxWebView * webView, wxString const &url)
{
    auto url2  = url;
#ifdef __WIN32__
    url2.Replace("\\", "/");
#endif
    if (!url2.empty()) { url2 = wxURI(url2).BuildURI(); }
    //BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << url2.ToUTF8();
    webView->LoadURL(url2);
}

bool WebView::RunScript(wxWebView *webView, wxString const &javascript, bool force_execute)
{
    if (Slic3r::GUI::wxGetApp().app_config->get("internal_developer_mode") == "true"
            && javascript.find("studio_userlogin") == wxString::npos)
        wxLogMessage("Running JavaScript:\n%s\n", javascript);

    if (webView == nullptr)
        return false;

#ifdef __WXMAC__
    // Skip JS evaluation on hidden webviews on macOS. Several panels keep a
    // pool of wxWebView instances that are Hide()'d and swapped in on demand
    // (see WebViewPanel::SetWebviewShow). Pushing JS into a hidden view
    // still wakes the WebContent process via WKWebView evaluateJavaScript
    // (runJavaScriptInFrameInScriptWorld cancels ProcessThrottler
    // suspension) while the events delivered to its NSView are silently
    // dropped because it is setHidden:YES. After sleep/wake this has been
    // observed to produce a minutes-long "frozen input" state for the user
    // -- the window has focus but the hit-test view is hidden.
    //
    // Return true (not false) because "view is hidden, skipped" is not an
    // error from the caller's perspective: the wxWebView's wxEVT_SHOW
    // handler in WebViewDialog re-pushes the relevant state when a hidden
    // panel becomes visible. Returning false would conflate this benign
    // skip with a real wkWebView/ICoreWebView2 failure and trigger the
    // error-log paths in callers like wgtFilaManagerPanel::SendMsg. Same
    // truthy contract as the macOS evaluateJavaScript path further down.
    //
    // Known follow-up: the timer-driven JS pushes that fire on a hidden
    // home tab (e.g. m_LoginUpdateTimer's user-print-task refresh in
    // WebViewPanel::OnFreshLoginStatus) drop on the floor without an
    // explicit replay-on-show hook. The home page already lazy-initializes
    // most state on tab activation, so this is mostly cosmetic, but a
    // future commit could add the same m_has_pending_* defer/replay
    // pattern used by SendDesignStaffpick at WebViewDialog.cpp:763.

    // 这边隐藏态直接拦截js消息引入了多个业务问题，先注释掉，等0908beta发版之后再考虑pr优化
    // if (!force_execute && !webView->IsShownOnScreen()) return true;
#endif // __WXMAC__

    try {
#ifdef __WIN32__
        ICoreWebView2 *   webView2 = (ICoreWebView2 *) webView->GetNativeBackend();
        if (webView2 == nullptr)
            return false;
        return webView2->ExecuteScript(javascript, NULL) == 0;
#elif defined __WXMAC__
        WKWebView * wkWebView = (WKWebView *) webView->GetNativeBackend();
        Slic3r::GUI::WKWebView_evaluateJavaScript(wkWebView, javascript, nullptr);
        return true;
#else
        WebKitWebView *wkWebView = (WebKitWebView *) webView->GetNativeBackend();
#if defined(BBL_WEBKITGTK_4_1)
        webkit_web_view_evaluate_javascript(
            wkWebView, javascript.utf8_str(), -1, NULL, NULL, NULL,
            [](GObject *wkWebView, GAsyncResult *res, void *) {
                GError *error = NULL;
                JSCValue *result = webkit_web_view_evaluate_javascript_finish((WebKitWebView*)wkWebView, res, &error);
                if (!result) {
                    if (error) g_error_free(error);
                } else {
                    g_object_unref(result);
                }
        }, NULL);
#else
        webkit_web_view_run_javascript(
            wkWebView, javascript.utf8_str(), NULL,
            [](GObject *wkWebView, GAsyncResult *res, void *) {
                GError * error = NULL;
                auto result = webkit_web_view_run_javascript_finish((WebKitWebView*)wkWebView, res, &error);
                if (!result)
                    g_error_free (error);
                else
                    webkit_javascript_result_unref (result);
        }, NULL);
#endif
        return true;
#endif
    } catch (std::exception &/*e*/) {
        BOOST_LOG_TRIVIAL(warning) << Slic3r::current_exception_message();
        return false;
    }
}

// Single source of truth for "the active webview backend is CEF/libcef".
// libcef is built and shipped cross-platform, so when it is enabled BOTH the
// Windows (WebView2) and macOS (WebKit) cookie paths must be bypassed in favour
// of the CEF path below. Map this to the real build flag once libcef lands
// (e.g. wxUSE_WEBVIEW_CHROMIUM or a dedicated define).
#ifndef BBL_WEBVIEW_USE_CEF
#  if defined(wxUSE_WEBVIEW_CHROMIUM) && wxUSE_WEBVIEW_CHROMIUM
#    define BBL_WEBVIEW_USE_CEF 1
#  else
#    define BBL_WEBVIEW_USE_CEF 0
#  endif
#endif

void WebView::ClearBambulabTokenCookies()
{
    // Dispatch on the active webview backend, not the platform: the cookie store
    // is owned by the backend (WebView2 / WebKit / CEF), so a future backend
    // switch must land in the matching branch instead of mis-casting the native
    // pointer returned by GetNativeBackend().
#if BBL_WEBVIEW_USE_CEF
    // CEF/Chromium backend (Windows + macOS): cookies live in Chromium's network
    // context, reachable via CefCookieManager::GetGlobalManager()->
    // VisitAllCookies(visitor); the visitor sets its deleteCookie out-param for
    // name=="token" on domains that contain "bambulab". Wire this up once the
    // libcef headers are part of the build.
    BOOST_LOG_TRIVIAL(warning)
        << "WebView: ClearBambulabTokenCookies not yet implemented for the Chromium/CEF backend";
#elif defined(__WIN32__) && wxUSE_WEBVIEW_EDGE
    using Microsoft::WRL::ComPtr;
    using Microsoft::WRL::Callback;

    // Every WebView created via CreateWebView shares one WebView2 profile/cookie
    // store, so clearing through any live backend covers all of them.
    ICoreWebView2 *backend = nullptr;
    for (wxWebView *webView : g_webviews) {
        if (webView && (backend = static_cast<ICoreWebView2 *>(webView->GetNativeBackend())))
            break;
    }
    if (!backend) {
        BOOST_LOG_TRIVIAL(warning) << "WebView: ClearBambulabTokenCookies skipped, no WebView2 backend ready";
        return;
    }

    ComPtr<ICoreWebView2_2> webView2_2;
    if (FAILED(backend->QueryInterface(IID_PPV_ARGS(&webView2_2))) || !webView2_2) {
        BOOST_LOG_TRIVIAL(warning) << "WebView: ClearBambulabTokenCookies failed to get ICoreWebView2_2";
        return;
    }

    ComPtr<ICoreWebView2CookieManager> cookieManager;
    if (FAILED(webView2_2->get_CookieManager(&cookieManager)) || !cookieManager)
        return;

    // nullptr uri => enumerate all cookies; capturing cookieManager keeps it alive
    // until the async handler runs. WRL handles the handler's lifetime/refcount.
    cookieManager->GetCookies(
        nullptr,
        Callback<ICoreWebView2GetCookiesCompletedHandler>(
            [cookieManager](HRESULT result, ICoreWebView2CookieList *list) -> HRESULT {
                if (FAILED(result) || !list)
                    return S_OK;
                UINT count = 0;
                list->get_Count(&count);
                for (UINT i = 0; i < count; ++i) {
                    ComPtr<ICoreWebView2Cookie> cookie;
                    if (FAILED(list->GetValueAtIndex(i, &cookie)) || !cookie)
                        continue;
                    LPWSTR name = nullptr, domain = nullptr;
                    cookie->get_Name(&name);
                    cookie->get_Domain(&domain);
                    if (name && wcscmp(name, kLogoutCookieName) == 0 && domain_matches_bambulab(domain)) {
                        cookieManager->DeleteCookie(cookie.Get());
                        BOOST_LOG_TRIVIAL(info) << "WebView: cleared bambulab token cookie";
                    }
                    CoTaskMemFree(name);
                    CoTaskMemFree(domain);
                }
                return S_OK;
            })
            .Get());
#elif defined(__WXOSX__)
    // Native WebKit backend only. Under a macOS CEF build this branch is skipped
    // because BBL_WEBVIEW_USE_CEF wins above; WKWebsiteDataStore does not own the
    // CEF cookie store, so it must not run there.
    // wxWebView WebKit uses the default WKWebsiteDataStore; cookies are process-wide.
    Slic3r::GUI::WKWebView_clearBambulabTokenCookies();
    BOOST_LOG_TRIVIAL(info) << "WebView: requested bambulab token cookie cleanup (WebKit)";
#else
    BOOST_LOG_TRIVIAL(warning)
        << "WebView: ClearBambulabTokenCookies has no implementation for the active webview backend";
#endif
}

void WebView::StartReadyWatchdog(wxWebView *webView)
{
    if (Slic3r::GUI::WebViewWatcher *watcher = webview_watcher(webView))
        watcher->StartReadyWatchdog();
}

void WebView::CancelReadyWatchdog(wxWebView *webView)
{
    if (Slic3r::GUI::WebViewWatcher *watcher = webview_watcher(webView))
        watcher->CancelReadyWatchdog();
}

void WebView::CancelRecovery(wxWebView *webView)
{
    if (Slic3r::GUI::WebViewWatcher *watcher = webview_watcher(webView))
        watcher->CancelRecovery();
}

bool WebView::NotifyReady(wxWebView *webView)
{
    Slic3r::GUI::WebViewWatcher *watcher = webview_watcher(webView);
    if (watcher == nullptr)
        return false;

    const auto duration_ms = watcher->MarkReady();
    if (!duration_ms)
        return false;

    log_webview(Slic3r::GUI::WebViewTraceLogger::Stage::L4_READY, webView->GetName(), "ready",
                Slic3r::GUI::WebViewTraceLogger::Fields().Add(
                    "duration_ms", static_cast<long long>(*duration_ms)));
    return true;
}

void WebView::SetReadyWatchdogPaused(wxWebView *webView, bool paused)
{
    if (Slic3r::GUI::WebViewWatcher *watcher = webview_watcher(webView))
        watcher->SetReadyWatchdogPaused(paused);
}

void WebView::RecreateAll()
{
    auto dark = Slic3r::GUI::wxGetApp().dark_mode();
    wxString language_code = Slic3r::GUI::wxGetApp().current_language_code().BeforeFirst('_');
    language_code          = language_code.ToStdString();
    for (auto webView : g_webviews) {
        webView->SetUserAgent(wxString::Format("Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) BBL-Slicer/v%s (%s) BBL-Language/%s",
                                               SLIC3R_VERSION, dark ? "dark" : "light", language_code.mb_str()));
        webView->Reload();
    }
}

void WebView::ApplyDevToolsSetting()
{
    // Every embedded page is created once and lives until the process exits, so
    // without this the preference would only reach views created afterwards -
    // which in practice meant "restart Studio".
    const bool enable = devtools_enabled_from_config();
    for (wxWebView *webView : g_webviews)
        apply_devtools(webView, enable);
    BOOST_LOG_TRIVIAL(info) << "WebView: devtools " << (enable ? "enabled" : "disabled")
                            << " at runtime for " << g_webviews.size() << " views";
}
