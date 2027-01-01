#include "FilamentUsage.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <locale>
#include <set>
#include <sstream>

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr int EXTERNAL_MAIN   = 255;
constexpr int EXTERNAL_DEPUTY = 254;

std::string get_string(const json& j, const char* key)
{
    auto it = j.find(key);
    if (it == j.end()) return {};
    if (it->is_string()) return it->get<std::string>();
    if (it->is_number_integer()) return std::to_string(it->get<int64_t>());
    return {};
}

double get_number(const json& j, const char* key, double fallback = 0)
{
    auto it = j.find(key);
    return it != j.end() && it->is_number() ? it->get<double>() : fallback;
}

int64_t get_int(const json& j, const char* key, int64_t fallback = 0)
{
    auto it = j.find(key);
    return it != j.end() && it->is_number() ? static_cast<int64_t>(it->get<double>()) : fallback;
}

// "00AE42FF" -> "#00AE42"
std::string normalize_color(std::string c)
{
    if (!c.empty() && c[0] == '#') c.erase(0, 1);
    if (c.size() < 6) return {};
    c.resize(6);
    for (char& ch : c) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return "#" + c;
}

// Days since 1970-01-01 of a Gregorian date.
int64_t days_from_civil(int64_t y, int m, int d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

std::string format_local(int64_t t, const char* format)
{
    if (t <= 0) return {};
    const std::time_t tt = static_cast<std::time_t>(t);
    std::tm           tm{};
#ifdef _WIN32
    localtime_s(&tm, &tt);
#else
    localtime_r(&tt, &tm);
#endif
    char buf[64];
    return std::strftime(buf, sizeof(buf), format, &tm) > 0 ? std::string(buf) : std::string();
}

// The application may switch the C locale, so never print numbers with printf.
std::string format_number(double v, int decimals)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out.setf(std::ios::fixed);
    out.precision(decimals);
    out << v;
    return out.str();
}

std::string csv_field(std::string s)
{
    // Titles come from other people's models: never let a spreadsheet run one.
    if (!s.empty() && std::string("=+-@\t\r").find(s[0]) != std::string::npos) s.insert(0, 1, '\'');
    if (s.find_first_of(",\"\r\n") == std::string::npos) return s;
    std::string quoted = "\"";
    for (char c : s) {
        if (c == '"') quoted += '"';
        quoted += c;
    }
    return quoted + "\"";
}

// Physical slot of one amsDetailMapping entry. Its own amsId / slotId are not
// reliable (usually 0). "ams" holds the value that amsMapping has for the
// filament, and amsMapping2 has the real slot at the same position. The shape
// of this reply was first worked out in bambulab/BambuStudio#12594.
std::string resolve_slot(const json& task, const json& detail)
{
    const int64_t tray = get_int(detail, "ams", -1);
    if (tray < 0) return {};

    auto m1 = task.find("amsMapping");
    auto m2 = task.find("amsMapping2");
    if (m1 != task.end() && m2 != task.end() && m1->is_array() && m2->is_array()) {
        for (size_t i = 0; i < std::min(m1->size(), m2->size()); ++i) {
            const json& value = (*m1)[i];
            if (!value.is_number() || static_cast<int64_t>(value.get<double>()) != tray || !(*m2)[i].is_object()) continue;
            const int64_t ams_id  = get_int((*m2)[i], "amsId", -1);
            const int64_t slot_id = get_int((*m2)[i], "slotId", -1);
            if (ams_id < 0 || slot_id < 0 || slot_id == 255) continue;
            return FilamentLedger::make_slot(static_cast<int>(ams_id), static_cast<int>(slot_id));
        }
    }

    if (tray == EXTERNAL_MAIN || tray == EXTERNAL_DEPUTY) return FilamentLedger::make_slot(static_cast<int>(tray), 0);
    if (tray < 16) return FilamentLedger::make_slot(static_cast<int>(tray / 4), static_cast<int>(tray % 4));
    return {};
}

} // namespace

// ---------------------------------------------------------------- PrintRecord

bool PrintRecord::is_manual() const { return id.rfind("manual-", 0) == 0; }

double PrintRecord::fraction() const
{
    switch (status) {
    case Printing: return 0; // counted once it ends
    case Failed:
    case Cancelled:
        // The history has no progress, only times. A print that is running or
        // has just finished can also be reported as 4, with an end shortly
        // after the start: it becomes exact on a later refresh.
        if (estimate <= 0 || start <= 0 || end < start) return 1;
        return std::min(1.0, static_cast<double>(end - start) / static_cast<double>(estimate));
    default: return 1;
    }
}

bool PrintRecord::is_estimated() const { return measured_grams < 0 && (status == Failed || status == Cancelled); }

double PrintRecord::grams(const FilamentUse& use) const
{
    if (measured_grams < 0) return use.grams * fraction();
    double sliced = 0;
    for (const FilamentUse& u : uses) sliced += u.grams;
    return sliced > 0 ? measured_grams * use.grams / sliced : measured_grams / static_cast<double>(uses.size());
}

double PrintRecord::grams() const
{
    double sum = 0;
    for (const FilamentUse& u : uses) sum += grams(u);
    return sum;
}

// ------------------------------------------------------------- FilamentLedger

std::string FilamentLedger::make_slot(int ams_id, int slot_id)
{
    if (ams_id == EXTERNAL_MAIN || ams_id == EXTERNAL_DEPUTY) return "ext:" + std::to_string(ams_id);
    return "ams:" + std::to_string(ams_id) + ":" + std::to_string(slot_id);
}

bool FilamentLedger::is_external_slot(const std::string& slot) { return slot.rfind("ext:", 0) == 0; }

int64_t FilamentLedger::parse_utc(const std::string& iso)
{
    int y, mo, d, h, mi, s;
    if (std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) return 0;
    if (y < 1971 || mo < 1 || mo > 12 || d < 1 || d > 31) return 0; // "0001-01-01" means not set
    return days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s;
}

void FilamentLedger::from_json(const json& j)
{
    FilamentLedger l;
    l.m_next_spool = static_cast<int>(get_int(j, "next_spool", 1));
    for (const json& p : j.at("prints")) {
        PrintRecord r;
        r.id             = get_string(p, "id");
        r.dev_id         = get_string(p, "dev_id");
        r.dev_name       = get_string(p, "dev_name");
        r.title          = get_string(p, "title");
        r.status         = static_cast<int>(get_int(p, "status", PrintRecord::Success));
        r.start          = get_int(p, "start");
        r.end            = get_int(p, "end");
        r.estimate       = get_int(p, "estimate");
        r.measured_grams = get_number(p, "measured_grams", -1);
        for (const json& u : p.at("uses"))
            r.uses.push_back({get_string(u, "slot"), get_string(u, "material"), get_string(u, "color"), get_number(u, "grams"),
                              get_string(u, "spool_id")});
        l.m_prints.push_back(std::move(r));
    }
    for (const json& s : j.at("spools")) {
        SpoolRecord r;
        r.id         = get_string(s, "id");
        r.name       = get_string(s, "name");
        r.material   = get_string(s, "material");
        r.color      = get_string(s, "color");
        r.price      = get_number(s, "price");
        r.full_grams = get_number(s, "full_grams", 1000);
        r.tare_grams = get_number(s, "tare_grams");
        r.archived   = s.value("archived", false);
        for (const json& w : s.at("weighings")) r.weighings.push_back({get_int(w, "time"), get_number(w, "grams"), static_cast<int>(get_int(w, "running"))});
        l.m_spools.push_back(std::move(r));
    }
    for (const json& m : j.at("loads"))
        l.m_loads.push_back({get_string(m, "dev_id"), get_string(m, "slot"), get_string(m, "spool_id"), get_int(m, "from")});
    l.sort_prints();
    *this = std::move(l);
}

json FilamentLedger::to_json() const
{
    json j = {{"version", 1}, {"next_spool", m_next_spool}, {"prints", json::array()}, {"spools", json::array()}, {"loads", json::array()}};
    for (const PrintRecord& r : m_prints) {
        json p = {{"id", r.id},       {"dev_id", r.dev_id}, {"dev_name", r.dev_name}, {"title", r.title},
                  {"status", r.status}, {"start", r.start},   {"end", r.end},           {"estimate", r.estimate},
                  {"uses", json::array()}};
        if (r.measured_grams >= 0) p["measured_grams"] = r.measured_grams;
        for (const FilamentUse& u : r.uses) {
            json use = {{"slot", u.slot}, {"material", u.material}, {"color", u.color}, {"grams", u.grams}};
            if (!u.spool_id.empty()) use["spool_id"] = u.spool_id;
            p["uses"].push_back(std::move(use));
        }
        j["prints"].push_back(std::move(p));
    }
    for (const SpoolRecord& r : m_spools) {
        json s = {{"id", r.id},       {"name", r.name},             {"material", r.material},     {"color", r.color},
                  {"price", r.price}, {"full_grams", r.full_grams}, {"tare_grams", r.tare_grams}, {"archived", r.archived},
                  {"weighings", json::array()}};
        for (const SpoolWeighing& w : r.weighings) {
            json weighing = {{"time", w.time}, {"grams", w.grams}};
            if (w.running != SpoolWeighing::Prorate) weighing["running"] = w.running;
            s["weighings"].push_back(std::move(weighing));
        }
        j["spools"].push_back(std::move(s));
    }
    for (const SpoolLoad& m : m_loads)
        j["loads"].push_back({{"dev_id", m.dev_id}, {"slot", m.slot}, {"spool_id", m.spool_id}, {"from", m.from}});
    return j;
}

int FilamentLedger::merge_cloud_tasks(const json& reply)
{
    auto hits = reply.find("hits");
    if (hits == reply.end() || !hits->is_array()) return 0;

    int added = 0;
    for (const json& task : *hits) {
        if (!task.is_object()) continue;
        PrintRecord r;
        r.id = get_string(task, "id");
        if (r.id.empty()) continue;
        r.dev_id   = get_string(task, "deviceId");
        r.dev_name = get_string(task, "deviceName");
        r.title    = get_string(task, "title");
        r.status   = static_cast<int>(get_int(task, "status", PrintRecord::Success));
        r.start    = parse_utc(get_string(task, "startTime"));
        r.end      = parse_utc(get_string(task, "endTime"));
        r.estimate = get_int(task, "costTime");

        auto details = task.find("amsDetailMapping");
        if (details != task.end() && details->is_array())
            for (const json& d : *details) {
                if (!d.is_object()) continue;
                FilamentUse u;
                u.slot     = resolve_slot(task, d);
                u.material = get_string(d, "targetFilamentType");
                if (u.material.empty()) u.material = get_string(d, "filamentType");
                // targetColor is what the slot held, sourceColor what the project asked for.
                u.color = normalize_color(get_string(d, "targetColor"));
                if (u.color.empty()) u.color = normalize_color(get_string(d, "sourceColor"));
                u.grams = std::max(0.0, get_number(d, "weight"));
                r.uses.push_back(std::move(u));
            }
        if (r.uses.empty() && get_number(task, "weight") > 0) {
            FilamentUse u;
            u.grams = get_number(task, "weight");
            r.uses.push_back(std::move(u));
        }

        if (PrintRecord* known = find_print(r.id)) {
            r.measured_grams = known->measured_grams;
            for (size_t i = 0; i < std::min(r.uses.size(), known->uses.size()); ++i) r.uses[i].spool_id = known->uses[i].spool_id;
            *known = std::move(r);
        } else {
            m_prints.push_back(std::move(r));
            ++added;
        }
    }
    sort_prints();
    return added;
}

bool FilamentLedger::is_settled(const std::string& print_id, int64_t now) const
{
    for (const PrintRecord& p : m_prints)
        if (p.id == print_id)
            return p.status == PrintRecord::Success || p.status == PrintRecord::Failed ||
                   (p.status == PrintRecord::Cancelled && p.end > 0 && now - p.end > 24 * 3600);
    return false;
}

PrintRecord* FilamentLedger::find_print(const std::string& id)
{
    for (PrintRecord& p : m_prints)
        if (p.id == id) return &p;
    return nullptr;
}

const SpoolRecord* FilamentLedger::find_spool(const std::string& id) const
{
    if (id.empty()) return nullptr;
    for (const SpoolRecord& s : m_spools)
        if (s.id == id) return &s;
    return nullptr;
}

SpoolRecord* FilamentLedger::find_spool(const std::string& id)
{
    return const_cast<SpoolRecord*>(static_cast<const FilamentLedger*>(this)->find_spool(id));
}

void FilamentLedger::add_print(PrintRecord print)
{
    m_prints.push_back(std::move(print));
    sort_prints();
}

void FilamentLedger::remove_print(const std::string& id)
{
    m_prints.erase(std::remove_if(m_prints.begin(), m_prints.end(), [&](const PrintRecord& p) { return p.id == id; }), m_prints.end());
}

std::string FilamentLedger::add_spool(SpoolRecord spool)
{
    spool.id = "spool-" + std::to_string(m_next_spool++);
    m_spools.push_back(std::move(spool));
    return m_spools.back().id;
}

void FilamentLedger::remove_spool(const std::string& id)
{
    m_spools.erase(std::remove_if(m_spools.begin(), m_spools.end(), [&](const SpoolRecord& s) { return s.id == id; }), m_spools.end());
    // Keep the entry as "slot emptied": otherwise its prints would fall back to
    // the spool that was in the slot before.
    for (SpoolLoad& l : m_loads)
        if (l.spool_id == id) l.spool_id.clear();
    for (PrintRecord& p : m_prints)
        for (FilamentUse& u : p.uses)
            if (u.spool_id == id) u.spool_id.clear();
}

void FilamentLedger::load_spool(const std::string& dev_id, const std::string& slot, const std::string& spool_id, int64_t from)
{
    // A spool is in one place only: taking it somewhere else empties its slot.
    std::string old_dev, old_slot;
    if (!spool_id.empty() && current_slot(spool_id, old_dev, old_slot) && (old_dev != dev_id || old_slot != slot))
        m_loads.push_back({old_dev, old_slot, {}, from});
    m_loads.erase(std::remove_if(m_loads.begin(), m_loads.end(),
                                 [&](const SpoolLoad& l) { return l.dev_id == dev_id && l.slot == slot && l.from == from; }),
                  m_loads.end());
    m_loads.push_back({dev_id, slot, spool_id, from});
    std::stable_sort(m_loads.begin(), m_loads.end(), [](const SpoolLoad& a, const SpoolLoad& b) { return a.from < b.from; });

    // Loading the spool that is already there changes nothing, and keeping the
    // entry would bring it back after a later correction.
    std::map<std::pair<std::string, std::string>, std::string> in_slot;
    std::vector<SpoolLoad>                                     loads;
    for (SpoolLoad& l : m_loads) {
        auto [it, first] = in_slot.emplace(std::make_pair(l.dev_id, l.slot), l.spool_id);
        if (!first && it->second == l.spool_id) continue;
        it->second = l.spool_id;
        loads.push_back(std::move(l));
    }
    m_loads = std::move(loads);
}

void FilamentLedger::weigh_spool(const std::string& spool_id, int64_t time, double grams, int running)
{
    if (SpoolRecord* s = find_spool(spool_id)) {
        s->weighings.push_back({time, grams, running});
        std::stable_sort(s->weighings.begin(), s->weighings.end(),
                         [](const SpoolWeighing& a, const SpoolWeighing& b) { return a.time < b.time; });
    }
}

const SpoolRecord* FilamentLedger::spool_of(const PrintRecord& print, const FilamentUse& use) const
{
    if (!use.spool_id.empty()) return find_spool(use.spool_id);
    if (use.slot.empty()) return nullptr;
    const SpoolLoad* load = nullptr;
    for (const SpoolLoad& l : m_loads)
        if (l.dev_id == print.dev_id && l.slot == use.slot && l.from <= print.start) load = &l;
    return load ? find_spool(load->spool_id) : nullptr;
}

bool FilamentLedger::current_slot(const std::string& spool_id, std::string& dev_id, std::string& slot) const
{
    std::map<std::pair<std::string, std::string>, const SpoolLoad*> last;
    for (const SpoolLoad& l : m_loads) last[{l.dev_id, l.slot}] = &l;
    for (const auto& entry : last)
        if (entry.second->spool_id == spool_id) {
            dev_id = entry.second->dev_id;
            slot   = entry.second->slot;
            return true;
        }
    return false;
}

static void add_usage(UsageTotals& t, const PrintRecord& p, const FilamentUse& u, const SpoolRecord* spool)
{
    const double grams = p.grams(u);
    t.grams += grams;
    if (p.status == PrintRecord::Failed || p.status == PrintRecord::Cancelled) t.unfinished_grams += grams;
    if (spool) t.cost += grams * spool->price_per_gram();
}

UsageTotals FilamentLedger::spool_totals(const std::string& spool_id) const
{
    UsageTotals t;
    for (const PrintRecord& p : m_prints) {
        bool used = false;
        for (const FilamentUse& u : p.uses) {
            const SpoolRecord* s = spool_of(p, u);
            if (!s || s->id != spool_id) continue;
            add_usage(t, p, u, s);
            used = true;
        }
        t.prints += used;
    }
    return t;
}

const PrintRecord* FilamentLedger::running_print(const std::string& spool_id, int64_t now) const
{
    for (const PrintRecord& p : m_prints) { // newest first, and only the newest one can be running
        if (p.is_manual() || p.start <= 0 || p.start > now) continue;
        for (const FilamentUse& u : p.uses) {
            const SpoolRecord* s = spool_of(p, u);
            if (!s || s->id != spool_id) continue;
            if (p.status == PrintRecord::Printing) return &p;
            // See fraction(): 4 does not tell a cancelled print from a running one.
            return p.status == PrintRecord::Cancelled && now - p.start < p.estimate + p.estimate / 2 ? &p : nullptr;
        }
    }
    return nullptr;
}

// Part of the print that came off the spool after the weighing, 0..1.
static double share_after(const PrintRecord& p, const SpoolWeighing& w)
{
    if (p.start >= w.time) return 1;
    if (p.start <= 0 || p.end <= w.time) return 0;
    switch (w.running) {
    case SpoolWeighing::Subtract: return 1;
    case SpoolWeighing::Included: return 0;
    default: return static_cast<double>(p.end - w.time) / static_cast<double>(p.end - p.start);
    }
}

double FilamentLedger::remaining_grams(const SpoolRecord& spool) const
{
    const SpoolWeighing base = spool.weighings.empty() ? SpoolWeighing{0, spool.full_grams} : spool.weighings.back();
    double              left = base.grams;
    for (const PrintRecord& p : m_prints) {
        const double share = share_after(p, base);
        if (share <= 0) continue;
        for (const FilamentUse& u : p.uses)
            if (spool_of(p, u) == &spool) left -= p.grams(u) * share;
    }
    return left;
}

UsageTotals FilamentLedger::totals() const
{
    UsageTotals t;
    for (const PrintRecord& p : m_prints) {
        for (const FilamentUse& u : p.uses) add_usage(t, p, u, spool_of(p, u));
        ++t.prints;
    }
    return t;
}

std::vector<std::pair<std::string, UsageTotals>> FilamentLedger::summary(GroupBy group) const
{
    std::map<std::string, UsageTotals> groups;
    for (const PrintRecord& p : m_prints) {
        std::set<std::string> touched;
        for (const FilamentUse& u : p.uses) {
            const SpoolRecord* spool = spool_of(p, u);
            std::string        key;
            switch (group) {
            case GroupBy::Month: key = format_local(p.start, "%Y-%m"); break;
            case GroupBy::Material: key = u.material; break;
            case GroupBy::Spool: key = spool ? spool->name : std::string(); break;
            case GroupBy::Printer: key = p.dev_name; break;
            }
            add_usage(groups[key], p, u, spool);
            touched.insert(key);
        }
        for (const std::string& key : touched) ++groups[key].prints;
    }

    std::vector<std::pair<std::string, UsageTotals>> out(groups.begin(), groups.end());
    if (group == GroupBy::Month)
        std::reverse(out.begin(), out.end());
    else
        std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second.grams > b.second.grams; });
    return out;
}

std::string FilamentLedger::to_csv() const
{
    std::string csv = "Start,End,Print,Printer,Status,Slot,Material,Color,Spool,Grams,Estimated,Cost\r\n";
    for (const PrintRecord& p : m_prints) {
        const char* status = p.status == PrintRecord::Printing  ? "Printing" :
                             p.status == PrintRecord::Success   ? "Success" :
                             p.status == PrintRecord::Failed    ? "Failed" :
                             p.status == PrintRecord::Cancelled ? "Cancelled" : "Unknown";
        for (const FilamentUse& u : p.uses) {
            const SpoolRecord* spool = spool_of(p, u);
            csv += format_local(p.start, "%Y-%m-%d %H:%M") + "," + format_local(p.end, "%Y-%m-%d %H:%M") + "," + csv_field(p.title) + "," +
                   csv_field(p.dev_name) + "," + status + "," + csv_field(u.slot) + "," + csv_field(u.material) + "," + csv_field(u.color) +
                   "," + csv_field(spool ? spool->name : std::string()) + "," + format_number(p.grams(u), 2) + "," +
                   (p.is_estimated() ? "yes" : "no") + "," +
                   (spool && spool->price > 0 ? format_number(p.grams(u) * spool->price_per_gram(), 2) : std::string()) + "\r\n";
        }
    }
    return csv;
}

void FilamentLedger::sort_prints()
{
    std::stable_sort(m_prints.begin(), m_prints.end(), [](const PrintRecord& a, const PrintRecord& b) { return a.start > b.start; });
}

}} // namespace Slic3r::GUI
