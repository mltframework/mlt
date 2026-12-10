/*
 * sdl_display.h -- SDL2 Vulkan window, swapchain, and frame presentation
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

#ifndef PLACEBO_SDL_DISPLAY_H
#define PLACEBO_SDL_DISPLAY_H

#include <framework/mlt.h>

#include <SDL.h>
#include <libplacebo/vulkan.h>

typedef struct
{
    SDL_Window *window;
    VkSurfaceKHR surface;
    pl_swapchain swapchain;
    pl_tex upload_tex;
    int window_width;
    int window_height;
    int rect_x;
    int rect_y;
    int rect_w;
    int rect_h;
} placebo_sdl_display;

/* Create the hidden Vulkan window, initialize/publish the Vulkan display
   device, and attach a surface. Returns 0 on success. */
int placebo_sdl_display_init(placebo_sdl_display *d, mlt_service service, int width, int height);

/* Show/resize the window and create the swapchain on the start() thread. */
int placebo_sdl_display_start(
    placebo_sdl_display *d, mlt_service service, mlt_properties props, int win_w, int win_h);

/* Destroy upload texture, swapchain, surface, and SDL window. */
void placebo_sdl_display_destroy(placebo_sdl_display *d);

/* Render and present one MLT frame onto the swapchain. */
int placebo_sdl_display_present(placebo_sdl_display *d,
                                mlt_service service,
                                mlt_properties props,
                                mlt_frame frame,
                                uint8_t *image,
                                mlt_image_format format,
                                int width,
                                int height);

#endif /* PLACEBO_SDL_DISPLAY_H */
