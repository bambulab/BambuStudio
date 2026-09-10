#include "WebViewDialog.hpp"
#include "WebViewSecurity.hpp"

#include "I18N.hpp"
#include "slic3r/GUI/wxExtensions.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "libslic3r/PerfTrace.hpp"
#include "libslic3r_version.h"
#include "../Utils/Http.hpp"

#include <regex>
#include <utility>
#include <algorithm>

#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/chrono.hpp>
#include <boost/beast/core/detail/base64.hpp>
#include <boost/algorithm/string.hpp>

#include <wx/sizer.h>
#include <wx/toolbar.h>
#include <wx/textdlg.h>
#include <wx/url.h>

#include <slic3r/GUI/Widgets/WebView.hpp>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "libslic3r/Log.hpp"

namespace pt = boost::property_tree;

namespace Slic3r {
namespace GUI {
    wxDECLARE_EVENT(EVT_RESPONSE_MESSAGE, wxCommandEvent);

    wxDEFINE_EVENT(EVT_RESPONSE_MESSAGE, wxCommandEvent);

    #define LOGIN_INFO_UPDATE_TIMER_ID 10002

    // Poll interval for the login/print-task refresh. Only runs while the panel
    // is on screen; see the wxEVT_SHOW handler in the constructor.
    static constexpr int LOGIN_INFO_UPDATE_INTERVAL_MS = 2000;

    namespace {
    bool IsBlankWebUrl(const wxString &url)
    {
        if (url.IsEmpty())
            return true;
        wxString lower = url.Lower();
        return lower.StartsWith("about:blank");
    }

    std::string GetSafeWebUrlForLog(const wxString &url)
    {
        std::string safe_url = url.ToUTF8().data();
        const size_t sensitive_part = safe_url.find_first_of("?#");
        if (sensitive_part != std::string::npos)
            safe_url.erase(sensitive_part);
        return safe_url.empty() ? "<empty>" : safe_url;
    }

    bool IsMakerWorldSignInUrl(const wxString &url)
    {
        return url.Contains("/api/sign-in/ticket");
    }

    bool IsMakerWorldAuthenticationPage(const wxString &url)
    {
        const wxString lower = url.Lower();
        return lower.Contains("/login") || lower.Contains("/sign-in") || lower.Contains("/agree-terms");
    }
    }

    BEGIN_EVENT_TABLE(WebViewPanel, wxPanel)
    EVT_TIMER(LOGIN_INFO_UPDATE_TIMER_ID, WebViewPanel::OnFreshLoginStatus)
    END_EVENT_TABLE()


WebViewPanel::WebViewPanel(wxWindow *parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize)
 {
     PERF_TRACE("Creating WebViewPanel");

     m_Region      = wxGetApp().app_config->get_country_code();
     m_loginstatus = -1;

     // Connect the webview events
     Bind(wxEVT_WEBVIEW_NAVIGATING, &WebViewPanel::OnNavigationRequest, this);
     Bind(wxEVT_WEBVIEW_NAVIGATED, &WebViewPanel::OnNavigationComplete, this);
     Bind(wxEVT_WEBVIEW_LOADED, &WebViewPanel::OnDocumentLoaded, this);
     Bind(wxEVT_WEBVIEW_TITLE_CHANGED, &WebViewPanel::OnTitleChanged, this);
     Bind(wxEVT_WEBVIEW_ERROR, &WebViewPanel::OnError, this);
     Bind(wxEVT_WEBVIEW_NEWWINDOW, &WebViewPanel::OnNewWindow, this);
     Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &WebViewPanel::OnScriptMessage, this);
     Bind(EVT_RESPONSE_MESSAGE, &WebViewPanel::OnScriptResponseMessage, this);

     wxString UrlLeft  = wxString::Format("file://%s/web/homepage3/left.html", from_u8(resources_dir()));
     wxString UrlRight = wxString::Format("file://%s/web/homepage3/home.html", from_u8(resources_dir()));
     wxString UrlWiki  = wxString::Format("file://%s/web/homepage3/wiki.html", from_u8(resources_dir()));
     wxString wiki_region_param;
    if (!m_Region.empty())
        wiki_region_param = wxString::Format("region=%s", from_u8(m_Region));
    if (!wiki_region_param.empty())
        UrlWiki = wxString::Format("file://%s/web/homepage3/wiki.html?%s", from_u8(resources_dir()), wiki_region_param);

     wxString strlang = GetStudioLanguage();
    if (strlang != "")
    {
        UrlLeft = wxString::Format("file://%s/web/homepage3/left.html?lang=%s", from_u8(resources_dir()), strlang);
         UrlRight = wxString::Format("file://%s/web/homepage3/home.html?lang=%s", from_u8(resources_dir()), strlang);
         if (!wiki_region_param.empty())
             UrlWiki = wxString::Format("file://%s/web/homepage3/wiki.html?lang=%s&%s", from_u8(resources_dir()), strlang, wiki_region_param);
         else
             UrlWiki = wxString::Format("file://%s/web/homepage3/wiki.html?lang=%s", from_u8(resources_dir()), strlang);
     }

    topsizer = new wxBoxSizer(wxVERTICAL);

#if !BBL_RELEASE_TO_PUBLIC
    // Create the button
    bSizer_toolbar = new wxBoxSizer(wxHORIZONTAL);

    m_button_back = new wxButton(this, wxID_ANY, wxT("Back"), wxDefaultPosition, wxDefaultSize, 0);
    m_button_back->Enable(false);
    bSizer_toolbar->Add(m_button_back, 0, wxALL, 5);

    m_button_forward = new wxButton(this, wxID_ANY, wxT("Forward"), wxDefaultPosition, wxDefaultSize, 0);
    m_button_forward->Enable(false);
    bSizer_toolbar->Add(m_button_forward, 0, wxALL, 5);

    m_button_stop = new wxButton(this, wxID_ANY, wxT("Stop"), wxDefaultPosition, wxDefaultSize, 0);

    bSizer_toolbar->Add(m_button_stop, 0, wxALL, 5);

    m_button_reload = new wxButton(this, wxID_ANY, wxT("Reload"), wxDefaultPosition, wxDefaultSize, 0);
    bSizer_toolbar->Add(m_button_reload, 0, wxALL, 5);

    m_url = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
    bSizer_toolbar->Add(m_url, 1, wxALL | wxEXPAND, 5);

    m_button_tools = new wxButton(this, wxID_ANY, wxT("Tools"), wxDefaultPosition, wxDefaultSize, 0);
    bSizer_toolbar->Add(m_button_tools, 0, wxALL, 5);

    topsizer->Add(bSizer_toolbar, 0, wxEXPAND, 0);
    bSizer_toolbar->Show(false);

    // Create panel for find toolbar.
    wxPanel* panel = new wxPanel(this);
    topsizer->Add(panel, wxSizerFlags().Expand());

    // Create sizer for panel.
    wxBoxSizer* panel_sizer = new wxBoxSizer(wxVERTICAL);
    panel->SetSizer(panel_sizer);
#endif //BBL_RELEASE_TO_PUBLIC
    // Create the info panel
    m_info = new wxInfoBar(this);
    topsizer->Add(m_info, wxSizerFlags().Expand());

    // Online container (toolbar + MakerWorld/MakerLab webviews)
    m_online_container       = new wxPanel(this);
    m_online_container_sizer = new wxBoxSizer(wxVERTICAL);
    m_online_container->SetSizer(m_online_container_sizer);
    m_online_container->Hide();

    m_online_toolbar_panel = new wxPanel(m_online_container);
    wxColour toolbar_bg = StateColor::darkModeColorFor(*wxWHITE);
    m_online_toolbar_panel->SetBackgroundColour(toolbar_bg);
    m_online_container->SetBackgroundColour(m_online_toolbar_panel->GetBackgroundColour());
    m_online_toolbar_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_online_toolbar_panel->SetSizer(m_online_toolbar_sizer);

    // Icon color: map dark icons based on the StateColor mapping
    std::string icon_color = StateColor::darkModeColorFor(wxColour("#262E30")).GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
    auto make_online_toolbar_button = [this, &toolbar_bg, &icon_color](const std::string &icon, const wxString &tooltip) {
        wxBitmap bitmap = create_scaled_bitmap(icon, this, m_online_toolbar_icon_px, false, icon_color);
        auto *btn       = new wxBitmapButton(m_online_toolbar_panel, wxID_ANY, bitmap, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
        btn->SetToolTip(tooltip);
        btn->SetBackgroundColour(toolbar_bg);
        btn->SetBitmapDisabled(create_scaled_bitmap(icon, this, m_online_toolbar_icon_px, false, StateColor::darkModeColorFor(wxColour("#c0babaff")).GetAsString(wxC2S_HTML_SYNTAX).ToStdString()));
        btn->SetMinSize(wxSize(FromDIP(28), FromDIP(28)));
        return btn;
    };

    wxBoxSizer *left_group  = new wxBoxSizer(wxHORIZONTAL);
    wxBoxSizer *right_group = new wxBoxSizer(wxHORIZONTAL);
    m_online_back_btn    = make_online_toolbar_button("mall_control_back", _CTX(L_CONTEXT("Back", "WebView"), "WebView"));
    m_online_refresh_btn = make_online_toolbar_button("mall_control_refresh", _L("Refresh"));
    left_group->Add(m_online_back_btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
    left_group->Add(m_online_refresh_btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));

    m_online_open_browser_btn = make_online_toolbar_button("open_in_browser", _L("Open in browser"));
    right_group->Add(m_online_open_browser_btn, 0, wxALIGN_CENTER_VERTICAL);

    m_online_toolbar_sizer->Add(left_group, 0, wxALIGN_CENTER_VERTICAL);
    m_online_toolbar_sizer->AddStretchSpacer(1);
    m_online_toolbar_sizer->Add(right_group, 0, wxALIGN_CENTER_VERTICAL | wxALIGN_RIGHT);

    m_online_back_btn->Enable(false);
    m_online_refresh_btn->Enable(false);
    m_online_open_browser_btn->Enable(false);

    m_online_toolbar_panel->Hide();
    int toolbar_top_padding = FromDIP(8);
    m_online_container_sizer->Add(m_online_toolbar_panel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP | wxBOTTOM, toolbar_top_padding);

    //Create Webview Panel
    m_home_web = new wxBoxSizer(wxHORIZONTAL);

    // LeftMenu webview
    m_leftfirst   = false;
    m_browserLeft = WebView::CreateWebView(this, UrlLeft, "LeftMenu");
    if (m_browserLeft == nullptr) {
        wxLogError("Could not init m_browser");
        return;
    }
    m_browserLeft->SetSize(wxSize(FromDIP(224), -1));
    m_browserLeft->SetMinSize(wxSize(FromDIP(224), -1));
    m_browserLeft->SetMaxSize(wxSize(FromDIP(224), -1));

    // Create the webview
    m_browser = WebView::CreateWebView(this, UrlRight, "Home");
    if (m_browser == nullptr) {
        wxLogError("Could not init m_browser");
        return;
    }

    // Makerworld webview
    m_browserMW = WebView::CreateWebView(m_online_container, "about:blank", "Makerworld");
    if (m_browserMW == nullptr) {
        wxLogError("Could not init  m_browserMW");
        return;
    }
    m_browserMW->Hide();
    SetMakerworldModelID("");
    m_onlinefirst    = false;

    // MakerLab webview
    m_browserML = WebView::CreateWebView(m_online_container, "about:blank", "MakerLab");
    if (m_browserML == nullptr) {
        wxLogError("Could not init  m_browserML");
        return;
    }
    m_browserML->Hide();
    SetMakerlabUrl("");
    m_MakerLabFirst = false;

    // PrintHistory webview
    m_browserPH = WebView::CreateWebView(this, "about:blank", "PrintHistory");
    if (m_browserPH == nullptr) {
        wxLogError("Could not init  m_browserPH");
        return;
    }
    m_browserPH->Hide();
    SetPrintHistoryTaskID(0);
    m_printhistoryfirst = false;

    // Wiki webview
    m_browserWiki = WebView::CreateWebView(this, UrlWiki, "Wiki");
    if (m_browserWiki == nullptr) {
        wxLogError("Could not init  m_browserWiki");
        return;
    }
    m_browserWiki->Hide();
    m_WikiFirst = false;

    // Position
    m_home_web->Add(m_browserLeft, 0, wxEXPAND | wxALL, 0);
    m_home_web->Add(m_browser, 1, wxEXPAND | wxALL, 0);
    m_online_container_sizer->Add(m_browserMW, 1, wxEXPAND | wxALL, 0);
    m_online_container_sizer->Add(m_browserML, 1, wxEXPAND | wxALL, 0);
    m_home_web->Add(m_online_container, 1, wxEXPAND | wxALL, 0);
    m_home_web->Add(m_browserPH, 1, wxEXPAND | wxALL, 0);
    m_home_web->Add(m_browserWiki, 1, wxEXPAND | wxALL, 0);

    topsizer->Add(m_home_web,1, wxEXPAND | wxALL, 0);

    SetSizer(topsizer);
    Layout();

    // Create the Tools menu
    m_tools_menu = new wxMenu();
    wxMenuItem* viewSource = m_tools_menu->Append(wxID_ANY, _L("View Source"));
    wxMenuItem* viewText = m_tools_menu->Append(wxID_ANY, _L("View Text"));
    m_tools_menu->AppendSeparator();
    m_tools_handle_navigation = m_tools_menu->AppendCheckItem(wxID_ANY, _L("Handle Navigation"));
    m_tools_handle_new_window = m_tools_menu->AppendCheckItem(wxID_ANY, _L("Handle New Windows"));
    m_tools_menu->AppendSeparator();

    //Create an editing menu
    wxMenu* editmenu = new wxMenu();
    m_edit_cut = editmenu->Append(wxID_ANY, _L("Cut"));
    m_edit_copy = editmenu->Append(wxID_ANY, _L("Copy"));
    m_edit_paste = editmenu->Append(wxID_ANY, _L("Paste"));
    editmenu->AppendSeparator();
    m_edit_undo = editmenu->Append(wxID_ANY, _L("Undo"));
    m_edit_redo = editmenu->Append(wxID_ANY, _L("Redo"));
    editmenu->AppendSeparator();
    m_edit_mode = editmenu->AppendCheckItem(wxID_ANY, _L("Edit Mode"));
    m_tools_menu->AppendSubMenu(editmenu, "Edit");

    wxMenu* script_menu = new wxMenu;
    m_script_string = script_menu->Append(wxID_ANY, "Return String");
    m_script_integer = script_menu->Append(wxID_ANY, "Return integer");
    m_script_double = script_menu->Append(wxID_ANY, "Return double");
    m_script_bool = script_menu->Append(wxID_ANY, "Return bool");
    m_script_object = script_menu->Append(wxID_ANY, "Return JSON object");
    m_script_array = script_menu->Append(wxID_ANY, "Return array");
    m_script_dom = script_menu->Append(wxID_ANY, "Modify DOM");
    m_script_undefined = script_menu->Append(wxID_ANY, "Return undefined");
    m_script_null = script_menu->Append(wxID_ANY, "Return null");
    m_script_date = script_menu->Append(wxID_ANY, "Return Date");
    m_script_message = script_menu->Append(wxID_ANY, "Send script message");
    m_script_custom = script_menu->Append(wxID_ANY, "Custom script");
    m_tools_menu->AppendSubMenu(script_menu, _L("Run Script"));
    wxMenuItem* addUserScript = m_tools_menu->Append(wxID_ANY, _L("Add user script"));
    wxMenuItem* setCustomUserAgent = m_tools_menu->Append(wxID_ANY, _L("Set custom user agent"));

    //Selection menu
    wxMenu* selection = new wxMenu();
    m_selection_clear = selection->Append(wxID_ANY, _L("Clear Selection"));
    m_selection_delete = selection->Append(wxID_ANY, _L("Delete Selection"));
    wxMenuItem* selectall = selection->Append(wxID_ANY, _L("Select All"));

    editmenu->AppendSubMenu(selection, "Selection");

    wxMenuItem* loadscheme = m_tools_menu->Append(wxID_ANY, _L("Custom Scheme Example"));
    wxMenuItem* usememoryfs = m_tools_menu->Append(wxID_ANY, _L("Memory File System Example"));

    m_context_menu = m_tools_menu->AppendCheckItem(wxID_ANY, _L("Enable Context Menu"));
    m_dev_tools = m_tools_menu->AppendCheckItem(wxID_ANY, _L("Enable Dev Tools"));

    //By default we want to handle navigation and new windows
    m_tools_handle_navigation->Check();
    m_tools_handle_new_window->Check();

    //Zoom
    m_zoomFactor = 100;

    // Connect the button events
#if !BBL_RELEASE_TO_PUBLIC
    Bind(wxEVT_BUTTON, &WebViewPanel::OnBack, this, m_button_back->GetId());
    Bind(wxEVT_BUTTON, &WebViewPanel::OnForward, this, m_button_forward->GetId());
    Bind(wxEVT_BUTTON, &WebViewPanel::OnStop, this, m_button_stop->GetId());
    Bind(wxEVT_BUTTON, &WebViewPanel::OnReload, this, m_button_reload->GetId());
    Bind(wxEVT_BUTTON, &WebViewPanel::OnToolsClicked, this, m_button_tools->GetId());
    Bind(wxEVT_TEXT_ENTER, &WebViewPanel::OnUrl, this, m_url->GetId());

#endif //BBL_RELEASE_TO_PUBLIC
    Bind(wxEVT_BUTTON, &WebViewPanel::OnOnlineBack, this, m_online_back_btn->GetId());
    Bind(wxEVT_BUTTON, &WebViewPanel::OnOnlineReload, this, m_online_refresh_btn->GetId());
    Bind(wxEVT_BUTTON, &WebViewPanel::OnOpenInBrowser, this, m_online_open_browser_btn->GetId());

    // Connect the menu events
    Bind(wxEVT_MENU, &WebViewPanel::OnViewSourceRequest, this, viewSource->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnViewTextRequest, this, viewText->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnCut, this, m_edit_cut->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnCopy, this, m_edit_copy->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnPaste, this, m_edit_paste->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnUndo, this, m_edit_undo->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRedo, this, m_edit_redo->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnMode, this, m_edit_mode->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptString, this, m_script_string->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptInteger, this, m_script_integer->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptDouble, this, m_script_double->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptBool, this, m_script_bool->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptObject, this, m_script_object->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptArray, this, m_script_array->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptDOM, this, m_script_dom->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptUndefined, this, m_script_undefined->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptNull, this, m_script_null->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptDate, this, m_script_date->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptMessage, this, m_script_message->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnRunScriptCustom, this, m_script_custom->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnAddUserScript, this, addUserScript->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnSetCustomUserAgent, this, setCustomUserAgent->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnClearSelection, this, m_selection_clear->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnDeleteSelection, this, m_selection_delete->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnSelectAll, this, selectall->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnLoadScheme, this, loadscheme->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnUseMemoryFS, this, usememoryfs->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnEnableContextMenu, this, m_context_menu->GetId());
    Bind(wxEVT_MENU, &WebViewPanel::OnEnableDevTools, this, m_dev_tools->GetId());

    //Connect the idle events
    Bind(wxEVT_IDLE, &WebViewPanel::OnIdle, this);
    Bind(wxEVT_CLOSE_WINDOW, &WebViewPanel::OnClose, this);

    m_LoginUpdateTimer = nullptr;

    Bind(wxEVT_SHOW, [this](auto &e) {
        if (e.IsShown() && m_has_pending_staff_pick) {
            SendDesignStaffpick(true);
        }

        // Suspend the login/print-task poll while this panel is off screen.
        //
        // RefreshLoginStatus() pushes JS into m_browser / m_browserMW on every
        // tick (ShowUserPrintTask, and the Makerworld/Makerlab updates on a
        // status change) and additionally calls get_login_info(). On macOS each
        // evaluateJavaScript on a hidden WKWebView cancels that WebContent
        // process's ProcessThrottler suspension, so a 2 s poll against a panel
        // nobody is looking at keeps the WebContent, GPU and Networking helper
        // processes awake for the whole life of the application, with the
        // associated GPU priority churn. Nothing it computes is observable while
        // hidden, so there is no reason to run it.
        //
        // Refresh once immediately on becoming visible, otherwise the panel
        // could show login/task state up to one interval stale — previously the
        // poll had already run while hidden, so the state was warm on show.
        if (m_LoginUpdateTimer != nullptr) {
            if (e.IsShown()) {
                if (!m_LoginUpdateTimer->IsRunning())
                    m_LoginUpdateTimer->Start(LOGIN_INFO_UPDATE_INTERVAL_MS);
                RefreshLoginStatus();
            } else {
                m_LoginUpdateTimer->Stop();
            }
        }
    });
 }

WebViewPanel::~WebViewPanel()
{
    BOOST_LOG_TRIVIAL(trace) << "Start";
    SetEvtHandlerEnabled(false);

    delete m_tools_menu;

    if (m_LoginUpdateTimer != nullptr) {
        m_LoginUpdateTimer->Stop();
        delete m_LoginUpdateTimer;
        m_LoginUpdateTimer = NULL;
    }
    BOOST_LOG_TRIVIAL(trace) << "End";
}

void WebViewPanel::ResetWholePage()
{
    std::string tmp_Region = wxGetApp().app_config->get_country_code();
    if (tmp_Region == m_Region) return;

    m_Region = tmp_Region;

    //loginstatus
    m_loginstatus = -1;

    //left
    if (m_browserLeft != nullptr && m_leftfirst) m_browserLeft->Reload();

    //right
    json m_Res           = json::object();
    m_Res["command"]     = "homepage_rightarea_reset";
    m_Res["sequence_id"] = "10001";

    wxString strJS = wxString::Format("window.postMessage(%s)", m_Res.dump(-1, ' ', false, json::error_handler_t::ignore));
    RunScript(strJS);

    //online
    SetMakerworldModelID("");
    m_onlinefirst = false;
    m_online_type.Clear();

    //PrintHistory
    SetPrintHistoryTaskID(0);
    m_printhistoryfirst = false;

    //MakerLab
    m_MakerLabFirst = false;
    SetMakerlabUrl("");

    //Wiki
    m_WikiFirst = false;
    m_Wiki_LastUrl.Clear();

    // The left panel was reloaded above, which drops the online/makerlab menu
    // items back to their CSS-hidden default. Clear the retry state as well, or
    // the heartbeat would treat them as still loaded and never fetch them again.
    m_makerlab_loaded    = false;
    m_academy_loaded         = false;
    m_content_retry_last     = std::chrono::steady_clock::now();
    m_content_retry_interval = CONTENT_RETRY_INTERVAL_MIN;
}

wxString WebViewPanel::MakeDisconnectUrl(std::string MenuName)
{
    wxString UrlDisconnect = wxString::Format("file://%s/web/homepage3/disconnect.html?menu=%s", from_u8(resources_dir()), MenuName);
    wxString strlang       = GetStudioLanguage();
    if (strlang != "") { UrlDisconnect = wxString::Format("file://%s/web/homepage3/disconnect.html?menu=%s&lang=%s", from_u8(resources_dir()), MenuName, strlang); }

    return UrlDisconnect;
}

void WebViewPanel::load_url(wxString& url)
{
    this->Show();
    this->Raise();
    m_url->SetLabelText(url);

    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage(m_url->GetValue());
    m_browser->LoadURL(url);
    m_browser->SetFocus();
    UpdateState();
}

/**
    * Method that retrieves the current state from the web control and updates the GUI
    * the reflect this current state.
    */
void WebViewPanel::UpdateState()
{
#if !BBL_RELEASE_TO_PUBLIC
    if (m_browser == nullptr) return;

    if (m_browser->CanGoBack()) {
        m_button_back->Enable(true);
    }
    else {
        m_button_back->Enable(false);
    }
    if (m_browser->CanGoForward()) {
        m_button_forward->Enable(true);
    }
    else {
        m_button_forward->Enable(false);
    }
    if (m_browser->IsBusy())
    {
        m_button_stop->Enable(true);
    }
    else
    {
        m_button_stop->Enable(false);
    }

    //SetTitle(m_browser->GetCurrentTitle());
    m_url->SetValue(m_browser->GetCurrentURL());
#endif //BBL_RELEASE_TO_PUBLIC
}

void WebViewPanel::OnIdle(wxIdleEvent& WXUNUSED(evt))
{
#if !BBL_RELEASE_TO_PUBLIC
    if (m_browser == nullptr) return;

    if (m_browser->IsBusy())
    {
        wxSetCursor(wxCURSOR_ARROWWAIT);
        m_button_stop->Enable(true);
    }
    else
    {
        wxSetCursor(wxNullCursor);
        m_button_stop->Enable(false);
    }
#endif //BBL_RELEASE_TO_PUBLIC
}

/**
    * Callback invoked when user entered an URL and pressed enter
    */
void WebViewPanel::OnUrl(wxCommandEvent& WXUNUSED(evt))
{
    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage(m_url->GetValue());
    m_browser->LoadURL(m_url->GetValue());
    m_browser->SetFocus();
    UpdateState();
}

/**
    * Callback invoked when user pressed the "back" button
    */
void WebViewPanel::OnBack(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->GoBack();
    UpdateState();
}

/**
    * Callback invoked when user pressed the "forward" button
    */
void WebViewPanel::OnForward(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->GoForward();
    UpdateState();
}

/**
    * Callback invoked when user pressed the "stop" button
    */
void WebViewPanel::OnStop(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Stop();
    UpdateState();
}

/**
    * Callback invoked when user pressed the "reload" button
    */
void WebViewPanel::OnReload(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Reload();
    UpdateState();
}

void WebViewPanel::OnOnlineBack(wxCommandEvent& WXUNUSED(evt))
{
    wxWebView *target = nullptr;
    if (m_contentname == "online")
        target = m_browserMW;
    else if (m_contentname == "makerlab")
        target = m_browserML;

    if (!target) return;

    if (target->CanGoBack()) {
        m_isPerformingBack = true;
        target->GoBack();
    }
    UpdateOnlineToolbarState();
}

void WebViewPanel::OnOnlineReload(wxCommandEvent& WXUNUSED(evt))
{
    wxWebView *target = nullptr;
    if (m_contentname == "online")
        target = m_browserMW;
    else if (m_contentname == "makerlab")
        target = m_browserML;

    if (target)
        target->Reload();
    UpdateOnlineToolbarState();
}

void WebViewPanel::OnOpenInBrowser(wxCommandEvent& WXUNUSED(evt))
{
    wxWebView *target = nullptr;
    if (m_contentname == "online")
        target = m_browserMW;
    else if (m_contentname == "makerlab")
        target = m_browserML;

    if (!target) return;

    wxString current_url = target->GetCurrentURL();
    if (IsBlankWebUrl(current_url))
        return;

    wxLaunchDefaultBrowser(current_url);
    UpdateOnlineToolbarState();
}

void WebViewPanel::OnCut(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Cut();
}

void WebViewPanel::OnCopy(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Copy();
}

void WebViewPanel::OnPaste(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Paste();
}

void WebViewPanel::OnUndo(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Undo();
}

void WebViewPanel::OnRedo(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->Redo();
}

void WebViewPanel::OnMode(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->SetEditable(m_edit_mode->IsChecked());
}

void WebViewPanel::OnLoadScheme(wxCommandEvent& WXUNUSED(evt))
{
    wxPathList pathlist;
    pathlist.Add(".");
    pathlist.Add("..");
    pathlist.Add("../help");
    pathlist.Add("../../../samples/help");

    wxFileName helpfile(pathlist.FindValidPath("doc.zip"));
    helpfile.MakeAbsolute();
    wxString path = helpfile.GetFullPath();
    //Under MSW we need to flip the slashes
    path.Replace("\\", "/");
    path = "wxfs:///" + path + ";protocol=zip/doc.htm";
    m_browser->LoadURL(path);
}

void WebViewPanel::OnUseMemoryFS(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->LoadURL("memory:page1.htm");
}

void WebViewPanel::OnEnableContextMenu(wxCommandEvent& evt)
{
    m_browser->EnableContextMenu(evt.IsChecked());
}

void WebViewPanel::OnEnableDevTools(wxCommandEvent& evt)
{
    m_browser->EnableAccessToDevTools(evt.IsChecked());
}

void WebViewPanel::OnClose(wxCloseEvent& evt)
{
    this->Hide();
}

void WebViewPanel::OnFreshLoginStatus(wxTimerEvent &event)
{
    RefreshLoginStatus();
}

// Body of the former OnFreshLoginStatus, unchanged. Split out so the wxEVT_SHOW
// handler can refresh once on becoming visible without synthesising a
// wxTimerEvent; the timer event argument was never used.
void WebViewPanel::RefreshLoginStatus()
{
    //wxString mwnow = m_browserMW->GetCurrentURL();

    if (m_makerworld_sso_navigation_pending &&
        std::chrono::steady_clock::now() - m_makerworld_sso_navigation_started_at > std::chrono::seconds(15)) {
        BOOST_LOG_TRIVIAL(error) << "MakerWorld SSO: flow=" << m_makerworld_sso_flow_id
                                 << " sign-in navigation timed out";
        m_makerworld_sso_navigation_pending = false;
    }

    auto mainframe = Slic3r::GUI::wxGetApp().mainframe;
    if (mainframe && mainframe->m_webview == this)
        Slic3r::GUI::wxGetApp().get_login_info();

    std::string phShow = wxGetApp().app_config->get("app", "show_print_history");

    if (wxGetApp().is_user_login())
    {
        if (m_loginstatus != 1)
        {
            m_loginstatus = 1;

            if (m_onlinefirst)
            {
                UpdateMakerworldLoginStatus();
            }

            if (m_MakerLabFirst)
            {
                SetMakerlabUrl("");
                UpdateMakerlabStatus();
            }
        }

        if (m_TaskInfo == "" && m_browser && phShow != "false" && !IsMenuAccessDisabled("printhistory"))
        {
            SetPrintHistoryTaskID(0);
            ShowUserPrintTask(true);
        }
    } else {
        if (m_loginstatus != 0) {
            m_loginstatus = 0;

            if (m_onlinefirst)
                SetMakerworldPageLoginStatus(false);

            if (m_MakerLabFirst) {
                SetMakerlabUrl("");
                UpdateMakerlabStatus();
            }
        }

        if (m_TaskInfo != "" && m_browser) ShowUserPrintTask(false);
    }

    // Re-fetch the home-page content whose cloud request failed earlier, typically
    // because Studio was started with no network: without this the menus stay
    // hidden until the user happens to switch tabs (home.js OnBoardChange refetches
    // lazily) or, for the academy list, until a restart. Throttled with a
    // doubling interval so an offline session, or a server that keeps answering
    // with an error, does not fire requests and log lines on every 2s tick.
    auto now = std::chrono::steady_clock::now();
    if (now - m_content_retry_last >= m_content_retry_interval) {
        m_content_retry_last = now;
        bool retried = false;

        // staff_pick_switch off is a deliberate user choice, not a failure, so it
        // must not be retried back into view. Without model mall, or while access
        // is restricted, the success callback bails out before setting
        // m_online_type, so it would never stop.
        if (m_online_type.IsEmpty() && wxGetApp().has_model_mall() && !IsMenuAccessDisabled("online") &&
            wxGetApp().app_config->get("staff_pick_switch") == "true") {
            SendDesignStaffpick(true);
            retried = true;
        }

        if (!m_makerlab_loaded && !IsMenuAccessDisabled("makerlab")) {
            SendMakerlabList();
            retried = true;
        }

        // Nothing to push until the user has opened the wiki tab at least once;
        // before that m_browserWiki is still about:blank.
        if (m_WikiFirst && !m_academy_loaded) {
            get_academy_list();
            retried = true;
        }

        if (retried)
            m_content_retry_interval = std::min(m_content_retry_interval * 2, CONTENT_RETRY_INTERVAL_MAX);
    }
}

void WebViewPanel::SendRecentList(int images)
{
    boost::property_tree::wptree req;
    boost::property_tree::wptree data;
    wxGetApp().mainframe->get_recent_projects(data, images);
    req.put(L"sequence_id", "");
    req.put(L"command", L"get_recent_projects");
    req.put_child(L"response", data);
    std::wostringstream oss;
    pt::write_json(oss, req, false);
    RunScript(wxString::Format("window.postMessage(%s)", oss.str()));
}

void WebViewPanel::SendDesignStaffpick(bool on)
{
    if (on && IsMenuAccessDisabled("online")) {
        m_has_pending_staff_pick = false;
        return;
    }

    static long long StaffPickMs = 0;

    auto      now       = std::chrono::system_clock::now();
    long long TmpMs     = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    long long nInterval = TmpMs - StaffPickMs;
    if (nInterval < 500) return;
    StaffPickMs = TmpMs;

    BOOST_LOG_TRIVIAL(info) << "Begin SendDesignStaffpick: " << nInterval;

    try {
        if (on) {
            std::string sguide = wxGetApp().app_config->get("firstguide", "finish");
            if (sguide != "true") return;

            if (!IsShownOnScreen()) {
                m_has_pending_staff_pick = true;
                return;
            }

            //For U Pick
            NetworkAgent *agent = GUI::wxGetApp().getAgent();
            if (agent && agent->is_user_login()) {
                get_user_mw_4u_config([this](std::string body) {
                    if (body.empty() || body.front() != '{') {
                        BOOST_LOG_TRIVIAL(warning) << "get_mw_user_preference failed " + body;
                        return;
                    }
                    CallAfter([this, body] {
                        // Runs outside the try/catch below; an uncaught exception
                        // here reaches OnExceptionInMainLoop and terminates Studio.
                        int nRecommendStatus = 0;
                        try {
                            json jPrefer     = json::parse(body);
                            nRecommendStatus = jPrefer.value("recommendStatus", 0);
                        } catch (const std::exception &e) {
                            BOOST_LOG_TRIVIAL(warning) << "get_mw_user_preference parse failed: " << e.what();
                            return;
                        }

                        if (nRecommendStatus != 1 && nRecommendStatus != 3)
                        {
                            // Default : Staff Pick
                            get_design_staffpick(0, 10, [this](std::string body) {
                                if (body.empty() || body.front() != '{') {
                                    BOOST_LOG_TRIVIAL(warning) << "get_design_staffpick failed " + body;
                                    return;
                                }
                                CallAfter([this, body] {
                                    if (!wxGetApp().has_model_mall() || IsMenuAccessDisabled("online")) return;

                                    auto body2 = from_u8(body);
                                    body2.insert(1, "\"command\": \"modelmall_model_advise_get\", ");
                                    RunScript(wxString::Format("window.postMessage(%s)", body2));

                                    m_online_type = "browse";
                                    //Show Online Menu
                                    SetLeftMenuShow("online", 1);
                                });
                            });
                        } else {
                            //For U Pick
                                get_4u_staffpick(0, 10, [this](std::string body) {
                                if (body.empty() || body.front() != '{') {
                                    BOOST_LOG_TRIVIAL(warning) << "get_mw_user_4ulist failed " + body;
                                    return;
                                }
                                CallAfter([this, body] {
                                    if (!wxGetApp().has_model_mall() || IsMenuAccessDisabled("online")) return;

                                    auto body2 = from_u8(body);
                                    body2.insert(1, "\"command\": \"modelmall_model_customized_get\", ");
                                    RunScript(wxString::Format("window.postMessage(%s)", body2));

                                    m_online_type = "recommend";
                                    //Show Online Menu
                                    SetLeftMenuShow("online", 1);
                                });
                            });
                        }
                    });
                });

            }
            else
            {
                // Default : Staff Pick
                get_design_staffpick(0, 10, [this](std::string body) {
                    if (body.empty() || body.front() != '{') {
                        BOOST_LOG_TRIVIAL(warning) << "get_design_staffpick failed " + body;
                        return;
                    }
                    CallAfter([this, body] {
                        if (!wxGetApp().has_model_mall() || IsMenuAccessDisabled("online")) return;

                        auto body2 = from_u8(body);
                        body2.insert(1, "\"command\": \"modelmall_model_advise_get\", ");
                        RunScript(wxString::Format("window.postMessage(%s)", body2));

                        m_online_type = "browse";
                        //Show Online Menu
                        SetLeftMenuShow("online", 1);
                    });
                });
            }
        } else {
            std::string body2 = "{\"total\":0, \"hits\":[]}";
            body2.insert(1, "\"command\": \"modelmall_model_advise_get\", ");
            RunScript(wxString::Format("window.postMessage(%s)", body2));

            m_online_type = "";
            SetLeftMenuShow("online", 0);
        }
    } catch (nlohmann::detail::parse_error &err) {
        BOOST_LOG_TRIVIAL(error) << "parse got a nlohmann::detail::parse_error, reason = " << err.what();
        return;
    } catch (std::exception &e) {
        // wxMessageBox(e.what(), "", MB_OK);
        // wxLogMessage("GUIDE: LoadFamily Error: %s", e.what());
        BOOST_LOG_TRIVIAL(error) << "parse got exception: " << e.what();
        return;
    }

    m_has_pending_staff_pick = false;
}

void WebViewPanel::get_wiki_search_result(std::string keyword)
{
    if (keyword.empty()) {
        return;
    }

    std::string url = "https://wiki.bambulab.com/graphql";
    Slic3r::Http http = Slic3r::Http::post(url);

    auto esc = [](std::string s) {
        std::string o; o.reserve(s.size());
        for (char c : s) {
            switch (c) {
            case '\\': o += "\\\\"; break;
            case '\"': o += "\\\""; break;
            case '\n': o += "\\n";  break;
            case '\r': o += "\\r";  break;
            case '\t': o += "\\t";  break;
            default:   o += c;      break;
            }
        }
        return o;
    };

    std::string json_body = (boost::format(
    R"JSON({"operationName":null,"variables":{"query":"%1%"},"extensions":{},"query":"query ($query: String!) { pages { search(query: $query) { results { id title description path locale } totalHits } } }"})JSON"
) % esc(keyword)).str();

    http.header("Content-Type", "application/json");
    http.set_post_body(json_body);
    http.on_complete([this](std::string body, unsigned status) {
        CallAfter([this, body]() {
            json j = json::parse(body);
            if (j.contains("data")) {
                auto body2 = from_u8(body);
                body2.insert(1, "\"command\": \"search_wiki_get\", ");
                WebView::RunScript(m_browserWiki, wxString::Format("HandleStudio(%s)", body2));
                return;
            }
        });
    }).on_error([this](std::string body, std::string error, unsigned int status) {
            BOOST_LOG_TRIVIAL(error) << "get wiki search result error" << body;
    }).perform();
}

void WebViewPanel::get_academy_list()
{
    std::string query_params = "v1/hub-service/academy/client/course/categories/tree";
    std::string url = wxGetApp().get_http_url(wxGetApp().app_config->get_country_code(), query_params);
    Http http = Http::get(url);
    http.header("accept", "application/json")
        .on_complete([this](std::string body, unsigned status) {
            if (status != 200) {
                BOOST_LOG_TRIVIAL(error) << "get academy list failed, status: " << status;
                return;
            }
            CallAfter([this, body = std::move(body)] {
                if (!m_browserWiki) return;
                try {
                    json resp = json::parse(body);
                    if (!resp.contains("data")) {
                        BOOST_LOG_TRIVIAL(warning) << "academy list response missing data";
                        return;
                    }
                    resp["command"] = "academy_list_get";
                    auto payload = from_u8(resp.dump(-1, ' ', true));
                    WebView::RunScript(m_browserWiki, wxString::Format("HandleStudio(%s)", payload));
                    m_academy_loaded = true;
                } catch (const std::exception &e) {
                    BOOST_LOG_TRIVIAL(error) << "parse academy list failed: " << e.what();
                }
            });
        })
        .on_error([](std::string body, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(error) << "get academy list error, status: " << status
                                     << ", err: " << error << ", body: " << body;
        })
        .perform();
}

void WebViewPanel::SendMakerlabList(  )
{
    if (IsMenuAccessDisabled("makerlab")) return;

    try {
        std::string sguide = wxGetApp().app_config->get("firstguide", "finish");
        if (sguide != "true") return;

        get_makerlab_list([this](std::string body) {
            if (body.empty() || body.front() != '{') {
                BOOST_LOG_TRIVIAL(warning) << "get_makerlab_list failed " + body;
                return;
            }
            CallAfter([this, body] {
                if (IsMenuAccessDisabled("makerlab")) return;

                // Runs outside the try/catch below; an uncaught exception here
                // reaches OnExceptionInMainLoop and terminates Studio.
                try {
                    auto body2 = from_u8(body);

                    json jLab = json::parse(body2);
                    if (jLab.contains("list"))
                    {
                        // A well-formed response ends the retry loop even when the
                        // list is empty - that is a legitimate answer, not a failure.
                        m_makerlab_loaded = true;

                        int nSize = jLab["list"].size();
                        if (nSize > 0)
                        {
                            body2.insert(1, "\"command\": \"homepage_makerlab_get\", ");
                            RunScript(wxString::Format("window.postMessage(%s)", body2));

                            SetLeftMenuShow("makerlab", 1);
                        }
                    }
                } catch (const std::exception &e) {
                    BOOST_LOG_TRIVIAL(warning) << "get_makerlab_list parse failed: " << e.what();
                }
            });
        });
    } catch (nlohmann::detail::parse_error &err) {
        BOOST_LOG_TRIVIAL(error) << "parse got a nlohmann::detail::parse_error, reason = " << err.what();
        return;
    } catch (std::exception &e) {
        // wxMessageBox(e.what(), "", MB_OK);
        // wxLogMessage("GUIDE: LoadFamily Error: %s", e.what());
        BOOST_LOG_TRIVIAL(error) << "parse got exception: " << e.what();
        return;
    }
}

void WebViewPanel::OpenModelDetail(std::string id, NetworkAgent *agent)
{
    if (IsMenuAccessDisabled("online")) {
        BOOST_LOG_TRIVIAL(info) << "open model detail blocked by minors decision";
        return;
    }

    SwitchLeftMenu("online");

    SetMakerworldModelID(id);
}


void WebViewPanel::SendLoginInfo()
{
    if (wxGetApp().getAgent()) {
        std::string login_info = wxGetApp().getAgent()->build_login_info();
        wxString strJS = wxString::Format("window.postMessage(%s)", login_info);
        RunScript(strJS);
    }
}

void WebViewPanel::ShowNetpluginTip()
{
    // Install Network Plugin
    //std::string NP_Installed = wxGetApp().app_config->get("installed_networking");
    bool        bValid       = wxGetApp().is_compatibility_version();

    int nShow = 0;
    if (!bValid) nShow = 1;

    BOOST_LOG_TRIVIAL(info) << boost::format("bValid=%1%, nShow=%2%")%bValid %nShow;

    json m_Res           = json::object();
    m_Res["command"]     = "network_plugin_installtip";
    m_Res["sequence_id"] = "10001";
    m_Res["show"]        = nShow;

    wxString strJS = wxString::Format("window.postMessage(%s)", m_Res.dump(-1, ' ', false, json::error_handler_t::ignore));

    RunScriptLeft(strJS, true);
}

void WebViewPanel::get_design_staffpick(int offset, int limit, std::function<void(std::string)> callback)
{
    auto host = wxGetApp().get_http_url(wxGetApp().app_config->get_country_code(), "v1/design-service/design/staffpick");
    std::string url = (boost::format("%1%/?offset=%2%&limit=%3%") % host % offset % limit).str();

    Http http = Http::get(url);
    http.header("accept", "application/json")
        .header("Content-Type", "application/json")
        .on_complete([this, callback](std::string body, unsigned status) { callback(body); })
        .on_error([this, callback](std::string body, std::string error, unsigned status) {
            // A 4xx/5xx often carries a JSON error body. Prefix it so the caller's
            // '{' check rejects it instead of posting it as the model list and
            // ending the staff pick retry.
            callback("HTTP " + std::to_string(status) + " " + error + " " + body);
        })
        .perform();
}

void WebViewPanel::get_makerlab_list(std::function<void(std::string)> callback)
{
    std::string url = wxGetApp().get_http_url(wxGetApp().app_config->get_country_code(), "v1/operation-service/makerlabhomepage");

    Http http = Http::get(url);
    http.header("accept", "application/json")
        .header("Content-Type", "application/json")
        .on_complete([this, callback](std::string body, unsigned status) { callback(body); })
        .on_error([this, callback](std::string body, std::string error, unsigned status) {
            // Same as get_design_staffpick: a JSON error body, or a truncated one
            // from a timed-out transfer, must not pass the caller's '{' check.
            callback("HTTP " + std::to_string(status) + " " + error + " " + body);
        })
        .perform();
}

void WebViewPanel::SetMakerlabUrl(std::string url) {
    auto        host   = wxGetApp().get_model_http_url(wxGetApp().app_config->get_country_code());
    std::string LabUrl;
    if (url == "")
        LabUrl = (boost::format("%1%makerlab?from=bambustudio") % host).str();
    else
        LabUrl = (boost::format("%1%%2%?from=bambustudio") % host % url).str();

    m_MakerLab_LastUrl  = LabUrl;
}

void WebViewPanel::OpenOneMakerlab(std::string url)
{
    if (IsMenuAccessDisabled("makerlab")) {
        BOOST_LOG_TRIVIAL(info) << "open makerlab blocked by minors decision";
        return;
    }

    NetworkAgent *agent    = GUI::wxGetApp().getAgent();
    if (!agent) return;

    //if (!agent->is_user_login()) {
    //    wxGetApp().CallAfter([this] { wxGetApp().handle_web_request("{\"sequence_id\":1,\"command\":\"homepage_login_or_register\"}"); });
    //}

    SetMakerlabUrl(url);
    SwitchLeftMenu("makerlab");

}

std::string GenerateRandomString(int length)
{
    std::string randomString;
    srand(static_cast<unsigned int>(time(nullptr)));
    for (int i = 0; i < length; ++i) {
        int randomAscii = rand() % 26 + 65;
        randomString += static_cast<char>(randomAscii);
    }
    return randomString;
}

bool WebViewPanel::SaveBase64ToLocal(std::string Base64Buf, std::string FileName, std::string FileTail, wxString &download_path, wxString &download_file)
{
    // Owned by a vector: this used new[] and freed it with delete, which is undefined behavior.
    std::vector<char> DstBuf(wxBase64DecodedSize(Base64Buf.length()) + 1, 0);
    const size_t nWrite = wxBase64Decode(DstBuf.data(), DstBuf.size(), Base64Buf.c_str(), Base64Buf.length());
    if (nWrite == wxCONV_FAILED) {
        BOOST_LOG_TRIVIAL(error) << "Invalid base64 data, nothing saved.";
        return false;
    }

    // Format Time String
    std::time_t currentTime = std::time(nullptr);
    std::tm    *timeInfo    = std::localtime(&currentTime);
    int         year        = timeInfo->tm_year % 100;
    int         month       = timeInfo->tm_mon + 1;
    int         day         = timeInfo->tm_mday;
    int         hour        = timeInfo->tm_hour;
    int         minute      = timeInfo->tm_min;
    int         second      = timeInfo->tm_sec;

    std::stringstream ss;
    ss << std::setfill('0') << std::setw(2) << year << std::setw(2) << month << std::setw(2) << day << std::setw(2) << hour << std::setw(2) << minute << std::setw(2) << second;
    std::string dateTimeString = ss.str();

    // Write 3MF to Disk
    char        separator = boost::filesystem::path::preferred_separator;
    std::string separatorStr(1, separator);

    download_path = wxString::FromUTF8(wxGetApp().app_config->get("download_path"));

    wxString safe_name = boost::filesystem::path(wxString(FileName.c_str(), wxConvLibc).wc_str()).filename().wstring();
    if (safe_name.empty() || safe_name == "." || safe_name == "..")
        safe_name = "makerlab";

    download_file = download_path + separatorStr + safe_name + "_" + ss.str() + "_" + GenerateRandomString(4) + "." + FileTail;

    std::ofstream outFile(download_file.ToStdString(), std::ios::binary);
    if (!outFile) {
        BOOST_LOG_TRIVIAL(error) << "Error opening file for writing.";
        return false;
    }
    outFile.write(DstBuf.data(), std::streamsize(nWrite));
    if (!outFile) {
        BOOST_LOG_TRIVIAL(error) << "Error writing to file.";
        return false;
    }

    outFile.close();
    BOOST_LOG_TRIVIAL(info) << "Data written to file successfully.";
    wxLogMessage("Makerlab Binary Write to %s", download_file.ToStdString());

    return true;
}

void WebViewPanel::OpenMakerlab3mf(std::string Base64Buf, std::string FileName)
{
    //Save
    wxString SavePath, SaveFile;
    bool     bRet = SaveBase64ToLocal(Base64Buf, FileName, "3mf", SavePath, SaveFile);
    if (!bRet) return;

    //Open File
    SaveFile = SaveFile.utf8_string();
    wxGetApp().request_open_project(SaveFile.ToStdString());

    //Remove File
    //boost::filesystem::remove(download_file.ToStdString());
}

void WebViewPanel::SaveMakerlabStl(int SequenceID, std::string Base64Buf, std::string FileName)
{
    // Save
    wxString SavePath, SaveFile;
    bool     bRet = SaveBase64ToLocal(Base64Buf, FileName, "stl", SavePath, SaveFile);

    // Response — must use window.postMessage like other homepage bridges
    json JFile;
    JFile["sequence_id"] = SequenceID;
    JFile["command"]     = "homepage_makerlab_stl_download";
    JFile["file_name"]   = FileName;
    JFile["result"]      = bRet ? "success" : "fail";

    wxString strJS = wxString::Format("window.postMessage(%s)",
                                      JFile.dump(-1, ' ', false, json::error_handler_t::ignore));

    wxGetApp().CallAfter([this, strJS] {
        if (!m_browserML) return;

        WebView::RunScript(m_browserML, strJS);
    });
}

void WebViewPanel::UpdateMakerlabStatus(  )
{
    if (m_browserML == nullptr) return;

    wxString ml_currenturl;
    if (m_MakerLab_LastUrl != "") {
        ml_currenturl = m_MakerLab_LastUrl;
    } else {
        ml_currenturl = m_browserML->GetCurrentURL();
        if (IsBlankWebUrl(ml_currenturl)) {
            SetMakerlabUrl("");
            ml_currenturl = m_MakerLab_LastUrl;
        }
    }

    if (wxGetApp().is_user_login())
    {
        NetworkAgent *agent = GUI::wxGetApp().getAgent();
        if (agent == nullptr) {
            wxString UrlDisconnect = MakeDisconnectUrl("makerlab");
            m_browserML->LoadURL(UrlDisconnect);
            return;
        }

        std::string newticket;
        int         ret = agent->request_bind_ticket(&newticket);
        if (ret == 0)
        {
            GetJumpUrl(login, newticket, ml_currenturl, ml_currenturl);
            m_browserML->LoadURL(ml_currenturl);
            m_MakerLab_LastUrl = "";
        }
        else {
            wxString UrlDisconnect = MakeDisconnectUrl("makerlab");
            m_browserML->LoadURL(UrlDisconnect);
        }
    }
    else
    {
        GetJumpUrl(false, "", ml_currenturl, ml_currenturl);
        m_browserML->LoadURL(ml_currenturl);
        m_MakerLab_LastUrl = "";
    }
}

unsigned char ToHex(unsigned char x) { return x > 9 ? x + 55 : x + 48; }

unsigned char FromHex(unsigned char x)
{
    unsigned char y;
    if (x >= 'A' && x <= 'Z')
        y = x - 'A' + 10;
    else if (x >= 'a' && x <= 'z')
        y = x - 'a' + 10;
    else if (x >= '0' && x <= '9')
        y = x - '0';
    else
        assert(0);
    return y;
}

std::string UrlEncode( const std::string &input )
{
    std::ostringstream escaped;
    escaped.fill('0');
    escaped << std::hex;
    for (char c : input) {
        if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') {
            escaped << c;
        } else {
            escaped << '%' << std::setw(2) << static_cast<int>(static_cast<unsigned char>(c));
        }
    }
    return escaped.str();
}

std::string UrlDecode(const std::string &str)
{
    std::string strTemp = "";
    size_t      length  = str.length();
    for (size_t i = 0; i < length; i++) {
        if (str[i] == '+')
            strTemp += ' ';
        else if (str[i] == '%') {
            assert(i + 2 < length);
            unsigned char high = FromHex((unsigned char) str[++i]);
            unsigned char low  = FromHex((unsigned char) str[++i]);
            strTemp += high * 16 + low;
        } else
            strTemp += str[i];
    }
    return strTemp;
}

bool WebViewPanel::GetJumpUrl(bool login, wxString ticket, wxString targeturl, wxString &finalurl)
{
    std::string h             = wxGetApp().get_model_http_url(wxGetApp().app_config->get_country_code());

    if (login) {
        if (ticket == "") return false;

        finalurl = wxString::Format("%sapi/sign-in/ticket?to=%s&ticket=%s", h, UrlEncode( std::string(targeturl.mb_str())), ticket);
    } else {
        finalurl = wxString::Format("%sapi/sign-out?to=%s", h, UrlEncode(std::string(targeturl.mb_str())));
    }

    return true;
}

void WebViewPanel::UpdateMakerworldLoginStatus()
{
    const std::uint64_t flow_id = ++m_makerworld_sso_flow_id;
    NetworkAgent *agent = GUI::wxGetApp().getAgent();
    if (agent == nullptr) {
        BOOST_LOG_TRIVIAL(error) << "MakerWorld SSO: flow=" << flow_id
                                 << " cannot request bind ticket because NetworkAgent is unavailable";
        m_makerworld_sso_navigation_pending = false;
        m_makerworld_sso_redirect_completed = false;
        return;
    }

    BOOST_LOG_TRIVIAL(info) << "MakerWorld SSO: flow=" << flow_id << " requesting bind ticket";
    m_makerworld_sso_redirect_completed = false;
    std::string newticket;
    int ret = agent->request_bind_ticket(&newticket);
    if (ret == 0) {
        BOOST_LOG_TRIVIAL(info) << "MakerWorld SSO: flow=" << flow_id
                                << " bind ticket acquired; starting sign-in navigation";
        SetMakerworldPageLoginStatus(true, newticket);
    } else {
        BOOST_LOG_TRIVIAL(error) << "MakerWorld SSO: flow=" << flow_id << " failed to acquire bind ticket " << KV(log_key::ret, ret);
        m_makerworld_sso_navigation_pending = false;
        m_makerworld_sso_redirect_completed = false;
        wxString UrlDisconnect = MakeDisconnectUrl("online");
        m_browserMW->LoadURL(UrlDisconnect);
    }
}


void WebViewPanel::SetMakerworldPageLoginStatus(bool login ,wxString ticket)
{
    if (m_browserMW == nullptr) return;

    if (!login)
        m_makerworld_sso_redirect_completed = false;

    wxString mw_currenturl;
    if (m_online_LastUrl != "") {
        mw_currenturl = m_online_LastUrl;
    } else {
        mw_currenturl = m_browserMW->GetCurrentURL();
        mw_currenturl.Replace("modelid=", "");
    }

    //If AgreeTerms, Redirect Other Url
    std::regex pattern("^https://.*/(.*/){0,1}agree-terms.*");
    if (std::regex_match(mw_currenturl.ToStdString(), pattern)) {
        std::regex  ParamPattern("agreeBackUrl=([^&]+)");
        std::smatch match;
        std::string CurUrl = mw_currenturl.ToStdString();
        if (std::regex_search(CurUrl, match, ParamPattern))
        {
            //std::cout << "Param Value: " << match[1] << std::endl;
            mw_currenturl = wxGetApp().url_decode(std::string(match[1]));
        } else {
            //std::cout << "Not Find agreeBackUrl" << std::endl;
            auto host = wxGetApp().get_model_http_url(wxGetApp().app_config->get_country_code());

            wxString language_code = wxGetApp().current_language_code_safe().BeforeFirst('_');

            mw_currenturl = (boost::format("%1%%2%/studio/webview?from=bambustudio") % host % language_code.mb_str()).str();
        }
    } else {
        //std::cout << "The string does not match the pattern." << std::endl;
    }

    wxString mw_jumpurl = "";

    bool b = GetJumpUrl(login, ticket, mw_currenturl, mw_jumpurl);
    if (b) {
        m_makerworld_sso_navigation_pending = login;
        if (login) {
            m_makerworld_sso_navigation_started_at = std::chrono::steady_clock::now();
            BOOST_LOG_TRIVIAL(info) << "MakerWorld SSO: flow=" << m_makerworld_sso_flow_id
                                    << " navigating to sign-in endpoint; target="
                                    << GetSafeWebUrlForLog(mw_currenturl);
        }
        m_browserMW->LoadURL(mw_jumpurl);
        m_online_LastUrl = "";
    } else if (login) {
        BOOST_LOG_TRIVIAL(error) << "MakerWorld SSO: flow=" << m_makerworld_sso_flow_id
                                 << " failed to build sign-in navigation URL";
        m_makerworld_sso_navigation_pending = false;
    }
}


void WebViewPanel::get_user_mw_4u_config(std::function<void(std::string)> callback) {
    NetworkAgent *agent = GUI::wxGetApp().getAgent();
    if (agent)
        int ret = agent->get_mw_user_preference(callback);
}

void WebViewPanel::get_4u_staffpick(int seed, int limit, std::function<void(std::string)> callback)
{
    NetworkAgent *agent = GUI::wxGetApp().getAgent();
    if (agent)
        int ret = agent->get_mw_user_4ulist(seed,limit,callback);
}

void WebViewPanel::ShowUserPrintTask(bool bShow, bool bForce)
{
    std::string phShow = wxGetApp().app_config->get("app", "show_print_history");
    if (bShow && (phShow == "false" || IsMenuAccessDisabled("printhistory"))) bShow = false;

    if (bShow)
    {
        NetworkAgent *agent = GUI::wxGetApp().getAgent();
        if (agent && agent->is_user_login()) {
            static long long PrintTaskMs = 0;

            auto      now       = std::chrono::system_clock::now();
            long long TmpMs     = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
            long long nInterval = TmpMs - PrintTaskMs;
            if (!bForce && nInterval < 1000 * 60 * 10) return;
            PrintTaskMs = TmpMs;

            BBL::TaskQueryParams task_query_params;
            task_query_params.limit  = 5;
            task_query_params.offset = 0;
            int result               = agent->get_user_tasks(task_query_params, &m_TaskInfo);

#if !BBL_RELEASE_TO_PUBLIC
            BOOST_LOG_TRIVIAL(trace) << "task_manager: get_task_list task_info=" << m_TaskInfo;
#endif

            if (result == 0) {
                try {
                    json j = json::parse(m_TaskInfo);
                    BOOST_LOG_TRIVIAL(trace) << "task_manager: get_task_list task count =" << j["hits"].size();

                    auto body2 = from_u8(m_TaskInfo);
                    body2.insert(1, "\"command\": \"printhistory_task_show\", ");
                    WebView::RunScript(m_browserLeft, wxString::Format("window.postMessage(%s)", body2));
                    RunScript(wxString::Format("window.postMessage(%s)", body2));

                    SetLeftMenuShow("printhistory", 1);

                    return;
                } catch (...) {
                    BOOST_LOG_TRIVIAL(warning) << current_exception_message();
                }
            }
            else
                m_TaskInfo = "";
        }
    }
    else
    {
        //Hide Left Menu
        SetLeftMenuShow("printhistory", 0);
        m_TaskInfo = "";

        //Hide WebBrowser
        if (m_contentname == "printhistory") SwitchLeftMenu("home");

        //refresh url
        // auto host = wxGetApp().get_model_http_url(wxGetApp().app_config->get_country_code());

        //wxString language_code = wxString::FromUTF8(GetStudioLanguage()).BeforeFirst('_');

        //wxString mw_OffUrl = (boost::format("%1%%2%/studio/print-history?from=bambustudio") % host % language_code.mb_str()).str();
        //wxString Finalurl  = wxString::Format("%sapi/sign-out?to=%s", host, UrlEncode("about:blank"));

        // m_browserPH->LoadURL(Finalurl);

        SetPrintHistoryTaskID(0);
        m_TaskInfo = "";

        //First Enter False
        m_printhistoryfirst = false;
    }

    return;
}


void WebViewPanel::update_mode()
{
    const bool dev_mode = wxGetApp().app_config->get("internal_developer_mode") == "true";

    if (bSizer_toolbar && GetSizer()) {
        if (wxSizerItem *item = GetSizer()->GetItem(bSizer_toolbar))
            item->Show(dev_mode);
    }

    GetSizer()->Layout();
}

/**
    * Callback invoked when there is a request to load a new page (for instance
    * when the user clicks a link)
    */
void WebViewPanel::HandleBlobDownload(wxWebView *browser, const wxString &blob_url)
{
    if (!browser || blob_url.empty())
        return;

    // Only accept WebKit-controlled blob: URLs; never treat arbitrary strings as script args.
    if (!blob_url.StartsWith("blob:")) {
        BOOST_LOG_TRIVIAL(warning) << "rejected non-blob url";
        return;
    }

    // Escape blob URL as a JSON string literal for safe JS embedding.
    // nlohmann::json::dump() quotes and escapes the string so it is safe as a JS argument.
    const std::string blob_url_js = json(std::string(blob_url.ToUTF8().data())).dump();

    // WKWebView rejects <a download href="blob:...">. Read the blob in-page and reuse the
    // existing homepage_makerlab_stl_download / open_3mf_binary bridge.
    const wxString js = wxString::Format(
        "(function(blobUrl){"
        "function toBase64(buffer){"
        "var bytes=new Uint8Array(buffer),binary='',chunk=0x8000;"
        "for(var i=0;i<bytes.length;i+=chunk)"
        "binary+=String.fromCharCode.apply(null,bytes.subarray(i,i+chunk));"
        "return btoa(binary);"
        "}"
        "function stripExt(name){return String(name||'makerlab').replace(/\\.(stl|3mf)$/i,'');}"
        "var fileName='makerlab.stl';"
        "try{"
        "var anchors=document.querySelectorAll('a[download]');"
        "for(var i=0;i<anchors.length;i++){"
        "if(anchors[i].href===blobUrl&&anchors[i].download){fileName=anchors[i].download;break;}"
        "}"
        "}catch(e){}"
        "fetch(blobUrl).then(function(r){return r.arrayBuffer();}).then(function(buf){"
        "var lower=fileName.toLowerCase();"
        "var is3mf=lower.indexOf('.3mf')>=0;"
        "var msg;"
        "if(is3mf){"
        "msg={sequence_id:1,command:'homepage_makerlab_open_3mf_binary','3mf':toBase64(buf),'3mf_name':stripExt(fileName)};"
        "}else{"
        "msg={sequence_id:1,command:'homepage_makerlab_stl_download',file_data:toBase64(buf),file_name:stripExt(fileName)};"
        "}"
        "if(window.wx&&typeof window.wx.postMessage==='function')"
        "window.wx.postMessage(JSON.stringify(msg));"
        "}).catch(function(err){console.error('studio blob download failed',err);});"
        "})(%s);",
        wxString::FromUTF8(blob_url_js));

    WebView::RunScript(browser, js);
}

void WebViewPanel::OnNavigationRequest(wxWebViewEvent& evt)
{
    //BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << evt.GetURL().ToUTF8().data();
    const wxString &url = evt.GetURL();

    if (m_browserMW != nullptr && evt.GetId() == m_browserMW->GetId() &&
        m_makerworld_sso_navigation_pending) {
        BOOST_LOG_TRIVIAL(info) << "MakerWorld SSO: flow=" << m_makerworld_sso_flow_id
                                << " navigation requested; page=" << GetSafeWebUrlForLog(url);
    } else if (m_browserMW != nullptr && evt.GetId() == m_browserMW->GetId() &&
               m_makerworld_sso_redirect_completed && IsMakerWorldAuthenticationPage(url)) {
        BOOST_LOG_TRIVIAL(warning) << "MakerWorld SSO: flow=" << m_makerworld_sso_flow_id
                                   << " navigated to an authentication page after SSO redirect; "
                                      "the MakerWorld session may not be persisted, page="
                                   << GetSafeWebUrlForLog(url);
        m_makerworld_sso_redirect_completed = false;
    }

#ifdef __WXOSX__
    // MakerLab STL download uses blob: object URLs. WebView2 on Windows handles this as a
    // file download; WKWebView treats it as navigation and fails with "Frame load interrupted".
    if (url.StartsWith("blob:")) {
        const bool is_ml = m_browserML && evt.GetId() == m_browserML->GetId();
        const bool is_mw = m_browserMW && evt.GetId() == m_browserMW->GetId();
        if (is_ml || is_mw) {
            evt.Veto();
            HandleBlobDownload(is_ml ? m_browserML : m_browserMW, url);
            return;
        }
    }
#endif

    if (url.StartsWith("File://") || url.StartsWith("file://")) {
        if (!url.Contains("/web/homepage3/")) {
            auto file = wxURL::Unescape(wxURL(url).GetPath());
#ifdef _WIN32
            if (file.StartsWith('/'))
                file = file.Mid(1);
#endif
            wxGetApp().plater()->load_files(wxArrayString{1, &file});
            evt.Veto();
            return;
        }
    }
    else {
        wxString surl = url;
        if(m_isPerformingBack) {
            // When navigating backward in MakeWorld, prevent going back if the next page is about:blank.
            m_isPerformingBack = false;
            if (IsBlankWebUrl(url)){
                evt.Veto();
                return;
            }
        }
        if (surl.find("?") != std::string::npos) {
            surl = surl.substr(0, surl.find("?")).Lower();
        }

        if (surl.EndsWith(".zip")  ||
            surl.EndsWith(".pdf")  ||
            surl.EndsWith(".stl")  ||
            surl.EndsWith(".3mf")  ||
            surl.EndsWith(".xlsx") ||
            surl.EndsWith(".xls")  ||
            surl.EndsWith(".txt")  ||
            surl.EndsWith("bbscfg") ||
            surl.EndsWith("bbsflmt")
            )
        {
            wxLaunchDefaultBrowser(url);

            evt.Veto();
            return;
        }
    }

    if (m_info->IsShown())
    {
        m_info->Dismiss();
    }

    const wxString log_url = (m_browserMW != nullptr && evt.GetId() == m_browserMW->GetId())
        ? wxString::FromUTF8(GetSafeWebUrlForLog(evt.GetURL()))
        : evt.GetURL();
    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage("%s", "Navigation request to '" + log_url + "' (target='" +
            evt.GetTarget() + "')");

    //If we don't want to handle navigation then veto the event and navigation
    //will not take place, we also need to stop the loading animation
    if (!m_tools_handle_navigation->IsChecked())
    {
        evt.Veto();
        m_button_stop->Enable(false);
    }
    else
    {
        UpdateState();
    }
}

/**
    * Callback invoked when a navigation request was accepted
    */
void WebViewPanel::OnNavigationComplete(wxWebViewEvent& evt)
{
    if (m_browserMW!=nullptr && evt.GetId() == m_browserMW->GetId())
    {
        wxString current_url = m_browserMW->GetCurrentURL();
        if (m_makerworld_sso_navigation_pending) {
            BOOST_LOG_TRIVIAL(info) << "MakerWorld SSO: flow=" << m_makerworld_sso_flow_id
                                    << " navigation completed; page=" << GetSafeWebUrlForLog(current_url);
        }
        std::string TmpNowUrl = current_url.ToStdString();
        std::string mwHost    = wxGetApp().get_model_http_url(wxGetApp().app_config->get_country_code());
        if (TmpNowUrl.find(mwHost) != std::string::npos) m_onlinefirst = true;

        if (m_contentname == "online") { // conf save
            SetWebviewShow("right", false);
            SetWebviewShow("online", true);
        }

        // search page jump to online page
        if (m_online_last_url.find("/studio/webview/search") != std::string::npos) {
            if ((TmpNowUrl.find("/studio/webview") != std::string::npos) &&
                (TmpNowUrl.find("/studio/webview/search") == std::string::npos)) {
                SwitchLeftMenu("online");
            }
        }
        // jump to search page
        if (TmpNowUrl.find("/studio/webview/search") != std::string::npos ) {
            SwitchLeftMenu("search");
        }
        m_online_last_url = TmpNowUrl;

        if (!m_online_history_cleared && IsBlankWebUrl(current_url)) {
            m_browserMW->ClearHistory();
            m_online_history_cleared = true;
        }

        UpdateOnlineToolbarState();
    }

    if (m_browserML != nullptr && evt.GetId() == m_browserML->GetId())
    {
        if (!m_makerlab_history_cleared && IsBlankWebUrl(m_browserML->GetCurrentURL())) {
            m_browserML->ClearHistory();
            m_makerlab_history_cleared = true;
        }
        if (m_contentname == "makerlab") {
            SetWebviewShow("right", false);
            SetWebviewShow("makerlab", true);
            UpdateOnlineToolbarState();
        }
    }

    if (m_browser != nullptr && evt.GetId() == m_browser->GetId())
    {
        SwitchWebContent("home");
        if (wxGetApp().app_config->get("staff_pick_switch") == "true")
            SendDesignStaffpick(true);
        else
            SendDesignStaffpick(false);
        SendMakerlabList();
    }

    //m_browser->Show();
    Layout();
    //BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << evt.GetURL().ToUTF8().data();
    const wxString completed_log_url = (m_browserMW != nullptr && evt.GetId() == m_browserMW->GetId())
        ? wxString::FromUTF8(GetSafeWebUrlForLog(evt.GetURL()))
        : evt.GetURL();
    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage("%s", "Navigation complete; url='" + completed_log_url + "'");
    UpdateState();
    ShowNetpluginTip();
}

/**
    * Callback invoked when a page is finished loading
    */
void WebViewPanel::OnDocumentLoaded(wxWebViewEvent& evt)
{
    wxString wurl = evt.GetURL();
    // Only notify if the document is the main frame, not a subframe
    if (m_browserMW != nullptr && evt.GetId() == m_browserMW->GetId()) {
        if (m_makerworld_sso_navigation_pending) {
            const wxString current_url = m_browserMW->GetCurrentURL();
            if (IsMakerWorldSignInUrl(current_url)) {
                BOOST_LOG_TRIVIAL(error) << "MakerWorld SSO: flow=" << m_makerworld_sso_flow_id
                                         << " sign-in endpoint loaded without redirect; authentication unverified";
            } else {
                BOOST_LOG_TRIVIAL(info) << "MakerWorld SSO: flow=" << m_makerworld_sso_flow_id
                                        << " sign-in redirect completed; final_page="
                                        << GetSafeWebUrlForLog(current_url);
                m_makerworld_sso_redirect_completed = true;
            }
            m_makerworld_sso_navigation_pending = false;
        }
    } else if (m_browser != nullptr && evt.GetId() == m_browser->GetId()) {
        wxString name = GetName();
        perf_mark((name.IsEmpty() ? std::string("WebView") : name.ToStdString()) + " loaded");
        if (wxGetApp().get_mode() == comDevelop) wxLogMessage("%s", "Document loaded; url='" + evt.GetURL() + "'");
    } else if (m_browserLeft != nullptr && evt.GetId() == m_browserLeft->GetId()) {
        m_leftfirst = true;
    }

    UpdateState();
}

void WebViewPanel::mark_home_shell_painted()
{
    if (m_home_shell_painted)
        return;
    m_home_shell_painted = true;
    perf_mark("startup.webview.home.shell_painted");
}

void WebViewPanel::OnTitleChanged(wxWebViewEvent &evt)
{
    BOOST_LOG_TRIVIAL(trace) << evt.GetString().ToUTF8().data();
    // wxGetApp().CallAfter([this] { SendRecentList(); });
}

/**
    * On new window, we veto to stop extra windows appearing
    */
void WebViewPanel::OnNewWindow(wxWebViewEvent& evt)
{
    //BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << ": " << evt.GetURL().ToUTF8().data();
    wxString flag = " (other)";

    if (evt.GetNavigationAction() == wxWEBVIEW_NAV_ACTION_USER)
    {
        flag = " (user)";
    }

    const wxString url = evt.GetURL();
    wxString scheme_url = url;
    scheme_url.Trim(false);
    const wxString lower = scheme_url.Lower();
    const bool is_web = lower.StartsWith("http://") || lower.StartsWith("https://");

    // An injected page can window.open("file:///..."). Passing that to the system
    // shell runs the target through its file association, so only web URLs leave
    // this process. Veto the rest so WebView does not open them either.
    if (!is_web) {
        evt.Veto();
        if (wxGetApp().get_mode() == comDevelop)
            wxLogMessage("New window blocked; non-http target");
        BOOST_LOG_TRIVIAL(warning) << "OnNewWindow: blocked a non-http target";
        UpdateState();
        return;
    }

    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage("%s", "New window; url='" + url + "'" + flag);

    //If we handle new window events then just load them in local browser
    if (m_tools_handle_new_window->IsChecked())
    {
        evt.Veto();
        wxLaunchDefaultBrowser(url);
    }

    UpdateState();
}

bool WebViewPanel::ResolveWebRequestSource(wxWebViewEvent& evt, WebRequestSource& source)
{
    const int id = evt.GetId();

    const bool is_local =
        (m_browser     && id == m_browser->GetId())     ||
        (m_browserLeft && id == m_browserLeft->GetId()) ||
        (m_browserWiki && id == m_browserWiki->GetId());

    const bool is_makerlab   = (m_browserML && id == m_browserML->GetId());
    const bool is_makerworld = (m_browserMW && id == m_browserMW->GetId());
    const bool is_print_history = (m_browserPH && id == m_browserPH->GetId());

    WebViewKind kind = WebViewKind::Unknown;
    wxWebView *browser = nullptr;
    const char *source_name = "unknown";
    if (m_browser && id == m_browser->GetId())
        browser = m_browser;
    else if (m_browserLeft && id == m_browserLeft->GetId())
        browser = m_browserLeft;
    else if (m_browserWiki && id == m_browserWiki->GetId())
        browser = m_browserWiki;

    if (is_local) {
        kind        = WebViewKind::Internal;
        source_name = "internal";
    } else if (is_makerlab) {
        kind        = WebViewKind::MakerLab;
        browser     = m_browserML;
        source_name = "makerlab";
    } else if (is_makerworld) {
        kind        = WebViewKind::MakerWorld;
        browser     = m_browserMW;
        source_name = "makerworld";
    } else if (is_print_history) {
        kind        = WebViewKind::PrintHistory;
        browser     = m_browserPH;
        source_name = "print_history";
    }

    const auto resolved_source = WebViewSecurity::SourceForWebViewKind(kind);
    if (!resolved_source) {
        BOOST_LOG_TRIVIAL(warning) << "OnScriptMessage: blocked command from unknown webview";
        return false;
    }
    source = *resolved_source;
    if (!browser)
        return false;

    // Script-message events expose the main document URL. WebView2 delivers them only for
    // that document; the macOS WKWebView backend does not include frameInfo, so a cross-origin
    // iframe cannot be distinguished here without a wxWidgets backend check.
    wxString page_url = evt.GetURL();
    if (page_url.empty())
        page_url = browser->GetCurrentURL();
    const std::string resources = resources_dir();
    if (source != WebRequestSource::Internal &&
        WebViewSecurity::IsLocalDisconnectPage(page_url, resources)) {
        source = WebRequestSource::DisconnectPage;
        return true;
    }
    if (source == WebRequestSource::Internal) {
        if (WebViewSecurity::IsResourcesFileUrl(page_url, resources))
            return true;
        BOOST_LOG_TRIVIAL(warning) << "OnScriptMessage: blocked internal command from a non-resource page"
                                   << " page=" << GetSafeWebUrlForLog(page_url);
        return false;
    }

    const wxString trusted_base =
        wxString::FromUTF8(wxGetApp().get_model_http_url(wxGetApp().app_config->get_country_code()));
    if (WebViewSecurity::IsTrustedHttpsOrigin(page_url, trusted_base))
        return true;

    BOOST_LOG_TRIVIAL(warning) << "OnScriptMessage: blocked command from untrusted origin"
                               << " src=" << source_name
                               << " page=" << GetSafeWebUrlForLog(page_url);
    return false;
}

void WebViewPanel::OnScriptMessage(wxWebViewEvent& evt)
{
    WebRequestSource source = WebRequestSource::Internal;
    if (!ResolveWebRequestSource(evt, source))
        return;

    // update login status
    if (m_LoginUpdateTimer == nullptr) {
        BOOST_LOG_TRIVIAL(info) << "Create Timer";
        m_LoginUpdateTimer = new wxTimer(this, LOGIN_INFO_UPDATE_TIMER_ID);
        // Only start polling if the panel is actually visible; if a script
        // message arrives while it is hidden, the wxEVT_SHOW handler starts the
        // timer when it next becomes visible.
        if (IsShownOnScreen())
            m_LoginUpdateTimer->Start(LOGIN_INFO_UPDATE_INTERVAL_MS);
    }

    if (wxGetApp().get_mode() == comDevelop)
        wxLogMessage("Script message received; value = %s, handler = %s", evt.GetString(), evt.GetMessageHandler());

    std::string response = wxGetApp().handle_web_request(evt.GetString().ToUTF8().data(), source);
    if (response.empty()) return;

    /* remove \n in response string */
    response.erase(std::remove(response.begin(), response.end(), '\n'), response.end());
    if (!response.empty()) {
        m_response_js = wxString::Format("window.postMessage('%s')", response);
        wxCommandEvent* event = new wxCommandEvent(EVT_RESPONSE_MESSAGE, this->GetId());
        wxQueueEvent(this, event);
    }
    else {
        m_response_js.clear();
    }
}

void WebViewPanel::OnScriptResponseMessage(wxCommandEvent& WXUNUSED(evt))
{
    if (!m_response_js.empty()) {
        RunScript(m_response_js);
    }
}

/**
    * Invoked when user selects the "View Source" menu item
    */
void WebViewPanel::OnViewSourceRequest(wxCommandEvent& WXUNUSED(evt))
{
    SourceViewDialog dlg(this, m_browser->GetPageSource());
    dlg.ShowModal();
}

/**
    * Invoked when user selects the "View Text" menu item
    */
void WebViewPanel::OnViewTextRequest(wxCommandEvent& WXUNUSED(evt))
{
    wxDialog textViewDialog(this, wxID_ANY, "Page Text",
        wxDefaultPosition, wxSize(700, 500),
        wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);

    wxTextCtrl* text = new wxTextCtrl(this, wxID_ANY, m_browser->GetPageText(),
        wxDefaultPosition, wxDefaultSize,
        wxTE_MULTILINE |
        wxTE_RICH |
        wxTE_READONLY);

    wxBoxSizer* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(text, 1, wxEXPAND);
    SetSizer(sizer);
    textViewDialog.ShowModal();
}

/**
    * Invoked when user selects the "Menu" item
    */
void WebViewPanel::OnToolsClicked(wxCommandEvent& WXUNUSED(evt))
{
    if (m_browser->GetCurrentURL() == "")
        return;

    m_edit_cut->Enable(m_browser->CanCut());
    m_edit_copy->Enable(m_browser->CanCopy());
    m_edit_paste->Enable(m_browser->CanPaste());

    m_edit_undo->Enable(m_browser->CanUndo());
    m_edit_redo->Enable(m_browser->CanRedo());

    m_selection_clear->Enable(m_browser->HasSelection());
    m_selection_delete->Enable(m_browser->HasSelection());

    m_context_menu->Check(m_browser->IsContextMenuEnabled());
    m_dev_tools->Check(m_browser->IsAccessToDevToolsEnabled());

    wxPoint position = ScreenToClient(wxGetMousePosition());
    PopupMenu(m_tools_menu, position.x, position.y);
}

void WebViewPanel::RunScript(const wxString& javascript)
{
    // Remember the script we run in any case, so the next time the user opens
    // the "Run Script" dialog box, it is shown there for convenient updating.
    m_javascript = javascript;

    if (!m_browser) return;

    WebView::RunScript(m_browser, javascript);
}

void WebViewPanel::RunScriptLeft(const wxString &javascript, bool force_execute)
{
    // Remember the script we run in any case, so the next time the user opens
    // the "Run Script" dialog box, it is shown there for convenient updating.
    m_javascript = javascript;

    if (!m_browserLeft) return;

    WebView::RunScript(m_browserLeft, javascript, force_execute);
}


void WebViewPanel::OnRunScriptString(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("setCount(345);");
}

void WebViewPanel::OnRunScriptInteger(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(a){return a;}f(123);");
}

void WebViewPanel::OnRunScriptDouble(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(a){return a;}f(2.34);");
}

void WebViewPanel::OnRunScriptBool(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(a){return a;}f(false);");
}

void WebViewPanel::OnRunScriptObject(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(){var person = new Object();person.name = 'Foo'; \
    person.lastName = 'Bar';return person;}f();");
}

void WebViewPanel::OnRunScriptArray(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(){ return [\"foo\", \"bar\"]; }f();");
}

void WebViewPanel::OnRunScriptDOM(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("document.write(\"Hello World!\");");
}

void WebViewPanel::OnRunScriptUndefined(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(){var person = new Object();}f();");
}

void WebViewPanel::OnRunScriptNull(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(){return null;}f();");
}

void WebViewPanel::OnRunScriptDate(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("function f(){var d = new Date('10/08/2017 21:30:40'); \
    var tzoffset = d.getTimezoneOffset() * 60000; \
    return new Date(d.getTime() - tzoffset);}f();");
}

void WebViewPanel::OnRunScriptMessage(wxCommandEvent& WXUNUSED(evt))
{
    RunScript("window.wx.postMessage('This is a web message');");
}

void WebViewPanel::OnRunScriptCustom(wxCommandEvent& WXUNUSED(evt))
{
    wxTextEntryDialog dialog
    (
        this,
        "Please enter JavaScript code to execute",
        wxGetTextFromUserPromptStr,
        m_javascript,
        wxOK | wxCANCEL | wxCENTRE | wxTE_MULTILINE
    );
    if (dialog.ShowModal() != wxID_OK)
        return;

    RunScript(dialog.GetValue());
}

void WebViewPanel::OnAddUserScript(wxCommandEvent& WXUNUSED(evt))
{
    wxString userScript = "window.wx_test_var = 'wxWidgets webview sample';";
    wxTextEntryDialog dialog
    (
        this,
        "Enter the JavaScript code to run as the initialization script that runs before any script in the HTML document.",
        wxGetTextFromUserPromptStr,
        userScript,
        wxOK | wxCANCEL | wxCENTRE | wxTE_MULTILINE
    );
    if (dialog.ShowModal() != wxID_OK)
        return;

    if (!m_browser->AddUserScript(dialog.GetValue()))
        wxLogError("Could not add user script");
}

void WebViewPanel::OnSetCustomUserAgent(wxCommandEvent& WXUNUSED(evt))
{
    wxString customUserAgent = "Mozilla/5.0 (iPhone; CPU iPhone OS 13_1_3 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/13.0.1 Mobile/15E148 Safari/604.1";
    wxTextEntryDialog dialog
    (
        this,
        "Enter the custom user agent string you would like to use.",
        wxGetTextFromUserPromptStr,
        customUserAgent,
        wxOK | wxCANCEL | wxCENTRE
    );
    if (dialog.ShowModal() != wxID_OK)
        return;

    if (!m_browser->SetUserAgent(customUserAgent))
        wxLogError("Could not set custom user agent");
}

void WebViewPanel::OnClearSelection(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->ClearSelection();
}

void WebViewPanel::OnDeleteSelection(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->DeleteSelection();
}

void WebViewPanel::OnSelectAll(wxCommandEvent& WXUNUSED(evt))
{
    m_browser->SelectAll();
}

/**
    * Callback invoked when a loading error occurs
    */
void WebViewPanel::OnError(wxWebViewEvent& evt)
{

#define WX_ERROR_CASE(type) \
    case type: \
    category = #type; \
    break;

    wxString category;
    switch (evt.GetInt())
    {
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_CONNECTION);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_CERTIFICATE);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_AUTH);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_SECURITY);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_NOT_FOUND);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_REQUEST);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_USER_CANCELLED);
        WX_ERROR_CASE(wxWEBVIEW_NAV_ERR_OTHER);
    }

    BOOST_LOG_TRIVIAL(warning) << "WebViewPanel got error: " << "[" << category << "] " << evt.GetString().ToUTF8().data();

    if (m_browserMW != nullptr && evt.GetId() == m_browserMW->GetId() &&
        m_makerworld_sso_navigation_pending) {
        BOOST_LOG_TRIVIAL(error) << "MakerWorld SSO: flow=" << m_makerworld_sso_flow_id
                                 << " sign-in navigation failed, category=" << category
                                 << ", page=" << GetSafeWebUrlForLog(evt.GetURL());
        m_makerworld_sso_navigation_pending = false;
    }

    if (wxGetApp().get_mode() == comDevelop)
    {
        const wxString error_log_url = (m_browserMW != nullptr && evt.GetId() == m_browserMW->GetId())
            ? wxString::FromUTF8(GetSafeWebUrlForLog(evt.GetURL()))
            : evt.GetURL();
        wxLogMessage("%s", "Error; url='" + error_log_url + "', error='" + category + " (" + evt.GetString() + ")'");

        // Show the info bar with an error
    }
    //m_info->ShowMessage(_L("An error occurred loading ") + evt.GetURL() + "\n" + "'" + category + "'", wxICON_ERROR);

    if (evt.GetInt() == wxWEBVIEW_NAV_ERR_CONNECTION && evt.GetId() == m_browserMW->GetId())
    {
        m_online_LastUrl = m_browserMW->GetCurrentURL();

        if (m_contentname == "online")
        {
            wxString errurl = evt.GetURL();

            wxString UrlDisconnect = MakeDisconnectUrl("online");
            m_browserMW->LoadURL(UrlDisconnect);

            SetWebviewShow("makerlab", false);
            SetWebviewShow("online", true);
            SetWebviewShow("right", false);
            SetWebviewShow("printhistory", false);
        }
    }

    if (evt.GetInt() == wxWEBVIEW_NAV_ERR_CONNECTION && evt.GetId() == m_browserPH->GetId()) {
        m_print_history_LastUrl = m_browserPH->GetCurrentURL();

        if (m_contentname == "printhistory") {
            wxString errurl = evt.GetURL();

            wxString UrlDisconnect = MakeDisconnectUrl("printhistory");
            m_browserPH->LoadURL(UrlDisconnect);

            SetWebviewShow("makerlab", false);
            SetWebviewShow("printhistory", true);
            SetWebviewShow("online", false);
            SetWebviewShow("right", false);
        }
    }

    if (evt.GetInt() == wxWEBVIEW_NAV_ERR_CONNECTION && evt.GetId() == m_browserML->GetId()) {
        m_MakerLab_LastUrl = m_browserML->GetCurrentURL();

        if (m_contentname == "makerlab") {
            wxString errurl = evt.GetURL();

            wxString UrlDisconnect = MakeDisconnectUrl("makerlab");
            m_browserML->LoadURL(UrlDisconnect);

            SetWebviewShow("makerlab", true);
            SetWebviewShow("printhistory", false);
            SetWebviewShow("online", false);
            SetWebviewShow("right", false);
        }
    }

    UpdateState();
}

void WebViewPanel::OpenMakerworldSearchPage(std::string KeyWord)
{
    if (KeyWord.empty()) return;

    if (IsMenuAccessDisabled("online")) {
        BOOST_LOG_TRIVIAL(info) << "makerworld search blocked by minors decision";
        return;
    }

    auto host = wxGetApp().get_model_http_url(wxGetApp().app_config->get_country_code());

    wxString language_code = wxGetApp().current_language_code_safe().BeforeFirst('_');

    m_online_LastUrl = (boost::format("%1%%2%/studio/webview/search?from=bambustudio&keyword=%3%&from_studio_home=true") % host % language_code.mb_str() % UrlEncode(KeyWord)).str();
    SwitchWebContent("online");
    //SwitchLeftMenu("online");
}

void WebViewPanel::SetMakerworldModelID(std::string ModelID)
{
    auto host = wxGetApp().get_model_http_url(wxGetApp().app_config->get_country_code());

    wxString language_code = wxGetApp().current_language_code_safe().BeforeFirst('_');

    if (ModelID != "")
        m_online_LastUrl = (boost::format("%1%%2%/studio/webview?modelid=%3%&from=bambustudio") % host % language_code.mb_str() % ModelID).str();
    else
        m_online_LastUrl = (boost::format("%1%%2%/studio/webview?from=bambustudio") % host % language_code.mb_str()).str();
}

void WebViewPanel::SetPrintHistoryTaskID(int TaskID)
{
    auto host = wxGetApp().get_model_http_url(wxGetApp().app_config->get_country_code());

    wxString language_code = wxGetApp().current_language_code_safe().BeforeFirst('_');

    if (TaskID != 0)
        m_print_history_LastUrl = (boost::format("%1%%2%/studio/print-history/%3%?from=bambustudio") % host % language_code.mb_str() % TaskID).str();
    else
        m_print_history_LastUrl = (boost::format("%1%%2%/studio/print-history?from=bambustudio") % host % language_code.mb_str()).str();
}

void WebViewPanel::SwitchWebContent(std::string modelname, int refresh)
{
    if (IsMenuAccessDisabled(modelname)) {
        if (modelname != "home") {
            BOOST_LOG_TRIVIAL(info) << "homepage menu blocked by minors decision: " << modelname;
            return;
        }
        // Library is hidden for this account, land on Recent instead.
        modelname = "recent";
        SwitchLeftMenu(modelname);
    }

    m_contentname = modelname;

    bool show_online_toolbar = false;
    CheckMenuNewTag();

    wxString strlang = GetStudioLanguage();

    if (modelname.compare("makersupply") == 0)
    {
        std::string strRegion = wxGetApp().app_config->get_country_code();
        wxString    MakerSupplyUrl;
        if (strRegion == "CN")
            MakerSupplyUrl = "https://mall.jd.com/view_search-2380482-25151560-99-1-20-1.html";
        else
            MakerSupplyUrl = "https://store.bambulab.com/collections/makers-supply?from=bambustudio&from=mw_homepage_ms";

        wxLaunchDefaultBrowser(MakerSupplyUrl);
    }
    else if (modelname.compare("makerlab") == 0)
    {
        wxString FinalUrl;

        if (!m_MakerLabFirst)
        {
            UpdateMakerlabStatus();
        }
        else {
            if (m_MakerLab_LastUrl != "") m_browserML->LoadURL(m_MakerLab_LastUrl);
        }

        m_MakerLabFirst = true;
        m_MakerLab_LastUrl = "";

        SetWebviewShow("makerlab", true);
        SetWebviewShow("online", false);
        SetWebviewShow("right", false);
        SetWebviewShow("printhistory", false);
        SetWebviewShow("wiki", false);

        // conf save
        wxGetApp().app_config->set_str("homepage", "makerlab_clicked", "1");
        wxGetApp().app_config->save();
        wxGetApp().CallAfter([this] { ShowMenuNewTag("makerlab", "0"); });

        show_online_toolbar = true;
    } else if (modelname.compare("online") == 0) {

        if (!m_onlinefirst) {
            if (m_loginstatus == 1) {
                UpdateMakerworldLoginStatus();
            } else {
                SetMakerworldPageLoginStatus(false);
            }
        } else {
            if (m_online_LastUrl != "") {
                m_browserMW->LoadURL(m_online_LastUrl);
                BOOST_LOG_TRIVIAL(trace) << "LoadURL " << m_online_LastUrl;
                m_online_LastUrl = "";
            } else {
                std::string TmpNowUrl = m_browserMW->GetCurrentURL().ToStdString();
                // If you click Online on the search page, navigate back to the Online page.
                if (auto pos = TmpNowUrl.find("/search"); pos != std::string::npos){
                    TmpNowUrl.erase(pos, 7);
                }
                if (auto pos = TmpNowUrl.find("&from_studio_home=true"); pos != std::string::npos) {
                    TmpNowUrl.erase(pos, 22);
                }
                std::regex pattern("&keyword=[^&]*");
                TmpNowUrl = std::regex_replace(TmpNowUrl, pattern, "");
                if(TmpNowUrl != m_browserMW->GetCurrentURL().ToStdString()) {
                    m_browserMW->LoadURL(TmpNowUrl);
                }
            }
        }

        SetWebviewShow("online", true);
        SetWebviewShow("makerlab", false);
        SetWebviewShow("right", false);
        SetWebviewShow("printhistory", false);
        SetWebviewShow("wiki", false);
        // conf save
        wxGetApp().app_config->set_str("homepage", "online_clicked", "1");
        wxGetApp().app_config->save();
        wxGetApp().CallAfter([this] { ShowMenuNewTag("online", "0"); });

        show_online_toolbar = true;
    } else if (modelname.compare("printhistory") == 0) {

        if (!m_printhistoryfirst)
        {
            NetworkAgent *agent = GUI::wxGetApp().getAgent();
            if (agent == nullptr) return;

            std::string BambuHost = agent->get_bambulab_host();
            wxString    FinalUrl = m_print_history_LastUrl;
            std::string newticket;
            int         ret = agent->request_bind_ticket(&newticket);
            if (ret == 0) {
                GetJumpUrl(true, newticket, FinalUrl, FinalUrl);
                m_browserPH->LoadURL(FinalUrl);

                m_print_history_LastUrl = "";
                m_printhistoryfirst     = true;
            } else {
                wxString UrlDisconnect = MakeDisconnectUrl("printhistory");
                m_browserPH->LoadURL(UrlDisconnect);
            }
        } else {
            if (m_print_history_LastUrl != "") {
                m_browserPH->LoadURL(m_print_history_LastUrl);

                m_print_history_LastUrl = "";
            } else {

            }
        }

        SetWebviewShow("online", false);
        SetWebviewShow("right", false);
        SetWebviewShow("printhistory", true);
        SetWebviewShow("makerlab", false);
        SetWebviewShow("wiki", false);

    } else if (modelname.compare("manual") == 0){
        wxString wikiUrl = wxString::Format("file://%s/web/homepage3/wiki.html", from_u8(resources_dir()));
        wxString wiki_region_param;
        if (!m_Region.empty())
            wiki_region_param = wxString::Format("region=%s", from_u8(m_Region));
        if (!wiki_region_param.empty())
            wikiUrl = wxString::Format("file://%s/web/homepage3/wiki.html?%s", from_u8(resources_dir()), wiki_region_param);
        if (strlang != "") {
            if (!wiki_region_param.empty())
                wikiUrl = wxString::Format("file://%s/web/homepage3/wiki.html?lang=%s&%s", from_u8(resources_dir()), strlang, wiki_region_param);
            else
                wikiUrl = wxString::Format("file://%s/web/homepage3/wiki.html?lang=%s", from_u8(resources_dir()), strlang);
        }

        if (!m_WikiFirst || m_Wiki_LastUrl != wikiUrl) {
            if (m_browserWiki != nullptr)
                m_browserWiki->LoadURL(wikiUrl);
            m_Wiki_LastUrl = wikiUrl;
            m_WikiFirst = true;
        }

        SetWebviewShow("wiki", true);
        SetWebviewShow("online", false);
        SetWebviewShow("right", false);
        SetWebviewShow("printhistory", false);
        SetWebviewShow("makerlab", false);

    } else if (modelname.compare("home") == 0 || modelname.compare("recent") == 0 ) {
        if (!m_browser) return;

        json m_Res           = json::object();
        m_Res["command"]     = "homepage_leftmenu_clicked";
        m_Res["sequence_id"] = "10001";
        m_Res["menu"]        = modelname;

        // wxString strJS = wxString::Format("HandleStudio(%s)", m_Res.dump(-1, ' ', false, json::error_handler_t::ignore));
        wxString strJS = wxString::Format("HandleStudio(%s)", m_Res.dump(-1, ' ', true));

        WebView::RunScript(m_browser, strJS);

        SetWebviewShow("online", false);
        SetWebviewShow("printhistory", false);
        SetWebviewShow("right", true);
        SetWebviewShow("makerlab", false);
        SetWebviewShow("wiki", false);
    }

    SetOnlineToolbarVisible(show_online_toolbar);
    GetSizer()->Layout();
}

void WebViewPanel::SwitchLeftMenu(std::string strMenu)
{
    if (!m_browserLeft) return;

    if (IsMenuAccessDisabled(strMenu)) {
        if (strMenu != "home") {
            BOOST_LOG_TRIVIAL(info) << "homepage menu blocked by minors decision: " << strMenu;
            return;
        }
        strMenu = "recent";
    }

    json m_Res           = json::object();
    m_Res["command"]     = "homepage_leftmenu_clicked";
    m_Res["sequence_id"] = "10001";
    m_Res["menu"]        = strMenu;

    // wxString strJS = wxString::Format("HandleStudio(%s)", m_Res.dump(-1, ' ', false, json::error_handler_t::ignore));
    wxString strJS = wxString::Format("HandleStudio(%s)", m_Res.dump(-1, ' ', true));

    WebView::RunScript(m_browserLeft, strJS);
}

void WebViewPanel::CheckMenuNewTag() {
    std::string sClick = wxGetApp().app_config->get("homepage", "online_clicked");
    if (sClick.compare("1")==0)
        ShowMenuNewTag("online", "0");
    else
        ShowMenuNewTag("online", "1");


    sClick = wxGetApp().app_config->get("homepage", "makerlab_clicked");
    if (sClick.compare("1") == 0)
        ShowMenuNewTag("makerlab", "0");
    else
        ShowMenuNewTag("makerlab", "1");
}

void WebViewPanel::ShowMenuNewTag(std::string menuname, std::string show)
{
    if (!m_browserLeft) return;

    if (menuname != "online" && menuname != "makerlab") return;

    json m_Res           = json::object();
    m_Res["command"]     = "homepage_leftmenu_newtag";
    m_Res["sequence_id"] = "10001";
    m_Res["menu"]           = menuname;


    if (show.compare("1") == 0)
        m_Res["show"] = 1;
    else
        m_Res["show"] = 0;

    wxString strJS = wxString::Format("HandleStudio(%s)", m_Res.dump(-1, ' ', true));
    WebView::RunScript(m_browserLeft, strJS);
}

void WebViewPanel::SetLeftMenuShow(std::string menuname, int show)
{
    if (!m_browserLeft) return;

    if (show && IsMenuAccessDisabled(menuname)) show = 0;

    json m_Res           = json::object();
    m_Res["command"]     = "homepage_leftmenu_show";
    m_Res["sequence_id"] = "10001";
    m_Res["menu"]        = menuname;
    m_Res["show"] = show;

    wxString strJS = wxString::Format("HandleStudio(%s)", m_Res.dump(-1, ' ', true));
    WebView::RunScript(m_browserLeft, strJS);
    WebView::RunScript(m_browser, strJS);
}

bool WebViewPanel::IsMenuAccessDisabled(const std::string &menu) const
{
    // Account restrictions from the minors decisions; "search" is the MakerWorld search page,
    // "printhistory" is the MakerWorld print-history page.
    if (menu == "home" || menu == "online" || menu == "search" || menu == "printhistory")
        return wxGetApp().is_maker_world_access_disabled();
    if (menu == "makerlab")
        return wxGetApp().is_maker_lab_access_disabled();
    if (menu == "makersupply")
        return wxGetApp().is_maker_supply_access_disabled();
    return false;
}

void WebViewPanel::RefreshMenuAccess()
{
    const bool online_disabled   = IsMenuAccessDisabled("online");
    const bool makerlab_disabled = IsMenuAccessDisabled("makerlab");
    const bool printhistory_disabled = IsMenuAccessDisabled("printhistory");
    BOOST_LOG_TRIVIAL(info) << "homepage menu access: maker_world_disabled=" << online_disabled
                            << " maker_lab_disabled=" << makerlab_disabled
                            << " maker_supply_disabled=" << IsMenuAccessDisabled("makersupply");

    // Both are visible by default in left.html, so a reloaded left page needs them pushed again.
    SetLeftMenuShow("home", IsMenuAccessDisabled("home") ? 0 : 1);
    SetLeftMenuShow("makersupply", IsMenuAccessDisabled("makersupply") ? 0 : 1);

    if (online_disabled) {
        SetLeftMenuShow("online", 0);
        m_online_type.Clear();
    } else if (m_online_access_disabled && wxGetApp().has_model_mall() &&
               wxGetApp().app_config->get("staff_pick_switch") == "true") {
        SendDesignStaffpick(true);
    }

    if (makerlab_disabled) {
        SetLeftMenuShow("makerlab", 0);
        m_makerlab_loaded = false;
    } else if (m_makerlab_access_disabled) {
        SendMakerlabList();
    }

    if (printhistory_disabled)
        ShowUserPrintTask(false);
    else if (m_printhistory_access_disabled)
        ShowUserPrintTask(true, true);

    m_online_access_disabled   = online_disabled;
    m_makerlab_access_disabled = makerlab_disabled;
    m_printhistory_access_disabled = printhistory_disabled;

    json m_Res                 = json::object();
    m_Res["command"]           = "homepage_access_restrict";
    m_Res["sequence_id"]       = "10001";
    m_Res["online_disabled"]   = online_disabled ? 1 : 0;
    m_Res["makerlab_disabled"] = makerlab_disabled ? 1 : 0;

    wxString strJS = wxString::Format("window.postMessage(%s)", m_Res.dump(-1, ' ', false, json::error_handler_t::ignore));
    RunScript(strJS);

    // SwitchLeftMenu() falls back to Recent when Library itself is restricted.
    if (IsMenuAccessDisabled(m_contentname))
        SwitchLeftMenu("home");
}

void WebViewPanel::SetLeftMenuWidth(int nWidth) {
    m_browserLeft->SetSize(wxSize(FromDIP(nWidth), -1));
    m_browserLeft->SetMinSize(wxSize(FromDIP(nWidth), -1));
    m_browserLeft->SetMaxSize(wxSize(FromDIP(nWidth), -1));
}

void WebViewPanel::SetWebviewShow(wxString name, bool show)
{
    wxWebView *TmpWeb = nullptr;
    if (name == "left")
        TmpWeb = m_browserLeft;
    else if (name == "right")
        TmpWeb = m_browser;
    else if (name == "online")
        TmpWeb = m_browserMW;
    else if (name == "printhistory")
        TmpWeb = m_browserPH;
    else if (name == "makerlab")
        TmpWeb = m_browserML;
    else if (name == "wiki")
        TmpWeb = m_browserWiki;

    if (TmpWeb != nullptr) {
        if (show)
            TmpWeb->Show();
        else
            TmpWeb->Hide();
    }

    if ((name == "online" || name == "makerlab") && m_online_container) {
        const bool show_container =
            (m_browserMW && m_browserMW->IsShown()) ||
            (m_browserML && m_browserML->IsShown());
        if (show_container)
            m_online_container->Show();
        else
            m_online_container->Hide();
    }
}

void WebViewPanel::SetOnlineToolbarVisible(bool visible)
{
    if (!m_online_toolbar_panel) return;

    m_online_toolbar_panel->Show(visible);

    if (!visible) {
        if (m_online_back_btn) m_online_back_btn->Enable(false);
        if (m_online_refresh_btn) m_online_refresh_btn->Enable(false);
        if (m_online_open_browser_btn) m_online_open_browser_btn->Enable(false);
    } else {
        UpdateOnlineToolbarState();
    }

    if (m_online_container)
        m_online_container->Layout();
}

void WebViewPanel::UpdateOnlineToolbarState()
{
    if (!m_online_toolbar_panel) return;

    const bool on_online_tab   = m_contentname == "online";
    const bool on_makerlab_tab = m_contentname == "makerlab";
    wxWebView *active_webview  = nullptr;
    if (on_online_tab)
        active_webview = m_browserMW;
    else if (on_makerlab_tab)
        active_webview = m_browserML;

    const bool has_webview         = active_webview != nullptr;
    const bool can_show_open_button = (on_online_tab || on_makerlab_tab) && has_webview;


    std::string enabled_color = StateColor::darkModeColorFor(wxColour("#262E30")).GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
    std::string disabled_color = StateColor::darkModeColorFor(wxColour("#c0babaff")).GetAsString(wxC2S_HTML_SYNTAX).ToStdString();
    auto update_btn_state = [this, &enabled_color, &disabled_color](wxBitmapButton *btn, bool enable, const std::string &icon) {
        if (!btn) return;
        btn->Enable(enable);
        const int px = m_online_toolbar_icon_px;
        btn->SetBitmap(enable ? create_scaled_bitmap(icon, this, px, false, enabled_color)
                              : create_scaled_bitmap(icon, this, px, false, disabled_color));
    };

    bool can_go_back = false;
    if (can_show_open_button)
        can_go_back = active_webview->CanGoBack();

    update_btn_state(m_online_back_btn, can_go_back, "mall_control_back");
    update_btn_state(m_online_refresh_btn, can_show_open_button, "mall_control_refresh");
    if (m_online_open_browser_btn) {
        bool has_url = false;
        if (can_show_open_button) {
            wxString url = active_webview->GetCurrentURL();
            has_url      = !IsBlankWebUrl(url);
        }
        m_online_open_browser_btn->Enable(has_url);
    }
}

std::string WebViewPanel::GetStudioLanguage()
{
    std::string strLanguage = wxGetApp().app_config->get("language");
    boost::trim(strLanguage);
    if (strLanguage.empty()) strLanguage = "en";

    return strLanguage;
}

SourceViewDialog::SourceViewDialog(wxWindow* parent, wxString source) :
                  wxDialog(parent, wxID_ANY, "Source Code",
                           wxDefaultPosition, wxSize(700,500),
                           wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
{
    wxTextCtrl* text = new wxTextCtrl(this, wxID_ANY, source,
                                      wxDefaultPosition, wxDefaultSize,
                                      wxTE_MULTILINE |
                                      wxTE_RICH |
                                      wxTE_READONLY);

    wxBoxSizer* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(text, 1, wxEXPAND);
    SetSizer(sizer);
}


} // GUI
} // Slic3r
