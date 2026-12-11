#include <catch2/catch.hpp>

#include "libslic3r/Print.hpp"

#include <boost/algorithm/string/predicate.hpp>

#include "test_data.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

DynamicPrintConfig make_wipe_tower_support_config(unsigned num_filaments)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_filaments(num_filaments);

    std::vector<double> filament_diameters(num_filaments, 1.75);
    std::vector<std::string> filament_colours;
    std::vector<std::string> filament_types;
    filament_colours.reserve(num_filaments);
    filament_types.reserve(num_filaments);
    for (unsigned i = 0; i < num_filaments; ++i) {
        filament_colours.emplace_back((i == 0) ? "#FF0000" : "#00FF00");
        filament_types.emplace_back("PLA");
    }

    config.set_key_value("enable_prime_tower", new ConfigOptionBool(true));
    config.set_key_value("enable_support", new ConfigOptionBool(true));
    config.set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(TimelapseType::tlSmooth));
    config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(true));
    config.set_key_value("filament_diameter", new ConfigOptionFloats(filament_diameters));
    config.set_key_value("filament_colour", new ConfigOptionStrings(filament_colours));
    config.set_key_value("filament_type", new ConfigOptionStrings(filament_types));
    return config;
}

void add_cube_object(Model &model, double offset_x = 0.0)
{
    ModelObject *object = model.add_object();
    object->add_volume(mesh(TestMesh::cube_20x20x20));
    object->add_instance();
    object->instances.front()->set_offset(Vec3d(offset_x, 0.0, 0.0));
}

void set_model_object_support(ModelObject &object, int extruder, int support_filament, int support_interface_filament)
{
    object.config.set_key_value("extruder", new ConfigOptionInt(extruder));
    object.config.set_key_value("enable_support", new ConfigOptionBool(true));
    object.config.set_key_value("support_filament", new ConfigOptionInt(support_filament));
    object.config.set_key_value("support_interface_filament", new ConfigOptionInt(support_interface_filament));
}

void init_support_on_wipe_tower_print(
    Print &print,
    Model &model,
    const DynamicPrintConfig &config_in,
    unsigned num_objects,
    const std::function<void(Model &)> &configure_model = nullptr)
{
    model.clear_objects();
    for (unsigned i = 0; i < num_objects; ++i)
        add_cube_object(model, 30.0 * i);

    if (configure_model)
        configure_model(model);

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    const size_t num_filaments = config_in.option<ConfigOptionFloats>("filament_diameter")->size();
    config.set_num_filaments(num_filaments);
    config.apply(config_in);
    // Loaded presets give every filament_* option one value per filament; set_num_filaments() only
    // resizes a few, and slicing indexes the rest per filament.
    for (const std::string &key : config.keys())
        if (boost::starts_with(key, "filament_"))
            if (auto *opt = dynamic_cast<ConfigOptionVectorBase *>(config.optptr(key)); opt && opt->size() == 1)
                opt->resize(num_filaments, nullptr);

    for (ModelObject *mo : model.objects) {
        mo->ensure_on_bed();
        print.auto_assign_extruders(mo);
    }

    print.apply(model, config);
    print.set_status_silent();
    print.set_no_check_flag(true);
}

// The per-filament value of a config vector. set_num_filaments() leaves these options at their
// default length, and get_at() falls back to element 0 past the end, so grow the vector first.
template<class Option>
auto &filament_value(DynamicPrintConfig &config, const char *key, unsigned filament_idx)
{
    auto &values = config.option<Option>(key, true)->values;
    if (values.size() <= filament_idx)
        values.resize(filament_idx + 1, values.front());
    return values[filament_idx];
}

void set_filament_is_support(DynamicPrintConfig &config, unsigned filament_idx, bool is_support)
{
    filament_value<ConfigOptionBools>(config, "filament_is_support", filament_idx) = is_support;
}

void set_mixed_filament(DynamicPrintConfig &config, unsigned filament_idx, const std::string &components, const std::string &ratios)
{
    filament_value<ConfigOptionBools>(config, "filament_is_mixed", filament_idx) = true;
    filament_value<ConfigOptionStrings>(config, "filament_mixed_components", filament_idx) = components;
    filament_value<ConfigOptionStrings>(config, "filament_mixed_sublayer_ratios", filament_idx) = ratios;
    config.set_key_value("enable_mixed_color_sublayer", new ConfigOptionBool(true));
}

} // namespace

TEST_CASE("support_material_on_wipe_tower: PLA model with Supp.PLA interface", "[SupportMaterialOnWipeTower]")
{
    DynamicPrintConfig config = make_wipe_tower_support_config(2);
    config.option<ConfigOptionStrings>("filament_type")->values[0] = "PLA";
    config.option<ConfigOptionStrings>("filament_type")->values[1] = "PLA";
    set_filament_is_support(config, 1, true);

    Print print;
    Model model;
    init_support_on_wipe_tower_print(print, model, config, 1, [](Model &m) {
        // support_filament=0 means support body follows model PLA; interface uses Supp.PLA.
        set_model_object_support(*m.objects.front(), 1, 0, 2);
    });

    REQUIRE(print.config().filament_diameter.size() == 2);
    REQUIRE(print.has_wipe_tower());
    REQUIRE(print.support_material_on_wipe_tower());
}

TEST_CASE("support_material_on_wipe_tower: TPU model with PLA support", "[SupportMaterialOnWipeTower]")
{
    DynamicPrintConfig config = make_wipe_tower_support_config(2);
    config.option<ConfigOptionStrings>("filament_type")->values[0] = "TPU";
    config.option<ConfigOptionStrings>("filament_type")->values[1] = "PLA";

    Print print;
    Model model;
    init_support_on_wipe_tower_print(print, model, config, 1, [](Model &m) {
        set_model_object_support(*m.objects.front(), 1, 2, 2);
    });

    REQUIRE(print.config().filament_diameter.size() == 2);
    REQUIRE(print.support_material_on_wipe_tower());
}

TEST_CASE("support_material_on_wipe_tower: PLA/PETG cross support interfaces", "[SupportMaterialOnWipeTower]")
{
    DynamicPrintConfig config = make_wipe_tower_support_config(2);
    config.option<ConfigOptionStrings>("filament_type")->values[0] = "PLA";
    config.option<ConfigOptionStrings>("filament_type")->values[1] = "PETG";

    Print print;
    Model model;
    init_support_on_wipe_tower_print(print, model, config, 2, [](Model &m) {
        set_model_object_support(*m.objects[0], 1, 0, 2);
        set_model_object_support(*m.objects[1], 2, 0, 1);
    });

    REQUIRE(print.support_material_on_wipe_tower());
}

TEST_CASE("support_material_on_wipe_tower: default support filament", "[SupportMaterialOnWipeTower]")
{
    DynamicPrintConfig config = make_wipe_tower_support_config(2);
    config.option<ConfigOptionStrings>("filament_type")->values[0] = "PLA";
    config.option<ConfigOptionStrings>("filament_type")->values[1] = "PETG";

    Print print;
    Model model;
    init_support_on_wipe_tower_print(print, model, config, 1, [](Model &m) {
        set_model_object_support(*m.objects.front(), 1, 0, 0);
    });

    REQUIRE_FALSE(print.support_material_on_wipe_tower());
}

TEST_CASE("support_material_on_wipe_tower: support same as model body", "[SupportMaterialOnWipeTower]")
{
    DynamicPrintConfig config = make_wipe_tower_support_config(2);
    config.option<ConfigOptionStrings>("filament_type")->values[0] = "PLA";
    config.option<ConfigOptionStrings>("filament_type")->values[1] = "PETG";

    Print print;
    Model model;
    init_support_on_wipe_tower_print(print, model, config, 1, [](Model &m) {
        set_model_object_support(*m.objects.front(), 1, 1, 1);
    });

    REQUIRE_FALSE(print.support_material_on_wipe_tower());
}

TEST_CASE("unused filament slot does not generate a wipe tower", "[SupportMaterialOnWipeTower]")
{
    DynamicPrintConfig config = make_wipe_tower_support_config(2);
    config.set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(TimelapseType::tlTraditional));

    Print print;
    Model model;
    init_support_on_wipe_tower_print(print, model, config, 1);

    REQUIRE(print.config().filament_diameter.size() == 2);
    REQUIRE(print.extruders(true).size() == 1);
    REQUIRE_FALSE(print.has_wipe_tower());
}

TEST_CASE("used mixed filament components generate a wipe tower", "[SupportMaterialOnWipeTower]")
{
    DynamicPrintConfig config = make_wipe_tower_support_config(3);
    config.set_key_value("enable_support", new ConfigOptionBool(false));
    config.set_key_value("timelapse_type", new ConfigOptionEnum<TimelapseType>(TimelapseType::tlTraditional));
    set_mixed_filament(config, 2, "1,2", "0.5,0.5");

    Print print;
    Model model;
    init_support_on_wipe_tower_print(print, model, config, 1, [](Model &m) {
        m.objects.front()->config.set_key_value("extruder", new ConfigOptionInt(3));
        m.objects.front()->config.set_key_value("enable_support", new ConfigOptionBool(false));
    });

    REQUIRE(print.extruders().size() == 1);
    REQUIRE(print.has_wipe_tower());

    print.process();
    REQUIRE(print.wipe_tower_data().number_of_toolchanges > 0);
}
