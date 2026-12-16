#ifndef slic3r_GUI_CalibrationWizardPresetPage_hpp_
#define slic3r_GUI_CalibrationWizardPresetPage_hpp_

#include "CalibrationWizardPage.hpp"
#include "DeviceCore/DevNozzleSystem.h"

#ifdef __WXOSX__
#include <chrono>
#include <unordered_map>
#endif

namespace Slic3r { namespace GUI {

enum CaliPresetStage {
    CALI_MANULA_STAGE_NONE = 0,
    CALI_MANUAL_STAGE_1,
    CALI_MANUAL_STAGE_2,
};

enum FlowRatioCaliSource {
    FROM_PRESET_PAGE = 0,
    FROM_COARSE_PAGE,
};

class CalibrationPresetPage;
class FilamentExtendComboBox;

/* Carries a subams radio click up to the page so it can enforce page-wide
   single-selection in CALI_MODEL_SINGLE mode. */
wxDECLARE_EVENT(EVT_SUBAMS_RADIO_SELECTED, wxCommandEvent);

class SubAmsPopup : public PopupWindow
{
public:
    SubAmsPopup(wxWindow* parent);

    void SetData(MachineObject* obj,
                 const std::map<int, DynamicPrintConfig>& fila_ams_list,
                 CalibrationFilamentMode mode,
                 FilamentExtendComboBox* owner,
                 const std::set<DevAmsSlotId>& slots = {});
    void PopupAt(wxWindow* anchor);
    void msw_rescale();

    FilamentExtendComboBox* GetOwner() const { return m_owner; }
    /* Page-driven visual sync used when another fcb claims the radio under SINGLE mode. */
    void ClearAllRadioVisuals();

protected:
    void Dismiss() override;

private:
#ifdef __WXOSX__
    /* PopupWindow's forwarding never wakes a native toggle's Cocoa layer, so wxEVT_TOGGLEBUTTON
       never fires in a popup (STUDIO-17396); re-emit it from raw mouse events instead. */
    bool TryToggleOSX(wxBitmapToggleButton* btn);
    void OnLeftUpOSX(wxMouseEvent& evt);
    std::unordered_map<wxBitmapToggleButton*, std::chrono::steady_clock::time_point> m_osx_last_click;
    void OnActivateAppOSX(wxActivateEvent& evt);
    bool m_activate_app_bound{false};
#endif

    // Size the popup to the anchor's width / content height and place it right below the anchor.
    void FitToAnchor(wxWindow* anchor);

    wxScrolledWindow*           m_scroll{nullptr};
    wxBoxSizer*                 m_list_sizer{nullptr};
    FilamentComboBoxList        m_fcb_list;

    FilamentExtendComboBox*     m_owner{nullptr};
    bool                        m_combo_dropdown_open{false};
};

class CaliPresetCaliStagePanel : public wxPanel
{
public:
    CaliPresetCaliStagePanel(wxWindow* parent,
        wxWindowID id = wxID_ANY,
        const wxPoint& pos = wxDefaultPosition,
        const wxSize& size = wxDefaultSize,
        long style = wxTAB_TRAVERSAL);
    void create_panel(wxWindow* parent);

    void msw_rescale();

    void set_cali_stage(CaliPresetStage stage, float value);
    void get_cali_stage(CaliPresetStage& stage, float& value);

    void set_flow_ratio_value(float flow_ratio);
    void set_parent(CalibrationPresetPage* parent) { m_stage_panel_parent = parent; }
    void set_flow_ratio_calibration_type(FlowRatioCalibrationType type);
protected:
    CaliPresetStage m_stage;
    wxBoxSizer*   m_top_sizer;
    wxRadioButton* m_complete_radioBox;
    wxRadioButton* m_fine_radioBox;
    TextInput *    flow_ratio_input;
    wxPanel*       input_panel;
    float m_flow_ratio_value;
    CalibrationPresetPage* m_stage_panel_parent;
};

class CaliComboBox : public wxPanel
{
public:
    CaliComboBox(wxWindow *parent,
        wxString title,
        wxArrayString values,
        int default_index = 0,  // default delected id
        std::function<void(wxCommandEvent &)> on_value_change = nullptr,
        wxWindowID id = wxID_ANY,
        const wxPoint& pos = wxDefaultPosition,
        const wxSize& size = wxDefaultSize,
        long style = wxTAB_TRAVERSAL);

    int get_selection() const;
    wxString get_value() const;
    void set_values(const wxArrayString& values);

private:
    wxBoxSizer* m_top_sizer;
    wxString m_title;
    ComboBox* m_combo_box;
    std::function<void(wxCommandEvent&)> m_on_value_change_call_back;
};

class CaliPresetWarningPanel : public wxPanel
{
public:
    CaliPresetWarningPanel(wxWindow* parent,
        wxWindowID id = wxID_ANY,
        const wxPoint& pos = wxDefaultPosition,
        const wxSize& size = wxDefaultSize,
        long style = wxTAB_TRAVERSAL);

    void create_panel(wxWindow* parent);

    void set_warning(wxString text);

    void set_color(wxColour color);

protected:
    wxBoxSizer*   m_top_sizer;
    Label* m_warning_text;
};

class CaliPresetTipsPanel : public wxPanel
{
public:
    CaliPresetTipsPanel(wxWindow* parent,
        wxWindowID id = wxID_ANY,
        const wxPoint& pos = wxDefaultPosition,
        const wxSize& size = wxDefaultSize,
        long style = wxTAB_TRAVERSAL);

    void create_panel(wxWindow* parent);

    void set_params(int nozzle_temp, int bed_temp, float max_volumetric);
    void get_params(int& nozzle_temp, int& bed_temp, float& max_volumetric);
protected:
    wxBoxSizer*     m_top_sizer;
    TextInput*      m_nozzle_temp;
    Label*   m_bed_temp;
    TextInput*      m_max_volumetric_speed;
};

class CaliPresetCustomRangePanel : public wxPanel
{
public:
    CaliPresetCustomRangePanel(wxWindow* parent,
        int input_value_nums = 3,
        wxWindowID id = wxID_ANY,
        const wxPoint& pos = wxDefaultPosition,
        const wxSize& size = wxDefaultSize,
        long style = wxTAB_TRAVERSAL);

    void create_panel(wxWindow* parent);

    void msw_rescale();

    void set_unit(wxString unit);
    void set_titles(wxArrayString titles);
    void set_values(wxArrayString values);
    wxArrayString get_values();

protected:
    wxBoxSizer*     m_top_sizer;
    int                       m_input_value_nums;
    std::vector<Label*> m_title_texts;
    std::vector<TextInput*>    m_value_inputs;
};

enum CaliPresetPageStatus
{
    CaliPresetStatusInit = 0,
    CaliPresetStatusNormal,
    CaliPresetStatusNoUserLogin,
    CaliPresetStatusInvalidPrinter,
    CaliPresetStatusConnectingServer,
    CaliPresetStatusInUpgrading,
    CaliPresetStatusInSystemPrinting,
    CaliPresetStatusInColdPull,
    CaliPresetStatusInPrinting,
    CaliPresetStatusLanModeNoSdcard,
    CaliPresetStatusNoSdcard,
    CaliPresetStatusNeedForceUpgrading,
    CaliPresetStatusNeedConsistencyUpgrading,
    CaliPresetStatusUnsupportedPrinter,
    CaliPresetStatusInConnecting,
    CaliPresetStatusFilamentIncompatible,
    CaliPresetStatusLanModeSDcardNotAvailable,
    CaliPresetStatusDifferentNozzleDiameters
};

struct CaliFilamentInfo
{
    Preset *    filament_preset{nullptr};
    int         nozzle_pos_id{-1};
    std::string nozzle_sn;

    int         extruder_id{-1};
    int         tray_id{-1};

    CaliFilamentInfo() {}
    CaliFilamentInfo(Preset *preset, int nozzle_pos_id_, const std::string &nozzle_sn_, int extruder_id_, int tray_id_)
        : filament_preset(preset), nozzle_pos_id(nozzle_pos_id_), nozzle_sn(nozzle_sn_), extruder_id(extruder_id_), tray_id(tray_id_)
    {}
};

class CalibrationPresetPage : public CalibrationWizardPage
{
public:
    CalibrationPresetPage(wxWindow* parent,
        CalibMode cali_mode,
        bool custom_range = false,
        wxWindowID id = wxID_ANY,
        const wxPoint& pos = wxDefaultPosition,
        const wxSize& size = wxDefaultSize,
        long style = wxTAB_TRAVERSAL);

    void create_page(wxWindow* parent);

    void update_print_status_msg(wxString msg, bool is_warning);
    wxString format_text(wxString& m_msg);
    void stripWhiteSpace(std::string& str);
    void update_priner_status_msg(wxString msg, bool is_warning);
    void update(MachineObject* obj) override;
    void update_flow_ratio_type(FlowRatioCalibrationType type) { if(curr_obj) curr_obj->GetCalib()->SetFlowRatioCalibType(type); }

    void on_device_connected(MachineObject* obj) override;

    void update_print_error_info(int code, const std::string& msg, const std::string& extra) { m_sending_panel->update_print_error_info(code, msg, extra); }

    void set_cali_filament_mode(CalibrationFilamentMode mode) override;

    void set_cali_method(CalibrationMethod method) override;

    void on_cali_start_job();

    void on_cali_finished_job();

    void on_cali_cancel_job();

    void init_with_machine(MachineObject* obj);

    void sync_ams_info(MachineObject* obj);

    void select_default_compatible_filament();

    int get_index_by_extruder_tray_id(int extruder_id, int tray_id);

    // Assign continuous model indices to rack direct slots / sub-AMS rows, stored on the fcbs.
    void assign_rack_model_indices();

    std::vector<SelectedFilamentInfo> get_selected_filament_combobox();

    // key is tray_id
    std::vector<CaliFilamentInfo> get_selected_filaments();

    std::map<int, DynamicPrintConfig> get_filament_ams_list() const { return m_filament_ams_list; }

    void get_preset_info(
        float& nozzle_dia,
        BedType& plate_type);

    void get_cali_stage(CaliPresetStage& stage, float& value);

    std::shared_ptr<ProgressIndicator> get_sending_progress_bar() {
        return m_sending_panel->get_sending_progress_bar();
    }

    Preset* get_printer_preset(MachineObject* obj, float nozzle_value);
    Preset* get_print_preset(float nozzle_value);
    std::string get_print_preset_name(float nozzle_value);

    wxArrayString get_custom_range_values();
    CalibMode     get_pa_cali_method();

    CaliPresetPageStatus get_page_status() { return m_page_status; }
    MachineObject* get_current_object() { return curr_obj; }
    void msw_rescale() override;
    void on_sys_color_changed() override;

    // For extruder ids 0/1 returns the UI combo value; for rack nozzle codes (>=0x10) returns the
    // actual nozzle diameter. (extruder_id == nozzle_pos_id for non-rack machines.)
    float get_nozzle_diameter(int nozzle_pos_id) const;
    NozzleVolumeType get_nozzle_volume_type(int extruder_id) const;
    ExtruderType get_extruder_type(int extruder_id) const;

    // Cached per printer preset name for one refresh pass (sync_ams_info clears it): set_calibrate_printer
    // rescans all filament presets on every call.
    const std::set<std::string>& get_calibrate_filament_names(const std::string& printer_preset_name);

protected:
    void create_selection_panel(wxWindow* parent);
    void create_filament_list_panel(wxWindow* parent);
    void create_rack_nozzle_panel(wxWindow* parent);
    wxSizer* create_ams_items_sizer(wxPanel* ams_preview_panel, std::vector<AMSPreview*> &ams_preview_list, std::vector<AMSinfo> &ams_info, ExtruderRole role);
    wxSizer* create_slot_items_sizer(wxPanel* slot_items_panel, FilamentComboBoxList& filament_comboBox_list, ExtruderRole extuder_role);
    wxSizer* create_rack_items_sizer(wxPanel* rack_items_panel, FilamentComboBoxList& rack_filament_comboBox_list);
    void update_rack_filament_combobox(MachineObject* obj);

    void manage_filament_radio_btn(FilamentComboBox* selected_fcb);

    void init_selection_values();

    void update_nozzle_id_combox();

    void on_select_nozzle(wxCommandEvent& evt);
    void on_select_plate_type(wxCommandEvent& evt);

    void on_choose_ams(wxCommandEvent& event);
    void on_choose_ext_spool(wxCommandEvent& event);

    void on_select_tray(wxCommandEvent& event);

    void on_subams_click(wxCommandEvent& event);
    void on_subams_radio_selected(wxCommandEvent& event);

    void on_switch_ams(std::string ams_id = "");

    void on_recommend_input_value();

    void check_nozzle_diameter_for_auto_cali();
    void check_filament_compatible();
    bool is_filaments_compatiable(const std::vector<CaliFilamentInfo>& prests);
    bool is_filament_in_blacklist(const CaliFilamentInfo& fila_info, std::string& error_tips);
    bool is_filaments_compatiable(const std::vector<CaliFilamentInfo> &prests,
        int& bed_temp,
        std::string& incompatiable_filament_name,
        std::string& error_tips);

    void check_filament_cali_reliability(const std::vector<Preset *> &prests);

    float get_nozzle_value();

    void update_slots_panel(FilamentComboBoxList& fila_combox_list, const std::string& ams_id, std::map<int, DynamicPrintConfig>& fila_ams_list);

    void update_plate_type_collection(CalibrationMethod method);
    void update_combobox_filaments(MachineObject* obj);
    void update_show_status();
    void update_sync_button_status();
    void show_status(CaliPresetPageStatus status);
    void Enable_Send_Button(bool enable);
    bool is_blocking_printing();
    bool need_check_sdcard(MachineObject* obj);

    void disable_bowden_extuder_auto_dyn_cali(wxWindow* cali_panel);
    std::vector<std::pair<wxString, int>> make_nozzles_info(const DevNozzle& r_nozzle, const std::map<int, DevNozzle>& nozzle_map, const NozzleDiameterType& nozzle_diameter, const std::vector<NozzleFlowType>& nozzle_flows);

    std::map<std::string, std::pair<bool, wxString>> m_tips_map;
    void init_filament_list_tips();
    wxString get_filament_tips();

    CaliPresetPageStatus  get_status() { return m_page_status; }

    CaliPageStepGuide* m_step_panel{ nullptr };
    CaliComboBox *            m_pa_cali_method_combox{nullptr};
    CaliPresetCaliStagePanel* m_cali_stage_panel { nullptr };
    wxPanel*                  m_selection_panel { nullptr };
    wxPanel*                  m_filament_from_panel { nullptr };
    Label*                    m_filament_list_tips{ nullptr };
    wxPanel*                  m_filament_list_panel { nullptr };
    wxPanel*                  m_rack_nozzle_panel { nullptr };
    CaliPresetWarningPanel*   m_warning_panel{nullptr};
    CaliPresetWarningPanel*   m_error_panel { nullptr };
    CaliPresetCustomRangePanel* m_custom_range_panel { nullptr };
    CaliPresetTipsPanel*      m_tips_panel { nullptr };
    CaliPageSendingPanel*     m_sending_panel { nullptr };

    wxBoxSizer* m_top_sizer;

    // m_selection_panel widgets
    ComboBox*       m_comboBox_nozzle_dia;
    ComboBox*       m_comboBox_nozzle_volume;
    ComboBox*       m_comboBox_bed_type;
    ComboBox*       m_comboBox_process;

    std::vector<BedType> m_displayed_bed_types;

    void update_extruder_filament_combobox(ExtruderRole role, const std::string &ams_id);

    // multi_extruder
    void create_multi_extruder_filament_list_panel(wxWindow *parent);
    void on_select_nozzle_volume_type(wxCommandEvent &evt, size_t extruder_id);

    Button *m_btn_sync{nullptr};
    Label* m_sync_button_text;

    wxPanel*    m_single_nozzle_info_panel{nullptr};
    wxPanel*    m_multi_nozzle_info_panel{nullptr};
    wxPanel*    m_multi_exutrder_filament_list_panel{nullptr};

    ComboBox * m_left_comboBox_nozzle_dia;
    ComboBox * m_right_comboBox_nozzle_dia;
    ComboBox * m_left_comboBox_nozzle_volume;
    ComboBox * m_right_comboBox_nozzle_volume;

    wxPanel*    m_single_ams_preview_panel{nullptr};
    wxPanel*    m_main_ams_preview_panel{nullptr};
    wxPanel*    m_deputy_ams_preview_panel{nullptr};
    wxPanel*    m_single_ams_items_panel{nullptr};
    wxPanel*    m_main_ams_items_panel{nullptr};
    wxPanel*    m_deputy_ams_items_panel{nullptr};

    std::vector<AMSPreview *> m_single_ams_preview_list;
    std::vector<AMSPreview *> m_main_ams_preview_list;
    std::vector<AMSPreview *> m_deputy_ams_preview_list;
    FilamentComboBoxList      m_single_filament_comboBox_list;
    FilamentComboBoxList      m_main_filament_comboBox_list;
    FilamentComboBoxList      m_deputy_filament_comboBox_list;

    std::unordered_map<int, int> m_ams_id_to_extruder_id_map;
    std::vector<NozzleVolumeType> m_extruder_nozzle_types;
    // printer preset name -> compatible filament preset names (see get_calibrate_filament_names)
    std::map<std::string, std::set<std::string>> m_calibrate_filament_names;
    bool                          m_main_extruder_on_left{true};

    wxBoxSizer* m_multi_extruder_ams_panel_sizer;
    wxBoxSizer *       m_multi_exturder_ams_sizer;
    wxStaticBoxSizer * m_main_sizer;
    wxStaticBoxSizer * m_deputy_sizer;
    wxStaticBoxSizer * m_left_nozzle_volume_type_sizer;
    wxStaticBoxSizer * m_right_nozzle_volume_type_sizer;
    wxPanel*           m_main_filament_cali_panel;
    wxPanel*           m_deputy_filament_cali_panel;

    Label*          m_nozzle_diameter_tips{nullptr};

    ScalableButton*      m_ams_sync_button;
    FilamentComboBoxList m_filament_comboBox_list;
    FilamentComboBoxList m_rack_filament_comboBox_list;

    /* One SubAmsPopup shared by all rack slots (only one popup is ever visible). Lazily created on
       first on_subams_click; each click re-targets it via SetData(owner=clicked slot). Lifetime is
       owned by its wx parent (the page). Replaces the old per-slot popups to cut popup/HWND count. */
    SubAmsPopup*         m_shared_subams_popup{nullptr};

    // for update filament combobox, key : tray_id
    std::map<int, DynamicPrintConfig> m_filament_ams_list;

    CaliPresetPageStatus    m_page_status { CaliPresetPageStatus::CaliPresetStatusInit };
    bool                    m_stop_update_page_status{ false };

    bool m_show_custom_range { false };
    bool m_has_filament_incompatible { false };
    MachineObject* curr_obj { nullptr };

};

class MaxVolumetricSpeedPresetPage : public CalibrationPresetPage
{
public:
    MaxVolumetricSpeedPresetPage(wxWindow *     parent,
                                 CalibMode      cali_mode,
                                 bool           custom_range = false,
                                 wxWindowID     id           = wxID_ANY,
                                 const wxPoint &pos          = wxDefaultPosition,
                                 const wxSize & size         = wxDefaultSize,
                                 long           style        = wxTAB_TRAVERSAL);
};

}} // namespace Slic3r::GUI

#endif
