#ifndef slic3r_GUI_StudioClipboardPalette_hpp_
#define slic3r_GUI_StudioClipboardPalette_hpp_

#include <algorithm>
#include <string_view>
#include <utility>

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
            if (!staged.project_config.has(key))
                m_project_keys.push_back(key);
        for (const auto& key : staged.project_config.keys())
            if (!current.project_config.has(key))
                m_project_keys.push_back(key);
        m_before = capture(current);
        m_after = capture(staged);
    }

    bool remap_process_filaments(DynamicPrintConfig& process, bool redo, DynamicPrintConfig* process_cache = nullptr) const
    {
        const int before_count = int(m_before.presets.size());
        const int physical_added = int(m_physical_added);
        bool changed = false;
        for (const char* key : {"wall_filament", "sparse_infill_filament", "solid_infill_filament",
                                "support_filament", "support_interface_filament"}) {
            auto* option = process.option<ConfigOptionInt>(key);
            if (option == nullptr || option->value <= int(m_physical_before))
                continue;

            const int id = option->value;
            int mapped_id = id;
            if (redo) {
                if (id <= before_count)
                    mapped_id += physical_added;
            } else if (id <= int(m_after.presets.size())) {
                // A selection of a removed slot returns to Default, as on filament deletion.
                if (id <= int(m_physical_before) + physical_added || id > before_count + physical_added)
                    mapped_id = 0;
                else
                    mapped_id -= physical_added;
            }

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

    bool apply(PresetBundle& bundle, DynamicPrintConfig& process_cache, bool redo) const
    {
        install(bundle, redo ? m_after : m_before);
        return remap_process_filaments(bundle.prints.get_edited_preset().config, redo, &process_cache);
    }

    bool replay(PresetBundle& bundle, DynamicPrintConfig& process_cache, bool redo) const
    {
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
            if (key == "flush_volumes_matrix") {
                const auto* from_matrix = bundle.project_config.option<ConfigOptionFloats>(key);
                auto* to_matrix = target.project_values.option<ConfigOptionFloats>(key);
                if (from_matrix != nullptr && to_matrix != nullptr && source_count != 0 && target_count != 0) {
                    const size_t source_plane = source_count * source_count;
                    const size_t target_plane = target_count * target_count;
                    const size_t planes = std::min(from_matrix->values.size() / source_plane,
                                                   to_matrix->values.size() / target_plane);
                    for (size_t plane = 0; plane < planes; ++plane)
                        for (const auto& [from_row, to_row] : retained)
                            for (const auto& [from_col, to_col] : retained)
                                to_matrix->values[plane * target_plane + to_row * target_count + to_col] =
                                    from_matrix->values[plane * source_plane + from_row * source_count + from_col];
                }
            } else if (const size_t stride = slot_stride(key); stride != 0) {
                const auto* from_values = dynamic_cast<const ConfigOptionVectorBase*>(live);
                auto* to_values = dynamic_cast<ConfigOptionVectorBase*>(target.project_values.option(key));
                if (from_values == nullptr || from_values->empty() || to_values == nullptr)
                    continue;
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

        install(bundle, std::move(target));
        return remap_process_filaments(bundle.prints.get_edited_preset().config, redo, &process_cache);
    }

private:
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

    void install(PresetBundle& bundle, State state) const
    {
        for (const auto& key : m_project_keys)
            if (!state.project_values.has(key))
                bundle.project_config.erase(key);
        bundle.project_config += std::move(state.project_values);
        bundle.filament_presets = std::move(state.presets);
        bundle.ams_multi_color_filment = std::move(state.color_packs);
    }

    t_config_option_keys m_project_keys;
    size_t m_physical_before;
    size_t m_physical_added;
    State m_before;
    State m_after;
};

} // namespace Slic3r::GUI

#endif
