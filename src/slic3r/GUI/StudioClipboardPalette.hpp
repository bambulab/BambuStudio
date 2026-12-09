#ifndef slic3r_GUI_StudioClipboardPalette_hpp_
#define slic3r_GUI_StudioClipboardPalette_hpp_

#include <algorithm>
#include <string_view>
#include <utility>

#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/PresetBundle.hpp"

namespace Slic3r::GUI {

// The model and plate configs are captured by UndoRedo. Replay the corresponding
// slot insertions on the live project palette because its settings are edited separately.
class ClipboardPaletteChange {
public:
    ClipboardPaletteChange(const PresetBundle& current, const PresetBundle& staged)
        : m_project_keys(current.project_config.diff(staged.project_config))
        , m_physical_before(current.physical_filament_count())
        , m_physical_added(staged.physical_filament_count() - m_physical_before)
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
        for (const auto& name : staged.filament_presets)
            if (!current.filaments.find_preset(name) && !m_embedded.count(name))
                if (const auto* preset = staged.filaments.find_preset(name); preset && preset->is_project_embedded)
                    m_embedded.emplace(name, EmbeddedPreset{*preset});
    }

    bool remap_process_filaments(DynamicPrintConfig& process, bool redo, DynamicPrintConfig* process_cache = nullptr) const
    {
        bool changed = false;
        for (const char* key : {"wall_filament", "sparse_infill_filament", "solid_infill_filament",
                                "support_filament", "support_interface_filament"}) {
            auto* option = process.option<ConfigOptionInt>(key);
            if (option == nullptr || option->value <= int(m_physical_before))
                continue;

            const int id = option->value;
            const int mapped_id = map_filament(id, redo);

            if (mapped_id != id) {
                if (process_cache != nullptr) {
                    if (auto* cached = process_cache->option<ConfigOptionInt>(key))
                        cached->value = mapped_id;
                    else
                        process_cache->set_key_value(key, new ConfigOptionInt(mapped_id));
                }
                option->value = mapped_id;
                changed = true;
            }
        }
        return changed;
    }

    bool apply(PresetBundle& bundle, DynamicPrintConfig& process_cache, bool redo)
    {
        install(bundle, redo ? m_after : m_before, redo);
        return remap_process_filaments(bundle.prints.get_edited_preset().config, redo, &process_cache);
    }

    bool replay(PresetBundle& bundle, DynamicPrintConfig& process_cache,
                std::map<int, CustomGCode::Info>& plate_gcodes, bool redo)
    {
        replay_tool_changes(plate_gcodes, redo);
        const State& source = redo ? m_before : m_after;
        const size_t source_count = bundle.filament_presets.size();
        const size_t source_physical = redo ? m_physical_before : m_physical_before + m_physical_added;
        // An independent slot insertion or deletion can invalidate the recorded indices.
        if (source_count != source.presets.size() || bundle.physical_filament_count() != source_physical)
            return apply(bundle, process_cache, redo);

        State target = redo ? m_after : m_before;
        const size_t target_count = target.presets.size();
        std::vector<std::pair<size_t, size_t>> retained;
        for (size_t before_slot = 0; before_slot < m_before.presets.size(); ++before_slot) {
            const size_t after_slot = before_slot < m_physical_before ? before_slot : before_slot + m_physical_added;
            const auto [from, to] = redo ? std::pair{before_slot, after_slot} : std::pair{after_slot, before_slot};
            if (from < source_count)
                retained.emplace_back(from, to);
        }

        target.color_packs.resize(target_count);
        for (const auto& [from, to] : retained) {
            target.presets[to] = bundle.filament_presets[from];
            if (from < bundle.ams_multi_color_filment.size())
                target.color_packs[to] = bundle.ams_multi_color_filment[from];
        }

        for (const auto& key : m_project_keys) {
            const auto* live = bundle.project_config.option(key);
            if (key == "flush_volumes_matrix")
                continue;
            if (const size_t stride = slot_stride(key); stride != 0) {
                const auto* from_values = dynamic_cast<const ConfigOptionVectorBase*>(live);
                auto* to_values = dynamic_cast<ConfigOptionVectorBase*>(target.project_values.option(key));
                if (from_values == nullptr || from_values->empty() || to_values == nullptr)
                    continue;
                if (from_values->size() == stride * source_count)
                    to_values->resize(stride * target_count, from_values);
                for (const auto& [from, to] : retained) {
                    if (stride * (from + 1) <= from_values->size()) {
                        if (stride * (to + 1) > to_values->size())
                            to_values->resize(stride * (to + 1), from_values);
                        for (size_t index = 0; index < stride; ++index)
                            to_values->set_at(from_values, stride * to + index, stride * from + index);
                    }
                }
            } else {
                const auto* original = source.project_values.option(key);
                if (live != nullptr && (original == nullptr || *live != *original))
                    target.project_values.set_key_value(key, live->clone());
                else if (live == nullptr)
                    target.project_values.erase(key);
            }
        }

        auto* matrix = target.project_values.option<ConfigOptionFloats>("flush_volumes_matrix");
        const auto* live_matrix = bundle.project_config.option<ConfigOptionFloats>("flush_volumes_matrix");
        if (matrix && live_matrix && source_count && target_count) {
            const size_t plane_size = target_count * target_count;
            const size_t saved_planes = matrix->values.size() / plane_size;
            const size_t live_planes = live_matrix->values.size() / (source_count * source_count);
            const auto* nozzles = bundle.printers.get_edited_preset().config.option<ConfigOptionFloatsNullable>("nozzle_diameter");
            const size_t extruders = nozzles ? nozzles->size() : live_planes;
            matrix->values.resize(extruders * plane_size);
            const auto* purge = target.project_values.option<ConfigOptionFloats>("flush_volumes_vector");
            for (size_t plane = 0; plane < extruders; ++plane) {
                if (plane >= saved_planes)
                    for (size_t row = 0; row < target_count; ++row)
                        for (size_t col = 0; col < target_count; ++col) {
                            const double transition = purge && purge->size() >= 2 * target_count
                                ? purge->values[2 * row] + purge->values[2 * col + 1] : 280.;
                            matrix->values[plane * plane_size + row * target_count + col] = row == col ? 0. : transition;
                        }
                if (plane < live_planes)
                    for (const auto& [from_row, to_row] : retained)
                        for (const auto& [from_col, to_col] : retained)
                            matrix->values[plane * plane_size + to_row * target_count + to_col] =
                                live_matrix->values[(plane * source_count + from_row) * source_count + from_col];
            }
        }
        // Keep edits to slots this undo removes, including their purge rows and columns.
        if (!redo)
            m_after = capture(bundle);
        install(bundle, std::move(target), redo);
        return remap_process_filaments(bundle.prints.get_edited_preset().config, redo, &process_cache);
    }

private:
    int map_filament(int id, bool redo) const
    {
        const int before = int(m_before.presets.size());
        const int added = int(m_physical_added);
        if (id <= int(m_physical_before))
            return id;
        if (redo)
            return id <= before ? id + added : id;
        if (id > int(m_after.presets.size()))
            return id;
        if (id <= int(m_physical_before) + added || id > before + added)
            return 0;
        return id - added;
    }

    // Layer slider edits live outside the model undo archive. Preserve those edits
    // and temporarily remove tool changes whose material disappears on Undo.
    void replay_tool_changes(std::map<int, CustomGCode::Info>& plates, bool redo)
    {
        if (!redo)
            m_removed_tool_changes.clear();
        for (auto& [plate, info] : plates) {
            auto& items = info.gcodes;
            for (auto it = items.begin(); it != items.end();) {
                if (it->type == CustomGCode::ToolChange) {
                    const int id = map_filament(it->extruder, redo);
                    if (!redo && id == 0 && it->extruder > 0) {
                        m_removed_tool_changes[plate].push_back(*it);
                        it = items.erase(it);
                        continue;
                    }
                    it->extruder = id;
                }
                ++it;
            }
            if (redo && m_removed_tool_changes.count(plate))
                for (const auto& event : m_removed_tool_changes.at(plate)) {
                    auto pos = std::lower_bound(items.begin(), items.end(), event);
                    if (pos == items.end() || pos->print_z != event.print_z)
                        items.insert(pos, event);
                }
        }
    }

    struct State {
        std::vector<std::string> presets;
        std::vector<std::vector<std::string>> color_packs;
        DynamicPrintConfig project_values;
    };

    // Project filament vectors are indexed by slot. The purge vector stores two values per slot.
    static size_t slot_stride(std::string_view key)
    {
        if (key == "flush_volumes_vector")
            return 2;
        return key.substr(0, std::string_view("filament_").size()) == "filament_" && key != "filament_map_mode" ? 1 : 0;
    }

    State capture(const PresetBundle& bundle) const
    {
        State state{bundle.filament_presets, bundle.ams_multi_color_filment, {}};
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
    size_t m_physical_before;
    size_t m_physical_added;
    State m_before;
    State m_after;
    std::map<std::string, EmbeddedPreset> m_embedded;
    std::map<int, std::vector<CustomGCode::Item>> m_removed_tool_changes;
};

} // namespace Slic3r::GUI

#endif
