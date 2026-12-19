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

#include <renderer/profile.h>

#include <renderer/gl/functions.h>
#include <renderer/gl/state.h>

#include <renderer/state.h>
#include <renderer/types.h>

#include <gxm/types.h>
#include <util/log.h>

#include <shader/spirv_recompiler.h>

#include <features/state.h>
#include <gxm/functions.h>

#include <spdlog/fmt/bin_to_hex.h>

#include <algorithm>
#include <vector>

namespace renderer::gl {
static GLenum translate_primitive(SceGxmPrimitiveType primType) {
    R_PROFILE(__func__);

    switch (primType) {
    case SCE_GXM_PRIMITIVE_TRIANGLES:
        return GL_TRIANGLES;
    case SCE_GXM_PRIMITIVE_TRIANGLE_STRIP:
        return GL_TRIANGLE_STRIP;
    case SCE_GXM_PRIMITIVE_TRIANGLE_FAN:
        return GL_TRIANGLE_FAN;
    case SCE_GXM_PRIMITIVE_LINES:
        return GL_LINES;
    case SCE_GXM_PRIMITIVE_POINTS:
        return GL_POINTS;
    case SCE_GXM_PRIMITIVE_TRIANGLE_EDGES: // Todo: Implement this
        LOG_WARN("Unsupported primitive: SCE_GXM_PRIMITIVE_TRIANGLE_EDGES, using GL_TRIANGLES instead");
        return GL_TRIANGLES;
    }
    return GL_TRIANGLES;
}

void draw(GLState &renderer, GLContext &context, const FeatureState &features, SceGxmPrimitiveType type, SceGxmIndexFormat format, void *indices, size_t count, uint32_t instance_count,
    MemState &mem, const Config &config) {
    R_PROFILE(__func__);

    // a draw whose color nothing observes and which leaves depth, stencil and guest memory untouched has no effect
    if (context.record.skip_color_output && !may_write_depth_stencil(context.record) && !may_store_to_memory(context.record, mem)) {
        for (auto &stream : context.record.vertex_streams) {
            stream.data = nullptr;
            stream.size = 0;
        }
        clear_previous_uniform_storage(context);
        return;
    }

    GLuint program_id = context.last_draw_program;

    const SceGxmFragmentProgram &gxm_fragment_program = *context.record.fragment_program.get(mem);
    const SceGxmProgram &fragment_program_gxp = *gxm_fragment_program.program.get(mem);

    if (!renderer.features.use_mask_bit && gxm_fragment_program.is_maskupdate) {
        static bool has_happened = false;
        LOG_ERROR_IF(!has_happened, "Mask bit is disabled!");
        has_happened = true;
        clear_previous_uniform_storage(context);
        return;
    }

    // Trying to cache: the last time vs this time shader pair. Does it different somehow?
    // If it's different, we need to switch. Else just stick to it.
    if (context.record.vertex_program.get(mem)->renderer_data->hash != context.last_draw_vertex_program_hash || context.record.fragment_program.get(mem)->renderer_data->hash != context.last_draw_fragment_program_hash) {
        // Need to recompile!
        SharedGLObject program = gl::compile_program(renderer, context, context.record, features, mem, config.shader_cache, config.spirv_shader, gxm_fragment_program.is_maskupdate);

        LOG_ERROR_IF(!program, "Fail to get program!");

        // Use it
        program_id = program ? (*program).get() : 0;
        context.last_draw_program = program_id;
    } else {
        program_id = context.last_draw_program;
    }

    if (config.log_active_shaders) {
        const std::string hash_text_f = hex_string(context.record.fragment_program.get(mem)->renderer_data->hash);
        const std::string hash_text_v = hex_string(context.record.vertex_program.get(mem)->renderer_data->hash);

        LOG_DEBUG("\nVertex  : {}\nFragment: {}", hash_text_v, hash_text_f);
        LOG_DEBUG(fmt::runtime("Vertex default uniform buffer: {}\n"), spdlog::to_hex(context.ubo_data[0], 16));
        LOG_DEBUG(fmt::runtime("Fragment default uniform buffer: {}\n"), spdlog::to_hex(context.ubo_data[SCE_GXM_REAL_MAX_UNIFORM_BUFFER], 16));
    }

    if (!program_id) {
        assert(false && "Should never happen");
        glGetIntegerv(GL_CURRENT_PROGRAM, reinterpret_cast<GLint *>(&program_id));
    }

    glUseProgram(program_id);

    const bool use_raw_image = renderer.features.preserve_f16_nan_as_u16 && color::is_write_surface_stored_rawly(gxm::get_base_format(context.record.color_surface.colorFormat));

    const SceGxmColorBaseFormat base_format = gxm::get_base_format(context.record.color_surface.colorFormat);
    const GLenum surface_format = color::translate_internal_format(base_format);

    const bool both_side_fragment_program_disabled = (context.record.front_side_fragment_program_mode == SCE_GXM_FRAGMENT_PROGRAM_DISABLED)
        && ((context.record.back_side_fragment_program_mode == SCE_GXM_FRAGMENT_PROGRAM_DISABLED) || (context.record.two_sided == SCE_GXM_TWO_SIDED_DISABLED));

    const bool binds_color_image = fragment_program_gxp.is_frag_color_used() && features.is_programmable_blending_need_to_bind_color_attachment()
        && !both_side_fragment_program_disabled && !use_raw_image;
    if (context.record.color_surface.gamma && renderer.surface_cache.support_srgb_decode && surface_format == GL_RGBA8)
        // sRGB textures cannot be used as images (reads return 0), the shader does the conversion then
        renderer.surface_cache.set_color_surface_srgb(context.record.color_surface.data, !binds_color_image);
    renderer.surface_cache.refresh_gamma_samplings();

    if (fragment_program_gxp.is_frag_color_used() && features.is_programmable_blending_need_to_bind_color_attachment()) {
        if (both_side_fragment_program_disabled) {
            // The color mask does not stop image stores, but stores to an unbound image have no effect
            glBindImageTexture(shader::COLOR_ATTACHMENT_RAW_TEXTURE_SLOT_IMAGE, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16UI);
            glBindImageTexture(shader::COLOR_ATTACHMENT_TEXTURE_SLOT_IMAGE, 0, 0, GL_FALSE, 0, GL_READ_WRITE, surface_format);
        } else if (use_raw_image) {
            glBindImageTexture(shader::COLOR_ATTACHMENT_RAW_TEXTURE_SLOT_IMAGE, context.current_color_attachment, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16UI);
            glBindImageTexture(shader::COLOR_ATTACHMENT_TEXTURE_SLOT_IMAGE, 0, 0, GL_FALSE, 0, GL_READ_WRITE, surface_format);
        } else {
            glBindImageTexture(shader::COLOR_ATTACHMENT_RAW_TEXTURE_SLOT_IMAGE, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16UI);
            glBindImageTexture(shader::COLOR_ATTACHMENT_TEXTURE_SLOT_IMAGE, context.current_color_attachment, 0, GL_FALSE, 0, GL_READ_WRITE, surface_format);
        }
    }

    if (renderer.features.use_mask_bit && !context.record.is_maskupdate) {
        if (!renderer.features.support_image_load_store) {
            // Unit 32 is reserved for the OpenGL mask sampler fallback.
            GLint previous_active_texture = GL_TEXTURE0;
            glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);

            glActiveTexture(GL_TEXTURE0 + shader::MASK_TEXTURE_SLOT_SAMPLER);
            glBindTexture(GL_TEXTURE_2D, context.render_target->masktexture[0]);

            static bool mask_sampler_logged = false;
            if (!mask_sampler_logged) {
                GLint actual_texture = 0;
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &actual_texture);
                LOG_INFO(
                    "Mask sampled-texture binding: unit={} actual_texture={} expected_texture={}",
                    shader::MASK_TEXTURE_SLOT_SAMPLER,
                    actual_texture,
                    static_cast<GLuint>(context.render_target->masktexture[0])
                );
                mask_sampler_logged = true;
            }

            glActiveTexture(static_cast<GLenum>(previous_active_texture));
        } else {
            // Preserve the existing storage-image path on capable drivers.
            // A read-write binding also avoids the fast-clear visibility issue
            // observed with read-only image bindings on some AMD integrated GPUs.
            glBindImageTexture(
                shader::MASK_TEXTURE_SLOT_IMAGE,
                context.render_target->masktexture[0],
                0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA8
            );
        }
    }

    shader::RenderVertUniformBlock &vert_ublock = context.current_vert_render_info;
    vert_ublock.viewport_flip = context.record.viewport_flip;
    vert_ublock.viewport_flag = (context.record.viewport_flat) ? 0.0f : 1.0f;
    vert_ublock.z_offset = context.record.z_offset;
    vert_ublock.z_scale = context.record.z_scale;
    vert_ublock.screen_width = static_cast<float>(context.record.color_surface.width);
    vert_ublock.screen_height = static_cast<float>(context.record.color_surface.height);

    // std140 block size must be rounded up to a 16-byte boundary.
    constexpr std::size_t vert_ubo_range_size =
        ((sizeof(shader::RenderVertUniformBlock) + 15u) / 16u) * 16u;

    if (memcmp(&context.previous_vert_info, &vert_ublock, sizeof(shader::RenderVertUniformBlock)) != 0) {
        std::pair<std::uint8_t *, std::size_t> allocated_buffer = context.vertex_info_uniform_buffer.allocate(vert_ubo_range_size);
        std::memset(allocated_buffer.first, 0, vert_ubo_range_size);
        std::memcpy(allocated_buffer.first, &vert_ublock, sizeof(shader::RenderVertUniformBlock));

        context.previous_vert_info = vert_ublock;

        glBindBufferRange(
            GL_UNIFORM_BUFFER,
            context.use_ubo_uniforms ? gxm::UBO_VERTEX_RENDER_INFO_BINDING : 2,
            context.vertex_info_uniform_buffer.handle(),
            allocated_buffer.second,
            vert_ubo_range_size
        );
    }

    shader::RenderFragUniformBlock &frag_ublock = context.current_frag_render_info;
    if (both_side_fragment_program_disabled) {
        frag_ublock.front_disabled = 0.0f;
        frag_ublock.back_disabled = 0.0f;
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    } else {
        frag_ublock.front_disabled = (context.record.front_side_fragment_program_mode == SCE_GXM_FRAGMENT_PROGRAM_DISABLED) ? 1.0f : 0.0f;
        if (context.record.two_sided == SCE_GXM_TWO_SIDED_DISABLED)
            frag_ublock.back_disabled = frag_ublock.front_disabled;
        else
            frag_ublock.back_disabled = (context.record.back_side_fragment_program_mode == SCE_GXM_FRAGMENT_PROGRAM_DISABLED) ? 1.0f : 0.0f;
    }

    // nothing can observe the color of this scene, see cmd_handle_draw
    if (context.record.skip_color_output)
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);

    if (context.record.is_maskupdate) {
        // Tests bypassed in maskupdate
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_STENCIL_TEST);

        glBindFramebuffer(GL_FRAMEBUFFER, context.render_target->maskbuffer[0]);
    }
    frag_ublock.writing_mask = context.record.writing_mask;
    frag_ublock.use_raw_image = static_cast<float>(use_raw_image);
    // must match the format used by the surface cache
    frag_ublock.is_srgb = (context.record.color_surface.gamma && renderer.surface_cache.support_srgb_decode && surface_format == GL_RGBA8) ? 1.0f : 0.0f;
    frag_ublock.res_multiplier = renderer.res_multiplier;
    const bool has_msaa = context.render_target->multisample_mode;
    const bool has_downscale = context.record.color_surface.downscale;
    if (has_msaa && !has_downscale)
        frag_ublock.res_multiplier *= 2;
    else if (!has_msaa && has_downscale)
        frag_ublock.res_multiplier /= 2;

    // std140 block size must be rounded up to a 16-byte boundary.
    constexpr std::size_t frag_ubo_range_size =
        ((sizeof(shader::RenderFragUniformBlock) + 15u) / 16u) * 16u;

    if (memcmp(&context.previous_frag_info, &frag_ublock, sizeof(shader::RenderFragUniformBlock)) != 0) {
        std::pair<std::uint8_t *, std::size_t> allocated_buffer = context.fragment_info_uniform_buffer.allocate(frag_ubo_range_size);
        std::memset(allocated_buffer.first, 0, frag_ubo_range_size);
        std::memcpy(allocated_buffer.first, &frag_ublock, sizeof(shader::RenderFragUniformBlock));

        context.previous_frag_info = frag_ublock;

        glBindBufferRange(
            GL_UNIFORM_BUFFER,
            context.use_ubo_uniforms ? gxm::UBO_FRAGMENT_RENDER_INFO_BINDING : 3,
            context.fragment_info_uniform_buffer.handle(),
            allocated_buffer.second,
            frag_ubo_range_size
        );
    }


    // One-shot diagnostic: capture the first ordinary sampled-mask draw inputs.
    if (renderer.features.use_mask_bit && !context.record.is_maskupdate
        && !renderer.features.support_image_load_store && context.render_target
        && glGetUniformLocation(program_id, "f_mask") >= 0) {
        static bool first_masked_input_probe_done = false;

        if (!first_masked_input_probe_done) {
            first_masked_input_probe_done = true;

            const SceGxmVertexProgram &vp =
                *context.record.vertex_program.get(mem);

            std::size_t max_index = 0;

            LOG_WARN(
                "FIRST MASKED INPUT DRAW: program={} primitive=0x{:X} "
                "index_format={} count={} instances={}",
                program_id,
                static_cast<unsigned>(type),
                static_cast<unsigned>(format),
                count,
                instance_count
            );

            for (std::size_t i = 0; i < count; ++i) {
                const std::size_t index =
                    format == SCE_GXM_INDEX_FORMAT_U16
                        ? static_cast<const std::uint16_t *>(indices)[i]
                        : static_cast<const std::uint32_t *>(indices)[i];

                max_index = std::max(max_index, index);

                if (i < 32) {
                    LOG_WARN(
                        "FIRST MASKED INPUT INDEX[{}]={}",
                        i, index
                    );
                }
            }

            LOG_WARN("FIRST MASKED INPUT MAX_INDEX={}", max_index);

            for (std::size_t i = 0; i < SCE_GXM_MAX_VERTEX_STREAMS; ++i) {
                const auto &data = context.record.vertex_streams[i];

                if (data.data || data.size) {
                    LOG_WARN(
                        "FIRST MASKED INPUT STREAM: index={} address=0x{:X} size={}",
                        i,
                        static_cast<std::uint64_t>(data.data.address()),
                        data.size
                    );

                    if (data.data && data.size) {
                        const auto *raw = data.data.get(mem);
                        const std::size_t bytes =
                            std::min<std::size_t>(data.size, 128);

                        LOG_WARN(
                            "FIRST MASKED INPUT STREAM RAW: index={} bytes={} data={}",
                            i, bytes, spdlog::to_hex(raw, raw + bytes)
                        );
                    }
                }
            }

            for (const SceGxmVertexAttribute &attribute : vp.attributes) {
                const SceGxmVertexStream &stream =
                    vp.streams[attribute.streamIndex];

                const auto &data =
                    context.record.vertex_streams[attribute.streamIndex];

                const std::size_t attribute_size =
                    gxm::attribute_format_size(attribute.format)
                    * attribute.componentCount;

                const bool instanced = gxm::is_stream_instancing(
                    static_cast<SceGxmIndexSource>(stream.indexSource)
                );

                const std::size_t passed =
                    instanced
                        ? (instance_count > 0
                            ? (instance_count - 1) * stream.stride
                            : 0)
                        : max_index * stream.stride;

                const std::size_t required =
                    attribute.offset + passed + attribute_size;

                LOG_WARN(
                    "FIRST MASKED INPUT ATTRIBUTE: reg={} format={} components={} "
                    "offset={} stream={} stride={} index_source={} "
                    "attribute_bytes={} stream_address=0x{:X} "
                    "stream_size={} required_size={}",
                    attribute.regIndex,
                    static_cast<unsigned>(attribute.format),
                    attribute.componentCount,
                    attribute.offset,
                    attribute.streamIndex,
                    stream.stride,
                    stream.indexSource,
                    attribute_size,
                    static_cast<std::uint64_t>(data.data.address()),
                    data.size,
                    required
                );
            }
        }
    }

    // Upload vertex stream
    sync_vertex_streams_and_attributes(context, context.record, mem);

    // Upload index data.
    const GLsizeiptr index_size = (format == SCE_GXM_INDEX_FORMAT_U16) ? 2 : 4;
    const std::size_t index_buffer_size = index_size * count;

    // Restore context for normal draws
    const auto restore_state = [&]() {
        if (context.record.is_maskupdate) {
            sync_depth_data(context.record);
            sync_stencil_data(context.record, mem);
            // sync_stencil_data writes every stencil bit, restore the write masks
            sync_stencil_func(context.record, true);
            sync_stencil_func(context.record, false);
            glBindFramebuffer(GL_FRAMEBUFFER, context.current_framebuffer);
        }

        if (both_side_fragment_program_disabled || context.record.skip_color_output) {
            sync_blending(context.record, features, mem);
        }
    };

    std::pair<std::uint8_t *, std::size_t> index_gpu_ptr = context.index_stream_ring_buffer.allocate(index_buffer_size);
    if (!index_gpu_ptr.first) {
        LOG_ERROR("Failed to allocate index stream ring buffer data from GPU!");
        restore_state();
        clear_previous_uniform_storage(context);
        return;
    }

    std::memcpy(index_gpu_ptr.first, indices, index_buffer_size);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, context.index_stream_ring_buffer.handle());

    // Non-coherent fetch only makes writes from commands before this barrier visible.
    // It does not provide coherent ordering for overlapping fragments within this draw.
    if (features.should_use_noncoherent_framebuffer_fetch() && fragment_program_gxp.is_frag_color_used()) {
        if (renderer.framebuffer_fetch_barrier) {
            renderer.framebuffer_fetch_barrier();
            static bool framebuffer_fetch_barrier_logged = false;
            if (!framebuffer_fetch_barrier_logged) {
                LOG_INFO("Non-coherent framebuffer-fetch barrier executed before the first FRAGCOLOR_USED draw");
                framebuffer_fetch_barrier_logged = true;
            }
        }
    }

    if (fragment_program_gxp.is_native_color()) {
        if (features.should_use_shader_interlock() && !config.spirv_shader) {
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
        } else if (features.should_use_texture_barrier()) {
            // Needs texture barrier
            glTextureBarrier();
        }
    } else if (!context.self_sampling_indices.empty()) {
        if (features.support_texture_barrier) {
            glTextureBarrier();
        } else {
            glActiveTexture(GL_TEXTURE0 + context.self_sampling_indices[0]);
            std::uint64_t ping_pong = renderer.surface_cache.retrieve_ping_pong_color_surface_texture_handle(context.record.color_surface.data);
            if (ping_pong != 0) {
                for (std::size_t i = 0; i < context.self_sampling_indices.size(); i++) {
                    glActiveTexture(GL_TEXTURE0 + context.self_sampling_indices[i]);
                    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(ping_pong));
                }
            }
        }
    }

    // One-shot diagnostic: verify the mask sampler binding after self-sampling handling.
    if (renderer.features.use_mask_bit && !context.record.is_maskupdate
        && !renderer.features.support_image_load_store && context.render_target) {
        static bool mask_draw_probe_done = false;
        if (!mask_draw_probe_done) {
            mask_draw_probe_done = true;

            bool self_sampling_has_mask_unit = false;
            for (const auto index : context.self_sampling_indices) {
                if (index == shader::MASK_TEXTURE_SLOT_SAMPLER) {
                    self_sampling_has_mask_unit = true;
                    break;
                }
            }

            GLint previous_active_texture = GL_TEXTURE0;
            GLint actual_mask_texture = 0;
            glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);
            glActiveTexture(GL_TEXTURE0 + shader::MASK_TEXTURE_SLOT_SAMPLER);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &actual_mask_texture);
            glActiveTexture(static_cast<GLenum>(previous_active_texture));

            LOG_WARN(
                "MASK DRAW PROBE: texture_barrier={} self_sampling_count={} "
                "self_sampling_has_mask_unit={} unit15_actual_texture={} "
                "expected_mask_texture={}",
                features.support_texture_barrier,
                context.self_sampling_indices.size(),
                self_sampling_has_mask_unit,
                actual_mask_texture,
                static_cast<GLuint>(context.render_target->masktexture[0])
            );
        }
    }

    // One-shot diagnostic: inspect the active f_mask sampler and its texture binding.
    if (renderer.features.use_mask_bit && !context.record.is_maskupdate
        && !renderer.features.support_image_load_store && context.render_target) {
        static bool mask_uniform_probe_done = false;
        static GLuint last_mask_uniform_probe_program = 0;
        static unsigned int mask_uniform_probe_program_count = 0;

        if (!mask_uniform_probe_done && program_id != last_mask_uniform_probe_program) {
            last_mask_uniform_probe_program = program_id;
            ++mask_uniform_probe_program_count;

            const GLint mask_location = glGetUniformLocation(program_id, "f_mask");

            if (mask_location >= 0) {
                GLint sampler_unit = -1;
                GLint max_fragment_units = 0;
                GLint max_combined_units = 0;
                GLint actual_mask_texture = 0;
                GLint previous_active_texture = GL_TEXTURE0;
                bool texture_unit_valid = false;

                glGetUniformiv(program_id, mask_location, &sampler_unit);
                glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &max_fragment_units);
                glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &max_combined_units);

                if (sampler_unit >= 0 && sampler_unit < max_fragment_units
                    && sampler_unit < max_combined_units) {
                    glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);
                    glActiveTexture(GL_TEXTURE0 + sampler_unit);
                    glGetIntegerv(GL_TEXTURE_BINDING_2D, &actual_mask_texture);
                    glActiveTexture(static_cast<GLenum>(previous_active_texture));
                    texture_unit_valid = true;
                }

                const GLuint expected_mask_texture =
                    static_cast<GLuint>(context.render_target->masktexture[0]);

                LOG_WARN(
                    "MASK UNIFORM PROBE: program={} location={} sampler_unit={} "
                    "fragment_units={} combined_units={} unit_valid={} "
                    "actual_texture={} expected_texture={} texture_matches={}",
                    program_id,
                    mask_location,
                    sampler_unit,
                    max_fragment_units,
                    max_combined_units,
                    texture_unit_valid,
                    actual_mask_texture,
                    expected_mask_texture,
                    texture_unit_valid && actual_mask_texture == static_cast<GLint>(expected_mask_texture)
                );

                mask_uniform_probe_done = true;
            } else if (mask_uniform_probe_program_count >= 256) {
                LOG_WARN(
                    "MASK UNIFORM PROBE: f_mask not active in first {} distinct programs",
                    mask_uniform_probe_program_count
                );
                mask_uniform_probe_done = true;
            }
        }
    }


    // Read-only diagnostic: capture actual GL and GXM state before early f_mask draws.
    if (renderer.features.use_mask_bit && !context.record.is_maskupdate
        && !renderer.features.support_image_load_store && context.render_target
        && glGetUniformLocation(program_id, "f_mask") >= 0) {
        static unsigned color_gl_state_probe_count = 0;
        if (color_gl_state_probe_count < 8) {
            ++color_gl_state_probe_count;

            GLint scissor_box[4] = {};
            GLint viewport[4] = {};
            GLint depth_func = 0;
            GLint stencil_func_front = 0, stencil_ref_front = 0;
            GLint stencil_value_mask_front = 0, stencil_write_mask_front = 0;
            GLint stencil_func_back = 0, stencil_ref_back = 0;
            GLint stencil_value_mask_back = 0, stencil_write_mask_back = 0;
            GLint stencil_fail_front = 0, stencil_depth_fail_front = 0, stencil_depth_pass_front = 0;
            GLint stencil_fail_back = 0, stencil_depth_fail_back = 0, stencil_depth_pass_back = 0;
            GLint cull_face_mode = 0, front_face = 0;
            GLint blend_eq_rgb = 0, blend_eq_alpha = 0;
            GLint blend_src_rgb = 0, blend_dst_rgb = 0;
            GLint blend_src_alpha = 0, blend_dst_alpha = 0;
            GLint color_mask[4] = {};
            GLint polygon_mode[2] = {};
            GLboolean depth_write = GL_FALSE;

            glGetIntegerv(GL_SCISSOR_BOX, scissor_box);
            glGetIntegerv(GL_VIEWPORT, viewport);
            glGetIntegerv(GL_DEPTH_FUNC, &depth_func);
            glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_write);

            glGetIntegerv(GL_STENCIL_FUNC, &stencil_func_front);
            glGetIntegerv(GL_STENCIL_REF, &stencil_ref_front);
            glGetIntegerv(GL_STENCIL_VALUE_MASK, &stencil_value_mask_front);
            glGetIntegerv(GL_STENCIL_WRITEMASK, &stencil_write_mask_front);
            glGetIntegerv(GL_STENCIL_BACK_FUNC, &stencil_func_back);
            glGetIntegerv(GL_STENCIL_BACK_REF, &stencil_ref_back);
            glGetIntegerv(GL_STENCIL_BACK_VALUE_MASK, &stencil_value_mask_back);
            glGetIntegerv(GL_STENCIL_BACK_WRITEMASK, &stencil_write_mask_back);

            glGetIntegerv(GL_STENCIL_FAIL, &stencil_fail_front);
            glGetIntegerv(GL_STENCIL_PASS_DEPTH_FAIL, &stencil_depth_fail_front);
            glGetIntegerv(GL_STENCIL_PASS_DEPTH_PASS, &stencil_depth_pass_front);
            glGetIntegerv(GL_STENCIL_BACK_FAIL, &stencil_fail_back);
            glGetIntegerv(GL_STENCIL_BACK_PASS_DEPTH_FAIL, &stencil_depth_fail_back);
            glGetIntegerv(GL_STENCIL_BACK_PASS_DEPTH_PASS, &stencil_depth_pass_back);

            glGetIntegerv(GL_CULL_FACE_MODE, &cull_face_mode);
            glGetIntegerv(GL_FRONT_FACE, &front_face);
            glGetIntegerv(GL_BLEND_EQUATION_RGB, &blend_eq_rgb);
            glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &blend_eq_alpha);
            glGetIntegerv(GL_BLEND_SRC_RGB, &blend_src_rgb);
            glGetIntegerv(GL_BLEND_DST_RGB, &blend_dst_rgb);
            glGetIntegerv(GL_BLEND_SRC_ALPHA, &blend_src_alpha);
            glGetIntegerv(GL_BLEND_DST_ALPHA, &blend_dst_alpha);
            glGetIntegerv(GL_COLOR_WRITEMASK, color_mask);
            glGetIntegerv(GL_POLYGON_MODE, polygon_mode);

            LOG_WARN(
                "COLOR GL STATE PROBE #{}: program={} count={} instances={} "
                "clip_mode=0x{:X} clip_rect=[{},{},{},{}] "
                "scissor={} scissor_box=[{},{},{},{}] "
                "viewport=[{},{},{},{}] raster_discard={} "
                "depth_test={} depth_func=0x{:X} depth_write={} "
                "stencil_test={} "
                "st_front=[func=0x{:X},ref={},value_mask=0x{:X},write_mask=0x{:X},ops=0x{:X}/0x{:X}/0x{:X}] "
                "st_back=[func=0x{:X},ref={},value_mask=0x{:X},write_mask=0x{:X},ops=0x{:X}/0x{:X}/0x{:X}] "
                "cull={} cull_face=0x{:X} front_face=0x{:X} "
                "blend={} blend_eq=0x{:X}/0x{:X} blend_func=0x{:X}/0x{:X}/0x{:X}/0x{:X} "
                "color_mask={}{}{}{} polygon_mode=0x{:X}/0x{:X} "
                "gxm_cull=0x{:X} gxm_depth_func=0x{:X}/0x{:X} "
                "gxm_depth_write=0x{:X}/0x{:X} "
                "gxm_stencil_front=0x{:X}/0x{:X}/0x{:X}/0x{:X} "
                "gxm_stencil_back=0x{:X}/0x{:X}/0x{:X}/0x{:X}",
                color_gl_state_probe_count,
                program_id, count, instance_count,
                static_cast<unsigned>(context.record.region_clip_mode),
                context.record.region_clip_min.x, context.record.region_clip_min.y,
                context.record.region_clip_max.x, context.record.region_clip_max.y,
                glIsEnabled(GL_SCISSOR_TEST),
                scissor_box[0], scissor_box[1], scissor_box[2], scissor_box[3],
                viewport[0], viewport[1], viewport[2], viewport[3],
                glIsEnabled(GL_RASTERIZER_DISCARD),
                glIsEnabled(GL_DEPTH_TEST), static_cast<unsigned>(depth_func), depth_write,
                glIsEnabled(GL_STENCIL_TEST),
                static_cast<unsigned>(stencil_func_front), stencil_ref_front,
                static_cast<unsigned>(stencil_value_mask_front), static_cast<unsigned>(stencil_write_mask_front),
                static_cast<unsigned>(stencil_fail_front), static_cast<unsigned>(stencil_depth_fail_front),
                static_cast<unsigned>(stencil_depth_pass_front),
                static_cast<unsigned>(stencil_func_back), stencil_ref_back,
                static_cast<unsigned>(stencil_value_mask_back), static_cast<unsigned>(stencil_write_mask_back),
                static_cast<unsigned>(stencil_fail_back), static_cast<unsigned>(stencil_depth_fail_back),
                static_cast<unsigned>(stencil_depth_pass_back),
                glIsEnabled(GL_CULL_FACE), static_cast<unsigned>(cull_face_mode),
                static_cast<unsigned>(front_face),
                glIsEnabled(GL_BLEND),
                static_cast<unsigned>(blend_eq_rgb), static_cast<unsigned>(blend_eq_alpha),
                static_cast<unsigned>(blend_src_rgb), static_cast<unsigned>(blend_dst_rgb),
                static_cast<unsigned>(blend_src_alpha), static_cast<unsigned>(blend_dst_alpha),
                color_mask[0], color_mask[1], color_mask[2], color_mask[3],
                static_cast<unsigned>(polygon_mode[0]), static_cast<unsigned>(polygon_mode[1]),
                static_cast<unsigned>(context.record.cull_mode),
                static_cast<unsigned>(context.record.front_depth_func),
                static_cast<unsigned>(context.record.back_depth_func),
                static_cast<unsigned>(context.record.front_depth_write_mode),
                static_cast<unsigned>(context.record.back_depth_write_mode),
                static_cast<unsigned>(context.record.front_stencil_state_op.func),
                static_cast<unsigned>(context.record.front_stencil_state_values.compare_mask),
                static_cast<unsigned>(context.record.front_stencil_state_values.write_mask),
                static_cast<unsigned>(context.record.front_stencil_state_values.ref),
                static_cast<unsigned>(context.record.back_stencil_state_op.func),
                static_cast<unsigned>(context.record.back_stencil_state_values.compare_mask),
                static_cast<unsigned>(context.record.back_stencil_state_values.write_mask),
                static_cast<unsigned>(context.record.back_stencil_state_values.ref)
            );
        }
    }

    // Draw.
    const GLenum mode = translate_primitive(type);
    const GLenum gl_type = format == SCE_GXM_INDEX_FORMAT_U16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;

    if (instance_count == 1) {
        glDrawElements(mode, static_cast<GLsizei>(count), gl_type, reinterpret_cast<const void *>(index_gpu_ptr.second));
    } else {
        glDrawElementsInstanced(mode, static_cast<GLsizei>(count), gl_type, reinterpret_cast<const void *>(index_gpu_ptr.second), instance_count);
    }

    // One-shot diagnostic: inspect the color attachment after the first ordinary f_mask draw.
    if (renderer.features.use_mask_bit && !context.record.is_maskupdate
        && !renderer.features.support_image_load_store && context.render_target
        && glGetUniformLocation(program_id, "f_mask") >= 0) {
        static bool color_surface_probe_done = false;
        if (!color_surface_probe_done) {
            color_surface_probe_done = true;

            GLint draw_fbo = 0;
            GLint draw_buffer0 = 0;
            GLint draw_buffer1 = 0;
            GLint attachment_object_type = 0;
            GLint attachment_object_name = 0;

            const GLenum probe_color_attachment =
                use_raw_image ? GL_COLOR_ATTACHMENT1 : GL_COLOR_ATTACHMENT0;

            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
            glGetIntegerv(GL_DRAW_BUFFER0, &draw_buffer0);
            glGetIntegerv(GL_DRAW_BUFFER1, &draw_buffer1);

            glGetFramebufferAttachmentParameteriv(
                GL_DRAW_FRAMEBUFFER,
                probe_color_attachment,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,
                &attachment_object_type
            );
            glGetFramebufferAttachmentParameteriv(
                GL_DRAW_FRAMEBUFFER,
                probe_color_attachment,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,
                &attachment_object_name
            );

            const auto &probe_surface = context.record.color_surface;
            GLint probe_color_mask[4] = {};
            glGetIntegerv(GL_COLOR_WRITEMASK, probe_color_mask);

            LOG_WARN(
                "COLOR SURFACE META PROBE: program={} draw_fbo={} context_fbo={} "
                "context_fbo_height={} context_texture={} attachment=0x{:X} "
                "attachment_type=0x{:X} attachment_object={} attachment_matches_context={} "
                "draw_buffer0=0x{:X} draw_buffer1=0x{:X} "
                "width={} height={} stride={} color_format=0x{:08X} base_format=0x{:08X} "
                "internal_format=0x{:X} raw_image={} gamma={} skip_color_output={} "
                "count={} instances={} gxm_primitive={} gl_primitive=0x{:X} "
                "front_mode=0x{:X} back_mode=0x{:X} two_sided=0x{:X} "
                "both_fragment_disabled={} frag_front_disabled={} frag_back_disabled={} "
                "writing_mask={} color_mask={}{}{}{} frag_color_used={}",
                program_id,
                draw_fbo,
                context.current_framebuffer,
                context.current_framebuffer_height,
                context.current_color_attachment,
                static_cast<unsigned>(probe_color_attachment),
                static_cast<unsigned>(attachment_object_type),
                attachment_object_name,
                static_cast<GLuint>(attachment_object_name) == context.current_color_attachment,
                static_cast<unsigned>(draw_buffer0),
                static_cast<unsigned>(draw_buffer1),
                probe_surface.width,
                probe_surface.height,
                probe_surface.strideInPixels,
                static_cast<unsigned>(probe_surface.colorFormat),
                static_cast<unsigned>(base_format),
                static_cast<unsigned>(surface_format),
                use_raw_image,
                probe_surface.gamma,
                context.record.skip_color_output,
                count,
                instance_count,
                static_cast<unsigned>(type),
                static_cast<unsigned>(mode),
                static_cast<unsigned>(context.record.front_side_fragment_program_mode),
                static_cast<unsigned>(context.record.back_side_fragment_program_mode),
                static_cast<unsigned>(context.record.two_sided),
                both_side_fragment_program_disabled,
                frag_ublock.front_disabled,
                frag_ublock.back_disabled,
                frag_ublock.writing_mask,
                probe_color_mask[0],
                probe_color_mask[1],
                probe_color_mask[2],
                probe_color_mask[3],
                fragment_program_gxp.is_frag_color_used()
            );
        }
    }

    // One-shot diagnostic: read back the first ordinary f_mask color surface.
    if (renderer.features.use_mask_bit && !context.record.is_maskupdate
        && !renderer.features.support_image_load_store && context.render_target
        && glGetUniformLocation(program_id, "f_mask") >= 0) {
        static bool color_readback_probe_done = false;
        if (!color_readback_probe_done) {
            color_readback_probe_done = true;

            const GLuint texture = context.current_color_attachment;
            GLint previous_active_texture = 0;
            GLint previous_texture = 0;
            GLint previous_pack_buffer = 0;
            GLint previous_pack_alignment = 0;
            GLint previous_pack_row_length = 0;
            GLint previous_pack_skip_pixels = 0;
            GLint previous_pack_skip_rows = 0;
            GLint texture_width = 0;
            GLint texture_height = 0;
            GLint texture_internal_format = 0;

            glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active_texture);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_texture);
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous_pack_buffer);
            glGetIntegerv(GL_PACK_ALIGNMENT, &previous_pack_alignment);
            glGetIntegerv(GL_PACK_ROW_LENGTH, &previous_pack_row_length);
            glGetIntegerv(GL_PACK_SKIP_PIXELS, &previous_pack_skip_pixels);
            glGetIntegerv(GL_PACK_SKIP_ROWS, &previous_pack_skip_rows);

            glBindTexture(GL_TEXTURE_2D, texture);
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &texture_width);
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &texture_height);
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &texture_internal_format);

            std::size_t black_pixels = 0;
            std::size_t nonblack_pixels = 0;
            std::size_t alpha_zero_pixels = 0;
            std::size_t alpha_nonzero_pixels = 0;
            GLubyte channel_min[4] = { 255, 255, 255, 255 };
            GLubyte channel_max[4] = { 0, 0, 0, 0 };
            GLubyte sample_center[4] = {};
            GLubyte sample_quarter[4] = {};
            bool readback_ok = false;
            GLenum read_error_before = glGetError();
            GLenum read_error_after = read_error_before;

            if (texture != 0 && texture_width > 0 && texture_height > 0
                && texture_internal_format == GL_RGBA8) {
                std::vector<GLubyte> pixels(
                    static_cast<std::size_t>(texture_width) *
                    static_cast<std::size_t>(texture_height) * 4u
                );

                if (previous_pack_buffer != 0)
                    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);

                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glPixelStorei(GL_PACK_ROW_LENGTH, 0);
                glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
                glPixelStorei(GL_PACK_SKIP_ROWS, 0);

                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                read_error_after = glGetError();
                readback_ok = (read_error_after == GL_NO_ERROR);

                if (readback_ok) {
                    for (std::size_t i = 0; i < pixels.size(); i += 4) {
                        bool rgb_zero = true;
                        for (std::size_t c = 0; c < 4; ++c) {
                            channel_min[c] = std::min(channel_min[c], pixels[i + c]);
                            channel_max[c] = std::max(channel_max[c], pixels[i + c]);
                            if (c < 3 && pixels[i + c] != 0)
                                rgb_zero = false;
                        }
                        if (rgb_zero)
                            ++black_pixels;
                        else
                            ++nonblack_pixels;
                        if (pixels[i + 3] == 0)
                            ++alpha_zero_pixels;
                        else
                            ++alpha_nonzero_pixels;
                    }

                    const std::size_t center =
                        (static_cast<std::size_t>(texture_height / 2) * texture_width
                            + texture_width / 2) * 4u;
                    const std::size_t quarter =
                        (static_cast<std::size_t>(texture_height / 4) * texture_width
                            + texture_width / 4) * 4u;
                    for (std::size_t c = 0; c < 4; ++c) {
                        sample_center[c] = pixels[center + c];
                        sample_quarter[c] = pixels[quarter + c];
                    }
                }
            }

            glPixelStorei(GL_PACK_ALIGNMENT, previous_pack_alignment);
            glPixelStorei(GL_PACK_ROW_LENGTH, previous_pack_row_length);
            glPixelStorei(GL_PACK_SKIP_PIXELS, previous_pack_skip_pixels);
            glPixelStorei(GL_PACK_SKIP_ROWS, previous_pack_skip_rows);

            if (previous_pack_buffer != 0)
                glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(previous_pack_buffer));

            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous_texture));

            LOG_WARN(
                "COLOR SURFACE READBACK PROBE: texture={} active_texture=0x{:X} "
                "size={}x{} internal_format=0x{:X} expected_size={}x{} "
                "black_rgb={} nonblack_rgb={} alpha_zero={} alpha_nonzero={} "
                "min=[{},{},{},{}] max=[{},{},{},{}] "
                "center=[{},{},{},{}] quarter=[{},{},{},{}] "
                "readback_ok={} error_before=0x{:04X} error_after=0x{:04X}",
                texture,
                static_cast<unsigned>(previous_active_texture),
                texture_width,
                texture_height,
                static_cast<unsigned>(texture_internal_format),
                context.render_target->width,
                context.render_target->height,
                black_pixels,
                nonblack_pixels,
                alpha_zero_pixels,
                alpha_nonzero_pixels,
                channel_min[0], channel_min[1], channel_min[2], channel_min[3],
                channel_max[0], channel_max[1], channel_max[2], channel_max[3],
                sample_center[0], sample_center[1], sample_center[2], sample_center[3],
                sample_quarter[0], sample_quarter[1], sample_quarter[2], sample_quarter[3],
                readback_ok,
                static_cast<unsigned>(read_error_before),
                static_cast<unsigned>(read_error_after)
            );
        }
    }

    // One-shot diagnostic: inspect the mask attachment after the first mask-update draw.
    if (context.record.is_maskupdate) {
        static bool mask_probe_done = false;
        if (!mask_probe_done) {
            mask_probe_done = true;

            GLint draw_fbo = 0;
            GLint read_fbo = 0;
            GLint color_mask[4] = {};
            GLint scissor_box[4] = {};
            GLint viewport[4] = {};
            GLint previous_pack_alignment = 4;
            GLint previous_pack_buffer = 0;
            GLint draw_buffer0 = 0;
            GLint cull_face_mode = 0;
            GLint front_face_mode = 0;
            GLint polygon_mode[2] = {};
            GLint cull_enabled = 0;
            GLint rasterizer_discard_enabled = 0;
            GLint current_program = 0;
            GLint program_linked = GL_FALSE;

            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
            glGetIntegerv(GL_COLOR_WRITEMASK, color_mask);
            glGetIntegerv(GL_SCISSOR_BOX, scissor_box);
            glGetIntegerv(GL_VIEWPORT, viewport);
            glGetIntegerv(GL_PACK_ALIGNMENT, &previous_pack_alignment);
            glGetIntegerv(GL_DRAW_BUFFER0, &draw_buffer0);
            glGetIntegerv(GL_CULL_FACE_MODE, &cull_face_mode);
            glGetIntegerv(GL_FRONT_FACE, &front_face_mode);
            glGetIntegerv(GL_POLYGON_MODE, polygon_mode);
            cull_enabled = glIsEnabled(GL_CULL_FACE) ? 1 : 0;
            rasterizer_discard_enabled =
                glIsEnabled(GL_RASTERIZER_DISCARD) ? 1 : 0;
            glGetIntegerv(GL_CURRENT_PROGRAM, &current_program);
            if (current_program > 0)
                glGetProgramiv(
                    static_cast<GLuint>(current_program),
                    GL_LINK_STATUS,
                    &program_linked
                );
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous_pack_buffer);

            const GLenum fbo_status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
            const GLint blend_enabled = glIsEnabled(GL_BLEND) ? 1 : 0;
            const GLint scissor_enabled = glIsEnabled(GL_SCISSOR_TEST) ? 1 : 0;

            const GLint mask_width = static_cast<GLint>(context.render_target->width);
            const GLint mask_height = static_cast<GLint>(context.render_target->height);
            const GLuint mask_texture = static_cast<GLuint>(context.render_target->masktexture[0]);

            std::size_t zero_pixels = 0;
            std::size_t white_pixels = 0;
            std::size_t other_pixels = 0;
            bool readback_ok = false;

            const GLenum gl_error_before_read = glGetError();
            GLenum gl_error_after_read = gl_error_before_read;

            if (draw_fbo != 0 &&
                mask_width > 0 &&
                mask_height > 0 &&
                fbo_status == GL_FRAMEBUFFER_COMPLETE) {

                std::vector<GLubyte> pixels(
                    static_cast<std::size_t>(mask_width) *
                    static_cast<std::size_t>(mask_height) * 4u
                );

                if (read_fbo != draw_fbo) {
                    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(draw_fbo));
                }

                if (previous_pack_buffer != 0) {
                    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
                }

                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(
                    0, 0, mask_width, mask_height,
                    GL_RGBA, GL_UNSIGNED_BYTE, pixels.data()
                );

                gl_error_after_read = glGetError();

                glPixelStorei(GL_PACK_ALIGNMENT, previous_pack_alignment);

                if (previous_pack_buffer != 0) {
                    glBindBuffer(
                        GL_PIXEL_PACK_BUFFER,
                        static_cast<GLuint>(previous_pack_buffer)
                    );
                }

                if (read_fbo != draw_fbo) {
                    glBindFramebuffer(
                        GL_READ_FRAMEBUFFER,
                        static_cast<GLuint>(read_fbo)
                    );
                }

                readback_ok = (gl_error_after_read == GL_NO_ERROR);

                for (std::size_t offset = 0; offset < pixels.size(); offset += 4) {
                    bool all_zero = true;
                    bool all_white = true;

                    for (std::size_t channel = 0; channel < 4; ++channel) {
                        all_zero &= pixels[offset + channel] == 0;
                        all_white &= pixels[offset + channel] == 255;
                    }

                    if (all_zero) {
                        ++zero_pixels;
                    } else if (all_white) {
                        ++white_pixels;
                    } else {
                        ++other_pixels;
                    }
                }
            }

            // Inspect the actual program and fragment render-info UBO.
            const GLenum ubo_error_before = glGetError();

            GLuint fragment_block_index = GL_INVALID_INDEX;
            GLint fragment_block_size = -1;
            GLint fragment_block_binding = -1;

            if (current_program > 0) {
                fragment_block_index = glGetUniformBlockIndex(
                    static_cast<GLuint>(current_program),
                    "GxmRenderFragBufferBlock"
                );

                if (fragment_block_index != GL_INVALID_INDEX) {
                    glGetActiveUniformBlockiv(
                        static_cast<GLuint>(current_program),
                        fragment_block_index,
                        GL_UNIFORM_BLOCK_DATA_SIZE,
                        &fragment_block_size
                    );
                    glGetActiveUniformBlockiv(
                        static_cast<GLuint>(current_program),
                        fragment_block_index,
                        GL_UNIFORM_BLOCK_BINDING,
                        &fragment_block_binding
                    );
                }
            }

            GLint ubo_buffer = 0;
            GLint64 ubo_start = 0;
            GLint64 ubo_range_size = 0;
            GLint ubo_mapped = -1;
            GLint generic_ubo_binding = 0;
            float frag_ubo_values[6] = {};
            bool ubo_read_ok = false;
            GLenum ubo_read_error = GL_NO_ERROR;

            glGetIntegeri_v(
                GL_UNIFORM_BUFFER_BINDING,
                gxm::UBO_FRAGMENT_RENDER_INFO_BINDING,
                &ubo_buffer
            );
            glGetInteger64i_v(
                GL_UNIFORM_BUFFER_START,
                gxm::UBO_FRAGMENT_RENDER_INFO_BINDING,
                &ubo_start
            );
            glGetInteger64i_v(
                GL_UNIFORM_BUFFER_SIZE,
                gxm::UBO_FRAGMENT_RENDER_INFO_BINDING,
                &ubo_range_size
            );

            if (ubo_buffer != 0 &&
                ubo_range_size >= static_cast<GLint64>(sizeof(frag_ubo_values))) {

                glGetIntegerv(
                    GL_UNIFORM_BUFFER_BINDING,
                    &generic_ubo_binding
                );
                glBindBuffer(
                    GL_UNIFORM_BUFFER,
                    static_cast<GLuint>(ubo_buffer)
                );
                glGetBufferParameteriv(
                    GL_UNIFORM_BUFFER,
                    GL_BUFFER_MAPPED,
                    &ubo_mapped
                );

                if (!ubo_mapped) {
                    glGetBufferSubData(
                        GL_UNIFORM_BUFFER,
                        static_cast<GLintptr>(ubo_start),
                        sizeof(frag_ubo_values),
                        frag_ubo_values
                    );
                    ubo_read_error = glGetError();
                    ubo_read_ok = (ubo_read_error == GL_NO_ERROR);
                }

                glBindBuffer(
                    GL_UNIFORM_BUFFER,
                    static_cast<GLuint>(generic_ubo_binding)
                );
            }

            const GLenum ubo_error_after = glGetError();

            // Read the active vertex uniform block and its indexed UBO range.
            const GLenum vertex_ubo_error_before = glGetError();

            const GLuint vertex_block_index = glGetUniformBlockIndex(
                current_program,
                "GxmRenderVertBufferBlock"
            );

            GLint vertex_block_size = 0;
            GLint vertex_block_binding = -1;

            if (vertex_block_index != GL_INVALID_INDEX) {
                glGetActiveUniformBlockiv(
                    current_program,
                    vertex_block_index,
                    GL_UNIFORM_BLOCK_DATA_SIZE,
                    &vertex_block_size
                );
                glGetActiveUniformBlockiv(
                    current_program,
                    vertex_block_index,
                    GL_UNIFORM_BLOCK_BINDING,
                    &vertex_block_binding
                );
            }

            const GLuint vertex_ubo_binding =
                vertex_block_binding >= 0
                    ? static_cast<GLuint>(vertex_block_binding)
                    : gxm::UBO_VERTEX_RENDER_INFO_BINDING;

            GLint vertex_ubo_buffer = 0;
            GLint64 vertex_ubo_start = 0;
            GLint64 vertex_ubo_range_size = 0;

            glGetIntegeri_v(
                GL_UNIFORM_BUFFER_BINDING,
                vertex_ubo_binding,
                &vertex_ubo_buffer
            );
            glGetInteger64i_v(
                GL_UNIFORM_BUFFER_START,
                vertex_ubo_binding,
                &vertex_ubo_start
            );
            glGetInteger64i_v(
                GL_UNIFORM_BUFFER_SIZE,
                vertex_ubo_binding,
                &vertex_ubo_range_size
            );

            const GLenum vertex_ubo_error_after = glGetError();

            LOG_WARN(
                "MASK PROBE vertex UBO: block_index=0x{:08X} block_size={} "
                "block_binding={} ubo_buffer={} offset={} range={} sizeof={} "
                "errors=0x{:04X}/0x{:04X}",
                static_cast<unsigned>(vertex_block_index),
                vertex_block_size,
                vertex_block_binding,
                vertex_ubo_buffer,
                vertex_ubo_start,
                vertex_ubo_range_size,
                sizeof(shader::RenderVertUniformBlock),
                static_cast<unsigned>(vertex_ubo_error_before),
                static_cast<unsigned>(vertex_ubo_error_after)
            );

            LOG_WARN(
                "MASK PROBE vertex CPU values: viewport_flip=[{:.6f},{:.6f},{:.6f},{:.6f}] "
                "viewport_flag={:.6f} screen_width={:.1f} screen_height={:.1f} "
                "z_offset={:.6f} z_scale={:.6f}",
                vert_ublock.viewport_flip[0],
                vert_ublock.viewport_flip[1],
                vert_ublock.viewport_flip[2],
                vert_ublock.viewport_flip[3],
                vert_ublock.viewport_flag,
                vert_ublock.screen_width,
                vert_ublock.screen_height,
                vert_ublock.z_offset,
                vert_ublock.z_scale
            );

            LOG_WARN(
                "MASK PROBE fragment CPU values: sizeof={} "
                "back_disabled={:.6f} front_disabled={:.6f} "
                "writing_mask={:.6f} use_raw_image={:.6f} "
                "res_multiplier={:.6f} is_srgb={:.6f}",
                sizeof(shader::RenderFragUniformBlock),
                frag_ublock.back_disabled,
                frag_ublock.front_disabled,
                frag_ublock.writing_mask,
                frag_ublock.use_raw_image,
                frag_ublock.res_multiplier,
                frag_ublock.is_srgb
            );


            LOG_WARN(
                "MASK PROBE GL state: program={} linked={} draw_buffer0=0x{:04X} "
                "cull={} cull_face=0x{:04X} front_face=0x{:04X} "
                "polygon_mode=[0x{:04X},0x{:04X}] rasterizer_discard={}",
                current_program,
                program_linked,
                static_cast<unsigned>(draw_buffer0),
                cull_enabled,
                static_cast<unsigned>(cull_face_mode),
                static_cast<unsigned>(front_face_mode),
                static_cast<unsigned>(polygon_mode[0]),
                static_cast<unsigned>(polygon_mode[1]),
                rasterizer_discard_enabled
            );

            LOG_WARN(
                "MASK PROBE fragment UBO: block_index=0x{:08X} block_size={} "
                "block_binding={} ubo_buffer={} offset={} range={} mapped={} "
                "read_ok={} values=[{:.6f},{:.6f},{:.6f},{:.6f},{:.6f},{:.6f}] "
                "read_error=0x{:04X} errors=0x{:04X}/0x{:04X}",
                static_cast<unsigned>(fragment_block_index),
                fragment_block_size,
                fragment_block_binding,
                ubo_buffer,
                ubo_start,
                ubo_range_size,
                ubo_mapped,
                ubo_read_ok ? 1 : 0,
                frag_ubo_values[0],
                frag_ubo_values[1],
                frag_ubo_values[2],
                frag_ubo_values[3],
                frag_ubo_values[4],
                frag_ubo_values[5],
                static_cast<unsigned>(ubo_read_error),
                static_cast<unsigned>(ubo_error_before),
                static_cast<unsigned>(ubo_error_after)
            );

            LOG_WARN(
                "MASK PROBE first update draw: fbo={} status=0x{:04X} texture={} "
                "size={}x{} indices={} instances={} background_mask={} writing_mask={} "
                "color_mask={}{}{}{} blend={} scissor={} "
                "scissor_box=[{},{},{},{}] viewport=[{},{},{},{}] "
                "pixels: zero={} white={} other={} readback_ok={} "
                "gl_error_before=0x{:04X} gl_error_after=0x{:04X}",
                draw_fbo,
                static_cast<unsigned>(fbo_status),
                mask_texture,
                mask_width,
                mask_height,
                count,
                instance_count,
                static_cast<uint32_t>(context.record.depth_stencil_surface.mask),
                context.record.writing_mask,
                color_mask[0], color_mask[1], color_mask[2], color_mask[3],
                blend_enabled,
                scissor_enabled,
                scissor_box[0], scissor_box[1], scissor_box[2], scissor_box[3],
                viewport[0], viewport[1], viewport[2], viewport[3],
                zero_pixels, white_pixels, other_pixels,
                readback_ok ? 1 : 0,
                static_cast<unsigned>(gl_error_before_read),
                static_cast<unsigned>(gl_error_after_read)
            );
        }
    }

    restore_state();

    context.last_draw_vertex_program_hash = context.record.vertex_program.get(mem)->renderer_data->hash;
    context.last_draw_fragment_program_hash = context.record.fragment_program.get(mem)->renderer_data->hash;

    context.vertex_stream_ring_buffer.draw_call_done();
    context.index_stream_ring_buffer.draw_call_done();
    context.vertex_uniform_stream_ring_buffer.draw_call_done();
    context.fragment_uniform_stream_ring_buffer.draw_call_done();
    context.vertex_info_uniform_buffer.draw_call_done();
    context.fragment_info_uniform_buffer.draw_call_done();

    clear_previous_uniform_storage(context);
}
} // namespace renderer::gl
