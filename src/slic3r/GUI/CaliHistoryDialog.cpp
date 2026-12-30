#include "CaliHistoryDialog.hpp"
#include "I18N.hpp"

#include "libslic3r/Utils.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "format.hpp"
#include "MsgDialog.hpp"
#include "slic3r/Utils/CalibUtils.hpp"
#include "DeviceCore/DevCalib.h"
#include "DeviceCore/DevConfigUtil.h"

#include "DeviceCore/DevExtruderSystem.h"
#include "DeviceCore/DevManager.h"
#include "DeviceCore/DevNozzleRack.h"
#include "libslic3r/Log.hpp"

namespace Slic3r {
namespace GUI {


#define HISTORY_WINDOW_SIZE                wxSize(FromDIP(740), FromDIP(600))
#define EDIT_HISTORY_DIALOG_INPUT_SIZE     wxSize(FromDIP(160), FromDIP(24))
#define NEW_HISTORY_DIALOG_INPUT_SIZE      wxSize(FromDIP(250), FromDIP(24))
#define HISTORY_WINDOW_ITEMS_COUNT         6
#define MAX_HISTORY_ITEMS_NUM              100

enum CaliColumnType : int {
    Cali_Name = 0,
    Cali_Filament,
    Cali_Nozzle_ID,
    Cali_Nozzle,
    Cali_K_Value,
    Cali_Delete,
    Cali_Edit,
    Cali_Type_Count
};

static std::array<NozzleDiameterType, 4> nozzle_diameter_list = {NozzleDiameterType::NOZZLE_DIAMETER_0_2, NozzleDiameterType::NOZZLE_DIAMETER_0_4,
                                                                 NozzleDiameterType::NOZZLE_DIAMETER_0_6, NozzleDiameterType::NOZZLE_DIAMETER_0_8};

bool is_high_volume(const NozzleVolumeType& type)
{
    std::set<NozzleVolumeType> high_volume_type = {NozzleVolumeType::nvtHighFlow, NozzleVolumeType::nvtTPUHighFlow};

    return high_volume_type.find(type) != high_volume_type.end();
}

bool support_nozzle_volume(const MachineObject* obj)
{
    if (!obj) return false;

    if (DevPrinterConfigUtil::support_disable_cali_flow_type(obj->printer_type) && !(obj->GetCalib() && obj->GetCalib()->IsSupportKNByNozzleId()))
        return false;

    if (obj->is_nozzle_flow_type_supported())
        return true;

    return false;
}

wxString nozzle_id_code_to_string(int code){
    if(code == 0){
        return "R";
    } else if(code >= 0x10){
        return wxString::Format("%d", code - 0x10 +1);
    } else {
        BOOST_LOG_TRIVIAL(warning) << "Nozzle position id is -1 or invalid.";
        return "N/A";
    }
}

static wxString get_preset_name_by_filament_id(std::string filament_id)
{
    auto preset_bundle = wxGetApp().preset_bundle;
    auto collection = &preset_bundle->filaments;
    wxString preset_name = "";
    for (auto it = preset_bundle->filaments.begin(); it != preset_bundle->filaments.end(); it++) {
        if (filament_id.compare(it->filament_id) == 0) {
            auto preset_parent = collection->get_preset_parent(*it);
            if (preset_parent) {
                if (preset_parent->is_system) {
                    if (!preset_parent->alias.empty())
                        preset_name = from_u8(preset_parent->alias);
                    else
                        preset_name = from_u8(preset_parent->name);
                }
                else { // is custom created filament
                    std::string name_str = preset_parent->name;
                    preset_name = from_u8(name_str.substr(0, name_str.find(" @")));
                }
            }
            else {
                if (it->is_system) {
                    if (!it->alias.empty())
                        preset_name = from_u8(it->alias);
                    else
                        preset_name = from_u8(it->name);
                }
                else { // is custom created filament
                    std::string name_str = it->name;
                    preset_name = from_u8(name_str.substr(0, name_str.find(" @")));
                }
            }
        }
    }
    return preset_name;
}

HistoryWindow::HistoryWindow(wxWindow* parent, const std::vector<PACalibResult>& calib_results_history, bool& show)
    : DPIDialog(parent, wxID_ANY, _L("Flow Dynamics Calibration Result"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
    , m_calib_results_history(calib_results_history)
    , m_show_history_dialog(show)
{
    this->SetBackgroundColour(*wxWHITE);
    auto main_sizer = new wxBoxSizer(wxVERTICAL);

    m_scroll_window = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxHSCROLL | wxVSCROLL);
    m_scroll_window->SetScrollRate(5, 5);
    m_scroll_window->SetBackgroundColour(*wxWHITE);
    m_scroll_window->SetMinSize(HISTORY_WINDOW_SIZE);
    m_scroll_window->SetSize(HISTORY_WINDOW_SIZE);
    m_scroll_window->SetMaxSize(HISTORY_WINDOW_SIZE);

    auto scroll_sizer = new wxBoxSizer(wxVERTICAL);
    m_scroll_window->SetSizer(scroll_sizer);

    Button *   mew_btn = new Button(m_scroll_window, _L("New"));
    StateColor btn_bg_green(std::pair<wxColour, int>(wxColour(27, 136, 68), StateColor::Pressed), std::pair<wxColour, int>(wxColour(61, 203, 115), StateColor::Hovered),
                            std::pair<wxColour, int>(wxColour(0, 174, 66), StateColor::Normal));
    mew_btn->SetBackgroundColour(*wxWHITE);
    mew_btn->SetBackgroundColor(btn_bg_green);
    mew_btn->SetBorderColor(wxColour(0, 174, 66));
    mew_btn->SetTextColor(wxColour("#FFFFFE"));
    mew_btn->SetMinSize(wxSize(FromDIP(100), FromDIP(24)));
    mew_btn->SetMaxSize(wxSize(FromDIP(100), FromDIP(24)));
    mew_btn->SetCornerRadius(FromDIP(12));
    mew_btn->Bind(wxEVT_BUTTON, &HistoryWindow::on_click_new_button, this);

    scroll_sizer->Add(mew_btn, 0, wxLEFT, FromDIP(20));
    scroll_sizer->AddSpacer(FromDIP(15));

    m_nozzle_tab_panel = new wxPanel(m_scroll_window);
    m_nozzle_tab_panel->SetBackgroundColour(*wxWHITE);
    m_nozzle_tab_panel->Hide();
    scroll_sizer->Add(m_nozzle_tab_panel, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(15));
    scroll_sizer->AddSpacer(FromDIP(10));

    m_extruder_switch_btn = new SwitchButton(m_scroll_window);
    m_extruder_switch_btn->SetBackgroundColour(wxColour(0, 174, 66));
    m_extruder_switch_btn->SetMinSize(wxSize(FromDIP(200), FromDIP(24)));
    m_extruder_switch_btn->SetMaxSize(wxSize(FromDIP(200), FromDIP(24)));
    std::string chd_pt = wxGetApp().preset_bundle->printers.get_edited_preset().get_printer_type(wxGetApp().preset_bundle);
    m_extruder_switch_btn->SetLabels(
        _L(DevPrinterConfigUtil::get_toolhead_display_name(chd_pt, DEPUTY_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::TitleCase)),
        _L(DevPrinterConfigUtil::get_toolhead_display_name(chd_pt, MAIN_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::TitleCase)));
    m_extruder_switch_btn->Bind(wxEVT_TOGGLEBUTTON, &HistoryWindow::on_switch_extruder, this);
    m_extruder_switch_btn->SetValue(false);
    scroll_sizer->Add(m_extruder_switch_btn, 0, wxCENTER | wxALL, FromDIP(10));
    scroll_sizer->AddSpacer(10);

    wxPanel* comboBox_panel = new wxPanel(m_scroll_window);
    comboBox_panel->SetBackgroundColour(wxColour(238, 238, 238));
    auto comboBox_sizer = new wxBoxSizer(wxVERTICAL);
    comboBox_panel->SetSizer(comboBox_sizer);
    comboBox_sizer->AddSpacer(10);

    auto nozzle_dia_title = new Label(comboBox_panel, _L("Nozzle Diameter"));
    nozzle_dia_title->SetFont(Label::Head_14);
    comboBox_sizer->Add(nozzle_dia_title, 0, wxLEFT | wxRIGHT, FromDIP(15));
    comboBox_sizer->AddSpacer(10);

    m_comboBox_nozzle_dia = new ComboBox(comboBox_panel, wxID_ANY, "", wxDefaultPosition, wxSize(-1, FromDIP(24)), 0, nullptr, wxCB_READONLY);
    m_comboBox_nozzle_dia->SetMaxSize(wxSize(HISTORY_WINDOW_SIZE.x - FromDIP(40), -1));
    m_comboBox_nozzle_dia->Bind(wxEVT_SIZE, [this](wxSizeEvent &evt) {
        evt.Skip();
        m_comboBox_nozzle_dia->GetDropDown().Rescale();
    });
    comboBox_sizer->Add(m_comboBox_nozzle_dia, 0, wxLEFT | wxEXPAND | wxRIGHT, FromDIP(15));
    comboBox_sizer->AddSpacer(10);

    scroll_sizer->Add(comboBox_panel, 0, wxEXPAND | wxRIGHT, FromDIP(10));

    scroll_sizer->AddSpacer(FromDIP(15));

    wxPanel* tips_panel = new wxPanel(m_scroll_window, wxID_ANY);
    tips_panel->SetBackgroundColour(*wxWHITE);
    auto tips_sizer = new wxBoxSizer(wxVERTICAL);
    tips_panel->SetSizer(tips_sizer);
    m_tips = new Label(tips_panel, "");
    m_tips->SetForegroundColour({ 145, 145, 145 });
    tips_sizer->Add(m_tips, 0, wxEXPAND);

    scroll_sizer->Add(tips_panel, 0, wxEXPAND);

    scroll_sizer->AddSpacer(FromDIP(15));

    m_history_data_panel = new wxPanel(m_scroll_window);
    m_history_data_panel->SetBackgroundColour(*wxWHITE);

    scroll_sizer->Add(m_history_data_panel, 1, wxEXPAND);

    main_sizer->Add(m_scroll_window, 1, wxEXPAND | wxALL, FromDIP(10));

    SetSizer(main_sizer);
    Layout();
    main_sizer->Fit(this);
    CenterOnParent();

    wxGetApp().UpdateDlgDarkUI(this);

    m_comboBox_nozzle_dia->Bind(wxEVT_COMBOBOX, &HistoryWindow::on_select_nozzle, this);

    m_refresh_timer = new wxTimer();
    m_refresh_timer->SetOwner(this);
    m_refresh_timer->Start(200);
    Bind(wxEVT_TIMER, &HistoryWindow::on_timer, this);

    m_show_history_dialog = true;
}

HistoryWindow::~HistoryWindow()
{
    if (m_refresh_timer) {
        m_refresh_timer->Stop();
        delete m_refresh_timer;
        m_refresh_timer = nullptr;
    }
    m_show_history_dialog = false;
}

void HistoryWindow::sync_history_result(MachineObject* obj)
{
    m_calib_results_history.clear();
    if (obj) {
        const int sel = m_comboBox_nozzle_dia->GetSelection();
        const std::optional<NozzleDiameterType> dia = (sel >= 0 && sel < int(nozzle_diameter_list.size())) ? std::optional<NozzleDiameterType>(nozzle_diameter_list[sel]) : std::nullopt;
        const std::optional<int> extruder_id = obj->is_multi_extruders() ? std::optional<int>(get_extruder_id()) : std::nullopt;

        m_calib_results_history = obj->GetCalib()->GetPaHistoryFilter()
            .set_nozzle_diameter(dia)
            .set_extruder_id(extruder_id)
            .get();
        BOOST_LOG_TRIVIAL(info)
                               << "dia=" << (dia.has_value() ? static_cast<int>(dia.value()) : -1)
                               << " ext=" << (extruder_id.has_value() ? extruder_id.value() : -1)
                               << " matched=" << m_calib_results_history.size();
    }

    if (curr_obj && m_nozzle_tab_panel && m_nozzle_tab_panel->IsShown() && m_selected_nozzle_pos.has_value()) {
        m_calib_results_history.erase(
            std::remove_if(m_calib_results_history.begin(), m_calib_results_history.end(),
                [this](const PACalibResult &r) { return r.nozzle_pos_id != m_selected_nozzle_pos.value(); }),
            m_calib_results_history.end());
    }

    if (m_calib_results_history.empty()) {
        m_tips->SetLabel(_L("No History Result"));
    } else {
        m_tips->SetLabel(_L("Success to get history result"));
    }
    m_tips->Refresh();

    sync_history_data();
}

void HistoryWindow::on_device_connected(MachineObject* obj)
{
    if (!obj) {
        return;
    }

    curr_obj = obj;
    // init nozzle value
    int selection = 1;
    for (int i = 0; i < nozzle_diameter_list.size(); i++) {
        auto diameter = DevNozzle::ToNozzleDiameterFloat(nozzle_diameter_list[i]);
        m_comboBox_nozzle_dia->AppendString(wxString::Format("%1.1f mm",  diameter));
        if(is_approx(curr_obj->GetExtderSystem()->GetNozzleDiameter(0), diameter)){
            selection = i;
        }
    }
    m_comboBox_nozzle_dia->SetSelection(selection);

    if (obj->is_multi_extruders()) {
        m_extruder_switch_btn->SetLabels(
            _L(DevPrinterConfigUtil::get_toolhead_display_name(obj->printer_type, DEPUTY_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::TitleCase)),
            _L(DevPrinterConfigUtil::get_toolhead_display_name(obj->printer_type, MAIN_EXTRUDER_ID, ToolHeadComponent::Nozzle, ToolHeadNameCase::TitleCase)));
        m_extruder_switch_btn->Show();
    } else {
        m_extruder_switch_btn->Hide();
    }

    auto rack = obj->GetNozzleSystem()->GetNozzleRack();
    if (rack->IsSupported() && rack->IsDirectConnectedRack()) {
        build_nozzle_tab_panel();
        m_nozzle_tab_panel->Show();
    } else {
        m_nozzle_tab_panel->Hide();
    }
    Layout();
    Fit();

    // trigger on_select nozzle
    wxCommandEvent evt(wxEVT_COMBOBOX);
    evt.SetEventObject(m_comboBox_nozzle_dia);
    wxPostEvent(m_comboBox_nozzle_dia, evt);
}

void HistoryWindow::on_timer(wxTimerEvent& event)
{
    update(curr_obj);
}

void HistoryWindow::update(MachineObject* obj)
{
    if (!obj) return;

    auto calib = obj->GetCalib();
    if (calib->IsVersionExpired()) {
        BOOST_LOG_TRIVIAL(info) << "version expired, prepare fetch queue";
        if (calib->PrepareFetchQueue()) {
            calib->SyncCalibVersion();
        }
    }

    calib->SendNextFetch();

    if (calib->IsPAHistoryReady() && m_pending_sync) {
        BOOST_LOG_TRIVIAL(info) << "history ready, sync pending view";
        m_pending_sync = false;
        sync_history_result(curr_obj);
    }
}

void HistoryWindow::on_select_nozzle(wxCommandEvent& evt)
{
    // Another data set: drop the stale list before requesting.
    clear_history_view();
    reqeust_history_result(curr_obj);
}

void HistoryWindow::on_switch_extruder(wxCommandEvent &evt)
{
    evt.Skip();
    clear_history_view();
    reqeust_history_result(curr_obj);
}

void HistoryWindow::clear_history_view()
{
    if (!curr_obj) return; // sync_history_data() needs the machine
    m_calib_results_history.clear();
    sync_history_data();
}

void HistoryWindow::lock_history_actions()
{
    // Same data set (new/edit/delete): keep the list and block further actions until it is rebuilt.
    m_ui_op_lock = true;
    enbale_action_buttons(false);
}

void HistoryWindow::reqeust_history_result(MachineObject* obj)
{
    if (curr_obj) {
        float nozzle_value = get_nozzle_value();
        int extruder_id = get_extruder_id();
        if (nozzle_value > 0) {
            PACalibExtruderInfo cali_info;
            cali_info.nozzle_diameter = nozzle_value;
            cali_info.extruder_id     = extruder_id;
            cali_info.use_nozzle_volume_type = false;
            cali_info.use_extruder_id        = false;
            CalibUtils::emit_get_PA_calib_infos(cali_info);
            m_pending_sync = true;
            m_tips->SetLabel(_L("Refreshing the historical Flow Dynamics Calibration records"));
            BOOST_LOG_TRIVIAL(info) << "request history dia=" << nozzle_value << " " << KV(log_key::extruder_id, extruder_id);
        }
    }
}

void HistoryWindow::enbale_action_buttons(bool enable) {
    auto childern = m_history_data_panel->GetChildren();
    for (auto child : childern) {
        auto button = dynamic_cast<Button*>(child);
        if (button) {
            button->Enable(enable);
        }
    }
}

void HistoryWindow::build_nozzle_tab_panel()
{
    m_nozzle_tab_btns.clear();
    m_nozzle_tab_panel->DestroyChildren();
    m_selected_nozzle_pos = std::nullopt;

    auto sizer = new wxBoxSizer(wxHORIZONTAL);

    auto label = new Label(m_nozzle_tab_panel, _L("PrintTool"));
    label->SetFont(Label::Head_13);
    label->SetForegroundColour(wxColour("#262E30"));
    sizer->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(22));

    auto create_tab_btn = [this, &sizer](const wxString &text, std::optional<int> nozzle_pos_id) {
        auto btn = new Button(m_nozzle_tab_panel, text);
        btn->SetFont(Label::Body_13);
        btn->SetMinSize(wxSize(FromDIP(36), FromDIP(24)));
        btn->SetMaxSize(wxSize(FromDIP(36), FromDIP(24)));
        btn->SetCornerRadius(FromDIP(12));
        btn->SetPaddingSize(wxSize(FromDIP(12), FromDIP(2)));
        btn->Bind(wxEVT_BUTTON, [this, nozzle_pos_id](auto &) { on_click_nozzle_tab(nozzle_pos_id); });
        m_nozzle_tab_btns.push_back(btn);
        sizer->Add(btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    };

    create_tab_btn("All", std::nullopt);

    auto rack = curr_obj->GetNozzleSystem()->GetNozzleRack();
    int total = rack->GetTotalRackNozzleCount();
    for (int i = 1; i <= total; i++) {
        create_tab_btn(wxString::Format("%d", i), 0x10 | (i - 1));
    }

    m_nozzle_tab_panel->SetSizer(sizer);
    m_nozzle_tab_panel->Layout();
    m_nozzle_tab_panel->Fit();

    update_nozzle_tab_styles();
}

void HistoryWindow::update_nozzle_tab_styles()
{
    StateColor btn_bg_selected(std::pair<wxColour, int>(wxColour("#DBFDE7"), StateColor::Normal));
    StateColor btn_bg_normal(std::pair<wxColour, int>(wxColour("#FFFFFF"), StateColor::Normal));

    for (int i = 0; i < (int)m_nozzle_tab_btns.size(); i++) {
        auto btn = m_nozzle_tab_btns[i];
        bool selected = (i == 0 && !m_selected_nozzle_pos.has_value()) ||
                        (i >= 1 && m_selected_nozzle_pos.has_value() && m_selected_nozzle_pos.value() == (0x10 | (i - 1)));
        if (selected) {
            btn->SetBackgroundColor(btn_bg_selected);
            btn->SetBorderColor(wxColour("#00AE42"));
            btn->SetTextColor(wxColour("#262E30"));
        } else {
            btn->SetBackgroundColor(btn_bg_normal);
            btn->SetBorderColor(wxColour("#EEEEEE"));
            btn->SetTextColor(wxColour("#262E30"));
        }
        btn->SetBackgroundColour(*wxWHITE);
        btn->Refresh();
    }
}

void HistoryWindow::on_click_nozzle_tab(std::optional<int> nozzle_pos_id)
{
    if (m_selected_nozzle_pos == nozzle_pos_id) return;
    m_selected_nozzle_pos = nozzle_pos_id;
    update_nozzle_tab_styles();
    sync_history_result(curr_obj);
}

void HistoryWindow::sync_history_data() {
    int column_idx = 0;

    Freeze();
    m_history_data_panel->DestroyChildren();
    m_history_data_panel->Enable();
    auto rack = curr_obj->GetNozzleSystem()->GetNozzleRack();
    bool show_nozzle_id_col = rack->IsSupported() && get_extruder_id() == MAIN_EXTRUDER_ID && !m_selected_nozzle_pos.has_value();

    wxGridBagSizer* gbSizer;
    gbSizer = new wxGridBagSizer(FromDIP(0), FromDIP(50));
    gbSizer->SetFlexibleDirection(wxBOTH);
    gbSizer->SetNonFlexibleGrowMode(wxFLEX_GROWMODE_SPECIFIED);

    m_history_data_panel->SetSizer(gbSizer, true);

    auto title_name = new Label(m_history_data_panel, _L("Name"));
    title_name->SetFont(Label::Head_14);
    gbSizer->Add(title_name, {0, column_idx++ }, {1, 1}, wxBOTTOM, FromDIP(15));
    BOOST_LOG_TRIVIAL(info) << "=====================" << title_name->GetLabelText();

    auto title_preset_name = new Label(m_history_data_panel, _L("Filament"));
    title_preset_name->SetFont(Label::Head_14);
    gbSizer->Add(title_preset_name, { 0, column_idx++ }, { 1, 1 }, wxBOTTOM, FromDIP(15));

    if(show_nozzle_id_col) {
        auto nozzle_name = new Label(m_history_data_panel, _L("Nozzle ID"));
        nozzle_name->SetFont(Label::Head_14);
        auto font = nozzle_name->GetFont();
        font.SetUnderlined(true);
        nozzle_name->SetFont(font);
        {
            std::string chd_tt_pt = curr_obj ? curr_obj->printer_type : wxGetApp().preset_bundle->printers.get_edited_preset().get_printer_type(wxGetApp().preset_bundle);
            wxString chd_ext_name = _L(DevPrinterConfigUtil::get_toolhead_display_name(chd_tt_pt, MAIN_EXTRUDER_ID, ToolHeadComponent::Extruder, ToolHeadNameCase::LowerCase));
            nozzle_name->SetToolTip(wxString::Format(_L("Note: The hotend number on the %s is tied to the holder. When the hotend is moved to a new holder, its number will update automatically."), chd_ext_name));
        }
        gbSizer->Add(nozzle_name, {0, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
    }

    if (support_nozzle_volume(curr_obj)) {
        auto nozzle_name = new Label(m_history_data_panel, _L("Nozzle Flow"));
        nozzle_name->SetFont(Label::Head_14);
        gbSizer->Add(nozzle_name, {0, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
    }

    auto title_k = new Label(m_history_data_panel, _L("Factor K"));
    title_k->SetFont(Label::Head_14);
    gbSizer->Add(title_k, { 0, column_idx++ }, { 1, 1 }, wxBOTTOM, FromDIP(15));

    // Hide
    //auto title_n = new Label(m_history_data_panel, wxID_ANY, _L("N"));
    //title_n->SetFont(Label::Head_14);
    //gbSizer->Add(title_n, { 0, 3 }, { 1, 1 }, wxBOTTOM, FromDIP(15));

    auto title_action = new Label(m_history_data_panel, _L("Action"));
    title_action->SetFont(Label::Head_14);
    gbSizer->Add(title_action, {0, column_idx++}, {1, 1});

    auto to_lower_case = [](const std::string &str) {
        std::string lowerStr = str;
        std::transform(lowerStr.begin(), lowerStr.end(), lowerStr.begin(), [](unsigned char c) {
            return std::tolower(c);
        });
        return lowerStr;
    };

    std::sort(m_calib_results_history.begin(), m_calib_results_history.end(), [&to_lower_case](const PACalibResult &left, const PACalibResult &right) {
        std::string left_str = to_lower_case(left.name);
        std::string right_str = to_lower_case(right.name);
        return left_str < right_str ? true : left_str > right_str ? false : (left_str < right_str);
    });

    // reset colume_idx
    column_idx = 0;

    int i = 1;
    for (auto& result : m_calib_results_history) {
        auto name_value = new Label(m_history_data_panel, from_u8(result.name));

        wxString preset_name = get_preset_name_by_filament_id(result.filament_id);
        auto preset_name_value = new Label(m_history_data_panel, preset_name);

        auto k_str = wxString::Format("%.3f", result.k_value);
        auto n_str = wxString::Format("%.3f", result.n_coef);
        auto k_value = new Label(m_history_data_panel, k_str);
        auto n_value = new Label(m_history_data_panel, n_str);
        n_value->Hide();
        auto delete_button = new Button(m_history_data_panel, _L("Delete"));
        delete_button->SetBackgroundColour(*wxWHITE);
        delete_button->SetMinSize(wxSize(-1, FromDIP(24)));
        delete_button->SetCornerRadius(FromDIP(12));
        delete_button->Bind(wxEVT_BUTTON, [this, result](auto& e) {
            if (m_ui_op_lock) {
                return;
            } else {
                m_ui_op_lock = true;
            }

            // Keep the list as is (no hide/relayout, which left stale fragments while the publishes below
            // block the UI thread) and rebuild once the printer returns the refreshed history.
            lock_history_actions();
            PACalibIndexInfo cali_info;
            cali_info.tray_id         = result.tray_id;
            cali_info.cali_idx        = result.cali_idx;
            cali_info.nozzle_volume_type = result.nozzle_volume_type;
            cali_info.nozzle_diameter = result.nozzle_diameter;
            cali_info.filament_id     = result.filament_id;
            cali_info.nozzle_pos_id   = result.nozzle_pos_id;
            cali_info.nozzle_sn       = result.nozzle_sn;
            CalibUtils::delete_PA_calib_result(cali_info);
            CallAfter([this] { reqeust_history_result(curr_obj); });
            });

        auto edit_button = new Button(m_history_data_panel, _L("Edit"));
        StateColor btn_bg_green(std::pair<wxColour, int>(wxColour(27, 136, 68), StateColor::Pressed),
            std::pair<wxColour, int>(wxColour(61, 203, 115), StateColor::Hovered),
            std::pair<wxColour, int>(wxColour(0, 174, 66), StateColor::Normal));
        edit_button->SetBackgroundColour(*wxWHITE);
        edit_button->SetBackgroundColor(btn_bg_green);
        edit_button->SetBorderColor(wxColour(0, 174, 66));
        edit_button->SetTextColor(wxColour("#FFFFFE"));
        edit_button->SetMinSize(wxSize(-1, FromDIP(24)));
        edit_button->SetCornerRadius(FromDIP(12));
        edit_button->Bind(wxEVT_BUTTON, [this, result, k_value, name_value](auto& e) {
            if (m_ui_op_lock) return;

            PACalibResult result_buffer = result;
            result_buffer.k_value = stof(k_value->GetLabel().ToStdString());
            result_buffer.name = name_value->GetLabel().ToUTF8().data();
            EditCalibrationHistoryDialog dlg(this, result_buffer, curr_obj, m_calib_results_history);
            if (dlg.ShowModal() == wxID_OK) {
                auto new_result = dlg.get_result();

                wxString new_k_str = wxString::Format("%.3f", new_result.k_value);
                k_value->SetLabel(new_k_str);
                name_value->SetLabel(from_u8(new_result.name));

                new_result.tray_id = -1;
                CalibUtils::set_PA_calib_result({ new_result }, true);

                lock_history_actions();
                CallAfter([this] { reqeust_history_result(curr_obj); });
            }
            });

        gbSizer->Add(name_value, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        gbSizer->Add(preset_name_value, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));

        if(show_nozzle_id_col){
            // Nozzle ID
            wxString nozzle_id       = nozzle_id_code_to_string(result.nozzle_pos_id);
            auto     nozzle_id_label = new Label(m_history_data_panel, nozzle_id);
            gbSizer->Add(nozzle_id_label, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        }

        if (support_nozzle_volume(curr_obj)) {
            wxString nozzle_name       = get_nozzle_volume_type_name(result.nozzle_volume_type);
            auto     nozzle_name_label = new Label(m_history_data_panel, nozzle_name);
            gbSizer->Add(nozzle_name_label, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        }
        gbSizer->Add(k_value, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        //gbSizer->Add(n_value, { i, 3 }, { 1, 1 }, wxBOTTOM, FromDIP(15));
        gbSizer->Add(delete_button, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        gbSizer->Add(edit_button, {i, column_idx++}, {1, 1}, wxBOTTOM, FromDIP(15));
        column_idx = 0;
        i++;
    }
    // A rebuild ends any pending delete/edit, including when the list ends up empty.
    m_ui_op_lock = false;

    wxGetApp().UpdateDlgDarkUI(this);

    // Header and rows show/hide together: a header-only table (while refreshing or with no result)
    // collapses to the header text widths and looks squeezed.
    m_history_data_panel->Show(!m_calib_results_history.empty());

    m_history_data_panel->Layout();
    m_history_data_panel->Fit();
    Layout();
    Fit();
    m_scroll_window->Layout();
    m_scroll_window->FitInside();
    Thaw();
    m_scroll_window->Refresh();
}

float HistoryWindow::get_nozzle_value()
{
    double nozzle_value = 0.0;
    wxString nozzle_value_str = m_comboBox_nozzle_dia->GetValue();
    try {
        nozzle_value_str.ToDouble(&nozzle_value);
    }
    catch (...) {
        BOOST_LOG_TRIVIAL(warning) << current_exception_message();
        ;
    }

    return nozzle_value;
}

int HistoryWindow::get_extruder_id()
{
    if (!curr_obj) {
        assert(false);
        return 0;
    }
    if (!curr_obj->is_multi_extruders() || !m_extruder_switch_btn)
        return MAIN_EXTRUDER_ID;

    bool is_left = !m_extruder_switch_btn->GetValue();
    bool main_on_left = curr_obj->is_main_extruder_on_left();

    if (is_left == main_on_left) {
        return 0;
    }

    return 1;
}

void HistoryWindow::on_click_new_button(wxCommandEvent& event)
{
    if (curr_obj && curr_obj->get_printer_series() == PrinterSeries::SERIES_P1P && m_calib_results_history.size() >= 16) {
        MessageDialog msg_dlg(nullptr, wxString::Format(_L("This machine type can only hold %d history results per nozzle."), 16), wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    NewCalibrationHistoryDialog dlg(this, m_calib_results_history);
    if (dlg.ShowModal() == wxID_OK) {
        lock_history_actions();
        reqeust_history_result(curr_obj);
    }
}

EditCalibrationHistoryDialog::EditCalibrationHistoryDialog(wxWindow                        *parent,
                                                           const PACalibResult             &result,
                                                           const MachineObject             *obj,
                                                           const std::vector<PACalibResult> history_results)
    : DPIDialog(parent, wxID_ANY, _L("Edit Flow Dynamics Calibration"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
    , m_new_result(result)
    , m_history_results(history_results)
    , m_old_name(result.name)
{
    curr_obj = obj;

    this->SetBackgroundColour(*wxWHITE);
    auto main_sizer = new wxBoxSizer(wxVERTICAL);

    auto top_panel = new wxPanel(this);
    top_panel->SetBackgroundColour(*wxWHITE);
    auto panel_sizer = new wxBoxSizer(wxVERTICAL);
    top_panel->SetSizer(panel_sizer);

    auto flex_sizer = new wxFlexGridSizer(0, 2, FromDIP(15), FromDIP(30));
    flex_sizer->SetFlexibleDirection(wxBOTH);
    flex_sizer->SetNonFlexibleGrowMode(wxFLEX_GROWMODE_SPECIFIED);

    Label* name_title = new Label(top_panel, _L("Name"));
    m_name_value = new TextInput(top_panel, from_u8(m_new_result.name), "", "", wxDefaultPosition, EDIT_HISTORY_DIALOG_INPUT_SIZE, wxTE_PROCESS_ENTER);

    flex_sizer->Add(name_title);
    flex_sizer->Add(m_name_value);

    Label* preset_name_title = new Label(top_panel, _L("Filament"));
    wxString preset_name = get_preset_name_by_filament_id(result.filament_id);
    Label* preset_name_value = new Label(top_panel, preset_name);
    flex_sizer->Add(preset_name_title);
    flex_sizer->Add(preset_name_value);

    if (obj && obj->is_multi_extruders()) {

        Label   *extruder_name_title = new Label(top_panel, _L("Extruder"));
        wxString extruder_name       = _L(DevPrinterConfigUtil::get_toolhead_display_name(
            obj->printer_type, result.extruder_id, ToolHeadComponent::Extruder, ToolHeadNameCase::TitleCase, true));
        Label   *extruder_name_value   = new Label(top_panel, extruder_name);
        flex_sizer->Add(extruder_name_title);
        flex_sizer->Add(extruder_name_value);
    }

    // Nozzle ID
    auto rack = obj->GetNozzleSystem()->GetNozzleRack();
    if(rack->IsSupported() && result.extruder_id == MAIN_EXTRUDER_ID) {
        Label* nozzle_id_title = new Label(top_panel, _L("Nozzle ID"));
        wxString nozzle_id     = nozzle_id_code_to_string(result.nozzle_pos_id);
        Label* nozzle_id_value = new Label(top_panel, nozzle_id);
        flex_sizer->Add(nozzle_id_title);
        flex_sizer->Add(nozzle_id_value);
    }

    if (support_nozzle_volume(curr_obj)) {
        Label                 *nozzle_name_title = new Label(top_panel, _L("Nozzle Flow"));
        wxString               nozzle_name;
        const ConfigOptionDef *nozzle_volume_type_def = print_config_def.get("nozzle_volume_type");
        if (nozzle_volume_type_def && nozzle_volume_type_def->enum_keys_map) {
            for (auto iter = nozzle_volume_type_def->enum_keys_map->begin(); iter != nozzle_volume_type_def->enum_keys_map->end(); ++iter) {
                if (iter->second == result.nozzle_volume_type) {
                    nozzle_name = _L(iter->first);
                    break;
                }
            }
        }
        Label *nozzle_name_value = new Label(top_panel, nozzle_name);
        flex_sizer->Add(nozzle_name_title);
        flex_sizer->Add(nozzle_name_value);
    }

    Label* k_title = new Label(top_panel, _L("Factor K"));
    auto k_str = wxString::Format("%.3f", m_new_result.k_value);
    m_k_value = new TextInput(top_panel, k_str, "", "", wxDefaultPosition, EDIT_HISTORY_DIALOG_INPUT_SIZE, wxTE_PROCESS_ENTER);
    flex_sizer->Add(k_title);
    flex_sizer->Add(m_k_value);

    // Hide:
    //Label* n_title = new Label(top_panel, _L("Factor N"));
    //TextInput* n_value = new TextInput(top_panel, n, "", "", wxDefaultPosition, EDIT_HISTORY_DIALOG_INPUT_SIZE, wxTE_PROCESS_ENTER);
    //flex_sizer->Add(n_title);
    //flex_sizer->Add(n_value);

    panel_sizer->Add(flex_sizer);

    panel_sizer->AddSpacer(FromDIP(25));

    auto btn_sizer = new wxBoxSizer(wxHORIZONTAL);
    Button* save_btn = new Button(top_panel, _L("Save"));
    StateColor btn_bg_green(std::pair<wxColour, int>(wxColour(27, 136, 68), StateColor::Pressed),
        std::pair<wxColour, int>(wxColour(61, 203, 115), StateColor::Hovered),
        std::pair<wxColour, int>(wxColour(0, 174, 66), StateColor::Normal));
    save_btn->SetBackgroundColour(*wxWHITE);
    save_btn->SetBackgroundColor(btn_bg_green);
    save_btn->SetBorderColor(wxColour(0, 174, 66));
    save_btn->SetTextColor(wxColour("#FFFFFE"));
    save_btn->SetMinSize(wxSize(-1, FromDIP(24)));
    save_btn->SetCornerRadius(FromDIP(12));
    Button* cancel_btn = new Button(top_panel, _L("Cancel"));
    cancel_btn->SetBackgroundColour(*wxWHITE);
    cancel_btn->SetMinSize(wxSize(-1, FromDIP(24)));
    cancel_btn->SetCornerRadius(FromDIP(12));
    save_btn->Bind(wxEVT_BUTTON, &EditCalibrationHistoryDialog::on_save, this);
    cancel_btn->Bind(wxEVT_BUTTON, &EditCalibrationHistoryDialog::on_cancel, this);
    btn_sizer->AddStretchSpacer();
    btn_sizer->Add(save_btn);
    btn_sizer->AddSpacer(FromDIP(20));
    btn_sizer->Add(cancel_btn);
    panel_sizer->Add(btn_sizer, 0, wxEXPAND, 0);


    main_sizer->Add(top_panel, 1, wxEXPAND | wxALL, FromDIP(20));

    SetSizer(main_sizer);
    Layout();
    Fit();
    CenterOnParent();

    wxGetApp().UpdateDlgDarkUI(this);
}

EditCalibrationHistoryDialog::~EditCalibrationHistoryDialog() {
}

PACalibResult EditCalibrationHistoryDialog::get_result() {
    return m_new_result;
}

void EditCalibrationHistoryDialog::on_save(wxCommandEvent& event) {
    wxString name = m_name_value->GetTextCtrl()->GetValue();
    if (!CalibUtils::validate_input_name(name))
        return;

    m_new_result.name = m_name_value->GetTextCtrl()->GetValue().ToUTF8().data();

    float k = 0.0f;
    if (!CalibUtils::validate_input_k_value(m_k_value->GetTextCtrl()->GetValue(), &k)) {
        MessageDialog msg_dlg(nullptr, wxString::Format(_L("Please input a valid value (K in %.1f~%.1f)"), MIN_PA_K_VALUE, MAX_PA_K_VALUE), wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }
    wxString k_str = wxString::Format("%.3f", k);
    m_k_value->GetTextCtrl()->SetValue(k_str);
    m_new_result.k_value = k;

    if (m_new_result.name != m_old_name) {
        auto iter = std::find_if(m_history_results.begin(), m_history_results.end(), [this](const PACalibResult &item) {
            bool has_same_name = item.name == m_new_result.name && item.filament_id == m_new_result.filament_id;
            if (curr_obj && curr_obj->is_multi_extruders()) {
                has_same_name &= (item.extruder_id == m_new_result.extruder_id);
            }
            if (support_nozzle_volume(curr_obj)) {
                has_same_name &= (item.nozzle_volume_type == m_new_result.nozzle_volume_type);
            }
            return has_same_name;
        });

        if (iter != m_history_results.end()) {
            wxString duplicate_name_info = wxString::Format(_L("Within the same extruder, the name '%s' must be unique when the filament type, nozzle diameter, and nozzle flow "
                                                               "are identical. Please choose a different name."),
                                                            from_u8(m_new_result.name));
            MessageDialog msg_dlg(nullptr, duplicate_name_info, wxEmptyString, wxICON_WARNING | wxOK);
            msg_dlg.ShowModal();
            return;
        }
    }

    EndModal(wxID_OK);
}

void EditCalibrationHistoryDialog::on_cancel(wxCommandEvent& event) {
    EndModal(wxID_CANCEL);
}

void EditCalibrationHistoryDialog::on_dpi_changed(const wxRect& suggested_rect)
{
}

wxArrayString NewCalibrationHistoryDialog::get_all_filaments(const MachineObject *obj)
{
    PresetBundle *preset_bundle = wxGetApp().preset_bundle;

    wxArrayString         filament_items;
    std::set<std::string> filament_id_set;
    std::set<std::string> printer_names;
    std::ostringstream    stream;
    stream << std::fixed << std::setprecision(1) << obj->GetExtderSystem()->GetNozzleDiameter(0);
    std::string nozzle_diameter_str = stream.str();

    for (auto printer_it = preset_bundle->printers.begin(); printer_it != preset_bundle->printers.end(); printer_it++) {
        // filter by system preset
        if (!printer_it->is_system)
            continue;
        // get printer_model
        ConfigOption *      printer_model_opt = printer_it->config.option("printer_model");
        ConfigOptionString *printer_model_str = dynamic_cast<ConfigOptionString *>(printer_model_opt);
        if (!printer_model_str)
            continue;

        // use printer_model as printer type
        if (printer_model_str->value != DevPrinterConfigUtil::get_printer_display_name(obj->printer_type))
            continue;

        if (printer_it->name.find(nozzle_diameter_str) != std::string::npos)
            printer_names.insert(printer_it->name);
    }

    if (preset_bundle) {
        BOOST_LOG_TRIVIAL(trace) << "system_preset_bundle filament number=" << preset_bundle->filaments.size();
        for (auto filament_it = preset_bundle->filaments.begin(); filament_it != preset_bundle->filaments.end(); filament_it++) {
            // filter by system preset
            Preset &preset = *filament_it;
            /*The situation where the user preset is not displayed is as follows:
                1. Not a root preset
                2. Not system preset and the printer firmware does not support user preset */
            if (preset_bundle->filaments.get_preset_base(*filament_it) != &preset || (!filament_it->is_system && ! obj->is_support_user_preset)) { continue; }

            ConfigOption *       printer_opt  = filament_it->config.option("compatible_printers");
            ConfigOptionStrings *printer_strs = dynamic_cast<ConfigOptionStrings *>(printer_opt);
            for (auto printer_str : printer_strs->values) {
                if (printer_names.find(printer_str) != printer_names.end()) {
                    if (filament_id_set.find(filament_it->filament_id) != filament_id_set.end()) {
                        continue;
                    } else {
                        filament_id_set.insert(filament_it->filament_id);
                        // name matched
                        if (filament_it->is_system) {
                            filament_items.push_back(filament_it->alias);
                            FilamentInfos filament_infos;
                            filament_infos.filament_id             = filament_it->filament_id;
                            filament_infos.setting_id              = filament_it->setting_id;
                            map_filament_items[filament_it->alias] = filament_infos;
                        } else {
                            char   target = '@';
                            size_t pos    = filament_it->name.find(target);
                            if (pos != std::string::npos) {
                                std::string user_preset_alias    = filament_it->name.substr(0, pos - 1);
                                wxString    wx_user_preset_alias = wxString(user_preset_alias.c_str(), wxConvUTF8);
                                user_preset_alias                = wx_user_preset_alias.ToStdString();

                                filament_items.push_back(user_preset_alias);
                                FilamentInfos filament_infos;
                                filament_infos.filament_id            = filament_it->filament_id;
                                filament_infos.setting_id             = filament_it->setting_id;
                                map_filament_items[user_preset_alias] = filament_infos;
                            }
                        }
                    }
                }
            }
        }
    }
    return filament_items;
}

NewCalibrationHistoryDialog::NewCalibrationHistoryDialog(wxWindow *parent, const std::vector<PACalibResult> history_results)
    : DPIDialog(parent, wxID_ANY, _L("New Flow Dynamic Calibration"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
    , m_history_results(history_results)
{
    Slic3r::DeviceManager *dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!dev)
        return;
    MachineObject *obj = dev->get_selected_machine();
    if (!obj)
        return;

    curr_obj = obj;

    this->SetBackgroundColour(*wxWHITE);
    auto main_sizer = new wxBoxSizer(wxVERTICAL);

    auto top_panel = new wxPanel(this);
    top_panel->SetBackgroundColour(*wxWHITE);
    auto panel_sizer = new wxBoxSizer(wxVERTICAL);
    top_panel->SetSizer(panel_sizer);

    auto flex_sizer = new wxFlexGridSizer(0, 2, FromDIP(15), FromDIP(30));
    flex_sizer->SetFlexibleDirection(wxBOTH);
    flex_sizer->SetNonFlexibleGrowMode(wxFLEX_GROWMODE_SPECIFIED);

    Label *name_title = new Label(top_panel, _L("Name"));
    m_name_value      = new TextInput(top_panel, "", "", "", wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, wxTE_PROCESS_ENTER);

    // Name
    flex_sizer->Add(name_title);
    flex_sizer->Add(m_name_value);

    if (curr_obj->is_multi_extruders())
    {
        Label *extruder_name_title = new Label(top_panel, _L("Extruder"));
        m_comboBox_extruder      = new ::ComboBox(top_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, 0, nullptr, wxCB_READONLY);
        wxArrayString extruder_items;
        extruder_items.push_back(_L(DevPrinterConfigUtil::get_toolhead_display_name(
            curr_obj->printer_type, DEPUTY_EXTRUDER_ID, ToolHeadComponent::Extruder, ToolHeadNameCase::TitleCase, true)));
        extruder_items.push_back(_L(DevPrinterConfigUtil::get_toolhead_display_name(
            curr_obj->printer_type, MAIN_EXTRUDER_ID, ToolHeadComponent::Extruder, ToolHeadNameCase::TitleCase, true)));
        m_comboBox_extruder->Set(extruder_items);
        m_comboBox_extruder->SetSelection(-1);
        m_comboBox_extruder->Bind(wxEVT_COMMAND_COMBOBOX_SELECTED, &NewCalibrationHistoryDialog::on_select_extruder, this);

        flex_sizer->Add(extruder_name_title);
        flex_sizer->Add(m_comboBox_extruder);
    }

    Label *  preset_name_title = new Label(top_panel, _L("Filament"));
    m_comboBox_filament = new ::ComboBox(top_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, 0, nullptr, wxCB_READONLY);

    wxArrayString filament_items = get_all_filaments(obj);
    m_comboBox_filament->Set(filament_items);
    m_comboBox_filament->SetSelection(-1);

    // Filament
    flex_sizer->Add(preset_name_title);
    flex_sizer->Add(m_comboBox_filament);

    // Nozzle ID
    auto rack = curr_obj->GetNozzleSystem()->GetNozzleRack();
    if(rack->IsSupported()){
        Label *nozzle_id_title = new Label(top_panel, _L("Nozzle ID"));
        m_comboBox_nozzle_id   = new ::ComboBox(top_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, 0, nullptr, wxCB_READONLY);
        m_comboBox_nozzle_id->Bind(wxEVT_COMMAND_COMBOBOX_SELECTED, &NewCalibrationHistoryDialog::on_select_nozzle_pos, this);

        if (rack->GetRackType() == DevNozzleRack::RackType::RackType_AB) {
            int r_nozzle_id = obj->GetExtderSystem()->GetExtderById(MAIN_EXTRUDER_ID)->GetNozzleId();
            auto r_nozzle = obj->GetNozzleSystem()->GetExtNozzle(r_nozzle_id);

            if(r_nozzle.IsNormal()){
                m_comboBox_nozzle_id->Append("R", wxNullBitmap, new int{0});
            }
        }

        if (rack->IsDirectConnectedRack()) {
            int head_nozzle_id = obj->GetExtderSystem()->GetExtderById(MAIN_EXTRUDER_ID)->GetNozzleId();
            auto head_nozzle = obj->GetNozzleSystem()->GetExtNozzle(head_nozzle_id);
            int head_home_slot = head_nozzle.GetAddrId().value_or(head_nozzle_id);
            const auto& rack_map = rack->GetRackNozzles();
            for (int idx = 0; idx < rack->GetTotalRackNozzleCount(); ++idx) {
                auto rack_it = rack_map.find(idx);
                if (rack_it != rack_map.end() && rack_it->second.IsNormal()) {
                    m_comboBox_nozzle_id->Append(wxString::Format("%d", idx + 1), wxNullBitmap, new int{0x10 | idx});
                    continue;
                }
                if (idx == head_home_slot && head_nozzle.IsNormal()) {
                    m_comboBox_nozzle_id->Append(wxString::Format("%d", idx + 1), wxNullBitmap, new int{MAIN_EXTRUDER_ID});
                }
            }
        } else {
            for (auto nozzle_item : rack->GetRackNozzles()) {
                if(nozzle_item.second.IsNormal()){
                    m_comboBox_nozzle_id->Append(wxString::Format("%d", nozzle_item.first + 1), wxNullBitmap, new int{0x10 | nozzle_item.first});
                }
            }
        }

        m_comboBox_nozzle_id->SetSelection(-1);
        // multi_extruder default disable
        m_comboBox_nozzle_id->Enable(!obj->is_multi_extruders());
        flex_sizer->Add(nozzle_id_title);
        flex_sizer->Add(m_comboBox_nozzle_id);
    }

    if (support_nozzle_volume(curr_obj)) {
        Label *nozzle_name_title = new Label(top_panel, _L("Nozzle Flow"));
        m_comboBox_nozzle_type   = new ::ComboBox(top_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, 0, nullptr, wxCB_READONLY);
        m_comboBox_nozzle_type->Bind(wxEVT_COMMAND_COMBOBOX_SELECTED, &NewCalibrationHistoryDialog::on_select_nozzle_volume, this);

        for (auto [volume_type, diameters] : CalibUtils::get_supported_nozzle_volume_and_diameters(curr_obj, false)) {
            m_comboBox_nozzle_type->Append(DevNozzle::GetNozzleVolumeTypeStr(volume_type), wxNullBitmap, new int{volume_type});
        }
        m_comboBox_nozzle_type->SetSelection(-1);
        flex_sizer->Add(nozzle_name_title);
        flex_sizer->Add(m_comboBox_nozzle_type);
    }

    Label *nozzle_diameter_title = new Label(top_panel, _L("Nozzle Diameter"));
    m_comboBox_nozzle_diameter = new ::ComboBox(top_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, 0, nullptr, wxCB_READONLY);

    for (int i = 0; i < nozzle_diameter_list.size(); i++)
    {
        auto diameter = nozzle_diameter_list[i];
        m_comboBox_nozzle_diameter->Append(wxString::Format("%1.1f mm", DevNozzle::ToNozzleDiameterFloat(diameter)), wxNullBitmap, new int{diameter});

        if(obj->GetExtderSystem()->GetNozzleDiameterType(0) == diameter){
            m_comboBox_nozzle_diameter->SetSelection(i);
        }
    }

    // Nozzle Diameter
    flex_sizer->Add(nozzle_diameter_title);
    flex_sizer->Add(m_comboBox_nozzle_diameter);

    Label *k_title = new Label(top_panel, _L("Factor K"));
    auto   k_str   = wxString::Format("%.3f", m_new_result.k_value);
    m_k_value      = new TextInput(top_panel, k_str, "", "", wxDefaultPosition, NEW_HISTORY_DIALOG_INPUT_SIZE, wxTE_PROCESS_ENTER);

    // Factor K
    flex_sizer->Add(k_title);
    flex_sizer->Add(m_k_value);

    panel_sizer->Add(flex_sizer);

    panel_sizer->AddSpacer(FromDIP(25));

    auto       btn_sizer = new wxBoxSizer(wxHORIZONTAL);
    Button *   ok_btn  = new Button(top_panel, _L("Ok"));
    StateColor btn_bg_green(std::pair<wxColour, int>(wxColour(27, 136, 68), StateColor::Pressed), std::pair<wxColour, int>(wxColour(61, 203, 115), StateColor::Hovered),
                            std::pair<wxColour, int>(wxColour(0, 174, 66), StateColor::Normal));
    ok_btn->SetBackgroundColour(*wxWHITE);
    ok_btn->SetBackgroundColor(btn_bg_green);
    ok_btn->SetBorderColor(wxColour(0, 174, 66));
    ok_btn->SetTextColor(wxColour("#FFFFFE"));
    ok_btn->SetMinSize(wxSize(-1, FromDIP(24)));
    ok_btn->SetCornerRadius(FromDIP(12));
    Button *cancel_btn = new Button(top_panel, _L("Cancel"));
    cancel_btn->SetBackgroundColour(*wxWHITE);
    cancel_btn->SetMinSize(wxSize(-1, FromDIP(24)));
    cancel_btn->SetCornerRadius(FromDIP(12));
    ok_btn->Bind(wxEVT_BUTTON, &NewCalibrationHistoryDialog::on_ok, this);
    cancel_btn->Bind(wxEVT_BUTTON, &NewCalibrationHistoryDialog::on_cancel, this);
    btn_sizer->AddStretchSpacer();
    btn_sizer->Add(ok_btn);
    btn_sizer->AddSpacer(FromDIP(20));
    btn_sizer->Add(cancel_btn);
    panel_sizer->Add(btn_sizer, 0, wxEXPAND, 0);

    main_sizer->Add(top_panel, 1, wxEXPAND | wxALL, FromDIP(20));

    SetSizer(main_sizer);
    Layout();
    Fit();
    CenterOnParent();

    wxGetApp().UpdateDlgDarkUI(this);
}

int NewCalibrationHistoryDialog::get_nozzle_combo_id_code() const{
    if(!m_comboBox_nozzle_id) return -1;

    auto sel = m_comboBox_nozzle_id->GetSelection();
    if (sel != wxNOT_FOUND) return *(reinterpret_cast<int*>(m_comboBox_nozzle_id->GetClientData(sel)));

    return -1;
}

int NewCalibrationHistoryDialog::get_extruder_id(int extruder_index)
{
    if ((extruder_index != -1) && curr_obj->is_multi_extruders()) {
        return curr_obj->is_main_extruder_on_left() ? extruder_index : (1 - extruder_index);
    }
    return 0;
}

void NewCalibrationHistoryDialog::on_select_extruder(wxCommandEvent &event)
{
    if (!m_comboBox_nozzle_id || !m_comboBox_nozzle_type) return;

    /* select right extruder */
    if (m_comboBox_extruder->GetSelection() == 1)
    {
        m_comboBox_nozzle_id->Enable();

        m_comboBox_nozzle_type->Disable();
        m_comboBox_nozzle_diameter->Disable();
    }
    else
    {
        m_comboBox_nozzle_id->Disable();
        m_comboBox_nozzle_id->SetValue(wxEmptyString);

        m_comboBox_nozzle_type->Enable();
        m_comboBox_nozzle_diameter->Enable();
    }
}

void NewCalibrationHistoryDialog::on_select_nozzle_pos(wxCommandEvent &event)
{
    if (!curr_obj || !m_comboBox_nozzle_id) return;

    auto sel = m_comboBox_nozzle_id->GetSelection();
    if (sel == wxNOT_FOUND) return;

    int pos = *(reinterpret_cast<int *>(m_comboBox_nozzle_id->GetClientData(sel)));

    auto nozzle = curr_obj->get_nozzle_by_id_code(pos);
    if (nozzle.IsNormal()) {
        auto nozzle_flow = nozzle.GetNozzleFlowType();
        m_comboBox_nozzle_type->SetSelection(-1);
        for(unsigned int i=0; i < m_comboBox_nozzle_type->GetCount(); i++) {
            if(DevNozzle::ToNozzleVolumeType(nozzle_flow) == NozzleVolumeType(*(int*)m_comboBox_nozzle_type->GetClientData(i))) {
                m_comboBox_nozzle_type->SetSelection(i);
            }
        }

        auto nozzle_diameter = nozzle.GetNozzleDiameterType();
        m_comboBox_nozzle_diameter->SetSelection(-1);
        for(unsigned int i=0; i < m_comboBox_nozzle_diameter->GetCount(); i++) {
            if(nozzle_diameter == NozzleDiameterType(*(int*)m_comboBox_nozzle_diameter->GetClientData(i))) {
                m_comboBox_nozzle_diameter->SetSelection(i);
            }
        }
    }
}

void NewCalibrationHistoryDialog::on_select_nozzle_volume(wxCommandEvent &event)
{
    if (!curr_obj || !m_comboBox_nozzle_type || !m_comboBox_nozzle_diameter) return;

    auto sel = m_comboBox_nozzle_type->GetSelection();
    if (sel == wxNOT_FOUND) return;

    NozzleVolumeType volume_type = NozzleVolumeType(*(reinterpret_cast<int *>(m_comboBox_nozzle_type->GetClientData(sel))));

    m_comboBox_nozzle_diameter->Clear();

    auto volume_diamters_map = CalibUtils::get_supported_nozzle_volume_and_diameters(curr_obj, false);
    if (volume_diamters_map.find(volume_type) == volume_diamters_map.end()) return;

    for (auto diameter : volume_diamters_map[volume_type]) {
        m_comboBox_nozzle_diameter->Append(wxString::Format("%1.1f mm", DevNozzle::ToNozzleDiameterFloat(diameter)), wxNullBitmap, new int{diameter});
    }

    for (unsigned int i = 0; i < m_comboBox_nozzle_diameter->GetCount(); i++) {
        if (curr_obj->GetExtderSystem()->GetNozzleDiameterType(MAIN_EXTRUDER_ID) == NozzleDiameterType(*(int *) m_comboBox_nozzle_diameter->GetClientData(i))) {
            m_comboBox_nozzle_diameter->SetSelection(i);
        }
    }
}

void NewCalibrationHistoryDialog::on_ok(wxCommandEvent &event)
{
    wxString name = m_name_value->GetTextCtrl()->GetValue();
    if (!CalibUtils::validate_input_name(name))
        return;

    float k = 0.0f;
    if (!CalibUtils::validate_input_k_value(m_k_value->GetTextCtrl()->GetValue(), &k)) {
        MessageDialog msg_dlg(nullptr, wxString::Format(_L("Please input a valid value (K in %.1f~%.1f)"), MIN_PA_K_VALUE, MAX_PA_K_VALUE), wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }
    wxString k_str = wxString::Format("%.3f", k);
    m_k_value->GetTextCtrl()->SetValue(k_str);

    auto   sel          = m_comboBox_nozzle_diameter->GetSelection();
    double nozzle_value = 0.0f;
    if (sel != wxNOT_FOUND) {
        nozzle_value = DevNozzle::ToNozzleDiameterFloat(NozzleDiameterType(*(int *) m_comboBox_nozzle_diameter->GetClientData(sel)));
    } else {
        nozzle_value = DevNozzle::ToNozzleDiameterFloat(NozzleDiameterType::NONE_DIAMETER_TYPE);
        BOOST_LOG_TRIVIAL(warning) << "invalid nozzle diameter type sel";
    }

    std::string filament_name = m_comboBox_filament->GetValue().ToStdString();
    if (filament_name.empty()) {
        MessageDialog msg_dlg(nullptr, _L("The filament must be selected."), wxEmptyString, wxICON_WARNING | wxOK);
        msg_dlg.ShowModal();
        return;
    }

    if (curr_obj->is_multi_extruders()) {
        std::string extruder_name = m_comboBox_extruder->GetValue().ToStdString();
        if (extruder_name.empty()) {
            MessageDialog msg_dlg(nullptr, _L("The extruder must be selected."), wxEmptyString, wxICON_WARNING | wxOK);
            msg_dlg.ShowModal();
            return;
        }
        m_new_result.extruder_id        = get_extruder_id(m_comboBox_extruder->GetSelection());
    }

    if (support_nozzle_volume(curr_obj)) {
        std::string nozzle_name = m_comboBox_nozzle_type->GetValue().ToStdString();
        if (nozzle_name.empty()) {
            MessageDialog msg_dlg(nullptr, _L("The nozzle must be selected."), wxEmptyString, wxICON_WARNING | wxOK);
            msg_dlg.ShowModal();
            return;
        }
        auto sel = m_comboBox_nozzle_type->GetSelection();
        if (sel != wxNOT_FOUND) {
            m_new_result.nozzle_volume_type = NozzleVolumeType(*(int*)m_comboBox_nozzle_type->GetClientData(sel));
        } else {
            m_new_result.nozzle_volume_type = NozzleVolumeType::nvtStandard;
            BOOST_LOG_TRIVIAL(warning) << "invalid nozzle flow type sel";
        }
    }

    int nozzle_pos_id = get_nozzle_combo_id_code();
    std::string nozzle_sn;
    if (nozzle_pos_id != -1) {
        DevNozzle nozzle = curr_obj->get_nozzle_by_id_code(nozzle_pos_id);
        nozzle_sn = nozzle.GetSerialNumber().ToStdString();
    }

    auto filament_item = map_filament_items[m_comboBox_filament->GetValue().ToStdString()];
    std::string filament_id   = filament_item.filament_id;
    std::string setting_id    = filament_item.setting_id;

    m_new_result.name = name.ToUTF8().data();
    m_new_result.k_value  = k;
    m_new_result.tray_id = -1;
    m_new_result.cali_idx = -1;

    m_new_result.nozzle_diameter = nozzle_value;
    m_new_result.filament_id = filament_id;
    m_new_result.setting_id = setting_id;
    m_new_result.nozzle_pos_id = nozzle_pos_id;
    m_new_result.nozzle_sn = nozzle_sn;

    // Check for duplicate names from history
    {
        auto iter = std::find_if(m_history_results.begin(), m_history_results.end(), [this](const PACalibResult &item) {
            bool has_same_name = item.name == m_new_result.name && item.filament_id == m_new_result.filament_id;
            if (curr_obj && curr_obj->is_multi_extruders()) {
                has_same_name &= (item.extruder_id == m_new_result.extruder_id);
            }
            if (support_nozzle_volume(curr_obj)) {
                has_same_name &= (item.nozzle_volume_type == m_new_result.nozzle_volume_type);
            }
            return has_same_name;
        });

        if (iter != m_history_results.end()) {

            wxString duplicate_name_info = wxString::Format(_L("There is already a historical calibration result with the same name: %s. Only one of the results with the same name "
                                                      "is saved. Are you sure you want to override the historical result?"), from_u8(m_new_result.name));

            duplicate_name_info = wxString::Format(_L("Within the same extruder, the name(%s) must be unique when the filament type, nozzle diameter, and nozzle flow are the same.\n"
                                                      "Are you sure you want to override the historical result?"), from_u8(m_new_result.name));

            MessageDialog msg_dlg(nullptr, duplicate_name_info, wxEmptyString, wxICON_WARNING | wxYES_NO);
            if (msg_dlg.ShowModal() != wxID_YES)
                return;
        }
    }

    try {
        json js;
        js["cali_type"]     = "cali_new_pa";
        js["nozzle_diameter"]     = m_new_result.nozzle_diameter;
        js["filament_id"]         = m_new_result.filament_id;
        js["printer_type"]        = curr_obj->printer_type;

        NetworkAgent *agent = GUI::wxGetApp().getAgent();
        if (agent) agent->track_event("cali", js.dump());
    } catch (...) {
        BOOST_LOG_TRIVIAL(warning) << current_exception_message();
    }

    CalibUtils::set_PA_calib_result({m_new_result}, true);

    EndModal(wxID_OK);
}

void NewCalibrationHistoryDialog::on_cancel(wxCommandEvent &event)
{
    EndModal(wxID_CANCEL);
}

} // namespace GUI
} // namespace Slic3r
