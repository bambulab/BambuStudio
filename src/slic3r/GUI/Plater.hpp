#ifndef slic3r_Plater_hpp_
#define slic3r_Plater_hpp_

#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>
#include <boost/filesystem/path.hpp>

#include <wx/panel.h>
// BBS
#include <wx/notebook.h>

#include "Selection.hpp"

#include "libslic3r/enum_bitmask.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "Jobs/Job.hpp"
#include "Jobs/Worker.hpp"
#include "Search.hpp"
#include "PartPlate.hpp"
#include "GUI_App.hpp"
#include "Jobs/PrintJob.hpp"
#include "Jobs/SendJob.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/Calib.hpp"
#include "libslic3r/FlushVolCalc.hpp"
#include "ExtruderHelpers.hpp"

#define FILAMENT_SYSTEM_COLORS_NUM      16

class wxButton;
class ScalableButton;
class wxScrolledWindow;
class wxString;
class ComboBox;
class Button;

namespace Slic3r {
class BackgroundSlicingProcess;
class HelioBackgroundProcess;
struct HelioMaterialInput;
class BuildVolume;
class Model;
class ModelObject;
enum class ModelObjectCutAttribute : int;
using ModelObjectCutAttributes = enum_bitmask<ModelObjectCutAttribute>;
class ModelInstance;
class Print;
class SLAPrint;
//BBS: add partplatelist and SlicingStatusEvent
class PartPlateList;
class SlicingStatusEvent;
class HelioCompletionEvent;
class HelioActionEvent;
enum SLAPrintObjectStep : unsigned int;
enum class ConversionType : int;
class DevAms;
namespace csg {
enum class BooleanFailReason;
}
using ModelInstancePtrs = std::vector<ModelInstance*>;


namespace UndoRedo {
    class Stack;
    enum class SnapshotType : unsigned char;
    struct Snapshot;
}

namespace GUI {
struct PendingNozzleMigration;
struct QueuePrintContext;
struct SyncResult; // SyncAmsDialog.hpp; returned by the sync-dialog helper, defined for Plater.cpp
class MainFrame;
class ConfigOptionsGroup;
class ObjectSettings;
class ObjectLayers;
class ObjectList;
class GLCanvas3D;
class Mouse3DController;
class NotificationManager;

inline constexpr int kSidebarContextMenuFilamentId = -2;
class DailyTipsWindow;
struct Camera;
class GLToolbar;
class PlaterPresetComboBox;
class PartPlateList;
class SyncNozzleAndAmsDialog;
class FinishSyncAmsDialog;
class Bed3D;
using t_optgroups = std::vector <std::shared_ptr<ConfigOptionsGroup>>;

class Plater;
enum class ActionButtonType : int;

#define EVT_PUBLISHING_START        1
#define EVT_PUBLISHING_STOP         2

//BBS: add EVT_SLICING_UPDATE declare here
wxDECLARE_EVENT(EVT_SLICING_UPDATE, Slic3r::SlicingStatusEvent);
wxDECLARE_EVENT(EVT_PUBLISH,        wxCommandEvent);
wxDECLARE_EVENT(EVT_OPEN_PLATESETTINGSDIALOG,        wxCommandEvent);

// Explanation of int param
// Bit 0: 1 = automatic mode, 0 = manual mode.
// Bit 1: 1 = need auto slicing(from preview page), 0 = not need auto slicing.
wxDECLARE_EVENT(EVT_OPEN_FILAMENT_MAP_SETTINGS_DIALOG, wxCommandEvent);
wxDECLARE_EVENT(EVT_REPAIR_MODEL,        wxCommandEvent);
wxDECLARE_EVENT(EVT_FILAMENT_COLOR_CHANGED,        wxCommandEvent);
wxDECLARE_EVENT(EVT_INSTALL_PLUGIN_NETWORKING,        wxCommandEvent);
wxDECLARE_EVENT(EVT_INSTALL_PLUGIN_HINT,        wxCommandEvent);
// EVT_UPDATE_PLUGINS_WHEN_LAUNCH: declared in NotificationManager.hpp (used by basic_notifications).
wxDECLARE_EVENT(EVT_PREVIEW_ONLY_MODE_HINT,        wxCommandEvent);
wxDECLARE_EVENT(EVT_GLCANVAS_COLOR_MODE_CHANGED,   SimpleEvent);
wxDECLARE_EVENT(EVT_ENABLE_GCODE_OPTION_ITEM_CHANGED, SimpleEvent);
wxDECLARE_EVENT(EVT_OBJECTS_PREVIEW_CHANGED, SimpleEvent);
wxDECLARE_EVENT(EVT_PRINT_FROM_SDCARD_VIEW,   SimpleEvent);
wxDECLARE_EVENT(EVT_CREATE_FILAMENT, SimpleEvent);
wxDECLARE_EVENT(EVT_MODIFY_FILAMENT, SimpleEvent);
wxDECLARE_EVENT(EVT_ADD_FILAMENT, SimpleEvent);
wxDECLARE_EVENT(EVT_DEL_FILAMENT, SimpleEvent);
wxDECLARE_EVENT(EVT_NOTICE_CHILDE_SIZE_CHANGED, SimpleEvent);
wxDECLARE_EVENT(EVT_NOTICE_FULL_SCREEN_CHANGED, IntEvent);
using ColorEvent = Event<wxColour>;
wxDECLARE_EVENT(EVT_ADD_CUSTOM_FILAMENT, ColorEvent);
wxDECLARE_EVENT(EVT_SWITCH_TO_PREPARE_TAB, wxCommandEvent);

// helio
wxDECLARE_EVENT(EVT_HELIO_PROCESSING_COMPLETED, HelioCompletionEvent);
wxDECLARE_EVENT(EVT_HELIO_PROCESSING_STARTED, HelioActionEvent);
wxDECLARE_EVENT(EVT_HELIO_INPUT_DLG, SimpleEvent);
// end helio
wxDECLARE_EVENT(EVT_GCODE_VIEWER_CHANGED, SimpleEvent);

const wxString DEFAULT_PROJECT_NAME = "Untitled";

enum class MultiDiameterPresetMigrationResult
{
    NotHandled, // Continue with the normal preset-switch path.
    Applied,    // Migration and preset switching completed successfully.
    Aborted,    // Stop the switch because it was cancelled or failed.
};

class Sidebar : public wxPanel
{
    ConfigOptionMode    m_mode;
    Button *         btn_sync{nullptr};
    ScalableButton *  ams_btn{nullptr};
    bool                                    m_last_slice_state = false;
    SyncNozzleAndAmsDialog*                 m_sna_dialog{nullptr};
    FinishSyncAmsDialog*                    m_fna_dialog{nullptr};
    std::vector<BedType>                    m_cur_combox_bed_types;
    std::string                             m_cur_image_bed_type;
    int                                     m_last_combo_bedtype_count{0};
    bool                                    m_begin_sync_printer_status{false};

    void update_sync_ams_btn_enable(wxUpdateUIEvent &e);

    /**
     * \brief Run the Sync-AMS dialog modally and return its result.
     *
     * Unsaved filament preset edits are discarded only after the user confirms. Without objects on any plate
     * there is nothing to map, so no dialog opens and the result asks for a direct sync.
     *
     * \param deferrable  true when the app suggested the sync; the dialog then offers "Later" instead of "Cancel"
     * \return the result; \c dlg_res is \c wxID_CANCEL when the user cancels
     */
    SyncResult run_sync_dialog(bool deferrable);

    /**
     * \brief Switch multi-diameter mode, running every follow-up step the mode selector needs.
     *
     * Moves the printer preset and writes the mode, keeps or restores the per-slot nozzle selections and
     * refreshes everything that reads the mode. The mode selector is rolled back when the switch fails.
     *
     * \param enabled         the mode to switch to
     * \param target_printer  printer preset to land on, or nothing for the default/remembered target
     * \return whether the project ended up in the requested mode
     */
    bool switch_multi_nozzle_diameter_mode(bool enabled,
                                           const std::optional<std::string> &target_printer = std::nullopt);

public:
    enum DockingState { None, Left, Right };
    Sidebar(Plater *parent);
    Sidebar(Sidebar &&) = delete;
    Sidebar(const Sidebar &) = delete;
    Sidebar &operator=(Sidebar &&) = delete;
    Sidebar &operator=(const Sidebar &) = delete;
    ~Sidebar();

    void on_enter_image_printer_bed(wxMouseEvent &evt);
    void on_leave_image_printer_bed(wxMouseEvent &evt);
    void on_change_color_mode(bool is_dark);
    void create_printer_preset();
    void init_filament_combo(PlaterPresetComboBox **combo, const int filament_idx);
    void remove_unused_filament_combos(const size_t current_extruder_count);
    void refresh_filament_diameter_buttons(bool validate_selections = false);
    // Coalesce startup / recreate_GUI diameter+combo refreshes into one call after
    // plater_on_config_change_suspended is cleared.
    void flush_pending_filament_ui_refresh();
    void sync_multi_nozzle_mode_from_project();
    /**
     * \brief Pick a printer preset that belongs to the other multi-diameter mode.
     *
     * Switches the mode the way the mode selector does, landing on the canonical printer in multi-diameter
     * mode or on \p printer_name in single-diameter mode.
     *
     * \param printer_name  the printer preset to land on
     * \param to_multi      the mode the preset belongs to, i.e. the mode to switch to
     */
    void select_printer_across_multi_nozzle_mode(const std::string &printer_name, bool to_multi);
    // Switch between two multi-diameter printer models. Empty projects land on the target's default
    // single-diameter preset; non-empty projects prompt when the target cannot preserve every nozzle
    // exactly or the project exceeds its physical nozzle capacity.
    MultiDiameterPresetMigrationResult try_migrate_multi_diameter_printer_preset(std::string preset_name);
    // Leave a user/project process of the other multi-diameter mode for the machine's default process.
    void replace_mismatched_process_for_multi_nozzle_mode();
    void set_bed_by_curr_bed_type(AppConfig *config);
    void update_all_preset_comboboxes();
    //void update_partplate(PartPlateList& list);
    void update_presets(Slic3r::Preset::Type preset_type);
    //BBS
    const std::vector<BedType>& get_cur_combox_bed_types() { return m_cur_combox_bed_types; }
    void update_presets_from_to(Slic3r::Preset::Type preset_type, std::string from, std::string to);
    bool set_bed_type(const std::string& bed_type_name);
    void save_bed_type_to_config(const std::string &bed_type_name);
    BedType get_cur_select_bed_type();
    std::string get_cur_select_bed_image(bool& exist);
    void set_bed_type_accord_combox(BedType bed_type);
    bool reset_bed_type_combox_choices(bool is_sidebar_init = false);
    bool use_default_bed_type(bool is_bbl_preset = true);
    void change_top_border_for_mode_sizer(bool increase_border);
    /**
     * \brief The narrowest the docked sidebar may be dragged without clipping its controls.
     */
    int  min_width() const;
    void msw_rescale();
    void sys_color_changed();
    void search();
    void jump_to_option(size_t selected);
    void jump_to_option(const std::string& opt_key, Preset::Type type, const std::wstring& category);
    // BBS. Add filament_added() method.
    void on_filament_count_change(size_t num_filaments);
    void on_filaments_delete(size_t filament_id);

    void add_filament();
    /**
     * \brief Delete a project filament and remap everything that references it.
     *
     * \param filament_id          0-based filament to delete; size_t(-1) deletes the last one
     * \param replace_filament_id  0-based filament that takes over the references ("Merge with"),
     *                             or -1 to reset them to the first remaining filament
     * \param confirm_if_used      ask the user before deleting a filament a model or mixed filament uses.
     *                             Pass false when the caller has already confirmed the delete, e.g. filament sync.
     */
    void delete_filament(size_t filament_id = size_t(-1), int replace_filament_id = -1, bool confirm_if_used = true);
    // Whether a model or mixed filament references this physical filament (0 base).
    bool is_filament_referenced(size_t filament_id) const;
    void change_filament(size_t from_id, size_t to_id);  // 0 base
    void edit_filament();
    void add_custom_filament(wxColour new_col, const std::string& preset_name = std::string(), bool skip_preset_validation = false, int inherit_nozzle_from = -1);
    // Batch-add physical filaments (physical-first). Returns the starting physical
    // index, or size_t(-1) if nothing was added. Truncates to MAX_PHYSICAL_FILAMENT_COUNT physicals.
    // inherit_nozzle_from: when >= 0 in multi-diameter mode, copy that slot's
    // diameter/flow onto the new physicals (color-decompose of a 0.4 source).
    // multi_colours: optional, aligned with items. {colour list, is_gradient} for
    // gradient / multi-colour filaments; lists shorter than 2 keep the single colour.
    size_t add_custom_filaments(const std::vector<std::pair<wxColour, std::string>>& items, int inherit_nozzle_from = -1,
                                const std::vector<std::pair<std::vector<std::string>, bool>>& multi_colours = {});
    void scroll_filament_area_to_bottom();
    void scroll_mixed_filament_area_to_bottom();
    bool is_new_project_in_gcode3mf();
    // BBS
    void on_bed_type_change(BedType bed_type);
    void load_ams_list(MachineObject* obj);
    std::map<int, DynamicPrintConfig> build_filament_ams_list(MachineObject* obj);
    void sync_ams_list(bool is_from_big_sync_btn = false);
    bool sync_extruder_list();
    // Arms the next sync_extruder_list() with the nozzle migration the user confirmed in
    // SyncPresetWithPrinterDialog. Consumed once; a sync that runs without it migrates nothing.
    void arm_nozzle_migration(const PendingNozzleMigration &migration);
    // Drops keys from the single-diameter process edits stashed while multi-diameter mode is on, so leaving the
    // mode does not restore them over a value written since.
    void forget_stashed_process_edits(const std::vector<std::string> &keys);
    void update_sync_status(const MachineObject* obj);
    int get_sidebar_pos_right_x();
    void on_size(SimpleEvent &e);
    void on_full_screen(IntEvent &);
    void get_big_btn_sync_pos_size(wxPoint &pt, wxSize &size);
    void get_small_btn_sync_pos_size(wxPoint &pt, wxSize &size);
    void set_extruder_nozzle_count(int extruder_id, int nozzle_count);
    void reset_fila_switch();
    void enable_nozzle_count_edit(bool enable);
    void enable_purge_mode_btn(bool enable);
    void open_extruder_settings_dialog();

    PlaterPresetComboBox *  printer_combox();
    ObjectList*             obj_list();
    ObjectSettings*         obj_settings();
    ObjectLayers*           obj_layers();
    wxPanel*                scrolled_panel();
    wxPanel* print_panel();
    wxPanel* filament_panel();

    ConfigOptionsGroup*     og_freq_chng_params(const bool is_fff);
    wxButton*               get_wiping_dialog_button();
    void                    set_flushing_volume_warning(const bool flushing_volume_modify);

    // BBS
    void                    enable_buttons(bool enable);
    void                    set_btn_label(const ActionButtonType btn_type, const wxString& label) const;
    bool                    show_reslice(bool show) const;
	bool                    show_export(bool show) const;
	bool                    show_send(bool show) const;
    bool                    show_eject(bool show)const;
	bool                    show_export_removable(bool show) const;
	bool                    get_eject_shown() const;
    bool                    is_multifilament();
    void                    deal_btn_sync();
    void                    pop_sync_nozzle_and_ams_dialog();
    void                    pop_finsish_sync_ams_dialog();
    void                    update_mode();
    bool                    is_collapsed();
    void                    collapse(bool collapse);
    bool                    is_fila_switch_ready();
    // Rebuild the options searcher. Pass a mode to include options up to that mode regardless
    // of the current view mode (e.g. comAdvanced when transferring modified options between
    // presets, so options hidden in Simple mode are still compared); omit to use the view mode.
    void                    update_searcher(std::optional<ConfigOptionMode> mode = std::nullopt);
    void                    update_ui_from_settings();
	bool                    show_object_list(bool show) const;
    void                    finish_param_edit();

    /**
     * @brief Automatically calculates flushing volumes
     * @param filament_idx Specifies the filament index to calculate. -1 indicates all filament indices.
     * @param extruder_id Specifies the extruder id to calculate. -1 indicates all extruders indices.
     */
    void                    auto_calc_flushing_volumes(const int filament_idx = -1, const int extruder_id = -1);
    void                    jump_to_object(ObjectDataViewModelNode* item);
    void                    can_search();
#ifdef _MSW_DARK_MODE
    void                    show_mode_sizer(bool show);
#endif

    std::vector<PlaterPresetComboBox*>&   combos_filament();
    void                                 clear_combos_filament_badge();
    void                                 udpate_combos_filament_badge();

    // Mixed Filament sidebar
    void add_mixed_filament();
    void edit_mixed_filament(size_t idx);
    void delete_mixed_filament_at(size_t idx);
    void recalc_filament_scroll_sizes();
    void update_mixed_filament_list(bool reload_3d = true);
    bool has_broken_mixed_filament() const;
    bool has_broken_mixed_filament(const PartPlate* plate) const;
    // True when the plate prints with a slot the filament list marks red (nozzle diameter not
    // installed, or AMS sync found no preset for its tray), which must block slicing that plate.
    bool has_incompatible_filament() const;
    bool has_incompatible_filament(const PartPlate* plate) const;
    // Pushes/closes the corner notifications describing the flagged slots the current plate prints
    // with. Plate-scoped like has_incompatible_filament(), so it also has to run whenever the
    // current plate or its contents change, not only on a sidebar refresh.
    void update_incompatible_nozzle_notifications();
    // Pushes/closes the corner card for broken mixed filaments the current plate actually prints
    // with. The row marker stays either way; only the corner card and the slice gate are plate-scoped.
    void update_broken_mixed_filament_notification();
    Search::OptionsSearcher&        get_searcher();
    std::string&                    get_search_line();
    void                            set_is_gcode_file(bool flag);
    void                            update_soft_first_start_state() { m_soft_first_start = false; }
    void                            cancel_update_3d_state() { m_update_3d_state = false; }
    bool                            get_update_3d_state() { return m_update_3d_state; }
    void                            update_printer_thumbnail();

private:
    // Clears and rebuilds the output vectors with physical filament slots only.
    void  collect_physical_filament_info(std::vector<std::string>& colors,
                                         std::vector<std::string>& names,
                                         std::vector<std::string>& types,
                                         std::vector<size_t>* config_indices = nullptr,
                                         std::vector<std::string>* diameters = nullptr,
                                         std::vector<std::string>* volume_shorts = nullptr);
    void  sync_filament_area_height();
    void  auto_calc_flushing_volumes_internal(const int filament_id, const int extruder_id);
    void  finalize_auto_calc_flushing_volumes();
    void  update_bed_thumbnail(std::string path);

private:
    struct priv;
    std::unique_ptr<priv> p;

    wxBoxSizer* m_scrolled_sizer = nullptr;
    bool            m_soft_first_start {true };
    bool            m_is_gcode_file{ false };
    bool            m_update_3d_state{false};
};

class Plater: public wxPanel
{
    bool m_force_ban_check_volume_bbox_state_with_extruder_area{false};
    bool m_last_is_system_preset{true};

public:
    using fs_path = boost::filesystem::path;

    Plater(wxWindow *parent, MainFrame *main_frame);
    Plater(Plater &&) = delete;
    Plater(const Plater &) = delete;
    Plater &operator=(Plater &&) = delete;
    Plater &operator=(const Plater &) = delete;
    ~Plater() = default;

    bool Show(bool show = true);

    /**
     * \brief Whether the project has unsaved changes, from any source
     *
     * The one answer for the title "*", the Save button and the close prompt, so they always agree.
     * Covers the preset and project config comparison, the plater dirty mark and the undo history.
     */
    bool is_project_dirty() const;
    bool is_presets_dirty() const;
    void set_plater_dirty(bool is_dirty);
    /**
     * \brief Mark a change that neither the config comparison nor the undo history can see
     *
     * Use it for project data such as auxiliary files. The change stays marked until the next save.
     */
    void mark_project_dirty();
    void update_project_dirty_from_presets();
    int  save_project_if_dirty(const wxString& reason);
    void reset_project_dirty_after_save();
    void reset_project_dirty_initial_presets();
#if ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW
    void render_project_state_debug_window() const;
#endif // ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW

    bool try_sync_preset_with_connected_printer(int &nozzle_diameter);

    Sidebar& sidebar();
    const Model& model() const;
    Model& model();
    const Model& assemble_model() const;
    Model& assemble_model();
    Bed3D& bed();
    const Print& fff_print() const;
    Print& fff_print();
    const SLAPrint& sla_print() const;
    SLAPrint& sla_print();
    BackgroundSlicingProcess &background_process();

    // Helper: returns config indices where filament_is_mixed == true
    std::vector<size_t> mixed_filament_config_indices() const;
    // Helper: returns config indices where filament_is_mixed == false
    std::vector<size_t> physical_filament_config_indices() const;

    void reset_post_process_script_choice();
    // True when reslice() would first ask whether to run the preset's post-processing scripts.
    bool needs_post_process_script_confirmation();
    void reset_flags_when_new_or_close_project();
    int new_project(bool skip_confirm = false, bool silent = false, const wxString &project_name = wxString());
    // BBS: save & backup
    int load_project(wxString const & filename = "", wxString const & originfile = "-");
    int save_project(bool saveAs = false);
    //BBS download project by project id
    void import_model_id(wxString download_info);
    void download_project(const wxString& project_id);
    void request_model_download(wxString url);
    void request_download_project(std::string project_id);
    // BBS: check snapshot
    bool up_to_date(bool saved, bool backup);

    bool open_3mf_file(const fs::path &file_path);
    int  get_3mf_file_count(std::vector<fs::path> paths);
    void add_file();
    void add_model(bool imperial_units = false, std::string fname = "");
    void import_sl1_archive();
    void extract_config_from_project();
    void load_gcode();
    void load_gcode(const wxString& filename);
    void reload_gcode_from_disk();
    void refresh_print();

    // OrcaSlicer calibration
    void calib_pa(const Calib_Params &params);
    void calib_flowrate(int pass);
    void calib_temp(const Calib_Params &params);
    void calib_max_vol_speed(const Calib_Params &params);
    void calib_retraction(const Calib_Params &params);
    void calib_VFA(const Calib_Params &params);

    // for helio slice
    void update_helio_background_process(std::string& printer_id,
                                         std::vector<HelioMaterialInput>& materials,
                                         bool& is_multi_color, bool& is_multi_material);
    std::vector<std::string> get_current_filaments_preset_names();

    //BBS: add only gcode mode
    bool is_gcode_3mf() { return m_exported_file; }
    bool only_gcode_mode() { return m_only_gcode; }
    void set_only_gcode(bool only_gcode) { m_only_gcode = only_gcode; }

    //BBS: add only gcode mode
    bool using_exported_file() { return m_exported_file; }
    void set_using_exported_file(bool exported_file) {
        m_exported_file = exported_file;
    }
    bool is_loading_project() const { return m_loading_project; }
    bool is_syncing_printer_after_load() const { return m_syncing_printer_after_load; }
    bool is_empty_project();
    bool is_multi_extruder_ams_empty();
    // BBS
    bool is_new_project_and_check_state() { return m_new_project_and_check_state; }
    wxString get_project_name();
    void update_all_plate_thumbnails(bool force_update = false);
    void update_obj_preview_origin_thumbnail(ModelObjectPtrs &model_objects, std::vector<std::array<float, 4>> colors, int camera_view_angle_type);
    void update_obj_preview_thumbnail(ModelObjectPtrs &model_objects, std::vector<std::array<float, 4>> colors, int camera_view_angle_type);
    void invalid_all_plate_thumbnails();
    void force_update_all_plate_thumbnails();

    const VendorProfile::PrinterModel * get_curr_printer_model();
    std::map<std::string, std::string> get_bed_texture_maps();
    int                                get_right_icon_offset_bed(int i = 0);
    bool                               get_enable_wrapping_detection();
    void                               on_show_bed_heat_soak_area_changed();

    static wxColour get_next_color_for_filament();
    static wxString get_slice_warning_string(GCodeProcessorResult::SliceWarning& warning);

    // BBS: restore
    // before_import runs for a single input file once it has been read and has geometry, before the
    // project is changed. It gets the model that was read; returning false stops the import.
    std::vector<size_t> load_files(const std::vector<boost::filesystem::path>& input_files, LoadStrategy strategy = LoadStrategy::LoadModel | LoadStrategy::LoadConfig,  bool ask_multi = false,
                                   std::function<bool(const Model&)> before_import = {});
    // To be called when providing a list of files to the GUI slic3r on command line.
    std::vector<size_t> load_files(const std::vector<std::string>& input_files, LoadStrategy strategy = LoadStrategy::LoadModel | LoadStrategy::LoadConfig,  bool ask_multi = false);
    // to be called on drag and drop
    bool emboss_svg(const wxString &svg_file, bool from_toolbar_or_file_menu = false);
    bool load_svg(const wxArrayString &filenames, bool from_toolbar_or_file_menu = false);
    bool load_same_type_files(const wxArrayString &filenames);
    bool load_files(const wxArrayString& filenames);
    // Open files handed to us by the OS (double-click / file association): into an empty scene a
    // 3mf becomes the project, unlike load_files(), which imports a non-Bambu 3mf into the scene.
    void open_files_from_desktop(const wxArrayString& filenames);
    void statistics_burial_data_once(std::string json_str);//Upload to the cloud immediately
    void statistics_burial_data(std::string file_path);
    void statistics_burial_data_form_mw();
    const wxString& get_last_loaded_gcode() const { return m_last_loaded_gcode; }

    void update(bool conside_update_flag = false, bool force_background_processing_update = false);
    //BBS
    Worker &      get_ui_job_worker();
    const Worker &get_ui_job_worker() const;
    void object_list_changed();
    void stop_jobs();
    bool is_any_job_running() const;
    void select_view(const std::string& direction);
    //BBS: add no_slice logic
    void set_slice_from_slice_btn(bool flag);
    void select_view_3D(const std::string& name, bool no_slice = true);

    void reload_paint_after_background_process_apply();
    bool is_preview_shown() const;
    bool is_preview_loaded() const;
    bool is_view3D_shown() const;

    bool are_view3D_layer_labels_shown() const;
    void show_view3D_layer_labels(bool show);
    bool are_view3D_object_labels_shown() const;
    void show_view3D_object_labels(bool show);

    bool is_view3D_overhang_shown() const;
    void show_view3D_overhang(bool show);

    bool is_sidebar_enabled() const;
    void enable_sidebar(bool enabled);
    bool is_sidebar_collapsed() const;
    void collapse_sidebar(bool show);
    Sidebar::DockingState get_sidebar_docking_state() const;
    void                  reset_window_layout(int width = -1);
    // Called after the Preferences dialog is closed and the program settings are saved.
    // Update the UI based on the current preferences.
    void update_ui_from_settings();

    //BBS
    void select_curr_plate_all();
    void remove_curr_plate_all();

    void select_all();
    void deselect_all();
    void exit_gizmo();
    void remove(size_t obj_idx);
    void reset(bool apply_presets_change = false);
    void reset_with_confirm();
    //BBS: return int for various result
    int close_with_confirm(std::function<bool(bool yes_or_no)> second_check = nullptr, bool allow_cancel = true); // BBS close project
    //BBS: trigger a restore project event
    void trigger_restore_project(int skip_confirm = 0);
    bool delete_object_from_model(size_t obj_idx, bool refresh_immediately = true); // BBS support refresh immediately
    void delete_all_objects_from_model(); //BBS delete all objects from model
    void remove_selected();
    void increase_instances(size_t num = 1);
    void decrease_instances(size_t num = 1);
    void set_number_of_copies(/*size_t num*/);
    void fill_bed_with_instances();
    bool is_selection_empty() const;
    void scale_selection_to_fit_print_volume();
    void convert_unit(ConversionType conv_type);

    // BBS: replace z with plane_points
    void cut(size_t obj_idx, size_t instance_idx, std::array<Vec3d, 4> plane_points, ModelObjectCutAttributes attributes);

    // BBS: segment model with CGAL
    void segment(size_t obj_idx, size_t instance_idx, double smoothing_alpha=0.5, int segment_number=5);
    void apply_cut_object_to_model(size_t obj_idx, const ModelObjectPtrs &cut_objects);
    void merge(size_t obj_idx, std::vector<int> &vol_indeces);

    void send_to_printer(bool isall = false);
    void export_gcode(bool prefer_removable);
    void export_gcode_3mf(bool export_all = false);
    void send_gcode_finish(wxString name);
    void export_core_3mf();
    static TriangleMesh combine_mesh_fff(const ModelObject& mo, int instance_id, std::function<void(const std::string&)> notify_func = {});
    void export_stl(bool extended = false, bool selection_only = false, bool multi_stls = false);
    //BBS: remove amf
    //void export_amf();
    //BBS add extra param for exporting 3mf silence
    // BBS: backup
    int export_3mf(const boost::filesystem::path& output_path = boost::filesystem::path(), SaveStrategy strategy = SaveStrategy::Default, int export_plate_idx = -1, Export3mfProgressFn proFn = nullptr);

    //BBS
    void publish_project();

    void reload_from_disk();
    void replace_with_stl();
    void reload_all_from_disk();
    bool has_toolpaths_to_export() const;
    void export_toolpaths_to_obj() const;
    void reslice();
    void stop_helio_process();
    void feedback_helio_process(float rating, std::string commend);
    void record_slice_preset(std::string action);
    void reslice_SLA_supports(const ModelObject &object, bool postpone_error_messages = false);
    void reslice_SLA_hollowing(const ModelObject &object, bool postpone_error_messages = false);
    void reslice_SLA_until_step(SLAPrintObjectStep step, const ModelObject &object, bool postpone_error_messages = false);

    void clear_before_change_mesh(int obj_idx);
    void clear_before_change_mesh(int obj_idx, int vol_idx);
    void changed_mesh(int obj_idx);

    void changed_object(ModelObject &object);
    void changed_object(int obj_idx);
    void changed_objects(const std::vector<size_t>& object_idxs);
    void schedule_background_process(bool schedule = true);
    bool is_background_process_update_scheduled() const;
    void suppress_background_process(const bool stop_background_process) ;
    /* -1: send current gcode if not specified
     * -2: send all gcode to target machine */
    int send_gcode(int plate_idx = -1, Export3mfProgressFn proFn = nullptr);
    void send_gcode_legacy(int plate_idx = -1, Export3mfProgressFn proFn = nullptr);
    int export_config_3mf(int plate_idx = -1, Export3mfProgressFn proFn = nullptr);
    //BBS jump to nonitor after print job finished
    void send_calibration_job_finished(wxCommandEvent &evt);
    void print_job_finished(wxCommandEvent &evt);
    void add_to_print_queue_finished(wxCommandEvent &evt);
    void send_job_finished(wxCommandEvent& evt);
    void publish_job_finished(wxCommandEvent& evt);
    void open_platesettings_dialog(wxCommandEvent& evt);
    void open_filament_map_setting_dialog(wxCommandEvent &evt);
    void on_change_color_mode(SimpleEvent& evt);
	void eject_drive();

    void take_snapshot(const std::string &snapshot_name);
    //void take_snapshot(const wxString &snapshot_name);
    void take_snapshot(const std::string &snapshot_name, UndoRedo::SnapshotType snapshot_type);
    //void take_snapshot(const wxString &snapshot_name, UndoRedo::SnapshotType snapshot_type);
    size_t get_active_snapshot_time();
    void undo();
    void redo();
    void undo_to(int selection);
    void redo_to(int selection);
    void undo_redo_to(size_t time_to_load);
    bool undo_redo_string_getter(const bool is_undo, int idx, const char** out_text);
    void undo_redo_topmost_string_getter(const bool is_undo, std::string& out_text);
    int update_print_required_data(Slic3r::DynamicPrintConfig config, Slic3r::Model model, Slic3r::PlateDataPtrs plate_data_list, std::string file_name, std::string file_path);
    bool search_string_getter(int idx, const char** label, const char** tooltip);
    // Asks for confirmation when a slot is switched to a filament that is not recommended for the
    // nozzle diameter that slot is actually going to print at. Returns false if the user backs out.
    bool on_filament_change(size_t filament_idx);
    // For the memory statistics.
    const Slic3r::UndoRedo::Stack& undo_redo_stack_main() const;
    void clear_undo_redo_stack_main();
    // Enter / leave the Gizmos specific Undo / Redo stack. To be used by the SLA support point editing gizmo.
    void enter_gizmos_stack();
    // BBS: return false if not changed
    bool leave_gizmos_stack();

    void on_filament_count_change(size_t extruders_count);
    void on_filaments_delete(size_t extruders_count, size_t filament_id, int replace_filament_id = -1, const std::vector<unsigned char>& is_mixed_before_delete = {});
    // Repaint model usage (objects, parts, height ranges, color painting, tool changes) of from_id with to_id, both 0-based.
    void replace_filament_on_model(size_t from_id, size_t to_id);
    void remap_mixed_filament_ids(size_t old_physical_count, size_t new_physical_count);
    std::vector<std::array<float, 4>> get_extruders_colors();
    // BBS
    void on_bed_type_change(BedType bed_type,bool is_gcode_file = false);

    bool update_filament_colors_in_full_config();
    void config_change_notification(const DynamicPrintConfig &config, const std::string& key);
    void on_config_change(const DynamicPrintConfig &config);
    bool cur_selected_preset_is_system_preset();
    void force_filament_colors_update();
    void force_print_bed_update();
    // On activating the parent window.
    void on_activate();
    std::vector<std::string> get_extruder_colors_from_plater_config(const GCodeProcessorResult* const result = nullptr) const;
    std::vector<std::string> get_filament_colors_render_info() const;
    std::vector<std::string> get_filament_color_render_type() const;

    struct FilamentGradientInfo {
        bool is_gradient = false;
        std::array<float, 4> color_from = {0.5f, 0.5f, 0.5f, 1.0f};
        std::array<float, 4> color_to   = {0.5f, 0.5f, 0.5f, 1.0f};
    };
    std::vector<FilamentGradientInfo> get_filament_gradient_info() const;

    std::vector<std::string> get_colors_for_color_print(const GCodeProcessorResult* const result = nullptr) const;
    bool is_color_size_equal() const;

    void set_global_filament_map_mode(FilamentMapMode mode);
    void set_global_filament_map(const std::vector<int>& filament_map);
    void set_global_filament_volume_map(const std::vector<int>& volume_map);
    std::vector<int> get_global_filament_map() const;
    FilamentMapMode get_global_filament_map_mode() const;
    std::vector<int> get_global_filament_volume_map() const;

    void update_menus();
    wxString get_selected_printer_name_in_combox();
    enum class PrinterWarningType {
        NOT_CONNECTED,
        INCONSISTENT,
        UNINSTALL_FILAMENT,
        EMPTY_FILAMENT,
        NotAvailable
    };
    void pop_warning_and_go_to_device_page(wxString printer_name, PrinterWarningType type, const wxString &title);
    bool check_printer_initialized(MachineObject *obj, bool only_warning = false,bool popup_warning = true);
    bool is_same_printer_for_connected_and_selected(bool popup_warning = true);
    bool is_printer_configed_by_BBL();
    bool is_preset_configed_by_BBL(const Preset& preset);
    // BBS
    //void show_action_buttons(const bool is_ready_to_slice) const;

    wxString get_project_filename(const wxString& extension = wxEmptyString) const;
    wxString get_export_gcode_filename(const wxString& extension = wxEmptyString, bool only_filename = false, bool export_all = false) const;
    void set_project_filename(const wxString& filename);
    void update_print_error_info(int code, std::string msg, std::string extra);

    bool is_export_gcode_scheduled() const;

    const Selection& get_selection() const;
    int get_selected_object_idx();
    bool is_single_full_object_selection() const;
    GLCanvas3D* canvas3D();
    const GLCanvas3D * canvas3D() const;
    GLCanvas3D* get_current_canvas3D(bool exclude_preview = false);
    bool        get_preview_min_max_value_of_option(int index, float &_min, float &_max);
    int         get_gcode_layers_count();
    GLCanvas3D* get_view3D_canvas3D();
    GLCanvas3D* get_preview_canvas3D();
    GLCanvas3D* get_assmeble_canvas3D();
    wxWindow* get_select_machine_dialog();
    bool show_print_queue_dialog(std::shared_ptr<QueuePrintContext> context, std::function<void()> on_opened = {});

    void arrange();
    void orient();
    void find_new_position(const ModelInstancePtrs  &instances);
    //BBS: add job state related functions
    void set_prepare_state(int state);
    int get_prepare_state();
    //BBS: add print job releated functions
    void get_print_job_data(PrintPrepareData* data);
    void set_print_job_plate_idx(int plate_idx);

    int get_send_calibration_finished_event();
    int get_print_finished_event();
    int get_add_to_print_queue_finished_event();
    int get_send_finished_event();
    int get_publish_finished_event();

    void set_current_canvas_as_dirty();
    // Thin canvas facades — prefer these over including GLCanvas3D.hpp in leaf .cpp files.
    void schedule_extra_frame(int miliseconds = 0);
    void highlight_toolbar_item(const std::string &item_name);
    void highlight_gizmo(const std::string &gizmo_name);
    // Same semantics as canvas3D()->deselect_all() (current canvas), unlike deselect_all() which always hits View3D.
    void deselect_current_canvas();
    wxWindow *get_assemble_wxglcanvas();
    bool is_allow_x_ray_in_assembly();
    bool get_orient_min_area();
    void unbind_canvas_event_handlers();
    void reset_canvas_volumes();

    PrinterTechnology   printer_technology() const;
    const DynamicPrintConfig * config() const;
    bool                set_printer_technology(PrinterTechnology printer_technology);

    //BBS
    void cut_selection_to_clipboard();

    void copy_selection_to_clipboard();
    void paste_from_clipboard();
    //BBS: add clone logic
    void clone_selection();
    void center_selection();
    void distribute_selection_y();
    void distribute_selection_x();
    void distribute_selection_z();
    void align_selection_y_max();
    void align_selection_y_min();
    void align_selection_y_center();
    void align_selection_x_max();
    void align_selection_x_min();
    void align_selection_x_center();
    void align_selection_z_max();
    void align_selection_z_min();
    void align_selection_z_center();

    // Show print sequence info notification
    void show_seqprintinfo_notification(bool has_error = false);
    void search(bool plater_is_active, Preset::Type  type, wxWindow *tag, TextInput *etag, wxWindow *stag);
    void mirror(Axis axis);
    void split_object(ModelObject *mo = nullptr, bool ignore_warning = false);
    // While set, prepare-side object removals are treated as internal restructuring (split / merge) and
    // are NOT propagated as deletes to the independent assembly model (m_assemble_model).
    void set_suppress_assemble_delete_propagation(bool suppress);
    // Seed each model-part volume's assemble transform from its current transform (once),
    // and ensure a stable part GUID. Used when cloning / loading / preparing assembly views.
    void ensure_model_object_volume_assemble_initialized(ModelObject *object);
    // Prepare-side per-volume delete: drop the assembly volume referencing this part (call before the
    // prepare ModelVolume is destroyed) so the independent assembly model stays consistent immediately,
    // and the persisted assembly_model.json does not keep referencing a part that no longer exists.
    void propagate_volume_delete_to_assemble(const ModelVolume &prepare_volume);
    // Propagate a prepare-side ModelVolume rename to the matching assembly model volume
    void sync_assemble_volume_name(const std::string &part_guid, const std::string &new_name);
    // Change filament for the current assembly-canvas selection. The assembly view owns an independent
    // model (m_assemble_model), so this edits that model directly and reloads the assembly scene; the
    // assemble->prepare write-back on assembly-view exit carries the change back to the prepare model.
    void change_extruder_for_assemble_selection(int extruder);
    void split_volume();
    void optimize_rotation();
    // find all empty cells on the plate and won't overlap with exclusion areas
    // safe_area_2d: 可选的可放置区域包围盒（毫米，世界坐标）。defined() 时优先使用，
    //               典型由 `get_shrink_bedpts` 收缩后的 m_bedpts 传入，使网格路径与
    //               NFP 路径在 bed_shrink/brim_skirt_distance 上保持一致；未提供时
    //               回落到 plate->get_build_volume(true)（旧行为）。
    // 网格无论使用哪个区域，都会按 step 在区域内居中，把整除剩余的空间均匀分到两端，
    //               避免边缘对象贴床边导致 brim/skirt 越出。
    static std::vector<Vec2f> get_empty_cells(const Vec2f step, const BoundingBoxf& safe_area_2d = BoundingBoxf());

    //BBS:
    void fill_color(int extruder_id);

    //BBS:
    void edit_text();
    bool can_edit_text() const;
    std::string get_3mf_filename() { return m_3mf_path; };
    bool can_delete() const;
    bool can_delete_all() const;
    bool can_add_model() const;
    bool can_add_plate() const;
    bool can_delete_plate() const;
    bool can_increase_instances() const;
    bool can_decrease_instances() const;
    bool can_set_instance_to_object() const;
    bool can_fix_through_netfabb() const;
    bool can_simplify() const;
    bool can_smooth_mesh() const;
    bool can_split_to_objects() const;
    bool can_split_to_volumes() const;
    bool can_do_ui_job() const;
    //BBS
    bool can_cut_to_clipboard() const;
    bool can_layers_editing() const;
    bool can_paste_from_clipboard() const;
    bool can_copy_to_clipboard() const;
    bool can_undo() const;
    bool can_redo() const;
    bool can_reload_from_disk() const;
    bool can_replace_with_stl() const;
    bool can_mirror() const;
    bool can_split(bool to_objects) const;
#if ENABLE_ENHANCED_PRINT_VOLUME_FIT
    bool can_scale_to_print_volume() const;
#endif // ENABLE_ENHANCED_PRINT_VOLUME_FIT

    //BBS:
    bool can_fillcolor() const;
    bool has_assmeble_view() const;

    void msw_rescale();
    void sys_color_changed();

    // BBS
#if 0
    bool init_view_toolbar();
    void enable_view_toolbar(bool enable);
#endif

    bool init_collapse_toolbar();

    const Camera& get_camera() const;
    Camera& get_camera();
    void mark_assemble_view_requires_zoom_to_volumes();
    // True while the assembly view owns Undo/Redo, i.e. snapshots go to the assembly stack
    // instead of the prepare one.
    bool is_assemble_undo_stack_active() const;
    const Camera& get_picking_camera() const;
    Camera& get_picking_camera();

    bool force_ban_check_volume_bbox_state_with_extruder_area();
    //BBS: partplate list related functions
    PartPlateList& get_partplate_list();
    void validate_current_plate(bool& model_fits, bool& validate_error);
    //BBS: select the plate by index
    int select_plate(int plate_index, bool need_slice = false);
    //BBS: update progress result
    void apply_background_progress();
    //BBS: select the plate by hover_id
    int select_plate_by_hover_id(int hover_id, bool right_click = false, bool isModidyPlateName = false, bool is_swap_plate = false);
    //BBS: delete the plate, index= -1 means the current plate
    int delete_plate(int plate_index = -1);
    //BBS: select the sliced plate by index
    int select_sliced_plate(int plate_index);
    //BBS: set bed positions
    void set_bed_position(Vec2d& pos);
    //BBS: is the background process slicing currently
    bool is_background_process_slicing() const;
    //BBS: update slicing context
    void update_slicing_context_to_current_partplate();
    //BBS: show object info
    void show_object_info();
    void show_assembly_info();

    //BBS Helio slice
    int  get_helio_process_status() const;
    void clear_helio_process_status() const;
    // Check if simulation/optimization result is available for "View Summary"
    bool has_helio_simulation_result() const;
    // Show the Helio simulation/optimization summary dialog (returns true if shown, false if no result available)
    bool show_helio_simulation_summary() const;

    //BBS
    bool show_publish_dialog(bool show = true);
    //BBS: post process string object exception strings by warning types
    void post_process_string_object_exception(StringObjectException &err);
    void update_objects_position_when_select_preset(const std::function<void()> &select_prest);

    bool check_ams_status(bool is_slice_all);
    // only check sync status and printer model id
    bool get_machine_sync_status();
    void update_machine_sync_status();
    void update_filament_volume_map(int extruder_id, int volume_type);

    void show_wrapping_detect_dialog_if_necessary();

#if ENABLE_ENVIRONMENT_MAP
    void init_environment_texture();
    unsigned int get_environment_texture_id() const;
#endif // ENABLE_ENVIRONMENT_MAP

    const BuildVolume& build_volume() const;

    // BBS
    //const GLToolbar& get_view_toolbar() const;
    //GLToolbar& get_view_toolbar();

    const GLToolbar& get_collapse_toolbar() const;
    GLToolbar& get_collapse_toolbar();
    /**
     * \brief Icon size of the sidebar collapse toolbar, in physical pixels.
     * \return 20 px multiplied by the DPI factor. The factor is 1.0 on macOS,
     *         because Retina scaling goes through GLToolbar::set_scale there.
     */
    int get_collapse_toolbar_size();
    void update_preview_bottom_toolbar();
    void update_preview_moves_slider();
    void enable_preview_moves_slider(bool enable);

#if 0
    void update_partplate();
#endif

    void reset_gcode_toolpaths();
    void reset_last_loaded_gcode() { m_last_loaded_gcode = ""; }

    const Mouse3DController& get_mouse3d_controller() const;
    Mouse3DController& get_mouse3d_controller();

    //BBS: update when switch muilti_extruder printer
    void update_flush_volume_matrix(size_t old_nozzle_size, size_t new_nozzle_size);
    //BBS: add bed exclude area
	void set_bed_shape() const;
    void set_bed_shape(const Pointfs       &shape,
                       const Pointfs       &exclude_area,
                       const Pointfs       &wrapping_exclude_area,
                       const double         printable_height,
                       std::vector<Pointfs> extruder_areas,
                       std::vector<double>  extruder_heights,
                       const std::string   &custom_texture,
                       const std::string   &custom_model,
                       bool                 force_as_custom = false) const;
    // Generic seam: plate layout / bed state changed
    void on_plate_layout_changed();

	const NotificationManager* get_notification_manager() const;
	NotificationManager* get_notification_manager();
    DailyTipsWindow* get_dailytips() const;
    //BBS: show message in status bar
    void show_status_message(std::string s);

    void init_notification_manager();

    void bring_instance_forward();

    bool need_update() const;
    void set_need_update(bool need_update);

    // ROII wrapper for suppressing the Undo / Redo snapshot to be taken.
	class SuppressSnapshots
	{
	public:
		SuppressSnapshots(Plater *plater) : m_plater(plater)
		{
			m_plater->suppress_snapshots();
		}
		~SuppressSnapshots()
		{
			m_plater->allow_snapshots();
		}
	private:
		Plater *m_plater;
	};

    // RAII wrapper for taking an Undo / Redo snapshot while disabling the snapshot taking by the methods called from inside this snapshot.
	class TakeSnapshot
	{
	public:
        TakeSnapshot(Plater *plater, const std::string &snapshot_name) : m_plater(plater)
        {
			m_plater->take_snapshot(snapshot_name);
			m_plater->suppress_snapshots();
		}
		/*TakeSnapshot(Plater *plater, const wxString &snapshot_name) : m_plater(plater)
		{
			m_plater->take_snapshot(snapshot_name);
			m_plater->suppress_snapshots();
		}*/
        TakeSnapshot(Plater* plater, const std::string& snapshot_name, UndoRedo::SnapshotType snapshot_type) : m_plater(plater)
        {
            m_plater->take_snapshot(snapshot_name, snapshot_type);
            m_plater->suppress_snapshots();
        }
        /*TakeSnapshot(Plater *plater, const wxString &snapshot_name, UndoRedo::SnapshotType snapshot_type) : m_plater(plater)
        {
            m_plater->take_snapshot(snapshot_name, snapshot_type);
            m_plater->suppress_snapshots();
        }*/

		~TakeSnapshot()
		{
			m_plater->allow_snapshots();
		}
	private:
		Plater *m_plater;
	};

    // BBS: limit to single snapshot taking by the methods called from inside
    // this snapshot.
    class SingleSnapshot
    {
    public:
        SingleSnapshot(Plater *plater) : m_plater(plater)
        {
            m_plater->single_snapshots_enter(this);
        }

        ~SingleSnapshot() { m_plater->single_snapshots_leave(this); }

        bool check(bool modify)
        {
            if (token && (this->modify || !modify)) return false;
            token = true;
            this->modify = modify;
            return true;
        }

    private:
        Plater *m_plater;
        bool    token = false;
        bool    modify = false;
    };

    bool inside_snapshot_capture();

    void toggle_render_statistic_dialog();
    bool is_render_statistic_dialog_visible() const;

    void toggle_non_manifold_edges();
    bool is_show_non_manifold_edges();
    void toggle_text_cs();
    bool is_show_text_cs();
    void toggle_show_wireframe();
    bool is_show_wireframe() const;
    void enable_wireframe(bool status);
    bool is_wireframe_enabled() const;

	// Wrapper around wxWindow::PopupMenu to suppress error messages popping out while tracking the popup menu.
	bool PopupMenu(wxMenu *menu, const wxPoint& pos = wxDefaultPosition);
    bool PopupMenu(wxMenu *menu, int x, int y) { return this->PopupMenu(menu, wxPoint(x, y)); }

    //BBS: add popup logic for table object
    bool PopupObjectTable(int object_id, int volume_id, const wxPoint& position);
    //BBS: popup selection at default position
    bool PopupObjectTableBySelection();

    // get same Plater/ObjectList menus
    wxMenu* plate_menu();
    wxMenu* object_menu();
    wxMenu* part_menu();
    wxMenu* text_part_menu();
    wxMenu* svg_part_menu();
    wxMenu* cut_connector_menu();
    wxMenu* sla_object_menu();
    wxMenu* default_menu();
    wxMenu* instance_menu();
    wxMenu* layer_menu();
    wxMenu* multi_selection_menu();
    wxMenu* assemble_object_menu();
    wxMenu* assemble_part_menu();
    wxMenu* assemble_multi_selection_menu();
    wxMenu* filament_action_menu(int active_filament_menu_id);
    int     GetPlateIndexByRightMenuInLeftUI();
    void    SetPlateIndexByRightMenuInLeftUI(int);
    static bool has_illegal_filename_characters(const wxString& name);
    static bool has_illegal_filename_characters(const std::string& name);
    // For paths that get rendered into the home page HTML: checks the whole path, not just the
    // file name, and only for characters that break out of HTML rather than the file name rules.
    static bool has_html_unsafe_path_characters(const wxString& path);
    static bool has_html_unsafe_path_characters(const std::string& path);
    static void show_illegal_characters_warning(wxWindow* parent);
    static void show_unsafe_path_warning(wxWindow* parent);


    std::string get_preview_only_filename() { return m_preview_only_filename; };

    bool last_arrange_job_is_finished()
    {
        bool prevRunning = false;
        return m_arrange_running.compare_exchange_strong(prevRunning, true);
    };
    std::atomic<bool> m_arrange_running{false};
    void              reset_check_status() { m_check_status = 0; }

    void mark_plate_toolbar_image_dirty();
    bool is_plate_toolbar_image_dirty() const;
    void clear_plate_toolbar_image_dirty();

private:
    struct priv;
    std::unique_ptr<priv> p;
    std::string           m_3mf_path;
    // Set true during PopupMenu() tracking to suppress immediate error message boxes.
    // The error messages are collected to m_tracking_popup_menu_error_message instead and these error messages
    // are shown after the pop-up dialog closes.
    bool 	 m_tracking_popup_menu = false;
    wxString m_tracking_popup_menu_error_message;

    wxString m_last_loaded_gcode;
    //BBS: add only gcode mode
    bool m_only_gcode { false };//just for .gcode file not for .gcode.3mf
    bool m_exported_file { false };
    bool skip_thumbnail_invalid { false };
    bool m_loading_project {false };
    // Set from the start of a 3mf load until the post-load printer sync is done, unless the printer
    // check on load is turned off: until then the nozzles may not be the connected printer's yet.
    bool m_syncing_printer_after_load {false};
    bool m_new_project_and_check_state{false};
    std::string m_preview_only_filename;
    int m_valid_plates_count { 0 };
    int m_check_status = 0; // 0 not check, 1 check success, 2 check failed
    bool m_b_plate_toolbar_image_dirty{ true };

    void suppress_snapshots();
    void allow_snapshots();
    // BBS: single snapshot
    void single_snapshots_enter(SingleSnapshot *single);
    void single_snapshots_leave(SingleSnapshot *single);
    // BBS: add project slice related functions
    int start_next_slice();

    void _calib_pa_pattern(const Calib_Params &params);
    void _calib_pa_tower(const Calib_Params &params);
    void _calib_pa_select_added_objects();

    void on_filament_map_mode_change();
    void update_bed_heat_soak_notification();
    friend class SuppressBackgroundProcessingUpdate;
};

class SuppressBackgroundProcessingUpdate
{
public:
    SuppressBackgroundProcessingUpdate();
    ~SuppressBackgroundProcessingUpdate();
private:
    bool m_was_scheduled;
};

std::vector<int> get_min_flush_volumes(const DynamicPrintConfig &full_config, size_t nozzle_id);
std::string      check_boolean_possible(const std::vector<const ModelVolume *> &volumes, csg::BooleanFailReason& fail_reason);

Preset *get_printer_preset(const MachineObject *obj);
wxArrayString get_all_camera_view_type();


} // namespace GUI
} // namespace Slic3r

#endif
