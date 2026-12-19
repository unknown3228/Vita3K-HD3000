// Vita3K emulator project
// Copyright (C) 2026 Vita3K team
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.

#include <renderer/gl/types.h>
#include <gxm/uniform_buffer_layout.h>
#include <renderer/types.h>
#include <util/log.h>

#include <algorithm>

namespace renderer::gl {
bool set_uniform_buffer(GLContext &context, const ShaderProgram *program, const bool vertex_shader, const int block_num, const int size, const uint8_t *data) {
    auto offset = program->uniform_buffer_data_offsets.at(block_num);
    if (offset == static_cast<std::uint32_t>(-1)) {
        return true;
    }

    const size_t data_size_upload = std::min<size_t>(size, program->uniform_buffer_sizes.at(block_num) * 4ull);

    if (context.use_ubo_uniforms) {
        const auto page_layout = gxm::make_uniform_buffer_page_layout(
            program->uniform_buffer_sizes,
            context.uniform_buffer_page_size,
            context.uniform_buffer_max_pages
        );

        if (!page_layout.valid) {
            LOG_ERROR(
                "UBO upload layout failed: slot {}, size {} bytes",
                page_layout.failed_slot,
                page_layout.failed_size_bytes
            );
            return false;
        }

        auto &pages = vertex_shader
            ? context.vertex_uniform_buffer_pages
            : context.fragment_uniform_buffer_pages;
        auto &page_count = vertex_shader
            ? context.vertex_uniform_buffer_page_count
            : context.fragment_uniform_buffer_page_count;
        auto &ring_buffer = vertex_shader
            ? context.vertex_uniform_stream_ring_buffer
            : context.fragment_uniform_stream_ring_buffer;

        const std::uint32_t binding_base = vertex_shader
            ? gxm::UBO_VERTEX_PAGE_BINDING_BASE
            : gxm::UBO_FRAGMENT_PAGE_BINDING_BASE;

        if (page_layout.page_sizes.size() > pages.size()) {
            LOG_ERROR("UBO layout exceeds GLContext page storage capacity");
            return false;
        }

        if (page_count == 0) {
            // Allocate all pages in one ring-buffer segment. Each page start
            // remains 256-byte aligned, matching separate RingBuffer allocations.
            std::array<std::size_t, gxm::UBO_MAX_PAGE_BINDINGS> page_offsets{};
            std::size_t total_storage_size = 0;

            for (std::size_t page = 0; page < page_layout.page_sizes.size(); ++page) {
                page_offsets[page] = total_storage_size;
                const std::size_t aligned_size =
                    (static_cast<std::size_t>(page_layout.page_sizes[page]) + 255u)
                    & ~std::size_t{255u};
                total_storage_size += aligned_size;
            }

            const auto page_storage = ring_buffer.allocate(total_storage_size);
            if (!page_storage.first) {
                LOG_ERROR("Unable to allocate contiguous UBO page storage");
                for (auto &allocated : pages)
                    allocated = { nullptr, 0 };
                page_count = 0;
                return false;
            }

            for (std::size_t page = 0; page < page_layout.page_sizes.size(); ++page) {
                pages[page] = {
                    page_storage.first + page_offsets[page],
                    page_storage.second + page_offsets[page]
                };

                glBindBufferRange(
                    GL_UNIFORM_BUFFER,
                    binding_base + static_cast<std::uint32_t>(page),
                    ring_buffer.handle(),
                    static_cast<GLintptr>(pages[page].second),
                    static_cast<GLsizeiptr>(page_layout.page_sizes[page])
                );
            }

            page_count = static_cast<std::uint32_t>(page_layout.page_sizes.size());
        } else if (page_count != page_layout.page_sizes.size()) {
            LOG_ERROR("UBO page count changed while the shader program is active");
            return false;
        }

        const auto &entry = page_layout.entries.at(static_cast<std::size_t>(block_num));
        if (entry.page_index >= page_count || !pages[entry.page_index].first) {
            LOG_ERROR("Invalid UBO page mapping for guest slot {}", block_num);
            return false;
        }

        std::memcpy(
            pages[entry.page_index].first + entry.offset_bytes,
            data,
            data_size_upload
        );
        return true;
    }

    const size_t offset_start_upload = offset * 4ull;

    if (vertex_shader) {
        if (!context.vertex_uniform_buffer_storage_ptr.first) {
            // Allocate a region for it. Don't worry though, when the shader program is changed
            context.vertex_uniform_buffer_storage_ptr = context.vertex_uniform_stream_ring_buffer.allocate(program->max_total_uniform_buffer_storage * 4);

            if (!context.vertex_uniform_buffer_storage_ptr.first) {
                LOG_ERROR("Unable to allocate vertex SSBO from persistent mapped buffer");
                return false;
            }

            glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 0, context.vertex_uniform_stream_ring_buffer.handle(), context.vertex_uniform_buffer_storage_ptr.second, program->max_total_uniform_buffer_storage * 4);
        }

        std::memcpy(context.vertex_uniform_buffer_storage_ptr.first + offset_start_upload, data, data_size_upload);
    } else {
        if (!context.fragment_uniform_buffer_storage_ptr.first) {
            // Allocate a region for it. Don't worry though, when the shader program is changed
            context.fragment_uniform_buffer_storage_ptr = context.fragment_uniform_stream_ring_buffer.allocate(program->max_total_uniform_buffer_storage * 4);

            if (!context.fragment_uniform_buffer_storage_ptr.first) {
                LOG_ERROR("Unable to allocate fragment SSBO from persistent mapped buffer");
                return false;
            }

            glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 1, context.fragment_uniform_stream_ring_buffer.handle(), context.fragment_uniform_buffer_storage_ptr.second, program->max_total_uniform_buffer_storage * 4);
        }

        std::memcpy(context.fragment_uniform_buffer_storage_ptr.first + offset_start_upload, data, data_size_upload);
    }

    return true;
}
} // namespace renderer::gl
