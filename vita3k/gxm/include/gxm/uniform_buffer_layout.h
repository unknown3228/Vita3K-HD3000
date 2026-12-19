#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace gxm {

inline constexpr std::size_t UNIFORM_BUFFER_SLOT_COUNT = 15;
inline constexpr std::uint32_t UBO_MAX_PAGE_BINDINGS = 14;

// OpenGL UBO binding points shared by the shader generator and renderer.
inline constexpr std::uint32_t UBO_VERTEX_PAGE_BINDING_BASE = 0;
inline constexpr std::uint32_t UBO_FRAGMENT_PAGE_BINDING_BASE = 14;
inline constexpr std::uint32_t UBO_VERTEX_RENDER_INFO_BINDING = 28;
inline constexpr std::uint32_t UBO_FRAGMENT_RENDER_INFO_BINDING = 29;
inline constexpr std::uint32_t INVALID_UNIFORM_BUFFER_PAGE =
    std::numeric_limits<std::uint32_t>::max();

struct UniformBufferPageEntry {
    std::uint32_t page_index = INVALID_UNIFORM_BUFFER_PAGE;
    std::uint32_t offset_bytes = 0;
    std::uint32_t size_bytes = 0;
};

struct UniformBufferPageLayout {
    std::array<UniformBufferPageEntry, UNIFORM_BUFFER_SLOT_COUNT> entries{};
    std::vector<std::uint32_t> page_sizes;

    bool valid = true;
    int failed_slot = -1;
    std::uint64_t failed_size_bytes = 0;
};

// Input sizes are expressed in 32-bit words.
// Each guest buffer is rounded up to a vec4 boundary.
inline UniformBufferPageLayout make_uniform_buffer_page_layout(
    const std::array<std::uint32_t, UNIFORM_BUFFER_SLOT_COUNT> &sizes,
    std::uint32_t page_size_bytes,
    std::uint32_t max_pages) {

    UniformBufferPageLayout result{};

    page_size_bytes &= ~std::uint32_t{15};

    if (page_size_bytes < 16) {
        result.valid = false;
        return result;
    }

    for (std::size_t slot = 0; slot < sizes.size(); ++slot) {
        if (sizes[slot] == 0)
            continue;

        const std::uint64_t vec4_count =
            (static_cast<std::uint64_t>(sizes[slot]) + 3) / 4;
        const std::uint64_t buffer_bytes = vec4_count * 16;

        if (buffer_bytes > page_size_bytes ||
            buffer_bytes > std::numeric_limits<std::uint32_t>::max()) {
            result.valid = false;
            result.failed_slot = static_cast<int>(slot);
            result.failed_size_bytes = buffer_bytes;
            return result;
        }

        if (result.page_sizes.empty()) {
            if (max_pages == 0) {
                result.valid = false;
                result.failed_slot = static_cast<int>(slot);
                result.failed_size_bytes = buffer_bytes;
                return result;
            }
            result.page_sizes.push_back(0);
        }

        if (static_cast<std::uint64_t>(result.page_sizes.back()) +
                buffer_bytes > page_size_bytes) {
            if (result.page_sizes.size() >= max_pages) {
                result.valid = false;
                result.failed_slot = static_cast<int>(slot);
                result.failed_size_bytes = buffer_bytes;
                return result;
            }
            result.page_sizes.push_back(0);
        }

        auto &entry = result.entries[slot];
        entry.page_index =
            static_cast<std::uint32_t>(result.page_sizes.size() - 1);
        entry.offset_bytes = result.page_sizes.back();
        entry.size_bytes = static_cast<std::uint32_t>(buffer_bytes);

        result.page_sizes.back() += entry.size_bytes;
    }

    return result;
}

} // namespace gxm
