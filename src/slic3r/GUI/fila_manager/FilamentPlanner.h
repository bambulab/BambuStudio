#ifndef slic3r_FilamentPlanner_h_
#define slic3r_FilamentPlanner_h_

#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "FilamentUsageCache.h"

namespace Slic3r { namespace GUI {

// Filament of one color. Supports have no color: projects give them placeholder colors.
struct FilamentKey
{
    std::string filament_id;
    // "#RRGGBB", empty for supports. The first color of a multi color filament: in the catalog of Bambu
    // it tells them apart from each other and from the single colors of the material.
    std::string color;

    static FilamentKey of(const std::string& filament_id, const std::string& color);
    bool operator<(const FilamentKey& o) const { return std::tie(filament_id, color) < std::tie(o.filament_id, o.color); }
    bool operator==(const FilamentKey& o) const { return filament_id == o.filament_id && color == o.color; }
};

struct StockSpool
{
    FilamentKey key;
    std::string name;       // e.g. "PLA Matte"
    std::string color_name;
    double      grams        = 0;
    double      full_grams   = 0;
    bool        has_rfid     = false;
    bool        multi_color  = false; // never picked for a color that is only close to it
};

struct CatalogColor
{
    FilamentKey key;
    std::string name;
    std::string color_name;
    std::string code;   // store number of the color, such as "10603"
    std::vector<std::string> colors; // all of them, for a multi color filament
    int                      color_type = 2; // as in FilamentSpool: 0 gradient, 1 multi color, 2 single
};

struct PlanDemand
{
    std::vector<FilamentUsage> usage; // of one copy
    int                        copies = 0;
};

struct PlanSource
{
    FilamentKey from;
    std::string type;
    double      grams      = 0;
    double      distance   = 0;     // CIEDE2000
    bool        poor_match = false; // no official color comes close
    bool        overridden = false;
};

// Owned filament that could be used instead of ordering.
struct SimilarStock
{
    FilamentKey key;
    std::string name;
    std::string color_name;
    double      grams = 0;
};

struct PlanRow
{
    FilamentKey             key;
    std::string             name;
    std::string             color_name;
    double                  needed      = 0; // with margin
    double                  opened      = 0;
    double                  unopened    = 0; // spools without RFID
    double                  short_by    = 0;
    double                  spool_grams = 0;
    int                     spools_to_order = 0;
    std::vector<std::string> colors; // as in CatalogColor
    int                     color_type = 2;
    std::vector<PlanSource> sources;
    std::optional<SimilarStock> similar; // only when short; changes no total
};

using ColorOverrides = std::map<FilamentKey, FilamentKey>;

constexpr double PLAN_MARGIN           = 0.05;
// Above this CIEDE2000 distance two colors are visibly different.
constexpr double PLAN_MAX_COLOR_DISTANCE = 10.;

double color_distance(const std::string& a, const std::string& b);

// Gives spools with a slightly different color, as an AMS can report it, the official color.
std::vector<StockSpool> with_official_colors(std::vector<StockSpool> stock, const std::vector<CatalogColor>& catalog);

// Every project color becomes an official Bambu filament, which is then compared with the spools of
// that filament (see with_official_colors). Supports are matched by material only.
std::vector<PlanRow> plan_filament(const std::vector<PlanDemand>&   demand,
                                   const std::vector<StockSpool>&   stock,
                                   const std::vector<CatalogColor>& catalog,
                                   const ColorOverrides&            overrides);

// Reads filaments_color_codes.json. Filaments with the same key get a common name.
std::vector<CatalogColor> load_color_catalog(const std::string& path, const std::string& language);

}} // namespace Slic3r::GUI

#endif // slic3r_FilamentPlanner_h_
