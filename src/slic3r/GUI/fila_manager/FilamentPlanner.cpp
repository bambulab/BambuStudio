#include "FilamentPlanner.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include <boost/nowide/fstream.hpp>

#include "libslic3r/Log.hpp"
#include "slic3r/Utils/ColorSpaceConvert.hpp"

namespace Slic3r { namespace GUI {

namespace {

bool is_support(const std::string& filament_id) { return filament_id.rfind("GFS", 0) == 0; }

// PLA Basic, PLA Matte and generic PLA replace each other.
bool is_common_pla(const std::string& id) { return id == "GFA00" || id == "GFA01" || id == "GFL99"; }

// Support for PLA and Support for PLA/PETG.
bool is_pla_support(const std::string& id) { return id == "GFS02" || id == "GFS05"; }

bool interchangeable(const std::string& a, const std::string& b)
{
    return a == b || (is_common_pla(a) && is_common_pla(b)) || (is_pla_support(a) && is_pla_support(b));
}

bool is_multi_color(const StockSpool& spool) { return spool.multi_color; }
bool is_multi_color(const CatalogColor& color) { return color.colors.size() > 1; }

// Closest single color among the items of an accepted material.
template<class Item, class Accept>
const Item* nearest(const std::vector<Item>& items, const FilamentKey& wanted, Accept accept, double& distance)
{
    const Item* best = nullptr;
    distance         = std::numeric_limits<double>::max();
    for (const Item& item : items) {
        const std::string& id = item.key.filament_id;
        if (is_multi_color(item) || !accept(item)) continue;
        const double d = color_distance(wanted.color, item.key.color);
        // When the colors are equally close: the requested material, then PLA Basic before Matte.
        const bool preferred = best && best->key.filament_id != wanted.filament_id && (id == wanted.filament_id || id < best->key.filament_id);
        if (d < distance || (d == distance && preferred)) {
            distance = d;
            best     = &item;
        }
    }
    return best;
}

const CatalogColor* find_color(const std::vector<CatalogColor>& catalog, const FilamentKey& key)
{
    const auto it = std::find_if(catalog.begin(), catalog.end(), [&key](const CatalogColor& c) { return c.key == key; });
    return it == catalog.end() ? nullptr : &*it;
}

// The filament to order for a project color.
FilamentKey official_key(const FilamentKey& key, const std::vector<StockSpool>& stock, const std::vector<CatalogColor>& catalog, double& distance)
{
    auto same        = [&key](const auto& item) { return item.key.filament_id == key.filament_id; };
    auto replacement = [&key](const auto& item) { return interchangeable(item.key.filament_id, key.filament_id); };
    distance         = 0;
    if (is_support(key.filament_id)) {
        const StockSpool* owned = nearest(stock, key, replacement, distance);
        distance                = 0;
        return owned ? owned->key : key;
    }
    if (find_color(catalog, key)) return key;
    const CatalogColor* color = nearest(catalog, key, same, distance);
    if (!color) color = nearest(catalog, key, replacement, distance);
    if (color) return color->key;
    // Not a material of Bambu: there is only the stock to compare with.
    const StockSpool* owned = nearest(stock, key, same, distance);
    if (owned && distance <= PLAN_MAX_COLOR_DISTANCE) return owned->key;
    distance = 0;
    return key;
}

} // namespace

FilamentKey FilamentKey::of(const std::string& filament_id, const std::string& color)
{
    return {filament_id, is_support(filament_id) ? std::string() : normalize_usage_color(color)};
}

double color_distance(const std::string& a, const std::string& b)
{
    if (a == b) return 0;
    if (a.size() != 7 || b.size() != 7) return std::numeric_limits<double>::max();
    auto to_lab = [](const std::string& hex, float lab[3]) {
        const int rgb = std::stoi(hex.substr(1), nullptr, 16);
        RGB2Lab((rgb >> 16 & 0xFF) / 255.f, (rgb >> 8 & 0xFF) / 255.f, (rgb & 0xFF) / 255.f, &lab[0], &lab[1], &lab[2]);
    };
    float la[3], lb[3];
    to_lab(a, la);
    to_lab(b, lb);
    return DeltaE00(la[0], la[1], la[2], lb[0], lb[1], lb[2]);
}

std::vector<StockSpool> with_official_colors(std::vector<StockSpool> stock, const std::vector<CatalogColor>& catalog)
{
    for (StockSpool& spool : stock) {
        if (spool.multi_color || is_support(spool.key.filament_id) || find_color(catalog, spool.key)) continue;
        double              distance;
        const CatalogColor* color = nearest(catalog, spool.key, [&spool](const CatalogColor& c) { return c.key.filament_id == spool.key.filament_id; }, distance);
        if (color && distance <= PLAN_MAX_COLOR_DISTANCE) spool.key = color->key;
    }
    return stock;
}

std::vector<PlanRow> plan_filament(const std::vector<PlanDemand>&   demand,
                                   const std::vector<StockSpool>&   stock,
                                   const std::vector<CatalogColor>& catalog,
                                   const ColorOverrides&            overrides)
{
    std::map<FilamentKey, PlanSource> wanted;
    for (const PlanDemand& d : demand) {
        if (d.copies <= 0) continue;
        for (const FilamentUsage& u : d.usage) {
            PlanSource& s = wanted[FilamentKey::of(u.filament_id, u.color)];
            s.type        = u.type;
            s.grams += u.grams * d.copies;
        }
    }

    std::map<FilamentKey, PlanRow> rows;
    for (auto& [key, source] : wanted) {
        source.from        = key;
        FilamentKey target;
        if (auto it = overrides.find(key); it != overrides.end()) {
            target            = it->second;
            source.distance   = color_distance(key.color, target.color);
            source.overridden = true;
        } else {
            target            = official_key(key, stock, catalog, source.distance);
            source.poor_match = source.distance > PLAN_MAX_COLOR_DISTANCE;
        }
        rows[target].sources.push_back(source);
    }

    std::vector<PlanRow> out;
    for (auto& [key, row] : rows) {
        row.key = key;
        for (const PlanSource& s : row.sources) row.needed += s.grams * (1. + PLAN_MARGIN);
        if (const CatalogColor* color = find_color(catalog, key)) {
            row.name       = color->name;
            row.color_name = key.color.empty() ? std::string() : color->color_name; // supports stand for all of their colors
            row.colors     = color->colors;
            row.color_type = color->color_type;
        }
        for (const StockSpool& spool : stock) {
            if (!(spool.key == key)) continue;
            (spool.has_rfid ? row.opened : row.unopened) += spool.grams;
            row.spool_grams = std::max(row.spool_grams, spool.full_grams);
            if (row.name.empty()) {
                row.name       = spool.name;
                row.color_name = spool.color_name;
            }
        }
        if (row.name.empty()) row.name = row.sources.front().type;
        // Bambu sells supports on 0.5 kg spools and nearly everything else on 1 kg ones.
        if (row.spool_grams <= 0) row.spool_grams = is_support(key.filament_id) ? 500 : 1000;
        row.short_by        = std::max(0., row.needed - row.opened - row.unopened);
        row.spools_to_order = static_cast<int>(std::ceil(row.short_by / row.spool_grams));
        if (row.short_by > 0 && row.colors.size() < 2) {
            double            distance;
            const StockSpool* owned = nearest(stock, key, [&key](const StockSpool& s) {
                return !(s.key == key) && interchangeable(s.key.filament_id, key.filament_id);
            }, distance);
            if (owned && distance <= PLAN_MAX_COLOR_DISTANCE) {
                row.similar = SimilarStock{owned->key, owned->name, owned->color_name, 0};
                for (const StockSpool& s : stock)
                    if (s.key == owned->key) row.similar->grams += s.grams;
            }
        }
        out.push_back(std::move(row));
    }
    std::stable_sort(out.begin(), out.end(), [](const PlanRow& a, const PlanRow& b) { return a.short_by > b.short_by; });
    return out;
}

std::vector<CatalogColor> load_color_catalog(const std::string& path, const std::string& language)
{
    std::vector<CatalogColor> out;
    boost::nowide::ifstream   in(path);
    if (!in) return out;
    try {
        const nlohmann::json j = nlohmann::json::parse(in);
        for (const auto& item : j.at("data")) {
            const auto& colors = item.at("fila_color");
            const auto& names  = item.at("fila_color_name");
            if (colors.empty()) continue;
            CatalogColor color = {FilamentKey::of(item.at("fila_id"), colors[0]), item.at("fila_type"),
                                  names.value(language, names.value("en", std::string())), item.value("fila_color_code", std::string())};
            if (colors.size() > 1) {
                for (const auto& c : colors) color.colors.push_back(normalize_usage_color(c));
                color.color_type = item.value("fila_color_type", std::string()) == "\u591a\u62fc\u8272" ? 1 : 0; // "multi color" in Chinese
            }
            out.push_back(std::move(color));
        }
        // Two filaments that start with the same color can't be told apart: offer them as one.
        for (size_t i = 0; i < out.size(); ++i)
            for (size_t k = i + 1; k < out.size(); ++k) {
                if (out[i].key.color.empty() || !(out[i].key == out[k].key)) continue;
                out[i].color_name = out[k].color_name = out[i].color_name + " / " + out[k].color_name;
                out[i].colors.clear();
                out[k].colors.clear();
                out[i].color_type = out[k].color_type = 2;
            }
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "[FilamentPlan] can't read the color catalog: " << e.what();
    }
    return out;
}

}} // namespace Slic3r::GUI
