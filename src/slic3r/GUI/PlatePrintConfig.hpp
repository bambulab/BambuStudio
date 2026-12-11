#ifndef slic3r_GUI_PlatePrintConfig_hpp_
#define slic3r_GUI_PlatePrintConfig_hpp_

namespace Slic3r {
class DynamicPrintConfig;
class PresetBundle;

namespace GUI {
class PartPlate;
DynamicPrintConfig plate_print_config(PresetBundle& bundle, PartPlate& plate);
}
}

#endif
