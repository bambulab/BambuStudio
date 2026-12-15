#ifndef slic3r_GUI_FilamentUsageDialog_hpp_
#define slic3r_GUI_FilamentUsageDialog_hpp_

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <wx/dataview.h>

#include "FilamentUsage.hpp"
#include "GUI_Utils.hpp"

class wxChoice;
class wxNotebook;
class wxStaticText;

namespace Slic3r { namespace GUI {

// Print history with the filament each print used, the spools it came from and
// what is left on them. Reads the print history of the signed-in account; all
// the rest stays in a file in the configuration folder.
class FilamentUsageDialog : public DPIDialog
{
public:
    explicit FilamentUsageDialog(wxWindow* parent);

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;

private:
    struct SlotChoice
    {
        std::string dev_id;
        std::string slot;
        wxString    label;
    };

    wxWindow* create_spools_page(wxWindow* parent);
    wxWindow* create_prints_page(wxWindow* parent);
    wxWindow* create_summary_page(wxWindow* parent);

    void load_file();
    bool save_file();
    void commit(); // save and show
    void refresh_views();
    void fetch_history();

    void on_add_spool();
    void on_edit_spool();
    void on_load_spool();
    void on_weigh_spool();
    void on_remove_spool();
    void on_assign_print();
    void on_set_print_weight();
    void on_add_print();
    void on_remove_print();
    void on_export_csv();

    SpoolRecord*            selected_spool();
    std::vector<SlotChoice> slot_choices() const;
    wxString                slot_label(const std::string& dev_id, const std::string& slot) const;
    // Moments a spool can be said to be loaded from: now, or the first print of a day.
    std::vector<std::pair<wxString, int64_t>> since_choices() const;

    FilamentLedger m_ledger;
    bool           m_read_only{false}; // the file exists but could not be read
    bool           m_fetching{false};

    wxStaticText*       m_total_text{nullptr};
    wxStaticText*       m_status_text{nullptr};
    wxDataViewListCtrl* m_spool_list{nullptr};
    wxDataViewListCtrl* m_print_list{nullptr};
    wxDataViewListCtrl* m_summary_list{nullptr};
    wxChoice*           m_group_choice{nullptr};

    std::vector<std::string>                    m_spool_rows; // spool id per row
    std::vector<std::pair<std::string, size_t>> m_print_rows; // print id and use index per row

    std::shared_ptr<int> m_alive{std::make_shared<int>(0)};
};

}} // namespace Slic3r::GUI

#endif
