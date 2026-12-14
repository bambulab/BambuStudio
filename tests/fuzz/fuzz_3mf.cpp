// 3MF project import (miniz, expat, the BBS 3MF reader), with the load strategy the CLI uses
// for a project: model, config and auxiliary files.
#include "fuzz_common.hpp"

#include <libslic3r/Model.hpp>
#include <libslic3r/Preset.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/Format/bbs_3mf.hpp>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    using namespace Slic3r;
    const std::string &path = write_fuzz_input(data, size, ".3mf");
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::Enable);
    PlateDataPtrs             plate_data;
    std::vector<Preset *>     project_presets;
    bool                      is_bbl_3mf = false;
    Semver                    file_version;
    try {
        const LoadStrategy strategy = LoadStrategy::LoadModel | LoadStrategy::LoadConfig |
                                      LoadStrategy::AddDefaultInstances | LoadStrategy::LoadAuxiliary;
        Model model = Model::read_from_file(path, &config, &substitutions, strategy, &plate_data,
                                            &project_presets, &is_bbl_3mf, &file_version);
    } catch (...) {}
    release_PlateData_list(plate_data);
    for (Preset *preset : project_presets)
        delete preset;
    return 0;
}
