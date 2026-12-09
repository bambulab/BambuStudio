#ifndef slic3r_GUI_StudioObjectClipboard_hpp_
#define slic3r_GUI_StudioObjectClipboard_hpp_

#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace Slic3r {
class Model;

namespace GUI::StudioObjectClipboard {
struct Filament;

inline constexpr std::size_t max_clipboard_bytes = 128 * 1024 * 1024;

struct Plate {
    std::string name;
    // Source plate origin used on encode. Decoded instance offsets are already plate-local.
    std::array<double, 2> origin{};
};

struct PlateLayout {
    std::vector<Plate> plates;
    // One row per model object, with a zero-based plate index for each instance.
    std::vector<std::vector<std::size_t>> instance_plates;
};

bool available();
unsigned long sequence();
// A layout is required to publish or read an explicit plate selection.
bool publish(const Model& model, const std::vector<Filament>& filaments,
             const std::array<double, 2>& source_plate_origin, std::string& error, const PlateLayout* layout = nullptr);
bool read(Model& model, std::vector<Filament>& filaments, std::string& error, PlateLayout* layout = nullptr,
          const Model* destination_model = nullptr);

bool encode(const Model& model, const std::vector<Filament>& filaments, std::vector<unsigned char>& bytes,
            std::string& error, const std::array<double, 2>& source_plate_origin = {}, const PlateLayout* layout = nullptr);
bool decode(const std::vector<unsigned char>& bytes, Model& model, std::vector<Filament>& filaments,
            std::string& error, PlateLayout* layout = nullptr, const Model* destination_model = nullptr);

// Implemented by the platform adapter. The byte transfer is completed before decoding.
bool write_bytes(const std::vector<unsigned char>& bytes, std::string& error);
bool read_bytes(std::vector<unsigned char>& bytes, std::string& error);
}
}

#endif
