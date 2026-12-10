#ifndef slic3r_GUI_StudioClipboardPalette_hpp_
#define slic3r_GUI_StudioClipboardPalette_hpp_

#include <algorithm>
#include <string_view>
#include <utility>

#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/FilamentMixer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/PresetBundle.hpp"

namespace Slic3r::GUI {

class PartPlate;
bool remap_project_filament_assignments(PresetBundle& bundle, DynamicPrintConfig& process_cache,
                                        const std::vector<PartPlate*>& plates, const std::vector<int>& old_to_new);

// The model and plate configs are captured by UndoRedo. Replay the corresponding
// slot insertions on the live project palette because its settings are edited separately.
class ClipboardPaletteChange {
public:
    ClipboardPaletteChange(const PresetBundle& current, const PresetBundle& staged)
        : m_project_keys(current.project_config.diff(staged.project_config))
    {
        for (const auto& key : current.project_config.keys())
            if (!staged.project_config.has(key) || slot_stride(key) || key == "flush_volumes_matrix")
                m_project_keys.push_back(key);
        for (const auto& key : staged.project_config.keys())
            if (!current.project_config.has(key))
                m_project_keys.push_back(key);
        std::sort(m_project_keys.begin(), m_project_keys.end());
        m_project_keys.erase(std::unique(m_project_keys.begin(), m_project_keys.end()), m_project_keys.end());
        m_before = capture(current);
        m_after = capture(staged);
        for (auto id : m_after.layout.ids)
            if (!position(m_before.layout.ids, id))
                m_owned.insert(id);
        for (const auto& name : staged.filament_presets)
            if (!current.filaments.find_preset(name) && !m_embedded.count(name))
                if (const auto* preset = staged.filaments.find_preset(name); preset && preset->is_project_embedded)
                    m_embedded.emplace(name, EmbeddedPreset{*preset});
    }

    struct Layout {
        std::vector<size_t> ids;
        size_t physical;
    };

    static Layout layout(const PresetBundle& bundle) { return {bundle.filament_slot_ids(), bundle.physical_filament_count()}; }

    // Each entry gives the new one-based filament number for the old slot. Zero means deleted.
    static std::vector<int> mapping(const std::vector<size_t>& from, const std::vector<size_t>& to)
    {
        std::vector<int> result;
        result.reserve(from.size());
        for (auto id : from)
            result.push_back(position(to, id));
        return result;
    }

    Layout replay_layout(Layout live, bool redo) const
    {
        if (!redo) {
            // Keep the last physical slot if every original physical slot was independently deleted.
            size_t retained_physical = live.physical;
            for (size_t i = live.ids.size(); i-- > 0;) {
                if (!m_owned.count(live.ids[i]))
                    continue;
                if (i < live.physical) {
                    if (retained_physical == 1)
                        continue;
                    --retained_physical;
                }
                live.ids.erase(live.ids.begin() + i);
            }
            live.physical = retained_physical;
        } else {
            // Restore only slots that existed immediately before undo. Anchor each in the
            // same physical or mixed group, even if adjacent slots were edited or deleted.
            const auto& saved = m_after.layout;
            for (size_t i = 0; i < saved.ids.size(); ++i) {
                if (!m_removed_slots.count(saved.ids[i]) || position(live.ids, saved.ids[i]))
                    continue;
                const bool physical = i < saved.physical;
                size_t index = physical ? 0 : live.physical;
                const size_t group_start = physical ? 0 : saved.physical;
                for (size_t j = i; j > group_start; --j)
                    if (int anchor = position(live.ids, saved.ids[j - 1])) {
                        index = size_t(anchor);
                        break;
                    }
                live.ids.insert(live.ids.begin() + index, saved.ids[i]);
                if (physical)
                    ++live.physical;
            }
        }
        return live;
    }

    static bool fits(const Layout& layout)
    {
        return layout.ids.size() <= MAX_FILAMENT_COUNT && layout.physical <= MAX_PHYSICAL_FILAMENT_COUNT &&
               layout.ids.size() - layout.physical <= MAX_MIXED_FILAMENT_COUNT;
    }

    bool remap_process_filaments(DynamicPrintConfig& process, bool redo, DynamicPrintConfig* cache = nullptr) const
    {
        const auto& from = redo ? m_before.layout.ids : m_after.layout.ids;
        const auto& to = redo ? m_after.layout.ids : m_before.layout.ids;
        const auto map = mapping(from, to);
        return remap_process(process, [&](const char*, int id) { return translate(map, id); }, cache);
    }

    bool apply(PresetBundle& bundle, DynamicPrintConfig& process_cache, bool redo)
    {
        install(bundle, redo ? m_after : m_before, redo);
        return remap_process_filaments(bundle.prints.get_edited_preset().config, redo, &process_cache);
    }

    bool replay(PresetBundle& bundle, DynamicPrintConfig& process_cache,
                std::map<int, CustomGCode::Info>& plate_gcodes, bool redo)
    {
        State live = capture(bundle);
        const State& saved = redo ? m_after : m_before;
        const State& source = redo ? m_before : m_after;
        State target = saved;
        target.layout = replay_layout(live.layout, redo);
        const auto& ids = target.layout.ids;
        const size_t count = ids.size();
        const auto live_to_target = mapping(live.layout.ids, ids);
        const auto saved_to_target = mapping(saved.layout.ids, ids);
        const auto in_live = mapping(ids, live.layout.ids);
        const auto in_saved = mapping(ids, saved.layout.ids);

        target.presets.resize(count);
        target.color_packs.resize(count);
        for (size_t i = 0; i < count; ++i) {
            const State& from = in_live[i] ? live : saved;
            size_t slot = size_t(in_live[i] ? in_live[i] : in_saved[i]) - 1;
            target.presets[i] = from.presets[slot];
            target.color_packs[i] = slot < from.color_packs.size() ? from.color_packs[slot] : std::vector<std::string>{};
        }

        for (const auto& key : m_project_keys) {
            const auto* current = live.project_values.option(key);
            if (key == "flush_volumes_matrix")
                continue;
            if (const size_t stride = slot_stride(key)) {
                const auto* current_values = dynamic_cast<const ConfigOptionVectorBase*>(current);
                const auto* saved_values = dynamic_cast<const ConfigOptionVectorBase*>(saved.project_values.option(key));
                if (!saved_values && !current_values)
                    continue;
                if (!target.project_values.has(key))
                    target.project_values.set_key_value(key, current->clone());
                auto* values = dynamic_cast<ConfigOptionVectorBase*>(target.project_values.option(key));
                if (!values)
                    continue;
                values->clear();
                for (size_t i = 0; i < count; ++i) {
                    const auto* from = in_live[i] ? current_values : saved_values;
                    const size_t slot = size_t(in_live[i] ? in_live[i] : in_saved[i]) - 1;
                    if (!from || stride * (slot + 1) > from->size())
                        continue;
                    values->resize(stride * (i + 1), from);
                    for (size_t j = 0; j < stride; ++j)
                        values->set_at(from, stride * i + j, stride * slot + j);
                }
            } else {
                const auto* original = source.project_values.option(key);
                if (current && (!original || *current != *original))
                    target.project_values.set_key_value(key, current->clone());
                else if (!current)
                    target.project_values.erase(key);
            }
        }

        if (auto* components = target.project_values.option<ConfigOptionStrings>("filament_mixed_components")) {
            for (size_t i = target.layout.physical; i < components->size(); ++i) {
                const auto& map = in_live[i] ? live_to_target : saved_to_target;
                auto parts = parse_mixed_components(components->values[i]);
                if (parts.empty())
                    continue;
                const auto* saved_components = saved.project_values.option<ConfigOptionStrings>("filament_mixed_components");
                const auto prior = redo && in_saved[i] && saved_components && size_t(in_saved[i]) <= saved_components->size()
                    ? parse_mixed_components(saved_components->values[in_saved[i] - 1]) : std::vector<unsigned>{};
                std::string result;
                for (size_t j = 0; j < parts.size(); ++j) {
                    int id = translate(map, parts[j]);
                    // A retained mix may refer to a slot temporarily removed on undo.
                    // Restore its component only while the corresponding position is vacant.
                    if (!id && prior.size() == parts.size() && prior[j] && prior[j] <= saved.layout.ids.size() &&
                        m_owned.count(saved.layout.ids[prior[j] - 1]))
                        id = translate(saved_to_target, prior[j]);
                    if (j) result += ',';
                    result += std::to_string(id);
                }
                components->values[i] = std::move(result);
            }
        }
        auto* matrix = target.project_values.option<ConfigOptionFloats>("flush_volumes_matrix");
        if (matrix && count) {
            const auto* nozzles = bundle.printers.get_edited_preset().config.option<ConfigOptionFloatsNullable>("nozzle_diameter");
            const auto* purge = target.project_values.option<ConfigOptionFloats>("flush_volumes_vector");
            const size_t planes = nozzles ? nozzles->size() : 1;
            matrix->values.resize(planes * count * count);
            for (size_t plane = 0; plane < planes; ++plane)
                for (size_t row = 0; row < count; ++row)
                    for (size_t col = 0; col < count; ++col) {
                        double value = row == col ? 0. : (purge && purge->size() >= 2 * count
                            ? purge->values[2 * row] + purge->values[2 * col + 1] : 280.);
                        if (!purge_cell(live, in_live[row], in_live[col], plane, value))
                            purge_cell(saved, in_saved[row], in_saved[col], plane, value);
                        matrix->values[(plane * count + row) * count + col] = value;
                    }
        }
        replay_tool_changes(plate_gcodes, live.layout.ids, ids, live_to_target, redo);
        if (!redo) {
            m_removed_slots.clear();
            m_removed_process_slots.clear();
            for (size_t i = 0; i < live_to_target.size(); ++i)
                if (!live_to_target[i])
                    m_removed_slots.insert(live.layout.ids[i]);
        }
        auto process_id = [&](const char* key, int id) {
            if (redo && id == 0) {
                auto it = m_removed_process_slots.find(key);
                if (it != m_removed_process_slots.end())
                    return position(ids, it->second);
            }
            const int result = translate(live_to_target, id);
            if (!redo && id > 0 && !result)
                m_removed_process_slots[key] = live.layout.ids[id - 1];
            return result;
        };
        const bool changed = remap_process(bundle.prints.get_edited_preset().config, process_id, &process_cache);
        if (!redo)
            m_after = std::move(live);
        install(bundle, std::move(target), redo);
        return changed;
    }

private:
    static int position(const std::vector<size_t>& ids, size_t id)
    {
        auto it = std::find(ids.begin(), ids.end(), id);
        return it == ids.end() ? 0 : int(it - ids.begin()) + 1;
    }

    static int translate(const std::vector<int>& map, int id)
    {
        return id > 0 && size_t(id) <= map.size() ? map[id - 1] : id;
    }

    template<class Map>
    static bool remap_process(DynamicPrintConfig& process, const Map& map, DynamicPrintConfig* cache)
    {
        bool changed = false;
        for (const char* key : {"wall_filament", "sparse_infill_filament", "solid_infill_filament",
                                "support_filament", "support_interface_filament"}) {
            auto* option = process.option<ConfigOptionInt>(key);
            if (!option)
                continue;
            const int mapped = map(key, option->value);
            if (mapped != option->value) {
                option->value = mapped;
                if (cache)
                    cache->set_key_value(key, option->clone());
                changed = true;
            }
        }
        return changed;
    }

    void replay_tool_changes(std::map<int, CustomGCode::Info>& plates, const std::vector<size_t>& old_ids,
                             const std::vector<size_t>& ids, const std::vector<int>& map, bool redo)
    {
        if (!redo)
            m_removed_tool_changes.clear();
        for (auto& [plate, info] : plates) {
            auto& items = info.gcodes;
            for (auto it = items.begin(); it != items.end();) {
                if (it->type == CustomGCode::ToolChange) {
                    const int id = translate(map, it->extruder);
                    if (!redo && id == 0 && it->extruder > 0) {
                        m_removed_tool_changes[plate].emplace_back(old_ids[it->extruder - 1], *it);
                        it = items.erase(it);
                        continue;
                    }
                    it->extruder = id;
                }
                ++it;
            }
            if (redo && m_removed_tool_changes.count(plate))
                for (const auto& [slot, removed] : m_removed_tool_changes.at(plate)) {
                    auto event = removed;
                    event.extruder = position(ids, slot);
                    auto pos = std::lower_bound(items.begin(), items.end(), event);
                    if (event.extruder && (pos == items.end() || pos->print_z != event.print_z))
                        items.insert(pos, event);
                }
        }
    }

    struct State {
        Layout layout;
        std::vector<std::string> presets;
        std::vector<std::vector<std::string>> color_packs;
        DynamicPrintConfig project_values;
    };

    static bool purge_cell(const State& state, int row, int col, size_t plane, double& value)
    {
        const auto* matrix = state.project_values.option<ConfigOptionFloats>("flush_volumes_matrix");
        const size_t n = state.layout.ids.size();
        if (!row || !col || !matrix || (plane + 1) * n * n > matrix->size())
            return false;
        value = matrix->values[(plane * n + row - 1) * n + col - 1];
        return true;
    }

    // Project filament vectors are indexed by slot. The purge vector stores two values per slot.
    static size_t slot_stride(std::string_view key)
    {
        if (key == "flush_volumes_vector")
            return 2;
        return key.substr(0, std::string_view("filament_").size()) == "filament_" && key != "filament_map_mode" ? 1 : 0;
    }

    State capture(const PresetBundle& bundle) const
    {
        State state{layout(bundle), bundle.filament_presets, bundle.ams_multi_color_filment, {}};
        for (const auto& key : m_project_keys)
            if (const auto* option = bundle.project_config.option(key))
                state.project_values.set_key_value(key, option->clone());
        return state;
    }

    struct EmbeddedPreset {
        Preset definition;
        bool installed = false;
    };

    void install(PresetBundle& bundle, State state, bool redo)
    {
        for (const auto& key : m_project_keys)
            if (!state.project_values.has(key))
                bundle.project_config.erase(key);
        bundle.project_config += std::move(state.project_values);
        bundle.restore_filament_slot_ids(std::move(state.layout.ids));
        bundle.filament_presets = std::move(state.presets);
        bundle.ams_multi_color_filment = std::move(state.color_packs);
        bool collection_changed = false;
        for (auto& [name, embedded] : m_embedded) {
            auto& presets = bundle.filaments;
            const bool used = std::find(bundle.filament_presets.begin(), bundle.filament_presets.end(), name) != bundle.filament_presets.end();
            const Preset* live = presets.find_preset(name);
            if (redo && used && !live) {
                const auto& saved = embedded.definition;
                auto& preset = presets.load_preset({}, name, saved.config, false, saved.version);
                preset.is_project_embedded = true;
                embedded.installed = true;
                collection_changed = true;
                preset.name_from_3mf = saved.name_from_3mf;
                preset.filament_id = saved.filament_id;
                preset.is_visible = saved.is_visible;
                preset.is_compatible = saved.is_compatible;
            } else if (!redo && embedded.installed && !used && live && live->is_project_embedded &&
                       std::none_of(presets.begin(), presets.end(), [&](const Preset& p) { return p.inherits() == name; })) {
                embedded.definition = *live;
                if (presets.get_selected_preset_name() == name)
                    presets.select_preset_by_name(bundle.filament_presets.empty() ? presets.default_preset().name : bundle.filament_presets.front(), true, true);
                presets.delete_preset(name);
                embedded.installed = false;
                collection_changed = true;
            }
        }
        // Insertion and erasure can invalidate cached pointers into the preset deque.
        if (collection_changed && !bundle.calibrate_filaments.empty())
            bundle.set_calibrate_printer(bundle.calibrate_printer ? bundle.calibrate_printer->name : bundle.printers.get_edited_preset().name);
    }

    t_config_option_keys m_project_keys;
    std::set<size_t> m_owned;
    std::set<size_t> m_removed_slots;
    std::map<std::string, size_t> m_removed_process_slots;
    State m_before;
    State m_after;
    std::map<std::string, EmbeddedPreset> m_embedded;
    std::map<int, std::vector<std::pair<size_t, CustomGCode::Item>>> m_removed_tool_changes;
};

struct ClipboardPaletteHistory {
    std::map<size_t, ClipboardPaletteChange> changes;

    void discard_after(size_t timestamp)
    {
        const auto first = changes.upper_bound(timestamp);
        if (first != changes.end()) {
            // Older snapshots may still reference slots that were deleted while the paste was live.
            m_discarded_paste = true;
            changes.erase(first, changes.end());
        }
    }

    void record_merge(size_t source, size_t target)
    {
        // Both IDs name live slots at the time of the merge. Keep earlier merges pointing at
        // their final target, including when that target is subsequently deleted.
        for (auto& entry : m_merged_into)
            if (entry.second == source)
                entry.second = target;
        m_merged_into[source] = target;
    }

    struct SnapshotMappings {
        std::vector<int> slots;       // Each surviving slot owns its own nozzle, volume and order entries.
        std::vector<int> assignments; // Multiple archived model or paint references can share a merge target.
    };

    SnapshotMappings snapshot_mappings(const std::vector<size_t>& captured, const std::vector<size_t>& live) const
    {
        if ((!m_discarded_paste && changes.empty()) || captured.empty() || captured == live)
            return {};
        auto slots = ClipboardPaletteChange::mapping(captured, live);
        auto assignments = slots;
        for (size_t i = 0; i < captured.size(); ++i) {
            if (slots[i] != 0)
                continue;
            const auto alias = m_merged_into.find(captured[i]);
            if (alias != m_merged_into.end()) {
                const auto target = std::find(live.begin(), live.end(), alias->second);
                if (target != live.end())
                    assignments[i] = int(target - live.begin()) + 1;
            }
        }
        return {std::move(slots), std::move(assignments)};
    }

private:
    std::map<size_t, size_t> m_merged_into;
    bool m_discarded_paste = false;
};

} // namespace Slic3r::GUI

#endif
