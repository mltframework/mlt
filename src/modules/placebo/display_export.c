/*
 * display_export.c -- render an mlt_image_vulkan into an exported image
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

#include "display_export.h"

#include <libplacebo/config.h>

/* The exported picture is scRGB, which libplacebo has since API 362. An older
   one has no transfer that keeps both 1.0 at 80 nits and the HDR range, so it
   publishes no export and the display uses its own path. */
#if !defined(PL_HAVE_VULKAN) || PL_API_VER < 362

const mlt_vulkan_export_api *placebo_display_export_api(void)
{
    return NULL;
}

void placebo_display_export_close(void) {}

#else

#include "display_export_vk.h"
#include "gpu_context.h"
#include "vulkan_frame.h"

#include <libplacebo/renderer.h>
#include <libplacebo/shaders/colorspace.h>
#include <libplacebo/tone_mapping.h>
#include <libplacebo/vulkan.h>

#include <pthread.h>
#include <string.h>

/* The placebo VkImage is not the one an importing window samples. Each slot is
   an RGBA16F image on the placebo device, created exclusive to the graphics
   queue and exported. pl_render_image writes linear scRGB into it. hold_ex then
   releases ownership to VK_QUEUE_FAMILY_EXTERNAL and signals one internal
   binary semaphore. A second submit fans that out to each attached side's
   ready semaphore, because hold can signal only one. The next use of the slot
   waits the done semaphores the sides signaled, then release_ex acquires
   the image back. Nothing here waits on the CPU. A slot whose ready has not
   been seen, or whose last submit is still queued, is left alone. */

static struct exp_slot s_slots[MLT_VULKAN_EXPORT_SLOTS];
static pl_gpu s_gpu;
static int s_next;
static int s_have_desc;
static mlt_vulkan_export_desc s_last;

/* What the importers have reported. The importers' threads change it while
   the render thread reads it, so it has a lock of its own and does not wait on
   the render lock, which is held across GPU work. */
static pthread_mutex_t s_sides_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct
{
    int attached;
    int seen[MLT_VULKAN_EXPORT_SLOTS];
} s_sides[MLT_VULKAN_EXPORT_SIDES];

/* The side state and the caller's parameters, taken once per render so that
   every decision in it sees the same picture of the importers. */
struct exp_request
{
    struct
    {
        int attached;
        int seen[MLT_VULKAN_EXPORT_SLOTS];
    } side[MLT_VULKAN_EXPORT_SIDES];
    mlt_vulkan_export_params params;
};

/* What happened when a slot was asked to render. A busy slot is not an error:
   an importer has not finished with it, or its last submit is still queued. */
enum slot_result {
    SLOT_RENDERED,
    SLOT_BUSY,
    SLOT_FAILED,
};

/* A side blocks the slot only while it is still attached and has not submitted
   its wait. A side that detached without looking is not blocked; its ready
   semaphore is consumed on the way back in. */
static int side_blocks(int armed, int attached, int seen, int generation)
{
    if (!armed || seen >= generation)
        return 0;
    return attached;
}

/* Wait every semaphore from the previous publish, then give the image back to
   libplacebo. Seen sides contribute their done semaphore. Abandoned sides
   contribute the ready semaphore nobody else will wait on. */
static int release_held(pl_gpu gpu,
                        pl_vulkan vk,
                        struct exp_slot *slot,
                        const struct exp_request *request)
{
    VkSemaphore wait = VK_NULL_HANDLE;
    VkSemaphore prior[MLT_VULKAN_EXPORT_SIDES];
    int nprior = 0;
    int index;
    int i;

    if (!slot->held)
        return 0;
    index = (int) (slot - s_slots);
    for (i = 0; slot->exported && i < MLT_VULKAN_EXPORT_SIDES; i++) {
        struct exp_side *side = &slot->side[i];
        int seen = request && request->side[i].seen[index] >= slot->generation;

        if (side->armed)
            prior[nprior++] = seen ? side->done.sem : side->ready.sem;
    }
    if (nprior > 1) {
        if (!placebo_export_vk_submit(vk, prior, nprior, &slot->internal_done.sem, 1, VK_NULL_HANDLE))
            return placebo_export_fail(ERR_COMBINE_SEMAPHORES);
        wait = slot->internal_done.sem;
    } else if (nprior == 1) {
        wait = prior[0];
    }
    pl_vulkan_release_ex(gpu,
                         pl_vulkan_release_params(
                                 .tex = slot->tex,
                                 .layout = slot->exported ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                                          : VK_IMAGE_LAYOUT_UNDEFINED,
                                 .qf = slot->exported ? VK_QUEUE_FAMILY_EXTERNAL
                                                      : VK_QUEUE_FAMILY_IGNORED,
                                 .semaphore = {
                                     .sem = wait,
                                     .value = 0,
                                 }, ));
    slot->held = 0;
    slot->exported = 0;
    for (i = 0; i < MLT_VULKAN_EXPORT_SIDES; i++)
        slot->side[i].armed = 0;
    return 0;
}

static int hold_and_signal(pl_gpu gpu,
                           pl_vulkan vk,
                           struct exp_slot *slot,
                           const struct exp_request *request)
{
    VkSemaphore signal_sems[MLT_VULKAN_EXPORT_SIDES] = {0};
    int nsignals = 0;
    int i;

    if (!pl_vulkan_hold_ex(gpu,
                           pl_vulkan_hold_params(.tex = slot->tex,
                                                 .layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                                 .qf = VK_QUEUE_FAMILY_EXTERNAL,
                                                 .semaphore = {
                                                     .sem = slot->internal_ready.sem,
                                                     .value = 0,
                                                 }, )))
        return placebo_export_fail(ERR_HOLD_IMAGE);
    slot->held = 1;
    slot->exported = 1;
    for (i = 0; i < MLT_VULKAN_EXPORT_SIDES; i++) {
        if (request->side[i].attached)
            signal_sems[nsignals++] = slot->side[i].ready.sem;
    }
    if (!nsignals
        || !placebo_export_vk_arm_fence(vk,
                                        slot,
                                        &slot->internal_ready.sem,
                                        1,
                                        signal_sems,
                                        nsignals)) {
        placebo_export_vk_submit(vk, &slot->internal_ready.sem, 1, NULL, 0, VK_NULL_HANDLE);
        return placebo_export_fail(ERR_SIGNAL_READY);
    }
    for (i = 0; i < MLT_VULKAN_EXPORT_SIDES; i++)
        slot->side[i].armed = request->side[i].attached ? 1 : 0;
    return 0;
}

static int slot_pending(const struct exp_slot *slot, const struct exp_request *request)
{
    int index = (int) (slot - s_slots);
    int i;

    if (!placebo_export_vk_fence_done(slot))
        return 1;
    for (i = 0; i < MLT_VULKAN_EXPORT_SIDES; i++) {
        if (side_blocks(slot->side[i].armed,
                        request->side[i].attached,
                        request->side[i].seen[index],
                        slot->generation))
            return 1;
    }
    return 0;
}

static void fill_desc(const struct exp_slot *slot, int index, mlt_vulkan_export_desc *desc)
{
    int i;

    memset(desc, 0, sizeof(*desc));
    desc->size = (int) sizeof(*desc);
    desc->slot = index;
    desc->width = slot->width;
    desc->height = slot->height;
    desc->vk_format = (int) VK_FORMAT_R16G16B16A16_SFLOAT;
    desc->usage = (int) placebo_export_vk_usage();
    desc->generation = slot->generation;
    desc->memory_size = slot->memory_size;
#ifndef _WIN32
    desc->handle_is_fd = 1;
#endif
    desc->memory = placebo_export_vk_handle_pointer(slot->memory_handle);
    for (i = 0; i < MLT_VULKAN_EXPORT_SIDES; i++) {
        desc->side[i].armed = slot->side[i].armed;
        desc->side[i].ready = placebo_export_vk_handle_pointer(slot->side[i].ready.handle);
        desc->side[i].done = placebo_export_vk_handle_pointer(slot->side[i].done.handle);
    }
}

static enum slot_result render_slot(pl_gpu gpu,
                                    pl_vulkan vk,
                                    pl_renderer renderer,
                                    struct exp_slot *slot,
                                    mlt_vulkan_image *image,
                                    const struct exp_request *request,
                                    int width,
                                    int height)
{
    struct pl_frame src;
    struct pl_frame dst;
    struct pl_render_params params;
    struct pl_color_map_params color_map;
    enum slot_result result = SLOT_RENDERED;

    if (slot->tex && (slot->width != width || slot->height != height)) {
        if (release_held(gpu, vk, slot, request))
            return SLOT_FAILED;
        if (!placebo_export_vk_arm_fence(vk, slot, NULL, 0, NULL, 0)) {
            placebo_export_fail(ERR_RESIZE_FENCE);
            return SLOT_FAILED;
        }
        /* The image is still referenced by the queue until the fence signals.
           Leave it in place; the next free pass destroys it. */
        slot->width = 0;
        slot->height = 0;
        return SLOT_BUSY;
    }
    if (slot->tex && slot->width == 0) {
        if (!placebo_export_vk_fence_done(slot))
            return SLOT_BUSY;
        placebo_export_vk_destroy_image(gpu, vk, slot);
    }
    if (!slot->tex && placebo_export_vk_create_image(gpu, vk, slot, width, height))
        return SLOT_FAILED;
    if (release_held(gpu, vk, slot, request))
        return SLOT_FAILED;

    memset(&src, 0, sizeof(src));
    if (!placebo_map_vulkan_image(gpu, (const uint8_t *) image, &src)) {
        placebo_export_fail(ERR_MAP_FRAME);
        return SLOT_FAILED;
    }
    if (request->params.max_content_nits > 0)
        src.color.hdr.max_luma = (float) request->params.max_content_nits;

    struct pl_color_space dst_color = {0};
    dst_color.primaries = PL_COLOR_PRIM_BT_709;
    dst_color.transfer = PL_COLOR_TRC_SCRGB;
    dst_color.hdr.max_luma = request->params.max_display_nits > 0
                                 ? (float) request->params.max_display_nits
                                 : 1000.f;
    dst_color.hdr.min_luma = 0.005f;
    dst = placebo_rgba_frame(slot->tex, &dst_color);
    dst.repr.levels = PL_COLOR_LEVELS_FULL;
    dst.repr.alpha = PL_ALPHA_UNKNOWN;
    dst.crop.x0 = 0.f;
    dst.crop.y0 = 0.f;
    dst.crop.x1 = (float) width;
    dst.crop.y1 = (float) height;

    color_map = pl_color_map_default_params;
    if (!request->params.tone_mapping)
        color_map.tone_mapping_function = &pl_tone_map_clip;
    params = pl_render_default_params;
    params.color_map_params = &color_map;
    if (!pl_render_image(renderer, &src, &dst, &params)) {
        placebo_export_fail(ERR_RENDER_IMAGE);
        result = SLOT_FAILED;
    } else if (hold_and_signal(gpu, vk, slot, request)) {
        result = SLOT_FAILED;
    } else {
        slot->generation += 1;
    }
    placebo_unmap_vulkan_image(gpu, &src);
    return result;
}

static int any_side_attached(const struct exp_request *request)
{
    int i;

    for (i = 0; i < MLT_VULKAN_EXPORT_SIDES; i++) {
        if (request->side[i].attached)
            return 1;
    }
    return 0;
}

static void snapshot_request(const mlt_vulkan_export_params *params, struct exp_request *request)
{
    int i;

    memset(request, 0, sizeof(*request));
    request->params = *params;
    pthread_mutex_lock(&s_sides_mutex);
    for (i = 0; i < MLT_VULKAN_EXPORT_SIDES; i++) {
        request->side[i].attached = s_sides[i].attached;
        memcpy(request->side[i].seen, s_sides[i].seen, sizeof(request->side[i].seen));
    }
    pthread_mutex_unlock(&s_sides_mutex);
}

/* params and desc are this version's whole structs. */
static int render_picture(mlt_vulkan_image *image,
                          const mlt_vulkan_export_params *params,
                          mlt_vulkan_export_desc *desc)
{
    struct exp_request request;
    pl_gpu gpu;
    pl_vulkan vk;
    pl_renderer renderer;
    int width;
    int height;
    int i;
    int pick = -1;

    memset(desc, 0, sizeof(*desc));
    desc->size = (int) sizeof(*desc);
    snapshot_request(params, &request);

    /* RENDER then LOCK, the same order as GPU teardown. */
    placebo_render_lock();
    if (!any_side_attached(&request)) {
        if (s_have_desc)
            *desc = s_last;
        placebo_render_unlock();
        return 0;
    }
    width = image->width - image->crop_left - image->crop_right;
    height = image->height - image->crop_top - image->crop_bottom;
    if (image->rotation == 90 || image->rotation == 270) {
        int tmp = width;
        width = height;
        height = tmp;
    }
    if (width < 1 || height < 1) {
        int err = placebo_export_fail(ERR_NO_VISIBLE_PIXELS);
        placebo_render_unlock();
        return err;
    }
    gpu = placebo_gpu_peek();
    vk = gpu ? pl_vulkan_get(gpu) : NULL;
    if (!gpu || !vk) {
        int err = placebo_export_fail(ERR_DEVICE_NOT_CURRENT);
        placebo_render_unlock();
        return err;
    }
    s_gpu = gpu;
    if (!placebo_export_vk_load_procs(vk)) {
        int err = placebo_export_fail(ERR_PROCS_MISSING);
        placebo_render_unlock();
        return err;
    }
    if (!(gpu->export_caps.sync & placebo_export_vk_handle_type())) {
        int err = placebo_export_fail(ERR_NO_SEMAPHORE_EXPORT);
        placebo_render_unlock();
        return err;
    }
    renderer = placebo_renderer_get();
    if (!renderer) {
        int err = placebo_export_fail(ERR_NO_RENDERER);
        placebo_render_unlock();
        return err;
    }

    for (i = 0; i < MLT_VULKAN_EXPORT_SLOTS; i++) {
        int index = (s_next + i) % MLT_VULKAN_EXPORT_SLOTS;
        struct exp_slot *slot = &s_slots[index];

        if (placebo_export_vk_ensure_sync(gpu, vk, slot)) {
            placebo_render_unlock();
            return 1;
        }
        if (slot->width == 0 && slot->tex && placebo_export_vk_fence_done(slot))
            placebo_export_vk_destroy_image(gpu, vk, slot);
        if (slot_pending(slot, &request))
            continue;
        if (render_slot(gpu, vk, renderer, slot, image, &request, width, height) != SLOT_RENDERED)
            continue;
        fill_desc(slot, index, desc);
        s_last = *desc;
        s_have_desc = 1;
        placebo_export_reset_errors();
        s_next = (index + 1) % MLT_VULKAN_EXPORT_SLOTS;
        pick = index;
        break;
    }
    if (pick < 0 && s_have_desc) {
        *desc = s_last;
        pick = s_last.slot;
    }
    placebo_render_unlock();
    return pick >= 0 ? 0 : 1;
}

/* Fields an older caller's structs do not have read as zero, and the ones its
   desc has no room for are not written. */
static int export_render(mlt_vulkan_image *image,
                         const mlt_vulkan_export_params *params,
                         mlt_vulkan_export_desc *desc)
{
    mlt_vulkan_export_params wanted = {0};
    mlt_vulkan_export_desc made;
    int caller_size;
    int room;
    int result;

    if (!image || !params || !desc || image->nb_planes < 1
        || image->nb_planes > MLT_VULKAN_MAX_PLANES || params->size < (int) sizeof(int)
        || desc->size < (int) sizeof(int))
        return 1;
    memcpy(&wanted, params, params->size < (int) sizeof(wanted) ? params->size : sizeof(wanted));
    wanted.size = (int) sizeof(wanted);
    caller_size = desc->size;
    result = render_picture(image, &wanted, &made);
    room = caller_size < (int) sizeof(made) ? caller_size : (int) sizeof(made);
    if (!result) {
        memcpy(desc, &made, room);
        desc->size = caller_size;
    }
    return result;
}

static void export_attach(int side)
{
    if (side < 0 || side >= MLT_VULKAN_EXPORT_SIDES)
        return;
    pthread_mutex_lock(&s_sides_mutex);
    s_sides[side].attached = 1;
    pthread_mutex_unlock(&s_sides_mutex);
}

static void export_detach(int side)
{
    if (side < 0 || side >= MLT_VULKAN_EXPORT_SIDES)
        return;
    pthread_mutex_lock(&s_sides_mutex);
    s_sides[side].attached = 0;
    pthread_mutex_unlock(&s_sides_mutex);
}

static void export_submitted(int side, int slot, int generation)
{
    if (side < 0 || side >= MLT_VULKAN_EXPORT_SIDES || slot < 0 || slot >= MLT_VULKAN_EXPORT_SLOTS)
        return;
    pthread_mutex_lock(&s_sides_mutex);
    if (generation > s_sides[side].seen[slot])
        s_sides[side].seen[slot] = generation;
    pthread_mutex_unlock(&s_sides_mutex);
}

static int export_seen(int side, int slot)
{
    int generation = 0;

    if (side < 0 || side >= MLT_VULKAN_EXPORT_SIDES || slot < 0 || slot >= MLT_VULKAN_EXPORT_SLOTS)
        return 0;
    pthread_mutex_lock(&s_sides_mutex);
    generation = s_sides[side].seen[slot];
    pthread_mutex_unlock(&s_sides_mutex);
    return generation;
}

static const mlt_vulkan_export_api s_api = {
    .size = sizeof(mlt_vulkan_export_api),
    .render = export_render,
    .attach = export_attach,
    .detach = export_detach,
    .submitted = export_submitted,
    .seen = export_seen,
};

const mlt_vulkan_export_api *placebo_display_export_api(void)
{
    return &s_api;
}

void placebo_display_export_close(void)
{
    pl_vulkan vk;
    int i;

    if (!s_gpu)
        return;
    vk = pl_vulkan_get(s_gpu);
    for (i = 0; i < MLT_VULKAN_EXPORT_SLOTS; i++)
        placebo_export_vk_destroy_slot(s_gpu, vk, &s_slots[i]);
    placebo_export_vk_reset_procs();
    s_gpu = NULL;
    s_next = 0;
    s_have_desc = 0;
    memset(&s_last, 0, sizeof(s_last));
    placebo_export_reset_errors();
    /* Generations start over with the next device, so earlier ones mean nothing. */
    pthread_mutex_lock(&s_sides_mutex);
    for (i = 0; i < MLT_VULKAN_EXPORT_SIDES; i++)
        memset(s_sides[i].seen, 0, sizeof(s_sides[i].seen));
    pthread_mutex_unlock(&s_sides_mutex);
}

#endif /* PL_HAVE_VULKAN && PL_API_VER >= 362 */
