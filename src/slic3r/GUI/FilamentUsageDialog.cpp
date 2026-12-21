#include "FilamentUsageDialog.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <thread>

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

#include <wx/bitmap.h>
#include <wx/button.h>
#include <wx/choice.h>
#include <wx/clrpicker.h>
#include <wx/dcmemory.h>
#include <wx/filedlg.h>
#include <wx/notebook.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>

#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "DeviceCore/DevFilaSystem.h"
#include "DeviceCore/DevManager.h"
#include "DeviceManager.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "format.hpp"

namespace Slic3r { namespace GUI {

namespace {

constexpr int PAGE_SIZE = 20;
constexpr int MAX_PAGES = 100;

std::string file_path() { return (boost::filesystem::path(data_dir()) / "filament_usage.json").string(); }

int64_t now_utc() { return static_cast<int64_t>(std::time(nullptr)); }

wxString format_time(int64_t t) { return t > 0 ? wxDateTime(static_cast<time_t>(t)).Format("%Y-%m-%d %H:%M") : wxString(); }

wxString format_grams(double g) { return wxString::Format("%.1f g", g); }

wxString format_cost(double c) { return c > 0 ? wxString::Format("%.2f", c) : wxString(); }

// Accepts "37,5" as well as "37.5".
bool parse_number(wxString text, double& value)
{
    text.Trim(true).Trim(false);
    text.Replace(",", ".");
    return text.ToCDouble(&value) && std::isfinite(value) && value >= 0;
}

wxString status_label(const PrintRecord& p)
{
    switch (p.status) {
    case PrintRecord::Printing: return _L("Printing");
    case PrintRecord::Success: return _L("Success");
    case PrintRecord::Failed: return _L("Failed");
    case PrintRecord::Cancelled: return _L("Cancelled");
    default: return _L("Unknown");
    }
}

wxIcon color_icon(const std::string& color, int size)
{
    wxBitmap   bmp(size, size);
    wxMemoryDC dc(bmp);
    wxColour   c(from_u8(color));
    dc.SetBrush(wxBrush(c.IsOk() ? c : wxColour(128, 128, 128)));
    dc.SetPen(wxPen(wxColour(128, 128, 128)));
    dc.DrawRectangle(0, 0, size, size);
    dc.SelectObject(wxNullBitmap);
    wxIcon icon;
    icon.CopyFromBitmap(bmp);
    return icon;
}

// Small form: a column of labelled fields with OK and Cancel.
class FormDialog : public DPIDialog
{
public:
    FormDialog(wxWindow* parent, const wxString& title) : DPIDialog(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
    {
        m_sizer = new wxBoxSizer(wxVERTICAL);
        m_grid  = new wxFlexGridSizer(2, FromDIP(8), FromDIP(12));
        m_grid->AddGrowableCol(1);
        m_sizer->Add(m_grid, 1, wxEXPAND | wxALL, FromDIP(16));
        SetSizer(m_sizer);
    }

    wxTextCtrl* add_text(const wxString& label, const wxString& value)
    {
        auto* ctrl = new wxTextCtrl(this, wxID_ANY, value, wxDefaultPosition, wxSize(FromDIP(260), -1));
        add_row(label, ctrl);
        return ctrl;
    }

    wxChoice* add_choice(const wxString& label, const wxArrayString& items, int selection)
    {
        auto* ctrl = new wxChoice(this, wxID_ANY, wxDefaultPosition, wxSize(FromDIP(260), -1), items);
        ctrl->SetSelection(selection);
        add_row(label, ctrl);
        return ctrl;
    }

    wxColourPickerCtrl* add_color(const wxString& label, const wxColour& value)
    {
        auto* ctrl = new wxColourPickerCtrl(this, wxID_ANY, value);
        add_row(label, ctrl);
        return ctrl;
    }

    void add_note(const wxString& text)
    {
        auto* note = new wxStaticText(this, wxID_ANY, text);
        note->Wrap(FromDIP(400));
        m_sizer->Add(note, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(16));
    }

    // validate returns an error to show, or nothing when the form is fine.
    bool run(std::function<wxString()> validate)
    {
        m_sizer->Add(CreateButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
        Bind(
            wxEVT_BUTTON,
            [this, validate](wxCommandEvent& evt) {
                const wxString error = validate();
                if (error.empty())
                    evt.Skip();
                else
                    MessageDialog(this, error, _L("Filament Usage"), wxICON_WARNING | wxOK).ShowModal();
            },
            wxID_OK);
        wxGetApp().UpdateDlgDarkUI(this);
        Fit();
        CenterOnParent();
        return ShowModal() == wxID_OK;
    }

protected:
    void on_dpi_changed(const wxRect&) override
    {
        Fit();
        Refresh();
    }

private:
    void add_row(const wxString& label, wxWindow* ctrl)
    {
        m_grid->Add(new wxStaticText(this, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL);
        m_grid->Add(ctrl, 1, wxEXPAND);
    }

    wxBoxSizer*      m_sizer;
    wxFlexGridSizer* m_grid;
};

// The form shows whole grams, so only a value the user really changed counts.
bool is_changed(double shown, double entered) { return std::abs(std::round(shown) - entered) >= 0.05; }

wxString number_error() { return _L("Please enter a valid number."); }

} // namespace

FilamentUsageDialog::FilamentUsageDialog(wxWindow* parent)
    : DPIDialog(parent, wxID_ANY, _L("Filament Usage"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
{
    auto* sizer = new wxBoxSizer(wxVERTICAL);

    m_total_text = new wxStaticText(this, wxID_ANY, "");
    m_total_text->SetFont(m_total_text->GetFont().Bold().Scaled(1.2f));
    sizer->Add(m_total_text, 0, wxEXPAND | wxALL, FromDIP(14));

    auto* book = new wxNotebook(this, wxID_ANY);
    book->AddPage(create_prints_page(book), _L("Prints"), true);
    book->AddPage(create_spools_page(book), _L("Spools"));
    book->AddPage(create_summary_page(book), _L("Summary"));
    sizer->Add(book, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(10));

    auto* bottom   = new wxBoxSizer(wxHORIZONTAL);
    m_status_text  = new wxStaticText(this, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END);
    auto* refresh  = new wxButton(this, wxID_ANY, _L("Refresh"));
    auto* export_b = new wxButton(this, wxID_ANY, _L("Export CSV") + dots);
    auto* close    = new wxButton(this, wxID_CANCEL, _L("Close"));
    refresh->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { fetch_history(); });
    export_b->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { on_export_csv(); });
    bottom->Add(m_status_text, 1, wxALIGN_CENTER_VERTICAL);
    for (wxButton* b : {refresh, export_b, close}) bottom->Add(b, 0, wxLEFT, FromDIP(14));
    sizer->Add(bottom, 0, wxEXPAND | wxALL, FromDIP(12));

    SetSizer(sizer);
    SetMinSize(wxSize(FromDIP(760), FromDIP(420)));
    SetSize(wxSize(FromDIP(1000), FromDIP(620)));
    wxGetApp().UpdateDlgDarkUI(this);
    CenterOnParent();

    load_file();
    refresh_views();
    fetch_history();
}

void FilamentUsageDialog::on_dpi_changed(const wxRect&)
{
    SetMinSize(wxSize(FromDIP(760), FromDIP(420)));
    Layout();
    Refresh();
}

static wxPanel* create_list_page(wxWindow* parent, wxDataViewListCtrl*& list, wxBoxSizer*& buttons)
{
    auto* page  = new wxPanel(parent);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    buttons     = new wxBoxSizer(wxHORIZONTAL);
    list        = new wxDataViewListCtrl(page, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxDV_SINGLE | wxDV_ROW_LINES);
    wxGetApp().UpdateDVCDarkUI(list);
    sizer->Add(buttons, 0, wxEXPAND | wxALL, page->FromDIP(8));
    sizer->Add(list, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, page->FromDIP(8));
    page->SetSizer(sizer);
    return page;
}

static void add_column(wxDataViewListCtrl* list, const wxString& title, int width, wxAlignment align = wxALIGN_LEFT)
{
    list->AppendTextColumn(title, wxDATAVIEW_CELL_INERT, list->FromDIP(width), align, wxDATAVIEW_COL_RESIZABLE);
}

wxWindow* FilamentUsageDialog::create_prints_page(wxWindow* parent)
{
    wxBoxSizer* buttons = nullptr;
    wxPanel*    page    = create_list_page(parent, m_print_list, buttons);
    add_column(m_print_list, _L("Date"), 125);
    add_column(m_print_list, _L("Print"), 210);
    add_column(m_print_list, _L("Status"), 75);
    add_column(m_print_list, _L("Slot"), 95);
    add_column(m_print_list, _L("Material"), 60);
    add_column(m_print_list, _L("Spool"), 95);
    add_column(m_print_list, _L("Filament"), 75, wxALIGN_RIGHT);
    add_column(m_print_list, _L("Cost"), 55, wxALIGN_RIGHT);

    auto add = [&](const wxString& label, void (FilamentUsageDialog::*handler)()) {
        auto* b = new wxButton(page, wxID_ANY, label);
        b->Bind(wxEVT_BUTTON, [this, handler](wxCommandEvent&) { (this->*handler)(); });
        buttons->Add(b, 0, wxRIGHT, FromDIP(14));
    };
    add(_L("Assign to spool") + dots, &FilamentUsageDialog::on_assign_print);
    add(_L("Set weight") + dots, &FilamentUsageDialog::on_set_print_weight);
    add(_L("Add print") + dots, &FilamentUsageDialog::on_add_print);
    add(_L("Remove added print"), &FilamentUsageDialog::on_remove_print);
    return page;
}

wxWindow* FilamentUsageDialog::create_spools_page(wxWindow* parent)
{
    wxBoxSizer* buttons = nullptr;
    wxPanel*    page    = create_list_page(parent, m_spool_list, buttons);
    m_spool_list->AppendIconTextColumn(_L("Spool"), wxDATAVIEW_CELL_INERT, FromDIP(190), wxALIGN_LEFT, wxDATAVIEW_COL_RESIZABLE);
    add_column(m_spool_list, _L("Material"), 80);
    add_column(m_spool_list, _L("Loaded in"), 190);
    add_column(m_spool_list, _L("Remaining"), 130, wxALIGN_RIGHT);
    add_column(m_spool_list, _L("Used"), 90, wxALIGN_RIGHT);
    add_column(m_spool_list, _L("Prints"), 60, wxALIGN_RIGHT);
    add_column(m_spool_list, _L("Cost"), 70, wxALIGN_RIGHT);

    auto add = [&](const wxString& label, void (FilamentUsageDialog::*handler)()) {
        auto* b = new wxButton(page, wxID_ANY, label);
        b->Bind(wxEVT_BUTTON, [this, handler](wxCommandEvent&) { (this->*handler)(); });
        buttons->Add(b, 0, wxRIGHT, FromDIP(14));
    };
    add(_L("Add spool") + dots, &FilamentUsageDialog::on_add_spool);
    add(_L("Load in slot") + dots, &FilamentUsageDialog::on_load_spool);
    add(_L("Weigh") + dots, &FilamentUsageDialog::on_weigh_spool);
    add(_L("Edit") + dots, &FilamentUsageDialog::on_edit_spool);
    add(_L("Remove"), &FilamentUsageDialog::on_remove_spool);
    // Double click. CallAfter: the form must not open while the list still handles the event.
    m_spool_list->Bind(wxEVT_DATAVIEW_ITEM_ACTIVATED, [this](wxDataViewEvent&) { CallAfter(&FilamentUsageDialog::on_edit_spool); });
    return page;
}

wxWindow* FilamentUsageDialog::create_summary_page(wxWindow* parent)
{
    wxBoxSizer* buttons = nullptr;
    wxPanel*    page    = create_list_page(parent, m_summary_list, buttons);

    wxArrayString groups;
    groups.Add(_L("Month"));
    groups.Add(_L("Material"));
    groups.Add(_L("Spool"));
    groups.Add(_L("Printer"));
    m_group_choice = new wxChoice(page, wxID_ANY, wxDefaultPosition, wxDefaultSize, groups);
    m_group_choice->SetSelection(0);
    m_group_choice->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { refresh_views(); });
    buttons->Add(new wxStaticText(page, wxID_ANY, _L("Group by")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    buttons->Add(m_group_choice, 0, wxALIGN_CENTER_VERTICAL);

    add_column(m_summary_list, _L("Group"), 240);
    add_column(m_summary_list, _L("Prints"), 80, wxALIGN_RIGHT);
    add_column(m_summary_list, _L("Filament"), 110, wxALIGN_RIGHT);
    add_column(m_summary_list, _L("Failed or cancelled"), 150, wxALIGN_RIGHT);
    add_column(m_summary_list, _L("Cost"), 90, wxALIGN_RIGHT);
    return page;
}

// ---------------------------------------------------------------------- data

void FilamentUsageDialog::load_file()
{
    const std::string path = file_path();
    if (!boost::filesystem::exists(path)) return;
    try {
        boost::nowide::ifstream in(path);
        m_ledger.from_json(nlohmann::json::parse(in));
    } catch (const std::exception& e) {
        // Never write over a file that holds the user's data but cannot be read.
        m_read_only = true;
        BOOST_LOG_TRIVIAL(error) << "[filament-usage] cannot read the ledger: " << e.what();
    }
}

bool FilamentUsageDialog::save_file()
{
    if (m_read_only) return false;
    try {
        const std::string path = file_path();
        const std::string tmp  = path + ".tmp";
        {
            boost::nowide::ofstream out(tmp);
            out << m_ledger.to_json().dump(1, ' ', false, nlohmann::json::error_handler_t::replace);
            out.close();
            if (!out) throw std::runtime_error("write failed");
        }
        boost::filesystem::rename(tmp, path);
        return true;
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "[filament-usage] cannot save the ledger: " << e.what();
        return false;
    }
}

void FilamentUsageDialog::commit()
{
    const bool saved = save_file();
    refresh_views();
    if (!saved)
        MessageDialog(this, format_wxstr(_L("The changes could not be saved to %1%."), from_u8(file_path())), _L("Filament Usage"),
                      wxICON_ERROR | wxOK)
            .ShowModal();
}

void FilamentUsageDialog::fetch_history()
{
    if (m_fetching) return;
    if (m_read_only) {
        m_status_text->SetLabel(format_wxstr(_L("%1% could not be read. Nothing will be saved."), from_u8(file_path())));
        return;
    }
    NetworkAgent* agent = wxGetApp().getAgent();
    if (!agent || !agent->is_user_login()) {
        m_status_text->SetLabel(_L("Sign in to load the print history."));
        return;
    }

    m_fetching = true;
    m_status_text->SetLabel(_L("Loading the print history") + dots);

    // Pages come newest first, so paging can stop at the first page that holds
    // nothing new and nothing that may still change.
    const int64_t         now = now_utc();
    std::set<std::string> settled;
    for (const PrintRecord& p : m_ledger.prints())
        if (m_ledger.is_settled(p.id, now)) settled.insert(p.id);

    std::weak_ptr<int> alive = m_alive;
    std::thread([this, agent, alive, settled]() {
        std::vector<nlohmann::json> pages;
        bool                        ok = true;
        for (int page = 0; page < MAX_PAGES; ++page) {
            BBL::TaskQueryParams params;
            params.limit  = PAGE_SIZE;
            params.offset = page * PAGE_SIZE;
            std::string body;
            if (agent->get_user_tasks(params, &body) != 0) {
                ok = false;
                break;
            }
            nlohmann::json reply = nlohmann::json::parse(body, nullptr, false);
            if (reply.is_discarded() || !reply.is_object()) {
                ok = false;
                break;
            }
            auto hits = reply.find("hits");
            if (hits == reply.end() || !hits->is_array() || hits->empty()) break;

            const size_t count = hits->size();
            const bool   known = std::all_of(hits->begin(), hits->end(), [&settled](const nlohmann::json& h) {
                auto id = h.find("id");
                return id != h.end() && id->is_number_integer() && settled.count(std::to_string(id->get<int64_t>())) > 0;
            });
            pages.push_back(std::move(reply));
            if (known || count < static_cast<size_t>(PAGE_SIZE)) break;
        }

        wxGetApp().CallAfter([this, alive, ok, pages = std::move(pages)]() {
            if (alive.expired()) return;
            m_fetching = false;
            for (const nlohmann::json& page : pages) m_ledger.merge_cloud_tasks(page);
            if (!pages.empty()) commit();
            m_status_text->SetLabel(ok ? format_wxstr(_L("Updated at %1%"), wxDateTime::Now().Format("%H:%M")) :
                                         _L("The print history could not be loaded."));
        });
    }).detach();
}

// --------------------------------------------------------------------- views

wxString FilamentUsageDialog::slot_label(const std::string& dev_id, const std::string& slot) const
{
    if (slot.empty()) return {};
    if (FilamentLedger::is_external_slot(slot)) return _L("External spool");

    DeviceManager* manager = wxGetApp().getDeviceManager();
    MachineObject* machine = manager ? manager->get_my_machine(dev_id) : nullptr;
    if (machine && machine->GetFilaSystem())
        for (const auto& ams : machine->GetFilaSystem()->GetAmsList()) {
            if (!ams.second) continue;
            for (const auto& tray : ams.second->GetTrays()) {
                if (!tray.second) continue;
                const DevAmsSlotId id = tray.second->get_ams_slot_id();
                if (FilamentLedger::make_slot(id.first, id.second) == slot)
                    return ams.second->GetDisplayName() + " - " + format_wxstr(_L("slot %1%"), id.second + 1);
            }
        }

    int ams_id = 0, slot_id = 0;
    if (std::sscanf(slot.c_str(), "ams:%d:%d", &ams_id, &slot_id) != 2) return from_u8(slot);
    return format_wxstr("AMS %1% - ", ams_id + 1) + format_wxstr(_L("slot %1%"), slot_id + 1);
}

std::vector<FilamentUsageDialog::SlotChoice> FilamentUsageDialog::slot_choices() const
{
    std::vector<std::pair<std::string, std::string>> slots; // device, slot
    std::map<std::string, wxString>                  names;
    auto add = [&](const std::string& dev_id, const std::string& slot) {
        if (dev_id.empty() || slot.empty()) return;
        const auto key = std::make_pair(dev_id, slot);
        if (std::find(slots.begin(), slots.end(), key) == slots.end()) slots.push_back(key);
    };

    DeviceManager* manager = wxGetApp().getDeviceManager();
    if (MachineObject* machine = manager ? manager->get_selected_machine() : nullptr) {
        const std::string dev_id = machine->get_dev_id();
        names[dev_id]            = from_u8(machine->get_dev_name());
        add(dev_id, FilamentLedger::make_slot(255, 0));
        if (machine->GetFilaSystem())
            for (const auto& ams : machine->GetFilaSystem()->GetAmsList()) {
                if (!ams.second) continue;
                for (const auto& tray : ams.second->GetTrays()) {
                    if (!tray.second) continue;
                    const DevAmsSlotId id = tray.second->get_ams_slot_id();
                    add(dev_id, FilamentLedger::make_slot(id.first, id.second));
                }
            }
    }
    for (const PrintRecord& p : m_ledger.prints()) {
        names.emplace(p.dev_id, from_u8(p.dev_name));
        for (const FilamentUse& u : p.uses) add(p.dev_id, u.slot);
    }

    std::vector<SlotChoice> out;
    for (const auto& s : slots) out.push_back({s.first, s.second, names[s.first] + " - " + slot_label(s.first, s.second)});
    return out;
}

std::vector<std::pair<wxString, int64_t>> FilamentUsageDialog::since_choices() const
{
    std::vector<std::pair<wxString, int64_t>> out;
    out.emplace_back(_L("From now on"), now_utc());
    std::vector<std::pair<wxString, int64_t>> days; // newest first, each with its earliest print
    for (const PrintRecord& p : m_ledger.prints()) {
        if (p.start <= 0 || p.is_manual()) continue;
        const wxString day = wxDateTime(static_cast<time_t>(p.start)).Format("%Y-%m-%d");
        if (days.empty() || days.back().first != day) days.emplace_back(day, p.start);
        days.back().second = p.start;
    }
    for (const auto& d : days) out.emplace_back(format_wxstr(_L("Since the first print of %1%"), d.first), d.second);
    return out;
}

void FilamentUsageDialog::refresh_views()
{
    const UsageTotals all     = m_ledger.totals();
    const wxString    month   = wxDateTime::Now().Format("%Y-%m");
    double            monthly = 0;
    for (const auto& g : m_ledger.summary(FilamentLedger::GroupBy::Month))
        if (from_u8(g.first) == month) monthly = g.second.grams;
    wxString total = format_wxstr(_L("This month: %1%"), format_grams(monthly)) + "     " +
                     format_wxstr(_L("Total: %1% in %2% prints"), format_grams(all.grams), all.prints);
    if (all.cost > 0) total += "     " + format_wxstr(_L("Cost: %1%"), format_cost(all.cost));
    m_total_text->SetLabel(total);

    // Prints
    const int print_row = m_print_list->GetSelectedRow();
    m_print_list->DeleteAllItems();
    m_print_rows.clear();
    for (const PrintRecord& p : m_ledger.prints())
        for (size_t i = 0; i < p.uses.size(); ++i) {
            const FilamentUse& u     = p.uses[i];
            const SpoolRecord* spool = m_ledger.spool_of(p, u);
            wxString           grams = format_grams(p.grams(u));
            if (p.is_estimated()) grams = "~" + grams;
            wxVector<wxVariant> row;
            row.push_back(format_time(p.start));
            row.push_back(from_u8(p.title));
            row.push_back(status_label(p));
            row.push_back(slot_label(p.dev_id, u.slot));
            row.push_back(from_u8(u.material));
            row.push_back(spool ? from_u8(spool->name) : wxString("-"));
            row.push_back(grams);
            row.push_back(spool ? format_cost(p.grams(u) * spool->price_per_gram()) : wxString());
            m_print_list->AppendItem(row);
            m_print_rows.emplace_back(p.id, i);
        }
    if (print_row >= 0 && print_row < static_cast<int>(m_print_rows.size())) m_print_list->SelectRow(print_row);

    // Spools
    const int spool_row = m_spool_list->GetSelectedRow();
    m_spool_list->DeleteAllItems();
    m_spool_rows.clear();
    for (const SpoolRecord& s : m_ledger.spools()) {
        const UsageTotals used = m_ledger.spool_totals(s.id);
        const double      left = std::max(0.0, m_ledger.remaining_grams(s));
        std::string       dev_id, slot;
        const bool        loaded = m_ledger.current_slot(s.id, dev_id, slot);

        wxVariant name;
        name << wxDataViewIconText(from_u8(s.name), color_icon(s.color, FromDIP(12)));
        wxVector<wxVariant> row;
        row.push_back(name);
        row.push_back(from_u8(s.material));
        row.push_back(loaded ? slot_label(dev_id, slot) : wxString("-"));
        row.push_back(s.full_grams > 0 ? format_grams(left) + wxString::Format(" (%.0f%%)", 100.0 * left / s.full_grams) : format_grams(left));
        row.push_back(format_grams(used.grams));
        row.push_back(wxString::Format("%d", used.prints));
        row.push_back(format_cost(used.cost));
        m_spool_list->AppendItem(row);
        m_spool_rows.push_back(s.id);
    }
    if (spool_row >= 0 && spool_row < static_cast<int>(m_spool_rows.size())) m_spool_list->SelectRow(spool_row);

    // Summary
    m_summary_list->DeleteAllItems();
    for (const auto& g : m_ledger.summary(static_cast<FilamentLedger::GroupBy>(m_group_choice->GetSelection()))) {
        wxVector<wxVariant> row;
        row.push_back(g.first.empty() ? _L("Not set") : from_u8(g.first));
        row.push_back(wxString::Format("%d", g.second.prints));
        row.push_back(format_grams(g.second.grams));
        row.push_back(format_grams(g.second.unfinished_grams));
        row.push_back(format_cost(g.second.cost));
        m_summary_list->AppendItem(row);
    }
    Layout();
}

// ------------------------------------------------------------------- actions

SpoolRecord* FilamentUsageDialog::selected_spool()
{
    const int row = m_spool_list->GetSelectedRow();
    if (row >= 0 && row < static_cast<int>(m_spool_rows.size())) return m_ledger.find_spool(m_spool_rows[row]);
    MessageDialog(this, _L("Select a spool first."), _L("Filament Usage"), wxICON_INFORMATION | wxOK).ShowModal();
    return nullptr;
}

void FilamentUsageDialog::on_add_spool()
{
    const std::vector<SlotChoice> slots = slot_choices();
    const auto                    since = since_choices();
    wxArrayString                 slot_names, since_names;
    slot_names.Add(_L("Not loaded"));
    for (const SlotChoice& s : slots) slot_names.Add(s.label);
    for (const auto& s : since) since_names.Add(s.first);

    FormDialog  form(this, _L("Add spool"));
    wxTextCtrl* name     = form.add_text(_L("Name"), "");
    wxTextCtrl* material = form.add_text(_L("Material"), "PLA");
    auto*       color    = form.add_color(_L("Color"), *wxWHITE);
    wxTextCtrl* price    = form.add_text(_L("Price of a full spool"), "0");
    wxTextCtrl* full     = form.add_text(_L("Filament on a full spool (g)"), "1000");
    wxChoice*   slot     = form.add_choice(_L("Loaded in"), slot_names, slots.empty() ? 0 : 1);
    wxChoice*   from     = form.add_choice(_L("In use"), since_names, 0);
    wxTextCtrl* start    = form.add_text(_L("Filament on it when loaded (g)"), "1000");
    form.add_note(_L("Weigh a started spool and subtract the empty spool to get the filament on it."));

    double price_v = 0, full_v = 0, start_v = 0;
    if (!form.run([&]() -> wxString {
            if (name->GetValue().Trim().empty()) return _L("Please enter a name.");
            if (!parse_number(price->GetValue(), price_v) || !parse_number(full->GetValue(), full_v) || full_v <= 0 ||
                !parse_number(start->GetValue(), start_v))
                return number_error();
            return {};
        }))
        return;

    SpoolRecord s;
    s.name            = into_u8(name->GetValue().Trim());
    s.material        = into_u8(material->GetValue().Trim());
    s.color           = into_u8(color->GetColour().GetAsString(wxC2S_HTML_SYNTAX));
    s.price           = price_v;
    s.full_grams      = full_v;
    const int64_t t   = since[std::max(0, from->GetSelection())].second;
    s.weighings       = {{t, start_v}};
    const auto id     = m_ledger.add_spool(std::move(s));
    const int  choice = slot->GetSelection() - 1;
    if (choice >= 0) m_ledger.load_spool(slots[choice].dev_id, slots[choice].slot, id, t);
    commit();
}

void FilamentUsageDialog::on_edit_spool()
{
    SpoolRecord* s = selected_spool();
    if (!s) return;
    FormDialog  form(this, _L("Edit spool"));
    wxTextCtrl* name     = form.add_text(_L("Name"), from_u8(s->name));
    wxTextCtrl* material = form.add_text(_L("Material"), from_u8(s->material));
    wxColour    current(from_u8(s->color));
    auto*       color    = form.add_color(_L("Color"), current.IsOk() ? current : *wxWHITE);
    wxTextCtrl* price    = form.add_text(_L("Price of a full spool"), wxString::FromCDouble(s->price, 2));
    wxTextCtrl* full     = form.add_text(_L("Filament on a full spool (g)"), wxString::FromCDouble(s->full_grams, 0));
    const double shown   = std::max(0.0, m_ledger.remaining_grams(*s));
    wxTextCtrl* left     = form.add_text(_L("Filament left now (g)"), wxString::FromCDouble(shown, 0));
    wxChoice*    running = nullptr;
    if (const PrintRecord* p = m_ledger.running_print(s->id, now_utc())) {
        wxArrayString modes; // in the order of SpoolWeighing::Subtract and Included
        modes.Add(_L("Subtract it when it ends"));
        modes.Add(_L("Already subtracted"));
        running = form.add_choice(_L("Print in progress"), modes, 0);
        form.add_note(format_wxstr(_L("%1% may still be printing. If you change the filament left, choose whether that print still has to be "
                                      "subtracted from it."),
                                   from_u8(p->title)));
    }
    form.add_note(_L("The full spool is only used for the cost and the percentage. Change the filament left to correct what remains."));

    double price_v = 0, full_v = 0, left_v = 0;
    if (!form.run([&]() -> wxString {
            if (name->GetValue().Trim().empty()) return _L("Please enter a name.");
            if (!parse_number(price->GetValue(), price_v) || !parse_number(full->GetValue(), full_v) || full_v <= 0 ||
                !parse_number(left->GetValue(), left_v))
                return number_error();
            return {};
        }))
        return;
    s->name       = into_u8(name->GetValue().Trim());
    s->material   = into_u8(material->GetValue().Trim());
    s->color      = into_u8(color->GetColour().GetAsString(wxC2S_HTML_SYNTAX));
    s->price      = price_v;
    s->full_grams = full_v;
    if (is_changed(shown, left_v))
        m_ledger.weigh_spool(s->id, now_utc(), left_v,
                             !running                     ? SpoolWeighing::Prorate :
                             running->GetSelection() == 1 ? SpoolWeighing::Included :
                                                            SpoolWeighing::Subtract);
    commit();
}

void FilamentUsageDialog::on_load_spool()
{
    SpoolRecord* s = selected_spool();
    if (!s) return;
    const std::vector<SlotChoice> slots = slot_choices();
    const auto                    since = since_choices();
    wxArrayString                 slot_names, since_names;
    for (const SlotChoice& c : slots) slot_names.Add(c.label);
    slot_names.Add(_L("Not loaded"));
    for (const auto& c : since) since_names.Add(c.first);

    FormDialog form(this, format_wxstr(_L("Load %1%"), from_u8(s->name)));
    wxChoice*  slot = form.add_choice(_L("Loaded in"), slot_names, 0);
    wxChoice*  from = form.add_choice(_L("In use"), since_names, 0);
    const double shown = std::max(0.0, m_ledger.remaining_grams(*s));
    wxTextCtrl*  left  = form.add_text(_L("Filament left now (g)"), wxString::FromCDouble(shown, 0));
    form.add_note(_L("Prints started in that slot from then on count for this spool. The spool that was there is taken out."));
    double left_v = 0;
    if (!form.run([&]() { return parse_number(left->GetValue(), left_v) ? wxString() : number_error(); })) return;

    const std::string id     = s->id;
    const int64_t     t      = since[std::max(0, from->GetSelection())].second;
    const int         choice = slot->GetSelection();
    if (choice >= 0 && choice < static_cast<int>(slots.size())) {
        m_ledger.load_spool(slots[choice].dev_id, slots[choice].slot, id, t);
    } else {
        std::string dev_id, old_slot;
        if (m_ledger.current_slot(id, dev_id, old_slot)) m_ledger.load_spool(dev_id, old_slot, {}, t);
    }
    // What the user sees is what must be left once the past prints count too.
    if (const SpoolRecord* spool = m_ledger.find_spool(id); spool && is_changed(m_ledger.remaining_grams(*spool), left_v))
        m_ledger.weigh_spool(id, now_utc(), left_v);
    commit();
}

void FilamentUsageDialog::on_weigh_spool()
{
    SpoolRecord* s = selected_spool();
    if (!s) return;
    const double expected = m_ledger.remaining_grams(*s);

    FormDialog  form(this, format_wxstr(_L("Weigh %1%"), from_u8(s->name)));
    wxTextCtrl* gross = form.add_text(_L("Weight on the scale (g)"), "");
    wxTextCtrl* tare  = form.add_text(_L("Empty spool (g)"), wxString::FromCDouble(s->tare_grams, 0));
    form.add_note(format_wxstr(_L("By the print history there should be %1% of filament on it. The weight you enter replaces that, and "
                                  "later prints are subtracted from it."),
                               format_grams(expected)));
    if (const PrintRecord* p = m_ledger.running_print(s->id, now_utc()))
        form.add_note(format_wxstr(_L("%1% may still be printing. Only what it prints from now on is subtracted."), from_u8(p->title)));

    double gross_v = 0, tare_v = 0;
    if (!form.run([&]() -> wxString {
            if (!parse_number(gross->GetValue(), gross_v) || !parse_number(tare->GetValue(), tare_v)) return number_error();
            if (gross_v < tare_v) return _L("The empty spool cannot weigh more than the spool with filament.");
            return {};
        }))
        return;
    s->tare_grams = tare_v;
    m_ledger.weigh_spool(s->id, now_utc(), gross_v - tare_v);
    commit();
}

void FilamentUsageDialog::on_remove_spool()
{
    SpoolRecord* s = selected_spool();
    if (!s) return;
    MessageDialog ask(this, format_wxstr(_L("Remove %1%? Its prints stay in the history without a spool."), from_u8(s->name)),
                      _L("Filament Usage"), wxICON_QUESTION | wxYES_NO);
    if (ask.ShowModal() != wxID_YES) return;
    m_ledger.remove_spool(s->id);
    commit();
}

void FilamentUsageDialog::on_assign_print()
{
    const int row = m_print_list->GetSelectedRow();
    if (row < 0 || m_ledger.spools().empty()) {
        MessageDialog(this, m_ledger.spools().empty() ? _L("Add a spool first.") : _L("Select a print first."), _L("Filament Usage"),
                      wxICON_INFORMATION | wxOK)
            .ShowModal();
        return;
    }
    const auto [print_id, use_index] = m_print_rows[row];
    const PrintRecord* p             = m_ledger.find_print(print_id);
    if (!p) return;
    const std::string current = p->uses[use_index].spool_id;

    wxArrayString names;
    names.Add(_L("The one loaded in the slot"));
    int selection = 0;
    for (const SpoolRecord& s : m_ledger.spools()) {
        names.Add(from_u8(s.name));
        if (s.id == current) selection = static_cast<int>(names.size()) - 1;
    }
    FormDialog form(this, _L("Assign to spool"));
    wxChoice*  spool = form.add_choice(_L("Spool"), names, selection);
    if (!form.run([]() { return wxString(); })) return;
    const int choice = spool->GetSelection();
    // Look it up again: the history may have been refreshed while the form was open.
    if (PrintRecord* print = m_ledger.find_print(print_id); print && use_index < print->uses.size())
        print->uses[use_index].spool_id = choice > 0 ? m_ledger.spools()[choice - 1].id : std::string();
    commit();
}

void FilamentUsageDialog::on_set_print_weight()
{
    const int row = m_print_list->GetSelectedRow();
    if (row < 0) {
        MessageDialog(this, _L("Select a print first."), _L("Filament Usage"), wxICON_INFORMATION | wxOK).ShowModal();
        return;
    }
    const std::string  print_id = m_print_rows[row].first;
    const PrintRecord* p        = m_ledger.find_print(print_id);
    if (!p) return;
    const bool  is_manual = p->is_manual();
    FormDialog  form(this, _L("Set weight"));
    wxTextCtrl* grams = form.add_text(_L("Filament used by the print (g)"), p->measured_grams >= 0 ? wxString::FromCDouble(p->measured_grams, 2) : wxString());
    form.add_note(_L("Include supports and purged filament: they came off the spool too. Leave it empty to use the sliced weight."));
    double value = -1;
    if (!form.run([&]() -> wxString {
            value = -1;
            if (is_manual || !grams->GetValue().Trim().empty())
                if (!parse_number(grams->GetValue(), value)) return number_error();
            return {};
        }))
        return;
    if (PrintRecord* print = m_ledger.find_print(print_id)) print->measured_grams = value;
    commit();
}

void FilamentUsageDialog::on_add_print()
{
    wxArrayString names;
    names.Add(_L("Not set"));
    for (const SpoolRecord& s : m_ledger.spools()) names.Add(from_u8(s.name));

    FormDialog  form(this, _L("Add print"));
    wxTextCtrl* title = form.add_text(_L("Name"), "");
    wxTextCtrl* grams = form.add_text(_L("Filament (g)"), "");
    wxChoice*   spool = form.add_choice(_L("Spool"), names, names.size() > 1 ? 1 : 0);
    form.add_note(_L("For prints that are not in the cloud history, such as those started from the SD card or in LAN mode."));
    double value = 0;
    if (!form.run([&]() -> wxString { return parse_number(grams->GetValue(), value) ? wxString() : number_error(); })) return;

    const int64_t t = now_utc();
    PrintRecord   p;
    p.id = "manual-" + std::to_string(t);
    for (int n = 2; m_ledger.find_print(p.id); ++n) p.id = "manual-" + std::to_string(t) + "-" + std::to_string(n);
    p.title          = into_u8(title->GetValue().Trim());
    p.start = p.end  = t;
    p.measured_grams = value;
    FilamentUse use;
    use.grams = value;
    if (const int choice = spool->GetSelection(); choice > 0) {
        use.spool_id = m_ledger.spools()[choice - 1].id;
        use.material = m_ledger.spools()[choice - 1].material;
        use.color    = m_ledger.spools()[choice - 1].color;
    }
    p.uses.push_back(std::move(use));
    m_ledger.add_print(std::move(p));
    commit();
}

void FilamentUsageDialog::on_remove_print()
{
    const int    row = m_print_list->GetSelectedRow();
    PrintRecord* p   = row >= 0 ? m_ledger.find_print(m_print_rows[row].first) : nullptr;
    if (!p || !p->is_manual()) {
        MessageDialog(this, _L("Select a print that you added by hand."), _L("Filament Usage"), wxICON_INFORMATION | wxOK).ShowModal();
        return;
    }
    const std::string id = p->id;
    m_ledger.remove_print(id);
    commit();
}

void FilamentUsageDialog::on_export_csv()
{
    wxFileDialog dlg(this, _L("Export CSV"), "", "filament-usage.csv", "CSV (*.csv)|*.csv", wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (dlg.ShowModal() != wxID_OK) return;
    boost::nowide::ofstream out(into_u8(dlg.GetPath()), std::ios::binary);
    out << "\xEF\xBB\xBF" << m_ledger.to_csv(); // the BOM makes Excel read it as UTF-8
    out.close();
    if (!out) MessageDialog(this, _L("The file could not be saved."), _L("Filament Usage"), wxICON_ERROR | wxOK).ShowModal();
}

}} // namespace Slic3r::GUI
