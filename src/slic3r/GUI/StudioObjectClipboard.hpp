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

bool available();
unsigned long sequence();
bool publish(const Model& model, const std::vector<Filament>& filaments,
             const std::array<double, 2>& source_plate_origin, std::string& error);
bool read(Model& model, std::vector<Filament>& filaments, std::string& error);

bool encode(const Model& model, const std::vector<Filament>& filaments, std::vector<unsigned char>& bytes,
            std::string& error, const std::array<double, 2>& source_plate_origin = {});
bool decode(const std::vector<unsigned char>& bytes, Model& model, std::vector<Filament>& filaments, std::string& error);

// Implemented by the platform adapter. The byte transfer is completed before decoding.
bool write_bytes(const std::vector<unsigned char>& bytes, std::string& error);
bool read_bytes(std::vector<unsigned char>& bytes, std::string& error);
}
}

#endif
