#define CATCH_CONFIG_MAIN
#include "catch2/catch.hpp"

#include "slic3r/GUI/OpenGLUtils.hpp"

using namespace Slic3r::GUI;

TEST_CASE("is_d3d12_renderer detects Microsoft OpenGLOn12 mapping layer adapters")
{
    CHECK(is_d3d12_renderer("Microsoft Corporation", "D3D12 (Qualcomm(R) Adreno(TM) X1-85 GPU)"));
    CHECK(is_d3d12_renderer("Microsoft Corporation", "D3D12 (Intel(R) Iris(R) Xe Graphics)"));
    CHECK(is_d3d12_renderer("Microsoft Corporation", "D3D12 (Microsoft Basic Render Driver)"));
    CHECK(is_d3d12_renderer("Microsoft Corporation", "D3D12 (Unknown)"));
    CHECK(is_d3d12_renderer("microsoft corporation", "d3d12 (qualcomm adreno)"));

    // Native OpenGL drivers and software renderers must NOT be flagged as OpenGLOn12.
    CHECK_FALSE(is_d3d12_renderer("NVIDIA Corporation", "NVIDIA GeForce RTX 4080/PCIe/SSE2"));
    CHECK_FALSE(is_d3d12_renderer("ATI Technologies Inc.", "AMD Radeon RX 7900 XTX"));
    CHECK_FALSE(is_d3d12_renderer("Intel", "Intel(R) UHD Graphics 770"));
    CHECK_FALSE(is_d3d12_renderer("Apple", "Apple M3 Max"));
    CHECK_FALSE(is_d3d12_renderer("Mesa/X.org", "llvmpipe (LLVM 15.0.7, 256 bits)"));
    CHECK_FALSE(is_d3d12_renderer("Microsoft Corporation", "GDI Generic"));
    CHECK_FALSE(is_d3d12_renderer("", "D3D12 (Unknown)"));
    CHECK_FALSE(is_d3d12_renderer("Microsoft Corporation", ""));
    CHECK_FALSE(is_d3d12_renderer("N/A", "N/A"));
}

TEST_CASE("compute_draw_element_chunks handles empty, small, exact, and sub-range inputs")
{
    SECTION("empty index range returns no chunks")
    {
        CHECK(compute_draw_element_chunks(0, 0, D3D12_MAX_INDICES_PER_DRAW_CALL, 3).empty());
        CHECK(compute_draw_element_chunks(120, 0, 300, 3).empty());
    }

    SECTION("range smaller than or equal to max returns a single chunk")
    {
        const auto small = compute_draw_element_chunks(0, 1200, D3D12_MAX_INDICES_PER_DRAW_CALL, 3);
        REQUIRE(small.size() == 1);
        CHECK(small[0] == DrawElementChunk{ 0, 1200 });

        const auto exact = compute_draw_element_chunks(9, D3D12_MAX_INDICES_PER_DRAW_CALL, D3D12_MAX_INDICES_PER_DRAW_CALL, 3);
        REQUIRE(exact.size() == 1);
        CHECK(exact[0] == DrawElementChunk{ 9, D3D12_MAX_INDICES_PER_DRAW_CALL });
    }

    SECTION("zero max_indices_per_chunk disables splitting")
    {
        const auto chunks = compute_draw_element_chunks(12, 999999, 0, 3);
        REQUIRE(chunks.size() == 1);
        CHECK(chunks[0] == DrawElementChunk{ 12, 999999 });
    }
}

TEST_CASE("compute_draw_element_chunks preserves primitive alignment and full coverage on 2.225M-triangle mesh")
{
    // Exact flat-shaded index count for Aha_LC.3mf: 2,225,310 triangles * 3 indices = 6,675,930 indices.
    constexpr size_t aha_lc_indices = 2225310 * 3;
    const auto chunks = compute_draw_element_chunks(0, aha_lc_indices, D3D12_MAX_INDICES_PER_DRAW_CALL, 3);

    REQUIRE(chunks.size() == 23); // 22 * 300,000 + 75,930
    size_t expected_first = 0;
    size_t total_count = 0;
    for (size_t i = 0; i < chunks.size(); ++i) {
        CHECK(chunks[i].first_index == expected_first);
        CHECK(chunks[i].index_count > 0);
        CHECK(chunks[i].index_count <= D3D12_MAX_INDICES_PER_DRAW_CALL);
        CHECK((chunks[i].index_count % 3) == 0);
        expected_first += chunks[i].index_count;
        total_count += chunks[i].index_count;
    }
    CHECK(total_count == aha_lc_indices);
    CHECK(chunks.back().index_count == 75930);
}

TEST_CASE("compute_draw_element_chunks aligns triangles, quads, lines, and sub-ranges")
{
    SECTION("triangles with unaligned max chunk size align down to multiple of 3")
    {
        // max=10 aligns down to 9; 24 indices starting at offset 6 -> [6..15), [15..24), [24..30)
        const auto chunks = compute_draw_element_chunks(6, 24, 10, 3);
        REQUIRE(chunks.size() == 3);
        CHECK(chunks[0] == DrawElementChunk{ 6, 9 });
        CHECK(chunks[1] == DrawElementChunk{ 15, 9 });
        CHECK(chunks[2] == DrawElementChunk{ 24, 6 });
    }

    SECTION("quads align to multiple of 4")
    {
        const auto chunks = compute_draw_element_chunks(4, 28, 10, 4);
        REQUIRE(chunks.size() == 4);
        CHECK(chunks[0] == DrawElementChunk{ 4, 8 });
        CHECK(chunks[1] == DrawElementChunk{ 12, 8 });
        CHECK(chunks[2] == DrawElementChunk{ 20, 8 });
        CHECK(chunks[3] == DrawElementChunk{ 28, 4 });
    }

    SECTION("lines align to multiple of 2")
    {
        const auto chunks = compute_draw_element_chunks(2, 10, 5, 2);
        REQUIRE(chunks.size() == 3);
        CHECK(chunks[0] == DrawElementChunk{ 2, 4 });
        CHECK(chunks[1] == DrawElementChunk{ 6, 4 });
        CHECK(chunks[2] == DrawElementChunk{ 10, 2 });
    }

    SECTION("max smaller than primitive size falls back to one primitive per chunk")
    {
        const auto chunks = compute_draw_element_chunks(0, 6, 2, 3);
        REQUIRE(chunks.size() == 2);
        CHECK(chunks[0] == DrawElementChunk{ 0, 3 });
        CHECK(chunks[1] == DrawElementChunk{ 3, 3 });
    }
}

TEST_CASE("select_silhouette_msaa disables MSAA on OpenGLOn12 and respects config on native drivers")
{
    CHECK(select_silhouette_msaa(EMSAAType::Disabled, true) == EMSAAType::Disabled);
    CHECK(select_silhouette_msaa(EMSAAType::X2, true) == EMSAAType::Disabled);
    CHECK(select_silhouette_msaa(EMSAAType::X4, true) == EMSAAType::Disabled);
    CHECK(select_silhouette_msaa(EMSAAType::X8, true) == EMSAAType::Disabled);
    CHECK(select_silhouette_msaa(EMSAAType::X16, true) == EMSAAType::Disabled);

    CHECK(select_silhouette_msaa(EMSAAType::Disabled, false) == EMSAAType::Disabled);
    CHECK(select_silhouette_msaa(EMSAAType::X2, false) == EMSAAType::X2);
    CHECK(select_silhouette_msaa(EMSAAType::X4, false) == EMSAAType::X4);
    CHECK(select_silhouette_msaa(EMSAAType::X8, false) == EMSAAType::X8);
    CHECK(select_silhouette_msaa(EMSAAType::X16, false) == EMSAAType::X16);
}
