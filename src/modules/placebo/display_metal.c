/*
 * display_metal.c -- render an mlt_image_vulkan into a device-local scRGB image
 * Copyright (C) 2026 Meltytech, LLC
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "display_metal.h"

#include <libplacebo/config.h>

/* The Metal window samples this picture after a copy into a CVPixelBuffer.
   The external-memory export stays the path for a second VkDevice. scRGB
   needs libplacebo API 362, the same requirement as that export. */
#if !defined(__APPLE__) || !defined(PL_HAVE_VULKAN) || PL_API_VER < 362

const mlt_vulkan_display_api *placebo_metal_display_api(void)
{
    return NULL;
}

void placebo_metal_display_close(pl_gpu gpu)
{
    (void) gpu;
}

#else

#include "color_space.h"
#include "gpu_context.h"
#include "tex_pool.h"
#include "vulkan_frame.h"

#include <framework/mlt_log.h>

#include <libplacebo/renderer.h>
#include <libplacebo/tone_mapping.h>
#include <libplacebo/vulkan.h>

#include <string.h>

static pl_tex s_tex;
static mlt_vulkan_image s_image;
static int s_width;
static int s_height;
static int s_held;
static int s_logged_fail;

static int visible_size(const mlt_vulkan_image *image, int *width, int *height)
{
    int w = image->width - image->crop_left - image->crop_right;
    int h = image->height - image->crop_top - image->crop_bottom;

    if (image->rotation == 90 || image->rotation == 270) {
        int tmp = w;
        w = h;
        h = tmp;
    }
    if (w < 1 || h < 1)
        return 1;
    *width = w;
    *height = h;
    return 0;
}

static int release_display(pl_gpu gpu)
{
    VkSemaphore sem;

    if (!s_held || !s_tex)
        return 0;
    sem = (VkSemaphore) (uintptr_t) s_image.planes[0].semaphore;
    pl_vulkan_release_ex(gpu,
                         pl_vulkan_release_params(.tex = s_tex,
                                                  .layout = (VkImageLayout) s_image.planes[0].layout,
                                                  .qf = VK_QUEUE_FAMILY_IGNORED,
                                                  .semaphore = {
                                                      .sem = sem,
                                                      .value = s_image.planes[0].sem_value,
                                                  }, ));
    s_held = 0;
    return 0;
}

static int ensure_tex(pl_gpu gpu, int width, int height)
{
    pl_fmt fmt;

    if (s_tex && s_width == width && s_height == height)
        return 0;
    if (release_display(gpu))
        return 1;
    placebo_tex_recycle(gpu, &s_tex);
    s_width = 0;
    s_height = 0;
    fmt = placebo_linear_format(gpu);
    if (!fmt)
        return 1;
    s_tex = placebo_tex_acquire(gpu,
                                pl_tex_params(.w = width,
                                              .h = height,
                                              .format = fmt,
                                              .sampleable = true,
                                              .renderable = true,
                                              .blit_src = true, ));
    if (!s_tex)
        return 1;
    s_width = width;
    s_height = height;
    return 0;
}

static int hold_display(pl_gpu gpu)
{
    VkSemaphore sem = VK_NULL_HANDLE;
    uint64_t sem_value = 0;
    VkImageLayout layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkFormat vk_format = VK_FORMAT_UNDEFINED;
    VkImageUsageFlags usage = 0;
    VkImage vk_image;
    int ok;

    sem = placebo_tex_semaphore(gpu, s_tex, &sem_value);
    if (!sem)
        return 1;
    /* out_layout makes libplacebo ignore layout, so the copy would see
       SHADER_READ_ONLY and refuse the picture. */
    ok = pl_vulkan_hold_ex(gpu,
                           pl_vulkan_hold_params(.tex = s_tex,
                                                 .layout = layout,
                                                 .qf = VK_QUEUE_FAMILY_IGNORED,
                                                 .semaphore = {
                                                     .sem = sem,
                                                     .value = sem_value + 1,
                                                 }, ));
    if (!ok) {
        layout = VK_IMAGE_LAYOUT_GENERAL;
        ok = pl_vulkan_hold_ex(gpu,
                               pl_vulkan_hold_params(.tex = s_tex,
                                                     .layout = layout,
                                                     .qf = VK_QUEUE_FAMILY_IGNORED,
                                                     .semaphore = {
                                                         .sem = sem,
                                                         .value = sem_value + 1,
                                                     }, ));
    }
    if (!ok)
        return 1;
    vk_image = pl_vulkan_unwrap(gpu, s_tex, &vk_format, &usage);
    placebo_tex_set_semaphore_value(s_tex, sem_value + 1);

    memset(&s_image, 0, sizeof(s_image));
    s_image.width = s_width;
    s_image.height = s_height;
    s_image.nb_planes = 1;
    s_image.usage = (uint32_t) usage;
    s_image.rgb = 1;
    s_image.full_range = 1;
    s_image.alpha = 1;
    s_image.bit_depth = 16;
    s_image.colorspace = mlt_colorspace_bt709;
    s_image.color_trc = mlt_color_trc_linear;
    s_image.color_primaries = mlt_color_pri_bt709;
    s_image.planes[0].image = (uint64_t) (uintptr_t) vk_image;
    s_image.planes[0].format = (int) vk_format;
    s_image.planes[0].width = s_width;
    s_image.planes[0].height = s_height;
    s_image.planes[0].layout = (int) layout;
    s_image.planes[0].semaphore = (uint64_t) (uintptr_t) sem;
    s_image.planes[0].sem_value = sem_value + 1;
    s_image.planes[0].components = 4;
    s_image.planes[0].component_mapping[0] = 0;
    s_image.planes[0].component_mapping[1] = 1;
    s_image.planes[0].component_mapping[2] = 2;
    s_image.planes[0].component_mapping[3] = 3;
    s_image.module_data = (void *) s_tex;
    s_held = 1;
    if (!vk_image || (usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0) {
        release_display(gpu);
        return 1;
    }
    return 0;
}

static int render_display(mlt_vulkan_image *image,
                          const mlt_vulkan_export_params *params,
                          mlt_vulkan_image **display)
{
    mlt_vulkan_export_params wanted = {0};
    pl_gpu gpu;
    pl_renderer renderer;
    struct pl_frame src;
    struct pl_frame dst;
    struct pl_color_space dst_color = {0};
    struct pl_color_map_params color_map;
    struct pl_render_params render_params;
    int width = 0;
    int height = 0;
    int err = 1;

    if (display)
        *display = NULL;
    if (!image || !params || !display || image->nb_planes < 1 || params->size < (int) sizeof(int))
        return 1;
    memcpy(&wanted, params, params->size < (int) sizeof(wanted) ? params->size : sizeof(wanted));
    if (visible_size(image, &width, &height))
        return 1;

    placebo_render_lock();
    gpu = placebo_gpu_peek();
    if (!gpu || !pl_vulkan_get(gpu))
        goto done;
    if (ensure_tex(gpu, width, height) || release_display(gpu))
        goto done;

    renderer = placebo_renderer_get();
    if (!renderer)
        goto done;
    memset(&src, 0, sizeof(src));
    if (!placebo_map_vulkan_image(gpu, (const uint8_t *) image, &src))
        goto done;
    if (wanted.max_content_nits > 0)
        src.color.hdr.max_luma = (float) wanted.max_content_nits;

    dst_color.primaries = PL_COLOR_PRIM_BT_709;
    dst_color.transfer = PL_COLOR_TRC_SCRGB;
    dst_color.hdr.max_luma = wanted.max_display_nits > 0 ? (float) wanted.max_display_nits : 1000.f;
    dst_color.hdr.min_luma = 0.005f;
    dst = placebo_rgba_frame(s_tex, &dst_color);
    dst.repr.levels = PL_COLOR_LEVELS_FULL;
    dst.repr.alpha = PL_ALPHA_UNKNOWN;
    dst.crop.x0 = 0.f;
    dst.crop.y0 = 0.f;
    dst.crop.x1 = (float) width;
    dst.crop.y1 = (float) height;

    color_map = pl_color_map_default_params;
    if (!wanted.tone_mapping)
        color_map.tone_mapping_function = &pl_tone_map_clip;
    render_params = pl_render_default_params;
    render_params.color_map_params = &color_map;
    if (!pl_render_image(renderer, &src, &dst, &render_params)) {
        placebo_unmap_vulkan_image(gpu, &src);
        goto done;
    }
    placebo_unmap_vulkan_image(gpu, &src);
    if (hold_display(gpu))
        goto done;
    *display = &s_image;
    err = 0;
    s_logged_fail = 0;

done:
    if (err && !s_logged_fail) {
        s_logged_fail = 1;
        mlt_log_warning(NULL, "[placebo] Metal display render failed\n");
    }
    placebo_render_unlock();
    return err;
}

static const mlt_vulkan_display_api s_api = {
    .size = sizeof(mlt_vulkan_display_api),
    .render = render_display,
};

const mlt_vulkan_display_api *placebo_metal_display_api(void)
{
    return &s_api;
}

void placebo_metal_display_close(pl_gpu gpu)
{
    if (s_held && gpu && s_tex)
        release_display(gpu);
    s_held = 0;
    if (gpu && s_tex)
        placebo_tex_recycle(gpu, &s_tex);
    s_tex = NULL;
    s_width = 0;
    s_height = 0;
    memset(&s_image, 0, sizeof(s_image));
}

#endif
