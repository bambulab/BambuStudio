#ifndef slic3r_OpenGLUtils_hpp_
#define slic3r_OpenGLUtils_hpp_

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "RenderEnums.hpp"

namespace Slic3r {
namespace GUI {

// Maximum number of vertex indices submitted in a single glDrawElements call when running on
// Windows OpenGL-on-D3D12 (OpenGLOn12). Divisible by 2 (lines), 3 (triangles), and 4 (quads).
// Splitting multi-million-triangle draws into bounded chunks with glFlush() prevents a single
// D3D12 command list from exceeding the Windows GPU TDR timeout (LIVE_KERNEL_EVENT 0x141 /
// DXGI_ERROR_DEVICE_REMOVED).
constexpr size_t D3D12_MAX_INDICES_PER_DRAW_CALL = 300000;

namespace detail {

inline bool ascii_contains_icase(const std::string& haystack, const char* needle)
{
    if (needle == nullptr || *needle == '\0')
        return true;

    const std::string needle_str(needle);
    if (needle_str.size() > haystack.size())
        return false;

    const auto it = std::search(
        haystack.begin(), haystack.end(),
        needle_str.begin(), needle_str.end(),
        [](unsigned char a, unsigned char b) {
            return std::tolower(a) == std::tolower(b);
        });
    return it != haystack.end();
}

} // namespace detail

// Detects Microsoft's OpenGL-on-D3D12 mapping layer (OpenGLOn12.dll), which reports:
//   GL_VENDOR   = "Microsoft Corporation"
//   GL_RENDERER = "D3D12 (<adapter name>)"
inline bool is_d3d12_renderer(const std::string& vendor, const std::string& renderer)
{
    return detail::ascii_contains_icase(vendor, "microsoft")
        && detail::ascii_contains_icase(renderer, "d3d12");
}

struct DrawElementChunk
{
    size_t first_index{ 0 };
    size_t index_count{ 0 };

    bool operator==(const DrawElementChunk& other) const noexcept
    {
        return first_index == other.first_index && index_count == other.index_count;
    }
};

// Splits an index range [first_index, first_index + index_count) into chunks of at most
// max_indices_per_chunk indices while keeping every non-final chunk aligned to
// primitive_vertex_count (e.g., 3 for GL_TRIANGLES, 4 for GL_QUADS, 2 for GL_LINES).
inline std::vector<DrawElementChunk> compute_draw_element_chunks(
    size_t first_index,
    size_t index_count,
    size_t max_indices_per_chunk,
    size_t primitive_vertex_count)
{
    std::vector<DrawElementChunk> chunks;
    if (index_count == 0)
        return chunks;

    if (max_indices_per_chunk == 0 || index_count <= max_indices_per_chunk) {
        chunks.push_back({ first_index, index_count });
        return chunks;
    }

    const size_t align = (primitive_vertex_count > 0) ? primitive_vertex_count : 1;
    size_t aligned_chunk = (max_indices_per_chunk / align) * align;
    if (aligned_chunk == 0)
        aligned_chunk = align;

    chunks.reserve((index_count + aligned_chunk - 1) / aligned_chunk);
    size_t offset = 0;
    while (offset < index_count) {
        const size_t count = std::min(aligned_chunk, index_count - offset);
        chunks.push_back({ first_index + offset, count });
        offset += count;
    }
    return chunks;
}

// Selects the MSAA sample mode for the offscreen silhouette highlight framebuffer.
// On OpenGLOn12, disabling MSAA on the silhouette FBO (which is immediately Gaussian-blurred)
// avoids allocating a large multisampled renderbuffer and full-screen resolve blit per frame.
// On native OpenGL drivers, respect the user's configured MSAA setting rather than hardcoding X4.
inline EMSAAType select_silhouette_msaa(EMSAAType configured_msaa, bool is_d3d12_mapping_layer)
{
    return is_d3d12_mapping_layer ? EMSAAType::Disabled : configured_msaa;
}

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_OpenGLUtils_hpp_
