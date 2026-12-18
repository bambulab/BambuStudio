// OBJ import, with its vertex colors and the MTL lookup the GUI does.
#include "fuzz_common.hpp"

#include <libslic3r/Model.hpp>
#include <libslic3r/Format/OBJ.hpp>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const std::string &path = write_fuzz_input(data, size, ".obj");
    try {
        Slic3r::Model   model;
        Slic3r::ObjInfo obj_info;
        std::string     message;
        Slic3r::load_obj(path.c_str(), &model, obj_info, message);
    } catch (...) {}
    return 0;
}
