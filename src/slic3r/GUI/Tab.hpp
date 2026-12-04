#ifndef slic3r_Tab_hpp_
#define slic3r_Tab_hpp_

//	 The "Expert" tab at the right of the main tabbed window.
//
//	 This file implements following packages:
//	   Slic3r::GUI::Tab;
//	       Slic3r::GUI::Tab::Print;
//	       Slic3r::GUI::Tab::Filament;
//	       Slic3r::GUI::Tab::Printer;
//	   Slic3r::GUI::Tab::Page
//	       - Option page: For example, the Slic3r::GUI::Tab::Print has option pages "Layers and perimeters", "Infill", "Skirt and brim" ...
//	   Slic3r::GUI::SavePresetWindow
//	       - Dialog to select a new preset name to store the configuration.
//	   Slic3r::GUI::Tab::Preset;
//	       - Single preset item: name, file is default or external.

#include <wx/panel.h>
#include <wx/notebook.h>
#include <wx/listbook.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/bmpcbox.h>
#include <wx/bmpbuttn.h>
#include <wx/treectrl.h>
#include <wx/imaglist.h>

#include <map>
#include <vector>
#include <memory>
#include <optional>

//#include "BedShapeDialog.hpp"
#include "Event.hpp"
#include "wxExtensions.hpp"
#include "ConfigManipulation.hpp"
#include "OptionsGroup.hpp"
#include "libslic3r/Preset.hpp"
//BBS: GUI refactor
#include "Notebook.hpp"
#include "ParamsPanel.hpp"
#include "Widgets/RoundedRectangle.hpp"
#include "Widgets/TextInput.hpp"
#include "Widgets/SwitchButton.hpp"
#include "Widgets/NozzleVariantSwitcher.hpp"
#include "UnsavedChangesDialog.hpp"
#include "DeviceCore/DevDefs.h"
#include "DeviceCore/DevNozzleSystem.h"
#include "SupportComboAdvisor.hpp"

class TabCtrl;
class ComboBox;

namespace Slic3r {

class ModelConfig;
class ModelObject;
class ObjectBase;

namespace GUI {

class TabPresetComboBox;
class OG_CustomCtrl;
//extern std::set<std::string> filament_options_with_variant;

// Single Tab page containing a{ vsizer } of{ optgroups }
// package Slic3r::GUI::Tab::Page;
using ConfigOptionsGroupShp = std::shared_ptr<ConfigOptionsGroup>;
class Page : public std::enable_shared_from_this<Page>// : public wxScrolledWindow
{
	//BBS: GUI refactor
	wxPanel*		m_tab_owner;
	wxWindow*		m_parent;
	wxString		m_title;
	size_t			m_iconID;
	wxBoxSizer*		m_vsizer;
	// BBS: new layout
	wxStaticText*	m_page_title;
    bool            m_show = true;
public:
	//BBS: GUI refactor
    Page(wxWindow* parent, const wxString& title, int iconID, wxPanel* tab_owner);
	~Page() {}

	bool				m_is_modified_values{ false };
	bool				m_is_nonsys_values{ true };
	// BBS
    bool            m_split_multi_line      = false;
    bool            m_option_label_at_right = false;

public:
	std::vector <ConfigOptionsGroupShp> m_optgroups;
	DynamicPrintConfig* m_config;

	wxBoxSizer*	vsizer() const { return m_vsizer; }
	wxWindow*	parent() const { return m_parent; }
	const wxString&	title()	 const { return m_title; }
	size_t		iconID() const { return m_iconID; }
	void		set_config(DynamicPrintConfig* config_in) { m_config = config_in; }
	void		reload_config();
    void        update_visibility(ConfigOptionMode mode, bool update_contolls_visibility);
    void        activate(ConfigOptionMode mode, std::function<void()> throw_if_canceled);
    void        clear();
    void        msw_rescale();
    void        sys_color_changed();
    void        refresh();
	Field*		get_field(const t_config_option_key& opt_key, int opt_index = -1) const;
    Line *      get_line(const t_config_option_key &opt_key, int opt_index = -1);
	bool		set_value(const t_config_option_key& opt_key, const boost::any& value);
	// BBS. Add is_extruder_og parameter.
	ConfigOptionsGroupShp	new_optgroup(const wxString& title, const wxString& icon = wxEmptyString, int noncommon_label_width = -1, bool is_extruder_og = false);
	const ConfigOptionsGroupShp	get_optgroup(const wxString& title) const;

	bool		set_item_colour(const wxColour *clr) {
		if (m_item_color != clr) {
			m_item_color = clr;
			return true;
		}
		return false;
	}

	const wxColour	get_item_colour() {
			return *m_item_color;
	}
    bool get_show() const { return m_show; }

    std::map<std::string, std::string> m_opt_id_map;

protected:
	// Color of TreeCtrlItem. The wxColour will be updated only if the new wxColour pointer differs from the currently rendered one.
	const wxColour*		m_item_color;
};


using PageShp = std::shared_ptr<Page>;

class Tab: public wxPanel
{
	//BBS: GUI refactor
protected:
	ParamsPanel*		m_parent;
/*#ifdef __WXOSX__
	wxPanel*			m_tmp_panel;
	int					m_size_move = -1;
#endif // __WXOSX__*/

    Preset::Type        m_type;
	std::string			m_name;
	const wxString		m_title;
	TabPresetComboBox*	m_presets_choice { nullptr };

	//BBS: GUI refactor
	wxPanel*			m_top_panel;
	wxStaticText* m_static_title;
	wxBoxSizer* m_main_sizer;
	wxBoxSizer* m_top_sizer;
	wxBoxSizer* m_top_left_sizer;
	wxGridSizer* m_top_right_sizer;
	wxBoxSizer* m_select_sizer;
	wxBoxSizer* m_tree_sizer;

	ScalableButton*		m_btn_compare_preset;
	ScalableButton*		m_btn_save_preset;
	ScalableButton*		m_btn_delete_preset;
	//ScalableButton*		m_btn_edit_ph_printer {nullptr};
	//ScalableButton*		m_btn_hide_incompatible_presets;
	//wxBoxSizer*			m_hsizer;
	//wxBoxSizer*			m_left_sizer;
	TabCtrl*			m_tabctrl;
	wxImageList*		m_icons;

	wxScrolledWindow*	m_page_view {nullptr};
	//wxBoxSizer*			m_page_sizer {nullptr};

    //ModeSizer*			m_mode_sizer {nullptr};

   	struct PresetDependencies {
		Preset::Type type	  = Preset::TYPE_INVALID;
		wxCheckBox 	*checkbox = nullptr;
		ScalableButton 	*btn  = nullptr;
		std::string  key_list; // "compatible_printers"
		std::string  key_condition;
		wxString     dialog_title;
		wxString     dialog_label;
	};
	PresetDependencies 	m_compatible_printers;
	PresetDependencies 	m_compatible_prints;

    /* Indicates, that default preset or preset inherited from default is selected
     * This value is used for a options color updating
     * (use green color only for options, which values are equal to system values)
     */
    bool                    m_is_default_preset {false};

	// just be used for edit filament dialog
    bool m_just_edit{false};

	ScalableButton*			m_undo_btn;
	ScalableButton*			m_undo_to_sys_btn;
	//ScalableButton*			m_question_btn;
	ScalableButton*			m_btn_search;
    StaticBox *				m_search_item;
    TextInput *				m_search_input;

    wxPanel*                            m_override_dashboard { nullptr };
    wxStaticText*                       m_override_title { nullptr };
    wxStaticText*                       m_override_summary { nullptr };
    wxStaticText*                       m_override_scope { nullptr };
    ScalableButton*                     m_override_review_btn { nullptr };

	// Cached bitmaps.
	// A "flag" icon to be displayned next to the preset name in the Tab's combo box.
	ScalableBitmap			m_bmp_show_incompatible_presets;
	ScalableBitmap			m_bmp_hide_incompatible_presets;
	// Bitmaps to be shown on the "Revert to system" aka "Lock to system" button next to each input field.
	ScalableBitmap 			m_bmp_value_lock;
	ScalableBitmap 			m_bmp_value_unlock;
	ScalableBitmap 			m_bmp_white_bullet;
	// The following bitmap points to either m_bmp_value_unlock or m_bmp_white_bullet, depending on whether the current preset has a parent preset.
	ScalableBitmap 		   *m_bmp_non_system;
	// Bitmaps to be shown on the "Undo user changes" button next to each input field.
	ScalableBitmap 			m_bmp_value_revert;

    std::vector<ScalableButton*>	m_scaled_buttons = {};
    std::vector<ScalableBitmap*>	m_scaled_bitmaps = {};
    std::vector<ScalableBitmap>     m_scaled_icons_list = {};

	// Colors for ui "decoration"
	wxColour			m_sys_label_clr;
	wxColour			m_modified_label_clr;
	wxColour			m_default_text_clr;

	// Tooltip text for reset buttons (for whole options group)
	wxString			m_ttg_value_lock;
	wxString			m_ttg_value_unlock;
	wxString			m_ttg_white_bullet_ns;
	// The following text points to either m_ttg_value_unlock or m_ttg_white_bullet_ns, depending on whether the current preset has a parent preset.
	wxString			*m_ttg_non_system;
	// Tooltip text to be shown on the "Undo user changes" button next to each input field.
	wxString			m_ttg_white_bullet;
	wxString			m_ttg_value_revert;

	// Tooltip text for reset buttons (for each option in group)
	wxString			m_tt_value_lock;
	wxString			m_tt_value_unlock;
	// The following text points to either m_tt_value_unlock or m_ttg_white_bullet_ns, depending on whether the current preset has a parent preset.
	wxString			*m_tt_non_system;
	// Tooltip text to be shown on the "Undo user changes" button next to each input field.
	wxString			m_tt_white_bullet;
	wxString			m_tt_value_revert;

	int					m_icon_count;
	std::map<std::string, size_t>	m_icon_index;		// Map from an icon file name to its index
	std::map<wxString, std::string>	m_category_icon;	// Map from a category name to an icon file name
	std::vector<PageShp>			m_pages;
	Page*				m_active_page {nullptr};
	bool				m_disable_tree_sel_changed_event {false};
	bool				m_show_incompatible_presets;
	int					m_last_select_item = -1;

    std::vector<Preset::Type>	m_dependent_tabs;
	enum OptStatus { osSystemValue = 1, osInitValue = 2 };
	std::map<std::string, int>	m_options_list;
    std::map<std::string, int> m_all_extruder_options_status;
	int							m_opt_status_value = 0;

	bool				m_is_modified_values{ false };
	bool				m_is_nonsys_values{ true };
	bool				m_postpone_update_ui {false};

    void                set_type();

    int                 m_em_unit;
    // To avoid actions with no-completed Tab
    bool                m_completed { false };
    ConfigOptionMode    m_mode = comAdvanced; // to correct first Tab update_visibility() set mode to Advanced

	struct Highlighter
	{
		void set_timer_owner(wxEvtHandler* owner, int timerid = wxID_ANY);
		void init(std::pair<OG_CustomCtrl*, bool*>);
		void blink();
		void invalidate();

	private:
		OG_CustomCtrl*	m_custom_ctrl	{nullptr};
		bool*			m_show_blink_ptr{nullptr};
		int				m_blink_counter	{0};
	    wxTimer         m_timer;
	}
    m_highlighter;

	DynamicPrintConfig 	m_cache_config;
    std::vector<std::string> m_cache_options;


    bool				m_page_switch_running = false;
	bool				m_page_switch_planned = false;

    bool				m_is_timelapse_wipe_tower_already_prompted = false;

    // Previous combo state for the "undo support material setup" detection. Re-seeded after every
    // check and by refresh_support_interface_combo_baseline(). See SupportComboAdvisor.hpp.
    SupportComboBaseline m_support_combo_baseline;
    // The dialog runs a nested event loop; without this, queued rechecks stack up more dialogs.
    bool				m_support_interface_revert_dialog_running = false;

public:
	PresetBundle*		m_preset_bundle;
	bool				m_show_btn_incompatible_presets = false;
	PresetCollection*	m_presets = nullptr;
	DynamicPrintConfig*	m_config;
	ogStaticText*		m_parent_preset_description_line = nullptr;
	ScalableButton*		m_detach_preset_btn	= nullptr;

	// map of option name -> wxColour (color of the colored label, associated with option)
    // Used for options which don't have corresponded field
	std::map<std::string, wxColour>	m_colored_Label_colors;

    // Counter for the updating (because of an update() function can have a recursive behavior):
    // 1. increase value from the very beginning of an update() function
    // 2. decrease value at the end of an update() function
    // 3. propagate changed configuration to the Plater when (m_update_cnt == 0) only
    int                 m_update_cnt = 0;

    SwitchButton *m_mode_view = nullptr;
    wxSizer *       m_variant_sizer   = nullptr;
    NozzleVariantSwitcher *m_variant_switch = nullptr;
    MultiSwitchButton *  m_variant_combo   = nullptr;
    wxSizer *       m_nozzle_status_sizer = nullptr;
    wxStaticBitmap * m_wiki_bmp  = nullptr;
	wxStaticText *  m_wiki_label = nullptr;
    ScalableButton *m_extruder_sync   = nullptr;
	wxPanel *       m_extruder_sync_box  = nullptr;
    std::vector<NozzleVolumeType> m_actual_nozzle_volumes;
    std::unordered_map<std::string, int> m_multi_variant_status;

public:
	// BBS
	Tab(ParamsPanel* parent, const wxString& title, Preset::Type type);

    ~Tab() {}

	wxWindow*	parent() const { return m_parent; }
	wxString	title()	 const { return m_title; }
	std::string	name()	 const { return m_presets->name(); }
    Preset::Type type()  const { return m_type; }
    // The tab is already constructed.
    bool 		completed() const { return m_completed; }
	virtual bool supports_printer_technology(const PrinterTechnology tech) const = 0;

	void		create_preset_tab();
    void        add_scaled_button(wxWindow* parent, ScalableButton** btn, const std::string& icon_name,
                                  const wxString& label = wxEmptyString,
                                  long style = wxBU_EXACTFIT | wxNO_BORDER);
    void        add_scaled_bitmap(wxWindow* parent, ScalableBitmap& btn, const std::string& icon_name);
	void		update_ui_items_related_on_parent_preset(const Preset* selected_preset_parent);
    void		load_current_preset();
    //BBS: reactive preset combo box
    void        reactive_preset_combo_box();
	void        rebuild_page_tree();
    void		update_btns_enabling();
    void		update_preset_choice();
    /**
     * \brief Bring the tab in line with the collection's edited preset
     *
     * Reloads the whole tab when the edited preset was switched without going through select_preset(),
     * otherwise only repaints the preset combo. Never loads a tab that has not loaded a preset yet.
     */
    void        sync_with_edited_preset();
    // Select a new preset, possibly delete the current one.
    bool select_preset(std::string preset_name = "", bool delete_current = false, const std::string &last_selected_ph_printer_name = "", bool force_select = false, bool force_no_transfer = false);
	bool		may_discard_current_dirty_preset(PresetCollection* presets = nullptr, const std::string& new_printer_name = "", bool no_transfer = false, ForceOption force_op = ForceOption::fopNone);

    virtual void    clear_pages();
    virtual void    update_description_lines();
    virtual void    activate_selected_page(std::function<void()> throw_if_canceled);

	void		OnTreeSelChange(wxCommandEvent& event);
	void		OnKeyDown(wxKeyEvent& event);

	void		compare_preset();
	//BBS: add project embedded preset relate logic
	void        save_preset(std::string name = std::string(), bool detach = false, bool save_to_project = false, bool from_input = false, std::string input_name = "");
	//void		save_preset(std::string name = std::string(), bool detach = false);

	void		delete_preset();
	void		toggle_show_hide_incompatible();
	void		update_show_hide_incompatible_button();
	void		update_ui_from_settings();
	void		update_label_colours();
	void		decorate();
        wxString        override_scope_label() const;
        void            update_override_dashboard(const std::vector<std::string>& dirty_options,
                                                  const std::vector<std::string>& nonsys_options);
	void		update_changed_ui();
	void		get_sys_and_mod_flags(const std::string& opt_key, bool& sys_page, bool& modified_page);
    void        update_changed_tree_ui();
	void		update_undo_buttons();
    void        update_extruder_switch_colors();
    void        update_all_extruder_options_status();
    void        check_extruder_options_status(int index, bool &sys_extruder, bool &modified_extruder, const std::vector<PageShp>& pages_to_check);
    bool        disable_arc_fitting();

    void		on_roll_back_value(const bool to_sys = false);

	PageShp		add_options_page(const wxString& title, const std::string& icon, bool is_extruder_pages = false);
	static wxString translate_category(const wxString& title, Preset::Type preset_type);

	virtual void	OnActivate();
	virtual void	on_preset_loaded() {}
	virtual void	build() = 0;
	virtual void	update() = 0;
	virtual void	toggle_options() = 0;
	// For lines whose visibility depends on state outside this tab's config, such as the nozzle setup.
	void			update_toggled_lines();
	virtual void	init_options_list();
    virtual void    update_custom_dirty(std::vector<std::string> &dirty_options, std::vector<std::string> &nonsys_options) {}
	void			load_initial_data();
	void			update_dirty();
	//BBS update plater presets if update_plater_presets = true
	void			update_tab_ui(bool update_plater_presets = false);
	void			load_config(const DynamicPrintConfig& config);
	virtual void	reload_config();
    void            update_mode();
    void            update_visibility();
    virtual void    msw_rescale();
    virtual void	sys_color_changed();
	Field*			get_field(const t_config_option_key& opt_key, int opt_index = -1) const;
	std::pair<OG_CustomCtrl*, bool*> get_custom_ctrl_with_blinking_ptr(const t_config_option_key& opt_key, int opt_index = -1);

    Field*          get_field(const t_config_option_key &opt_key, Page** selected_page, int opt_index = -1);
    void            toggle_option(const std::string &opt_key, bool toggle, int opt_index = -1);
    void            toggle_line(const std::string &opt_key, bool toggle, int opt_index = -1); // BBS: hide some line
	wxSizer*		description_line_widget(wxWindow* parent, ogStaticText** StaticText, wxString text = wxEmptyString);
	bool			current_preset_is_dirty() const;
	bool			saved_preset_is_dirty() const;
	void            update_saved_preset_from_current_preset();
    void            update_pages_with_multi_variant();

	DynamicPrintConfig*	get_config() { return m_config; }
    PresetCollection *  get_presets() { return m_presets; }
    TabPresetComboBox *  get_combo_box() { return m_presets_choice; }

	virtual void    on_value_change(const std::string& opt_key, const boost::any& value);

    void            update_wiping_button_visibility();
	void			activate_option(const std::string& opt_key, const wxString& category);
    void			apply_searcher();
	void			cache_config_diff(const std::vector<std::string>& selected_options);
	void			apply_config_from_cache();

private:
    // Name of the preset the option fields were last loaded from.
    std::string m_loaded_preset_name;

    // when transfer modified options to a new printer, we may need do some work here
    void remap_variant_cache();

    // If the baseline says we *were* a support-material combination and found_recommendation says
    // we no longer are, ask whether the user is exiting support material usage and, on Yes,
    // restore the still-applied support-specific parameters. Returns true if such a revert was
    // detected, whatever the answer. Never re-seeds the baseline -- callers do that afterwards.
    // Single-scope only: a filament delete releases many scopes at once and goes through
    // TabPrintModel::prompt_support_revert_after_filament_delete() instead.
    bool maybe_prompt_support_interface_revert(bool found_recommendation, int current_plate_idx);

public:
    // Silently recompute the combo baseline from the current m_config and plate, e.g. after a
    // preset/project load or a plate switch. only_if_plate_changed is for the plate-selection
    // event, which also fires for re-selections: re-seeding then would discard a baseline that a
    // queued recheck is about to need.
    void refresh_support_interface_combo_baseline(bool only_if_plate_changed = false);

    // Re-run the combo detection against the current config and model. Returns the keys this
    // tab's scope still holds at the values the recommendation set, now that the combination
    // stopped holding; empty when there is nothing to offer. Always re-seeds the baseline, so one
    // filament delete is evaluated exactly once. Never prompts: the delete path merges this with
    // the per-object leftovers into a single dialog.
    DynamicPrintConfig take_support_combo_leftovers();

    // Queue the post-delete recheck. The filament-delete path is mid-update (under a wxBusyCursor)
    // and must not raise a modal dialog inline. Repeated calls within one event-loop turn collapse
    // into a single recheck.
    static void schedule_support_interface_combo_recheck();

protected:
    // Applies a process-scope support recommendation to the preset, support z gaps included. On the global Print
    // tab in multi-diameter mode those gaps are also copied to the project config, as project_gap when set.
    void apply_support_recommendation(DynamicPrintConfig &conf, std::optional<double> project_gap = std::nullopt);
    // Shows the keys of the recommendation that differ from the current values and applies them on Yes.
    // Returns whether a dialog was shown.
    bool prompt_support_recommendation(const SupportComboRecommendation &rec, const DynamicPrintConfig &recommended_conf);
    void on_project_config_changed();
    // Support z gap this tab's scope slices with, -1 while multi-diameter auto still decides it.
    double effective_support_z_distance(const std::string &opt_key) const;
    // m_config with the support z gaps replaced by effective_support_z_distance(), for the combo baseline.
    DynamicPrintConfig support_combo_current_values() const;
    // Objects whose model materials the support combination is judged on; empty = every object on the plate.
    virtual std::vector<ModelObject *> support_combo_objects() const { return {}; }
    // compute_support_interface_recommendation() over this tab's scope.
    bool support_combo_recommendation(int interface_filament_id, SupportComboRecommendation &rec,
                                      bool require_interface = true) const;

public:

    // Restore the parameters listed in keys_conf to their "default", which depends on the scope
    // the tab edits: the selected preset's system value on the global Print tab, or an object
    // override pinned to that value / no override at all on an object tab. Only the key set of
    // keys_conf matters to the overrides.
    // extra_objects are unselected objects the user chose to restore along with the panel's own.
    virtual void restore_support_specific_params_to_default(const DynamicPrintConfig         &keys_conf,
                                                            const std::vector<ModelObject *> &extra_objects = {});

    // The value a support parameter falls back to with nothing overriding it: the selected
    // preset's system parent, else the definition default. Caller owns the clone; null when the
    // key has neither. Only meaningful on the global Print tab, which owns the presets.
    ConfigOption *clone_default_support_value(const std::string &key);

    // Whether this tab's scope can restore key on its own. The object scope cannot restore a key
    // with no object-level copy (today only independent_support_layer_height): it lives in the
    // global preset, which an object edit must not rewrite.
    virtual bool owns_support_revert_key(const std::string &) { return true; }

    void            show_timelapse_warning_dialog();

	const std::map<wxString, std::string>& get_category_icon_map() { return m_category_icon; }
	//BBS: GUI refactor
	bool update_current_page_in_background(int& item);
	void unselect_tree_item();
	// BBS: new layout
	void set_expanded(bool value);
	void restore_last_select_item();

	static bool validate_custom_gcode(const wxString& title, const std::string& gcode);
	bool        validate_custom_gcodes();
    bool        validate_custom_gcodes_was_shown{ false };
    void        set_just_edit(bool just_edit);

    void        update_extruder_variants(int extruder_id = -1, bool reload = true);
    void        switch_excluder(int extruder_id = -1, bool reload = true);
    void        sync_excluder();
	void        update_nozzle_status_display();
	void        parse_extruder_selection(int selection, int &extruder_id, NozzleVolumeType &nozzle_type);
    int         calculate_selection_index_for_variant(int extruder_id, NozzleVolumeType nozzle_type);
	bool        get_extruder_sync_enable_state(int extruder_id);
	int         get_current_active_extruder();
    void        show_wiki();

	std::vector<wxString>  generate_extruder_options();
	std::vector<NozzleVariantSwitcher::Option> generate_nozzle_variant_options();
    // 1-based slot indices in the nozzle inventory of extruder_id whose volume_type
    // matches `flow_type` and whose diameter matches the printer preset's
    // nozzle_diameter[extruder_id]. Reflects the user's saved nozzle inventory
    // (Extruder Settings dialog), independent of any connected machine.
    std::vector<int>       collect_configured_nozzles(int extruder_id, NozzleFlowType flow_type);
    NozzleVolumeType       get_actual_nozzle_volume_type(int extruder_id);
    NozzleFlowType         get_actual_nozzle_flow_type(int selection);
    ExtruderType           get_actual_extruder_type(int selection);

protected:
	void			create_line_with_widget(ConfigOptionsGroup* optgroup, const std::string& opt_key, const std::string& path, widget_t widget);
	wxSizer*		compatible_widget_create(wxWindow* parent, PresetDependencies &deps);
	void 			compatible_widget_reload(PresetDependencies &deps);
	void			load_key_value(const std::string& opt_key, const boost::any& value, bool saved_value = false);

	//BBS: GUI refactor
	// return true if cancelled
	bool			tree_sel_change_delayed(wxCommandEvent& event);
	void			on_presets_changed();
	void			build_preset_description_line(ConfigOptionsGroup* optgroup);
	void			update_preset_description_line();
	void			update_frequently_changed_parameters();
	void			set_tooltips_text();
    void			filter_diff_option(std::vector<std::string> &options);

    ConfigManipulation m_config_manipulation;
    ConfigManipulation get_config_manipulation();
};

class TabPrint : public Tab
{
public:
	//BBS: GUI refactor
	TabPrint(ParamsPanel* parent, Preset::Type type = Preset::TYPE_PRINT) :
        Tab(parent, _(L("Process")), type) {}
	~TabPrint() {}

	void		build() override;
	void		reload_config() override;
	void		update_description_lines() override;
	void		toggle_options() override;
	void		update() override;
	void		clear_pages() override;
	bool 		supports_printer_technology(const PrinterTechnology tech) const override { return tech == ptFFF; }

	void		init_options_list() override;

protected:
	// Multi-diameter support z gaps live on the project config; their field already wrote the new value there.
	void		on_value_change(const std::string &opt_key, const boost::any &value) override;
	void		update_custom_dirty(std::vector<std::string> &dirty_options, std::vector<std::string> &nonsys_options) override;
	// The project gaps stand in for the preset gaps while multi-diameter mode is on.
	void		toggle_project_support_z_distance_lines();

private:
	ogStaticText*	m_recommended_thin_wall_thickness_description_line = nullptr;
	ogStaticText*	m_top_bottom_shell_thickness_explanation = nullptr;
};

class TabPrintModel : public TabPrint
{
public:
	//BBS: GUI refactor
	TabPrintModel(ParamsPanel* parent, std::vector<std::string> const & keys);
	~TabPrintModel() {}

	void build() override;

	void set_model_config(std::map<ObjectBase *, ModelConfig *> const & object_configs);

	bool has_model_config() const { return !m_object_configs.empty(); }

	// 获取对象配置映射，用于支撑参数推荐等场景
	const std::map<ObjectBase *, ModelConfig *>& get_object_configs() const { return m_object_configs; }

	void update_model_config();

	virtual void reset_model_config();

	bool has_key(std::string const &key);

	bool owns_support_revert_key(const std::string &key) override { return has_key(key); }

	// The one dialog a filament delete raises. lost_objects / object_keys come from the pre-delete
	// snapshot (so this works with nothing selected), global_keys from the global Print tab. A
	// setup made in both scopes is undone by a single answer:
	//   affected objects selected -- selection wording, keeps the selected / all objects choice;
	//   nothing selected          -- the objects are named instead, one Yes takes back every scope.
	// The leading wording always names a scope that really is restored; the others get a line of
	// their own, so the dialog never promises a change it will not make.
	// Returns true when the dialog was shown, whatever the answer.
	bool prompt_support_revert_after_filament_delete(const std::vector<ModelObject *> &lost_objects,
	                                                 const DynamicPrintConfig         &object_keys,
	                                                 const DynamicPrintConfig         &global_keys);

	// Object/plate scope: "restore to default" keeps the change inside the object. Keys the global
	// preset still holds at the recommended value get an object override pinned to the default,
	// since dropping the override would inherit the recommendation straight back; the rest just
	// lose their override. Global-only keys are skipped. Applies to the current selection.
	void restore_support_specific_params_to_default(const DynamicPrintConfig         &keys_conf,
	                                                const std::vector<ModelObject *> &extra_objects = {}) override;

	// The same restore on an explicit set of objects, ignoring the selection.
	void restore_support_params_on_objects(const DynamicPrintConfig         &keys_conf,
	                                       const std::vector<ModelObject *> &objects);

protected:
	virtual void    activate_selected_page(std::function<void()> throw_if_canceled);

	virtual void    on_value_change(const std::string& opt_key, const boost::any& value) override;

	virtual void    notify_changed(ObjectBase * object) = 0;

	virtual void	reload_config();

	virtual void	update_custom_dirty(std::vector<std::string> &dirty_options, std::vector<std::string> &nonsys_options) override;

private:
	// Shared body of the two restores above, working on an explicit (owner, config) list so it can
	// serve both the selection -- which may hold volumes or layer ranges, not just objects -- and a
	// plain object list.
	void restore_support_params_on(const DynamicPrintConfig                                  &keys_conf,
	                               const std::vector<std::pair<ObjectBase *, ModelConfig *>> &targets);

protected:
	std::vector<std::string> m_keys;
	PresetCollection m_prints;
	Tab * m_parent_tab;
	std::map<ObjectBase *, ModelConfig *> m_object_configs;
	std::vector<std::string> m_all_keys;
	std::vector<std::string> m_null_keys;
	bool m_back_to_sys = false;
};


class TabPrintPlate : public TabPrintModel
{
public:
	//BBS: GUI refactor
	TabPrintPlate(ParamsPanel* parent);
	~TabPrintPlate() {}
	void build() override;
	void reset_model_config() override;
	void update_bed_type_list();
    void update_mixed_filament_seq_state();
	int show_spiral_mode_settings_dialog(bool is_object_config) { return m_config_manipulation.show_spiral_mode_settings_dialog(is_object_config); }

protected:
	virtual void    on_value_change(const std::string& opt_key, const boost::any& value) override;
	virtual void    notify_changed(ObjectBase* object) override;
	virtual void	update_custom_dirty(std::vector<std::string> &dirty_options, std::vector<std::string> &nonsys_options) override;
};

class TabPrintObject : public TabPrintModel
{
public:
	//BBS: GUI refactor
	TabPrintObject(ParamsPanel* parent);
	~TabPrintObject() {}
protected:
	virtual void    notify_changed(ObjectBase * object) override;
	// The selected objects only: an object's interface filament is judged on its own materials.
	std::vector<ModelObject *> support_combo_objects() const override;
};

class TabPrintPart : public TabPrintModel
{
public:
	//BBS: GUI refactor
	TabPrintPart(ParamsPanel* parent);
	~TabPrintPart() {}
	void build() override;
	void toggle_options() override;
protected:
	virtual void    notify_changed(ObjectBase * object) override;
};

class TabPrintLayer : public TabPrintModel
{
public:
	//BBS: GUI refactor
	TabPrintLayer(ParamsPanel* parent);
	~TabPrintLayer() {}
protected:
	virtual void    notify_changed(ObjectBase* object) override;
	virtual void    update_custom_dirty(std::vector<std::string> &dirty_options, std::vector<std::string> &nonsys_options) override;
};

class TabFilament : public Tab
{
private:
	ogStaticText*	m_volumetric_speed_description_line {nullptr};
	ogStaticText*	m_cooling_description_line {nullptr};
	// Auxiliary part cooling fan groups. Whether the optional one is shown, and how both
	// are titled, depends on the machine. See TabFilament::toggle_options().
	ConfigOptionsGroupShp m_aux_fan_standard_optgroup;
	ConfigOptionsGroupShp m_aux_fan_optional_optgroup;
	MultiSwitchButton* m_flush_mode_switch {nullptr};
	wxWindow*          m_flush_mode_panel {nullptr};
	int                m_flush_mode_selection {0};

    bool            m_single_hotend_change {false};
    void            build_filament_page(const PageShp& page);
    void            update_filament_page();

    void            add_filament_overrides_page();
    void            update_filament_overrides_page();
    int             get_override_variant_index(const std::string &opt_key);
    void            discard_override_last_values_on_preset_change();
    void            remember_filament_override_value(ConfigOptionsGroupShp optgroup, const std::string &opt_key);
    bool            restore_filament_override_value(Field *field, const std::string &opt_key);
    bool            seed_filament_override_from_printer(ConfigOptionsGroupShp optgroup, Field *field, const std::string &opt_key);
	void 			update_volumetric_flow_preset_hints();
    /**
     * \brief Flag the shown nozzle print temperatures that lie outside the recommended range
     */
    void            update_nozzle_temperature_warnings();

    std::map<std::string, wxCheckBox*> m_overrides_options;
    // Value each override held before it was unchecked, kept per extruder variant so that
    // re-checking restores the user value instead of re-seeding from the printer preset.
    std::map<std::pair<std::string, int>, boost::any> m_override_last_values;
    std::string                                       m_override_last_values_preset;

public:
	//BBS: GUI refactor
	TabFilament(ParamsPanel* parent) :
		Tab(parent, _(L("Filament")), Slic3r::Preset::TYPE_FILAMENT) {}
	~TabFilament() {}

	void		build() override;
	void		reload_config() override;
	void		update_description_lines() override;
	void		toggle_options() override;
	void		update() override;
    void        init_options_list() override;
    void        clear_pages() override;
    void        activate_selected_page(std::function<void()> throw_if_canceled) override;
	bool 		supports_printer_technology(const PrinterTechnology tech) const override { return tech == ptFFF; }
};

class TabPrinter : public Tab
{
private:
	bool		m_has_single_extruder_MM_page = false;
	bool		m_use_silent_mode = false;
	void		append_option_line(ConfigOptionsGroupShp optgroup, const std::string opt_key);
	void		build_ams_filament_time_options(ConfigOptionsGroupShp optgroup);
	void		toggle_ams_filament_time_options();
	bool		m_rebuild_kinematics_page = false;

	ogStaticText*	m_fff_print_host_upload_description_line {nullptr};
	ogStaticText*	m_sla_print_host_upload_description_line {nullptr};

    std::vector<PageShp> m_pages_fff;
    std::vector<PageShp> m_pages_sla;
    std::vector<int> 	 m_extruder_type;
    std::string          m_base_preset_name;
    std::string          m_base_preset_model;
    bool                 m_is_single_ext_multi_nozzle = false;

    /**
     * \brief Show the nozzle count and volume type of one extruder from the nozzle inventory
     *
     * \param extruder_id  0-based extruder
     */
    void refresh_nozzle_display(int extruder_id);

public:
	ScalableButton*	m_reset_to_filament_color = nullptr;

	size_t		m_extruders_count;
	size_t		m_extruders_count_old = 0;
	size_t		m_initial_extruders_count;
	size_t		m_sys_extruders_count;
	size_t		m_cache_extruder_count = 0;
	std::vector<std::string> m_extruder_variant_list;
	std::vector<int> m_extruder_id_list;
	int m_master_extruder_id = 1;

    PrinterTechnology               m_printer_technology = ptFFF;

	//BBS: GUI refactor
    TabPrinter(ParamsPanel* parent) :
        Tab(parent, _L("Machine"), Slic3r::Preset::TYPE_PRINTER) {}
	~TabPrinter() {}

	void		build() override;
    void		build_fff();
    void		build_sla();
	void		reload_config() override;
	void		activate_selected_page(std::function<void()> throw_if_canceled) override;
	void		clear_pages() override;
	void		toggle_options() override;
    void		update() override;
    void		update_fff();
    void		update_sla();
    void        update_pages(); // update m_pages according to printer technology
	void		extruders_count_changed(size_t extruders_count);
	PageShp		build_kinematics_page();
	void		build_unregular_pages(bool from_initial_build = false);
	/**
	 * \brief The selected printer changed; let the nozzles follow it
	 *
	 * Call it before update_compatible(), which reads the nozzles.
	 */
	void		refresh_nozzles_for_printer();
	void		on_preset_loaded() override;
	void		init_options_list() override;
	void		msw_rescale() override;
	bool 		supports_printer_technology(const PrinterTechnology /* tech */) const override { return true; }

	/**
	 * \brief The user picked the volume type of an extruder with one nozzle slot
	 *
	 * An extruder with a nozzle rack takes its type from its slots; there this does nothing.
	 *
	 * \param extruder_id  0-based extruder id, -1 for a single extruder printer
	 * \param type         new volume type of the extruder
	 */
	void		set_extruder_volume_type(int extruder_id, NozzleVolumeType type);

	/**
	 * \brief Refresh everything that follows the nozzles, after any change of preset_bundle->nozzle_inventory
	 *
	 * \param extruder_id  0-based extruder the change touched; null refreshes every extruder. An edit of one
	 *                     extruder must pass it, so the per-filament flow choices on the other extruders stay.
	 */
	void		on_nozzles_changed(std::optional<int> extruder_id = std::nullopt);

	wxSizer*	create_bed_shape_widget(wxWindow* parent);
	void		cache_extruder_cnt();
    bool        apply_extruder_cnt_from_cache();
};

class TabSLAMaterial : public Tab
{
public:
	//BBS: GUI refactor
    TabSLAMaterial(ParamsPanel* parent) :
		Tab(parent, _(_devL("Material Settings")), Slic3r::Preset::TYPE_SLA_MATERIAL) {}
    ~TabSLAMaterial() {}

	void		build() override;
	void		reload_config() override;
	void		toggle_options() override;
	void		update() override;
	bool 		supports_printer_technology(const PrinterTechnology tech) const override { return tech == ptSLA; }
};

class TabSLAPrint : public Tab
{
public:
	//BBS: GUI refactor
    TabSLAPrint(ParamsPanel* parent) :
        Tab(parent, _(L("Process Settings")), Slic3r::Preset::TYPE_SLA_PRINT) {}
    ~TabSLAPrint() {}

	ogStaticText* m_support_object_elevation_description_line = nullptr;

    void		build() override;
	void		reload_config() override;
	void		update_description_lines() override;
	void		toggle_options() override;
    void		update() override;
	void		clear_pages() override;
	bool 		supports_printer_technology(const PrinterTechnology tech) const override { return tech == ptSLA; }
};

} // GUI
} // Slic3r

#endif /* slic3r_Tab_hpp_ */
