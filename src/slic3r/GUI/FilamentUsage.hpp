#ifndef slic3r_GUI_FilamentUsage_hpp_
#define slic3r_GUI_FilamentUsage_hpp_

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

namespace Slic3r { namespace GUI {

// Filament bookkeeping for spools the printer cannot measure (AMS Lite, the
// external holder, third-party spools).
//
// Nothing is ever "deducted": the ledger keeps the print history, which spool
// was loaded in which slot and since when, and the times a spool was weighed.
// Usage and remaining weight are derived from those, so correcting any of them
// corrects every number, and no print can be counted twice.
//
// No wxWidgets and no file access here, so it can be tested on its own.

// Filament used by one print from one slot.
struct FilamentUse
{
    std::string slot;     // see make_slot(); empty when unknown
    std::string material; // "PLA"
    std::string color;    // "#RRGGBB"
    double      grams{0}; // sliced weight for the complete print
    std::string spool_id; // set only when the user picked the spool by hand
};

struct PrintRecord
{
    enum Status { Printing = 1, Success = 2, Failed = 3, Cancelled = 4 };

    std::string              id;
    std::string              dev_id;
    std::string              dev_name;
    std::string              title;
    int                      status{Success};
    int64_t                  start{0};    // UTC seconds, 0 when unknown
    int64_t                  end{0};
    int64_t                  estimate{0}; // sliced print time in seconds
    double                   measured_grams{-1}; // entered by the user, replaces the sliced weight
    std::vector<FilamentUse> uses;

    bool   is_manual() const;
    // Part of the sliced filament that was really printed, 0..1.
    double fraction() const;
    // True when grams() is prorated rather than the full sliced weight.
    bool   is_estimated() const;
    double grams(const FilamentUse& use) const;
    double grams() const;
};

struct SpoolWeighing
{
    // What a print that was running at that moment still takes off the weight.
    enum Running {
        Prorate  = 0, // the part printed afterwards: the spool was on a scale
        Subtract = 1, // all of it: the weight does not know about the print
        Included = 2  // nothing: the weight already has the whole print taken off
    };

    int64_t time{0};
    double  grams{0}; // filament only, without the empty spool
    int     running{Prorate};
};

struct SpoolRecord
{
    std::string                id;
    std::string                name;
    std::string                material;
    std::string                color;
    double                     price{0};         // of a full spool
    double                     full_grams{1000}; // filament on a full spool
    double                     tare_grams{0};    // the empty spool, last value used when weighing
    bool                       archived{false};
    std::vector<SpoolWeighing> weighings;        // sorted by time; the first one is the starting weight

    double price_per_gram() const { return full_grams > 0 ? price / full_grams : 0; }
};

// "From this moment on, this spool is in this slot." An empty spool_id means
// that the slot was emptied.
struct SpoolLoad
{
    std::string dev_id;
    std::string slot;
    std::string spool_id;
    int64_t     from{0};
};

struct UsageTotals
{
    int    prints{0};
    double grams{0};
    double unfinished_grams{0}; // the share of failed and cancelled prints
    double cost{0};
};

class FilamentLedger
{
public:
    enum class GroupBy { Month, Material, Spool, Printer };

    static std::string make_slot(int ams_id, int slot_id);
    static bool        is_external_slot(const std::string& slot);
    static int64_t     parse_utc(const std::string& iso); // 0 on failure

    void           from_json(const nlohmann::json& j); // throws when malformed
    nlohmann::json to_json() const;

    // Adds or refreshes prints from a cloud "user tasks" reply. What the user
    // edited is kept. Returns how many prints were new.
    int  merge_cloud_tasks(const nlohmann::json& reply);
    // True when the stored record can no longer change in the cloud.
    bool is_settled(const std::string& print_id, int64_t now) const;

    // Newest first.
    const std::vector<PrintRecord>& prints() const { return m_prints; }
    const std::vector<SpoolRecord>& spools() const { return m_spools; }
    const std::vector<SpoolLoad>&   loads() const { return m_loads; }
    PrintRecord*                    find_print(const std::string& id);
    SpoolRecord*                    find_spool(const std::string& id);
    const SpoolRecord*              find_spool(const std::string& id) const;

    void        add_print(PrintRecord print);
    void        remove_print(const std::string& id);
    std::string add_spool(SpoolRecord spool); // returns the new id
    void        remove_spool(const std::string& id);
    void        load_spool(const std::string& dev_id, const std::string& slot, const std::string& spool_id, int64_t from);
    void        weigh_spool(const std::string& spool_id, int64_t time, double grams, int running = SpoolWeighing::Prorate);

    // Spool that fed this use: the hand-picked one, else whatever was loaded
    // in the slot when the print started. Null when unknown.
    const SpoolRecord* spool_of(const PrintRecord& print, const FilamentUse& use) const;
    // Slot the spool sits in now. False when it is not loaded.
    bool               current_slot(const std::string& spool_id, std::string& dev_id, std::string& slot) const;
    UsageTotals        spool_totals(const std::string& spool_id) const;
    // The print that is, or may be, using the spool right now. Null when there is none.
    const PrintRecord* running_print(const std::string& spool_id, int64_t now) const;
    // Last weighing minus what was printed after it. Negative when the
    // prints used more than the spool was said to have.
    double             remaining_grams(const SpoolRecord& spool) const;

    UsageTotals                                      totals() const;
    std::vector<std::pair<std::string, UsageTotals>> summary(GroupBy group) const;
    std::string                                      to_csv() const;

private:
    void sort_prints();

    std::vector<PrintRecord> m_prints;
    std::vector<SpoolRecord> m_spools;
    std::vector<SpoolLoad>   m_loads; // sorted by time
    int                      m_next_spool{1};
};

}} // namespace Slic3r::GUI

#endif
