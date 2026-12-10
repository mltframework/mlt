/*
 * sdl_display.c -- SDL2 Vulkan window, swapchain, and frame presentation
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

#include "sdl_display.h"

#include "color_space.h"
#include "gpu_context.h"
#include "gpu_frame.h"
#include "vulkan_frame.h"

#include <SDL_vulkan.h>

#include <libplacebo/renderer.h>
#include <libplacebo/utils/upload.h>

#include <stdlib.h>
#include <string.h>

typedef struct
{
    placebo_sdl_display *display;
    mlt_service service;
} surface_ctx;

static void destroy_surface(placebo_sdl_display *d)
{
    pl_gpu gpu;
    pl_vulkan vk;
    PFN_vkDestroySurfaceKHR destroy_surface_fn = NULL;

    if (!d->surface)
        return;
    gpu = placebo_gpu_peek();
    vk = gpu ? pl_vulkan_get(gpu) : NULL;
    if (vk && vk->get_proc_addr)
        destroy_surface_fn = (PFN_vkDestroySurfaceKHR) vk->get_proc_addr(vk->instance,
                                                                         "vkDestroySurfaceKHR");
    if (destroy_surface_fn)
        destroy_surface_fn(vk->instance, d->surface, NULL);
    d->surface = VK_NULL_HANDLE;
}

void placebo_sdl_display_destroy(placebo_sdl_display *d)
{
    if (d->upload_tex) {
        pl_gpu gpu = placebo_gpu_peek();
        placebo_render_lock();
        if (gpu)
            pl_tex_destroy(gpu, &d->upload_tex);
        placebo_render_unlock();
        d->upload_tex = NULL;
    }
    if (d->swapchain)
        pl_swapchain_destroy(&d->swapchain);
    destroy_surface(d);
    if (d->window) {
        SDL_DestroyWindow(d->window);
        d->window = NULL;
    }
}

static int create_window(placebo_sdl_display *d, mlt_service service, int fallback_w, int fallback_h)
{
    int width = d->window_width > 0 ? d->window_width : fallback_w;
    int height = d->window_height > 0 ? d->window_height : fallback_h;

    if (d->window)
        return 0;
    if (width < 1)
        width = 640;
    if (height < 1)
        height = 360;
    if (!SDL_WasInit(SDL_INIT_VIDEO)) {
        if (SDL_Init(SDL_INIT_VIDEO) < 0) {
            mlt_log_error(service, "Failed to initialize SDL: %s\n", SDL_GetError());
            return 1;
        }
    }
    d->window = SDL_CreateWindow("MLT",
                                 SDL_WINDOWPOS_UNDEFINED,
                                 SDL_WINDOWPOS_UNDEFINED,
                                 width,
                                 height,
                                 SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN);
    if (!d->window) {
        mlt_log_error(service, "Failed to create SDL Vulkan window: %s\n", SDL_GetError());
        return 1;
    }
    d->window_width = width;
    d->window_height = height;
    return 0;
}

static uint64_t make_surface(void *instance, void *opaque)
{
    surface_ctx *ctx = opaque;
    VkSurfaceKHR surface = VK_NULL_HANDLE;

    if (!SDL_Vulkan_CreateSurface(ctx->display->window, (VkInstance) instance, &surface)) {
        mlt_log_error(ctx->service, "SDL_Vulkan_CreateSurface failed: %s\n", SDL_GetError());
        return 0;
    }
    ctx->display->surface = surface;
    return (uint64_t) surface;
}

static int ensure_surface(placebo_sdl_display *d, mlt_service service)
{
    pl_gpu gpu;
    pl_vulkan vk;

    if (d->surface)
        return 0;
    gpu = placebo_gpu_get();
    vk = gpu ? pl_vulkan_get(gpu) : NULL;
    if (!vk || !SDL_Vulkan_CreateSurface(d->window, vk->instance, &d->surface)) {
        mlt_log_error(service, "SDL_Vulkan_CreateSurface failed: %s\n", SDL_GetError());
        return 1;
    }
    return 0;
}

int placebo_sdl_display_init(placebo_sdl_display *d, mlt_service service, int width, int height)
{
    unsigned count = 0;
    const char **extensions = NULL;
    surface_ctx ctx = {.display = d, .service = service};
    int error;

    if (create_window(d, service, width, height))
        return 1;
    if (!SDL_Vulkan_GetInstanceExtensions(d->window, &count, NULL) || count < 1) {
        mlt_log_error(service, "SDL_Vulkan_GetInstanceExtensions failed: %s\n", SDL_GetError());
        return 1;
    }
    extensions = calloc(count, sizeof(*extensions));
    if (!extensions)
        return 1;
    if (!SDL_Vulkan_GetInstanceExtensions(d->window, &count, extensions)) {
        free(extensions);
        return 1;
    }
    error = placebo_vulkan_init_display(extensions, (int) count, make_surface, &ctx);
    free(extensions);
    if (error) {
        /* init_display destroys the surface it created when device setup fails. */
        d->surface = VK_NULL_HANDLE;
        return 1;
    }
    return ensure_surface(d, service);
}

static int create_swapchain(placebo_sdl_display *d, mlt_service service)
{
    pl_gpu gpu = placebo_gpu_get();
    pl_vulkan vk = gpu ? pl_vulkan_get(gpu) : NULL;

    if (!vk || !d->surface)
        return 1;
    if (d->swapchain)
        return 0;
    /* Mailbox keeps a tear-free image without waiting for vblank. The
       playtime clock in the video thread is the pacing, same as the sdl2
       consumer, which does not set SDL_RENDERER_PRESENTVSYNC. FIFO acquire
       waits inside pl_swapchain_start_frame while placebo_render_lock is
       held, so the real_time=1 read-ahead misses the frame and starts
       dropping. Unsupported mailbox falls back to FIFO inside libplacebo. */
    d->swapchain = pl_vulkan_create_swapchain(vk,
                                              pl_vulkan_swapchain_params(
                                                      .surface = d->surface,
                                                      .present_mode = VK_PRESENT_MODE_MAILBOX_KHR,
                                                      .swapchain_depth = 3, ));
    if (!d->swapchain) {
        mlt_log_error(service, "Failed to create Vulkan swapchain\n");
        return 1;
    }
    mlt_log_info(service, "Vulkan swapchain ready\n");
    return 0;
}

int placebo_sdl_display_start(
    placebo_sdl_display *d, mlt_service service, mlt_properties props, int win_w, int win_h)
{
    int created = d->window == NULL;

    d->window_width = win_w;
    d->window_height = win_h;
    if (create_window(d, service, win_w, win_h))
        return 1;
    if (created && mlt_properties_get_int(props, "fullscreen"))
        SDL_SetWindowFullscreen(d->window, SDL_WINDOW_FULLSCREEN_DESKTOP);
    if (ensure_surface(d, service))
        return 1;
    SDL_SetWindowSize(d->window, d->window_width, d->window_height);
    if (mlt_properties_get_int(props, "fullscreen"))
        SDL_SetWindowFullscreen(d->window, SDL_WINDOW_FULLSCREEN_DESKTOP);
    SDL_ShowWindow(d->window);
    SDL_PumpEvents();
    if (!d->swapchain && create_swapchain(d, service))
        return 1;
    return 0;
}

static void letterbox(placebo_sdl_display *d,
                      mlt_properties props,
                      mlt_frame frame,
                      int img_w,
                      int img_h,
                      int dst_w,
                      int dst_h)
{
    double this_aspect = dst_h > 0 ? (double) dst_w / dst_h : 1.0;
    double display_ratio = mlt_properties_get_double(props, "display_ratio");
    double frame_aspect = img_h > 0 ? mlt_frame_get_aspect_ratio(frame) * img_w / img_h
                                    : this_aspect;
    const char *rescale = mlt_properties_get(props, "rescale");

    if (rescale && !strcmp(rescale, "none")) {
        d->rect_w = frame_aspect / this_aspect * dst_w;
        d->rect_h = dst_h;
        if (d->rect_w > dst_w) {
            d->rect_w = dst_w;
            d->rect_h = this_aspect / frame_aspect * dst_h;
        }
    } else if ((int) (this_aspect * 1000) == (int) (display_ratio * 1000)) {
        d->rect_w = dst_w;
        d->rect_h = dst_h;
    } else if (dst_h * display_ratio > dst_w) {
        d->rect_w = dst_w;
        d->rect_h = display_ratio > 0 ? dst_w / display_ratio : dst_h;
    } else {
        d->rect_w = dst_h * display_ratio;
        d->rect_h = dst_h;
    }
    if (d->rect_w < 1)
        d->rect_w = 1;
    if (d->rect_h < 1)
        d->rect_h = 1;
    d->rect_x = (dst_w - d->rect_w) / 2;
    d->rect_y = (dst_h - d->rect_h) / 2;
    d->rect_x -= d->rect_x % 2;
    mlt_properties_set_int(props, "rect_x", d->rect_x);
    mlt_properties_set_int(props, "rect_y", d->rect_y);
    mlt_properties_set_int(props, "rect_w", d->rect_w);
    mlt_properties_set_int(props, "rect_h", d->rect_h);
}

static int upload_rgba(placebo_sdl_display *d,
                       pl_gpu gpu,
                       const uint8_t *rgba,
                       int width,
                       int height,
                       struct pl_frame *src)
{
    struct pl_plane_data data = {
        .type = PL_FMT_UNORM,
        .width = width,
        .height = height,
        .component_size = {8, 8, 8, 8},
        .component_map = {0, 1, 2, 3},
        .pixel_stride = 4,
        .row_stride = (size_t) width * 4,
        .pixels = rgba,
    };

    memset(src, 0, sizeof(*src));
    if (!pl_upload_plane(gpu, &src->planes[0], &d->upload_tex, &data))
        return 1;
    src->num_planes = 1;
    src->repr = pl_color_repr_rgb;
    src->color = pl_color_space_srgb;
    return 0;
}

int placebo_sdl_display_present(placebo_sdl_display *d,
                                mlt_service service,
                                mlt_properties props,
                                mlt_frame frame,
                                uint8_t *image,
                                mlt_image_format format,
                                int width,
                                int height)
{
    pl_gpu gpu = placebo_gpu_get();
    pl_renderer renderer;
    struct pl_swapchain_frame swframe;
    struct pl_frame src;
    struct pl_frame dst;
    struct pl_render_params params;
    int drawable_w = 0;
    int drawable_h = 0;
    int mapped = 0;
    const uint8_t *pixels = image;
    int fbo_h;

    if (!gpu || !d->swapchain || !image || width < 1 || height < 1)
        return 1;
    SDL_Vulkan_GetDrawableSize(d->window, &drawable_w, &drawable_h);
    if (drawable_w < 1 || drawable_h < 1)
        return 0;

    renderer = placebo_renderer_get();
    if (!renderer)
        return 1;

    /* CPU conversion takes placebo_render_lock itself. Do it before this
       function locks. A placebo texture is only a pointer here. Vulkan wrap
       and the swapchain touch the shared pl_gpu, so they stay inside the lock
       where the real_time=1 read-ahead thread also renders. */
    memset(&src, 0, sizeof(src));
    int is_vulkan = format == mlt_image_vulkan;
    int is_tex = placebo_frame_is_tex(frame, format);
    if (!is_vulkan && !is_tex && format != mlt_image_rgba) {
        mlt_image_format wanted = mlt_image_rgba;
        if (mlt_frame_convert_image(frame, &image, &format, wanted))
            return 1;
        pixels = image;
    }

    placebo_render_lock();
    if (!pl_swapchain_resize(d->swapchain, &drawable_w, &drawable_h)) {
        mlt_log_error(service, "swapchain resize failed\n");
        placebo_render_unlock();
        return 1;
    }
    if (is_vulkan || is_tex) {
        struct pl_color_space color = pl_color_space_srgb;
        pl_fmt ignored = NULL;
        if (is_tex)
            placebo_tex_encoding(gpu, frame, &color, &ignored);
        if (!placebo_map_source(gpu, image, is_vulkan, &color, &src, &mapped)) {
            placebo_render_unlock();
            return 1;
        }
    }
    if (!pl_swapchain_start_frame(d->swapchain, &swframe) || !swframe.fbo) {
        placebo_unmap_source(gpu, &src, mapped);
        placebo_render_unlock();
        return 0;
    }

    {
        float black[4] = {0.f, 0.f, 0.f, 1.f};
        pl_tex_clear(gpu, swframe.fbo, black);
    }

    if (!mapped && !src.planes[0].texture) {
        if (upload_rgba(d, gpu, pixels, width, height, &src))
            goto fail;
    }

    letterbox(d, props, frame, width, height, swframe.fbo->params.w, swframe.fbo->params.h);
    dst = placebo_rgba_frame(swframe.fbo, &swframe.color_space);
    dst.repr = swframe.color_repr;
    fbo_h = swframe.fbo->params.h;
    dst.crop.x0 = d->rect_x;
    dst.crop.x1 = d->rect_x + d->rect_w;
    if (swframe.flipped) {
        dst.crop.y0 = fbo_h - (d->rect_y + d->rect_h);
        dst.crop.y1 = fbo_h - d->rect_y;
    } else {
        dst.crop.y0 = d->rect_y;
        dst.crop.y1 = d->rect_y + d->rect_h;
    }

    params = pl_render_default_params;
    if (!pl_render_image(renderer, &src, &dst, &params))
        goto fail;

    placebo_unmap_source(gpu, &src, mapped);
    if (!pl_swapchain_submit_frame(d->swapchain)) {
        placebo_render_unlock();
        return 1;
    }
    placebo_render_unlock();
    pl_swapchain_swap_buffers(d->swapchain);
    return 0;

fail:
    placebo_unmap_source(gpu, &src, mapped);
    /* start_frame holds the swapchain until submit, including on failure. */
    pl_swapchain_submit_frame(d->swapchain);
    placebo_render_unlock();
    return 1;
}
