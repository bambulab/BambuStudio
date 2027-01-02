#include "FilamentPlanService.h"

#include <algorithm>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include "FilamentUsageSlicer.h"
#include "libslic3r/Log.hpp"

namespace Slic3r { namespace GUI {

namespace fs = boost::filesystem;

namespace {

nlohmann::json key_to_json(const FilamentKey& key) { return {{"filament_id", key.filament_id}, {"color", key.color}}; }

} // namespace

FilamentPlanService::FilamentPlanService(const std::string& storage_dir, std::string studio_path, std::function<void()> on_changed)
    : m_storage_path((fs::path(storage_dir) / "planner.json").string())
    , m_studio_path(std::move(studio_path))
    , m_on_changed(std::move(on_changed))
    , m_cache((fs::path(storage_dir) / "usage_cache.json").string())
{
    load();
    m_read_thread  = std::thread([this]() { read_loop(); });
    m_slice_thread = std::thread([this]() { slice_loop(); });
}

FilamentPlanService::~FilamentPlanService()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop   = true;
        m_cancel = true;
    }
    m_cv.notify_all();
    m_read_thread.join();
    m_slice_thread.join();
}

// ---------- saved settings ----------

void FilamentPlanService::load()
{
    boost::nowide::ifstream in(m_storage_path);
    if (!in) return;
    try {
        const nlohmann::json j = nlohmann::json::parse(in);
        j.at("library").get_to(m_library);
        j.at("copies").get_to(m_copies);
        j.at("orders").get_to(m_orders);
        for (const auto& o : j.at("overrides"))
            m_overrides[{o.at("from").at("filament_id"), o.at("from").at("color")}] = {o.at("to").at("filament_id"), o.at("to").at("color")};
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "[FilamentPlan] can't read planner.json: " << e.what();
        // Unlike the cache this can't be rebuilt: keep it aside instead of overwriting it.
        boost::system::error_code ec;
        in.close();
        fs::rename(m_storage_path, m_storage_path + ".unreadable", ec);
    }
}

void FilamentPlanService::save_locked() const
{
    nlohmann::json overrides = nlohmann::json::array();
    for (const auto& [from, to] : m_overrides) overrides.push_back({{"from", key_to_json(from)}, {"to", key_to_json(to)}});
    write_json_atomically(m_storage_path, {{"library", m_library}, {"copies", m_copies}, {"orders", m_orders}, {"overrides", std::move(overrides)}});
}

void FilamentPlanService::add_folder(const std::string& folder)
{
    const std::vector<std::string> projects = list_projects(folder);
    std::lock_guard<std::mutex>    lock(m_mutex);
    m_library.insert(projects.begin(), projects.end());
    save_locked();
}

void FilamentPlanService::remove_file(const std::string& path)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_library.erase(path);
    m_copies.erase(path);
    save_locked();
}

void FilamentPlanService::set_copies(const std::string& path, int copies)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (copies > 0 && m_library.count(path) > 0)
        m_copies[path] = copies;
    else
        m_copies.erase(path);
    save_locked();
}

void FilamentPlanService::set_override(const FilamentKey& from, const FilamentKey& to)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (to.filament_id.empty())
        m_overrides.erase(from);
    else
        m_overrides[from] = to;
    save_locked();
}

bool FilamentPlanService::add_order(const std::string& number)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_orders.insert(number).second) return false;
    save_locked();
    return true;
}

// ---------- files ----------

std::vector<std::string> FilamentPlanService::list_projects(const std::string& folder)
{
    std::vector<std::string>  out;
    boost::system::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (boost::iends_with(it->path().filename().string(), ".3mf") && it->path().filename().string()[0] != '.' && fs::is_regular_file(it->path()))
            out.push_back(it->path().string());
    return out;
}

FilamentPlanService::FileState FilamentPlanService::file_state(const std::string& path) const
{
    FileState         out;
    const bool        exists = FileStamp::of(path).has_value();
    const std::string md5    = exists ? m_cache.known_checksum(path) : m_cache.last_checksum(path);
    if (exists && md5.empty()) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (auto it = m_unreadable.find(path); it != m_unreadable.end()) {
            out.status = FileStatus::Failed;
            out.error  = it->second;
        }
        return out;
    }
    const std::optional<FileUsage> usage = m_cache.find(md5);
    if (usage) {
        out.usage    = usage->totals();
        out.complete = usage->complete();
        if (!usage->warnings.empty()) out.warning = usage->warnings.begin()->second;
    }
    if (!exists) {
        out.status = FileStatus::MissingFile;
        return out;
    }
    if (out.complete) {
        out.status = FileStatus::Ready;
        return out;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (auto it = m_errors.find(md5); it != m_errors.end()) {
        out.status = FileStatus::Failed;
        out.error  = it->second;
    } else {
        out.status = usage ? FileStatus::Incomplete : FileStatus::NeedsSlicing;
    }
    return out;
}

void FilamentPlanService::enqueue_read(const std::string& path)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_reading.insert(path).second) return;
    m_read_queue.push_back([this, path]() {
        const std::string md5 = m_cache.checksum(path);
        if (!md5.empty() && !m_cache.find(md5))
            if (const auto usage = FilamentUsageCache::read_sliced_3mf(path)) m_cache.record(md5, *usage);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_reading.erase(path);
        if (md5.empty())
            m_unreadable[path] = "The file can't be read";
        else
            m_unreadable.erase(path);
    });
    m_cv.notify_all();
}

void FilamentPlanService::record_plates(const std::string& path, const std::set<int>& expected_plates, const PlateUsage& plates)
{
    const std::optional<FileStamp> stamp = FileStamp::of(path);
    if (!stamp || plates.empty()) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_read_queue.push_back([this, path, stamp, expected_plates, plates]() {
        const std::string md5 = m_cache.checksum(path);
        const auto        now = FileStamp::of(path);
        // Saved again in the meantime: that save records the plates that are still valid.
        if (md5.empty() || !now || !(*now == *stamp)) return;
        m_cache.record(md5, {expected_plates, plates, {}});
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_library.insert(path).second) save_locked();
    });
    m_cv.notify_all();
}

void FilamentPlanService::read_loop()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    while (true) {
        m_cv.wait(lock, [this]() { return m_stop || !m_read_queue.empty(); });
        if (m_stop) return;
        auto job = std::move(m_read_queue.front());
        m_read_queue.pop_front();
        m_read_busy = true;
        lock.unlock();
        job();
        m_on_changed();
        lock.lock();
        m_read_busy = false;
        m_cv.notify_all();
    }
}

// ---------- slicing ----------

void FilamentPlanService::slice(const std::vector<std::string>& paths)
{
    std::vector<std::string> missing;
    for (const std::string& path : paths) {
        const FileStatus status = file_state(path).status;
        if (status == FileStatus::NeedsSlicing || status == FileStatus::Incomplete || status == FileStatus::Failed) missing.push_back(path);
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_slicing.empty() || !m_slice_queue.empty() || missing.empty()) return;
    m_cancel      = false;
    m_slice_done  = 0;
    m_slice_total = static_cast<int>(missing.size());
    m_slice_queue.assign(missing.begin(), missing.end());
    m_cv.notify_all();
}

void FilamentPlanService::cancel_slicing()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_cancel = true;
    m_slice_queue.clear();
}

void FilamentPlanService::slice_loop()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    while (true) {
        m_cv.wait(lock, [this]() { return m_stop || !m_slice_queue.empty(); });
        if (m_stop) return;
        m_slicing = m_slice_queue.front();
        m_slice_queue.pop_front();
        const std::string path = m_slicing;
        lock.unlock();
        m_on_changed();

        const std::string md5 = m_cache.checksum(path);
        // The same content may have been sliced under another name.
        const auto  known = md5.empty() ? std::nullopt : m_cache.find(md5);
        std::string error;
        if (!md5.empty() && !(known && known->complete())) {
            const SliceOutcome outcome = slice_for_usage(m_studio_path, path, m_cancel);
            error                      = outcome.error;
            // A file edited while it was sliced has another checksum by now and is left for the next run.
            if (error.empty() && m_cache.known_checksum(path) == md5) m_cache.record(md5, outcome.usage);
        }

        lock.lock();
        if (error.empty())
            m_errors.erase(md5);
        else if (!m_cancel)
            m_errors[md5] = error;
        ++m_slice_done;
        m_slicing.clear();
        m_cv.notify_all();
        lock.unlock();
        m_on_changed();
        lock.lock();
    }
}

void FilamentPlanService::wait_idle()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    m_cv.wait(lock, [this]() { return m_read_queue.empty() && !m_read_busy && m_slice_queue.empty() && m_slicing.empty(); });
}

// ---------- state ----------

nlohmann::json FilamentPlanService::state(const std::vector<StockSpool>& spools, const std::vector<CatalogColor>& catalog)
{
    const std::vector<StockSpool> stock = with_official_colors(spools, catalog);
    static const char* const STATUS[] = {"reading", "ready", "needs_slicing", "incomplete", "failed", "missing_file"};

    std::vector<std::string>       library;
    std::map<std::string, int>     copies;
    ColorOverrides                 overrides;
    nlohmann::json                 out;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        library.assign(m_library.begin(), m_library.end());
        copies        = m_copies;
        overrides     = m_overrides;
        out["orders"] = m_orders;
        out["job"]    = {{"running", !m_slicing.empty() || !m_slice_queue.empty()},
                          {"current", fs::path(m_slicing).filename().string()},
                          {"done", m_slice_done},
                          {"total", m_slice_total}};
    }

    std::sort(library.begin(), library.end(), [](const std::string& a, const std::string& b) { return boost::ilexicographical_compare(a, b); });

    std::vector<PlanDemand> demand;
    nlohmann::json          files = nlohmann::json::array();
    int                     missing = 0;
    for (const std::string& path : library) {
        const FileState file  = file_state(path);
        const auto      it    = copies.find(path);
        const int       count = it == copies.end() ? 0 : it->second;
        if (file.status == FileStatus::Reading) enqueue_read(path);

        if (count > 0) {
            if (file.complete)
                demand.push_back({file.usage, count});
            else
                ++missing;
        }

        nlohmann::json usage = nlohmann::json::array();
        for (const FilamentUsage& u : file.usage)
            usage.push_back({{"filament_id", u.filament_id}, {"type", u.type}, {"color", u.color}, {"grams", u.grams}});
        files.push_back({{"path", path},
                         {"name", fs::path(path).filename().string()},
                         {"folder", fs::path(path).parent_path().string()},
                         {"status", STATUS[static_cast<int>(file.status)]},
                         {"error", file.error},
                         {"warning", file.warning},
                         {"copies", count},
                         {"usage", std::move(usage)}});
    }

    nlohmann::json rows = nlohmann::json::array();
    for (const PlanRow& row : plan_filament(demand, stock, catalog, overrides)) {
        nlohmann::json sources = nlohmann::json::array();
        for (const PlanSource& s : row.sources) {
            nlohmann::json source = key_to_json(s.from);
            source.update({{"type", s.type}, {"grams", s.grams}, {"poor_match", s.poor_match}, {"overridden", s.overridden}});
            sources.push_back(std::move(source));
        }
        nlohmann::json r = key_to_json(row.key);
        r.update({{"name", row.name}, {"color_name", row.color_name}, {"needed", row.needed}, {"opened", row.opened},
                  {"unopened", row.unopened}, {"short_by", row.short_by}, {"spool_grams", row.spool_grams},
                  {"spools_to_order", row.spools_to_order}, {"colors", row.colors}, {"color_type", row.color_type}, {"sources", std::move(sources)}});
        if (row.similar) {
            r["similar"] = key_to_json(row.similar->key);
            r["similar"].update({{"name", row.similar->name}, {"color_name", row.similar->color_name}, {"grams", row.similar->grams}});
        }
        rows.push_back(std::move(r));
    }

    // Colors that a project color can be assigned to by hand.
    std::map<FilamentKey, nlohmann::json> choices;
    for (const CatalogColor& c : catalog) {
        // Supports are one choice for all of their colors.
        nlohmann::json& choice = choices[c.key];
        if (choice.is_null()) choice = {{"name", c.name}, {"color_name", c.color_name}, {"owned", false}, {"codes", nlohmann::json::array()},
                                          {"colors", c.colors}, {"color_type", c.color_type}};
        choice["codes"].push_back(c.code);
    }
    for (const StockSpool& s : stock) {
        nlohmann::json& choice = choices[s.key];
        if (choice.is_null()) choice = {{"name", s.name}, {"color_name", s.color_name}, {"codes", nlohmann::json::array()}};
        choice["owned"] = true;
    }
    nlohmann::json choice_list = nlohmann::json::array();
    for (auto& [key, choice] : choices) {
        choice.update(key_to_json(key));
        choice_list.push_back(std::move(choice));
    }

    out["files"]         = std::move(files);
    out["rows"]          = std::move(rows);
    out["choices"]       = std::move(choice_list);
    out["missing_files"] = missing;
    return out;
}

}} // namespace Slic3r::GUI
