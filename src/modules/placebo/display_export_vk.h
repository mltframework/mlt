/*
 * display_export_vk.h -- Vulkan external-memory and semaphore plumbing for display export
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

#ifndef PLACEBO_DISPLAY_EXPORT_VK_H
#define PLACEBO_DISPLAY_EXPORT_VK_H

#include <libplacebo/config.h>

#if defined(PL_HAVE_VULKAN) && PL_API_VER >= 362

#include <framework/mlt_vulkan_export.h>

#include <libplacebo/vulkan.h>

#include <stdint.h>

struct exp_sem
{
    VkSemaphore sem;
    union pl_handle handle;
    int is_export;
};

struct exp_side
{
    struct exp_sem ready;
    struct exp_sem done;
    int armed;
};

struct exp_slot
{
    VkImage image;
    VkDeviceMemory memory;
    union pl_handle memory_handle;
    uint64_t memory_size;
    int has_memory;
    pl_tex tex;
    VkFence fence;
    int width;
    int height;
    int held;
    int exported;
    int generation;
    struct exp_side side[MLT_VULKAN_EXPORT_SIDES];
    struct exp_sem internal_ready;
    struct exp_sem internal_done;
};

/* Every way an export can fail, with the text logged for it. */
#define EXPORT_ERRORS(X) \
    X(NO_VISIBLE_PIXELS, "Vulkan frame has no visible pixels") \
    X(DEVICE_NOT_CURRENT, "Vulkan device is not current") \
    X(PROCS_MISSING, "Vulkan export procedures are missing") \
    X(NO_SEMAPHORE_EXPORT, "this Vulkan device cannot export semaphores") \
    X(NO_RENDERER, "libplacebo renderer is missing") \
    X(CREATE_IMAGE, "vkCreateImage for the exported picture failed") \
    X(NO_MEMORY_TYPE, "no memory type for the exported picture") \
    X(ALLOCATE_MEMORY, "vkAllocateMemory for the exported picture failed") \
    X(BIND_MEMORY, "vkBindImageMemory for the exported picture failed") \
    X(MEMORY_HANDLE_WIN32, "vkGetMemoryWin32HandleKHR failed") \
    X(MEMORY_HANDLE_FD, "vkGetMemoryFdKHR failed") \
    X(WRAP_IMAGE, "pl_vulkan_wrap of the exported picture failed") \
    X(EXPORT_SEMAPHORES, "binary semaphore export failed") \
    X(CREATE_FENCE, "vkCreateFence failed") \
    X(COMBINE_SEMAPHORES, "previous preview semaphores could not be combined") \
    X(HOLD_IMAGE, "pl_vulkan_hold_ex failed") \
    X(SIGNAL_READY, "ready semaphore submit failed") \
    X(RESIZE_FENCE, "resize fence failed") \
    X(MAP_FRAME, "Vulkan frame map failed") \
    X(RENDER_IMAGE, "pl_render_image into the exported picture failed")

enum export_error {
#define X(id, text) ERR_##id,
    EXPORT_ERRORS(X)
#undef X
        ERR_COUNT
};

int placebo_export_fail(enum export_error error);
void placebo_export_reset_errors(void);

VkImageUsageFlags placebo_export_vk_usage(void);
enum pl_handle_type placebo_export_vk_handle_type(void);
void *placebo_export_vk_handle_pointer(union pl_handle handle);

int placebo_export_vk_load_procs(pl_vulkan vk);
void placebo_export_vk_reset_procs(void);
int placebo_export_vk_submit(pl_vulkan vk,
                             const VkSemaphore *waits,
                             int nwaits,
                             const VkSemaphore *signals,
                             int nsignals,
                             VkFence fence);
int placebo_export_vk_arm_fence(pl_vulkan vk,
                                struct exp_slot *slot,
                                const VkSemaphore *waits,
                                int nwaits,
                                const VkSemaphore *signals,
                                int nsignals);
int placebo_export_vk_fence_done(const struct exp_slot *slot);

int placebo_export_vk_create_image(
    pl_gpu gpu, pl_vulkan vk, struct exp_slot *slot, int width, int height);
void placebo_export_vk_destroy_image(pl_gpu gpu, pl_vulkan vk, struct exp_slot *slot);
int placebo_export_vk_ensure_sync(pl_gpu gpu, pl_vulkan vk, struct exp_slot *slot);
void placebo_export_vk_destroy_slot(pl_gpu gpu, pl_vulkan vk, struct exp_slot *slot);

#endif /* PL_HAVE_VULKAN && PL_API_VER >= 362 */

#endif /* PLACEBO_DISPLAY_EXPORT_VK_H */
