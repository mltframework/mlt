/*
 * display_export_vk.c -- Vulkan external-memory and semaphore plumbing for display export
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

#include "display_export_vk.h"

#if defined(PL_HAVE_VULKAN) && PL_API_VER >= 362

#ifdef _WIN32
/* windows.h before vulkan_win32.h: that header uses HANDLE. */
#include <windows.h>
#endif

#include "vulkan_publish.h"

#include <framework/mlt_log.h>

#include <string.h>

#ifdef _WIN32
#include <vulkan/vulkan_win32.h>
#else
#include <unistd.h>
#endif

static const VkImageUsageFlags k_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                                         | VK_IMAGE_USAGE_SAMPLED_BIT
                                         | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                                         | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

#ifdef _WIN32
static const enum pl_handle_type k_export = PL_HANDLE_WIN32;
static const VkExternalMemoryHandleTypeFlagBits k_handle_bit
    = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
#else
static const enum pl_handle_type k_export = PL_HANDLE_FD;
static const VkExternalMemoryHandleTypeFlagBits k_handle_bit
    = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
#endif

struct vk_procs
{
    VkDevice device;
    PFN_vkCreateImage create_image;
    PFN_vkDestroyImage destroy_image;
    PFN_vkGetImageMemoryRequirements image_reqs;
    PFN_vkAllocateMemory alloc_memory;
    PFN_vkFreeMemory free_memory;
    PFN_vkBindImageMemory bind_image;
    PFN_vkCreateFence create_fence;
    PFN_vkDestroyFence destroy_fence;
    PFN_vkResetFences reset_fences;
    PFN_vkGetFenceStatus fence_status;
    PFN_vkQueueSubmit queue_submit;
    VkQueue graphics_queue;
    PFN_vkGetPhysicalDeviceMemoryProperties mem_props;
#ifdef _WIN32
    PFN_vkGetMemoryWin32HandleKHR get_win32;
#else
    PFN_vkGetMemoryFdKHR get_fd;
#endif
};

static struct vk_procs s_procs;

static const char *const k_error_text[ERR_COUNT] = {
#define X(id, text) text,
    EXPORT_ERRORS(X)
#undef X
};

/* Each error is logged once, until a render succeeds. A failure that repeats
   every frame does not flood the log, errors that alternate do not either, and
   one that comes back after a good picture is reported again. */
static unsigned s_logged_errors;

int placebo_export_fail(enum export_error error)
{
    if (!(s_logged_errors & (1u << error))) {
        s_logged_errors |= 1u << error;
        mlt_log_warning(NULL, "[placebo] Vulkan display export: %s\n", k_error_text[error]);
    }
    return 1;
}

void placebo_export_reset_errors(void)
{
    s_logged_errors = 0;
}

VkImageUsageFlags placebo_export_vk_usage(void)
{
    return k_usage;
}

enum pl_handle_type placebo_export_vk_handle_type(void)
{
    return k_export;
}

void *placebo_export_vk_handle_pointer(union pl_handle handle)
{
#ifdef _WIN32
    return handle.handle;
#else
    return (void *) (intptr_t) handle.fd;
#endif
}

int placebo_export_vk_load_procs(pl_vulkan vk)
{
    PFN_vkGetInstanceProcAddr get;

    if (!vk || !vk->device || !vk->get_proc_addr)
        return 0;
    if (s_procs.device == vk->device && s_procs.create_image)
        return 1;
    memset(&s_procs, 0, sizeof(s_procs));
    get = vk->get_proc_addr;
#define LOAD(field, type, name) \
    s_procs.field = (type) get(vk->instance, name); \
    if (!s_procs.field) \
        goto missing;
    LOAD(create_image, PFN_vkCreateImage, "vkCreateImage")
    LOAD(destroy_image, PFN_vkDestroyImage, "vkDestroyImage")
    LOAD(image_reqs, PFN_vkGetImageMemoryRequirements, "vkGetImageMemoryRequirements")
    LOAD(alloc_memory, PFN_vkAllocateMemory, "vkAllocateMemory")
    LOAD(free_memory, PFN_vkFreeMemory, "vkFreeMemory")
    LOAD(bind_image, PFN_vkBindImageMemory, "vkBindImageMemory")
    LOAD(create_fence, PFN_vkCreateFence, "vkCreateFence")
    LOAD(destroy_fence, PFN_vkDestroyFence, "vkDestroyFence")
    LOAD(reset_fences, PFN_vkResetFences, "vkResetFences")
    LOAD(fence_status, PFN_vkGetFenceStatus, "vkGetFenceStatus")
    LOAD(queue_submit, PFN_vkQueueSubmit, "vkQueueSubmit")
    LOAD(mem_props, PFN_vkGetPhysicalDeviceMemoryProperties, "vkGetPhysicalDeviceMemoryProperties")
#ifdef _WIN32
    LOAD(get_win32, PFN_vkGetMemoryWin32HandleKHR, "vkGetMemoryWin32HandleKHR")
#else
    LOAD(get_fd, PFN_vkGetMemoryFdKHR, "vkGetMemoryFdKHR")
#endif
#undef LOAD
    s_procs.graphics_queue = placebo_vulkan_get_queue(vk, vk->queue_graphics.index, 0);
    s_procs.device = vk->device;
    return 1;
missing:
    memset(&s_procs, 0, sizeof(s_procs));
    return 0;
}

void placebo_export_vk_reset_procs(void)
{
    memset(&s_procs, 0, sizeof(s_procs));
}

int placebo_export_vk_submit(pl_vulkan vk,
                             const VkSemaphore *waits,
                             int nwaits,
                             const VkSemaphore *signals,
                             int nsignals,
                             VkFence fence)
{
    VkPipelineStageFlags stages[MLT_VULKAN_EXPORT_SIDES];
    VkSubmitInfo info;
    VkResult result;
    int i;
    uint32_t family;

    if (!vk || !vk->lock_queue || !vk->unlock_queue || nwaits < 0
        || nwaits > MLT_VULKAN_EXPORT_SIDES || nsignals < 0 || nsignals > MLT_VULKAN_EXPORT_SIDES
        || !s_procs.queue_submit || !s_procs.graphics_queue)
        return 0;
    family = vk->queue_graphics.index;
    for (i = 0; i < nwaits; i++)
        stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    info.waitSemaphoreCount = (uint32_t) nwaits;
    info.pWaitSemaphores = nwaits ? waits : NULL;
    info.pWaitDstStageMask = nwaits ? stages : NULL;
    info.signalSemaphoreCount = (uint32_t) nsignals;
    info.pSignalSemaphores = nsignals ? signals : NULL;

    vk->lock_queue(vk, family, 0);
    result = s_procs.queue_submit(s_procs.graphics_queue, 1, &info, fence);
    vk->unlock_queue(vk, family, 0);
    return result == VK_SUCCESS;
}

int placebo_export_vk_arm_fence(pl_vulkan vk,
                                struct exp_slot *slot,
                                const VkSemaphore *waits,
                                int nwaits,
                                const VkSemaphore *signals,
                                int nsignals)
{
    if (s_procs.reset_fences(vk->device, 1, &slot->fence) != VK_SUCCESS)
        return 0;
    if (placebo_export_vk_submit(vk, waits, nwaits, signals, nsignals, slot->fence))
        return 1;
    /* The fence is unsignaled. A follow-up submit is the only way to free it. */
    placebo_export_vk_submit(vk, NULL, 0, NULL, 0, slot->fence);
    return 0;
}

int placebo_export_vk_fence_done(const struct exp_slot *slot)
{
    VkResult result;

    if (!slot->fence)
        return 1;
    result = s_procs.fence_status(s_procs.device, slot->fence);
    return result == VK_SUCCESS;
}

static void close_export_handle(union pl_handle *handle, int is_export)
{
    if (!is_export)
        return;
#ifdef _WIN32
    if (handle->handle)
        CloseHandle((HANDLE) handle->handle);
#else
    if (handle->fd >= 0)
        close(handle->fd);
#endif
    memset(handle, 0, sizeof(*handle));
}

static void destroy_sem(pl_gpu gpu, struct exp_sem *sem)
{
    if (!sem)
        return;
    close_export_handle(&sem->handle, sem->is_export);
    sem->is_export = 0;
    if (sem->sem && gpu)
        pl_vulkan_sem_destroy(gpu, &sem->sem);
    sem->sem = VK_NULL_HANDLE;
}

static int create_sem(pl_gpu gpu, struct exp_sem *sem, int export)
{
    memset(sem, 0, sizeof(*sem));
#ifndef _WIN32
    sem->handle.fd = -1;
#endif
    if (export) {
        sem->sem = pl_vulkan_sem_create(gpu,
                                        pl_vulkan_sem_params(.type = VK_SEMAPHORE_TYPE_BINARY,
                                                             .export_handle = k_export,
                                                             .out_handle = &sem->handle, ));
        sem->is_export = sem->sem != VK_NULL_HANDLE;
    } else {
        sem->sem = pl_vulkan_sem_create(gpu,
                                        pl_vulkan_sem_params(.type = VK_SEMAPHORE_TYPE_BINARY, ));
    }
    if (!sem->sem)
        return 0;
#ifdef _WIN32
    if (export && !sem->handle.handle) {
        pl_vulkan_sem_destroy(gpu, &sem->sem);
        sem->is_export = 0;
        return 0;
    }
#else
    if (export && sem->handle.fd < 0) {
        pl_vulkan_sem_destroy(gpu, &sem->sem);
        sem->is_export = 0;
        return 0;
    }
#endif
    return 1;
}

static int ensure_sem(pl_gpu gpu, struct exp_sem *sem, int export)
{
    return sem->sem || create_sem(gpu, sem, export);
}

static int memory_type_index(pl_vulkan vk, uint32_t bits)
{
    VkPhysicalDeviceMemoryProperties props;
    uint32_t i;

    s_procs.mem_props(vk->phys_device, &props);
    for (i = 0; i < props.memoryTypeCount; i++) {
        if ((bits & (1u << i))
            && (props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            return (int) i;
    }
    for (i = 0; i < props.memoryTypeCount; i++) {
        if (bits & (1u << i))
            return (int) i;
    }
    return -1;
}

void placebo_export_vk_destroy_image(pl_gpu gpu, pl_vulkan vk, struct exp_slot *slot)
{
    if (slot->tex && gpu)
        pl_tex_destroy(gpu, &slot->tex);
    slot->tex = NULL;
    slot->held = 0;
    slot->exported = 0;
    if (slot->image && s_procs.destroy_image && vk)
        s_procs.destroy_image(vk->device, slot->image, NULL);
    slot->image = VK_NULL_HANDLE;
    if (slot->memory && s_procs.free_memory && vk)
        s_procs.free_memory(vk->device, slot->memory, NULL);
    slot->memory = VK_NULL_HANDLE;
    if (slot->has_memory)
        close_export_handle(&slot->memory_handle, 1);
    slot->has_memory = 0;
    slot->memory_size = 0;
    slot->width = 0;
    slot->height = 0;
}

int placebo_export_vk_create_image(
    pl_gpu gpu, pl_vulkan vk, struct exp_slot *slot, int width, int height)
{
    VkExternalMemoryImageCreateInfo external;
    VkImageCreateInfo image_info;
    VkMemoryRequirements reqs;
    VkMemoryDedicatedAllocateInfo dedicated;
    VkExportMemoryAllocateInfo export_info;
    VkMemoryAllocateInfo alloc;
    VkResult result;
    int type;

    memset(&external, 0, sizeof(external));
    external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    external.handleTypes = k_handle_bit;
    memset(&image_info, 0, sizeof(image_info));
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.pNext = &external;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    image_info.extent.width = (uint32_t) width;
    image_info.extent.height = (uint32_t) height;
    image_info.extent.depth = 1;
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = k_usage;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    result = s_procs.create_image(vk->device, &image_info, NULL, &slot->image);
    if (result != VK_SUCCESS)
        return placebo_export_fail(ERR_CREATE_IMAGE);

    s_procs.image_reqs(vk->device, slot->image, &reqs);
    type = memory_type_index(vk, reqs.memoryTypeBits);
    if (type < 0) {
        placebo_export_vk_destroy_image(gpu, vk, slot);
        return placebo_export_fail(ERR_NO_MEMORY_TYPE);
    }
    memset(&dedicated, 0, sizeof(dedicated));
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.image = slot->image;
    memset(&export_info, 0, sizeof(export_info));
    export_info.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
    export_info.pNext = &dedicated;
    export_info.handleTypes = k_handle_bit;
    memset(&alloc, 0, sizeof(alloc));
    alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc.pNext = &export_info;
    alloc.allocationSize = reqs.size;
    slot->memory_size = reqs.size;
    alloc.memoryTypeIndex = (uint32_t) type;
    result = s_procs.alloc_memory(vk->device, &alloc, NULL, &slot->memory);
    if (result != VK_SUCCESS) {
        placebo_export_vk_destroy_image(gpu, vk, slot);
        return placebo_export_fail(ERR_ALLOCATE_MEMORY);
    }
    if (s_procs.bind_image(vk->device, slot->image, slot->memory, 0) != VK_SUCCESS) {
        placebo_export_vk_destroy_image(gpu, vk, slot);
        return placebo_export_fail(ERR_BIND_MEMORY);
    }
#ifdef _WIN32
    {
        VkMemoryGetWin32HandleInfoKHR get;
        HANDLE handle = NULL;
        memset(&get, 0, sizeof(get));
        get.sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
        get.memory = slot->memory;
        get.handleType = k_handle_bit;
        if (s_procs.get_win32(vk->device, &get, &handle) != VK_SUCCESS || !handle) {
            placebo_export_vk_destroy_image(gpu, vk, slot);
            return placebo_export_fail(ERR_MEMORY_HANDLE_WIN32);
        }
        slot->memory_handle.handle = handle;
    }
#else
    {
        VkMemoryGetFdInfoKHR get;
        int fd = -1;
        memset(&get, 0, sizeof(get));
        get.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
        get.memory = slot->memory;
        get.handleType = k_handle_bit;
        if (s_procs.get_fd(vk->device, &get, &fd) != VK_SUCCESS || fd < 0) {
            placebo_export_vk_destroy_image(gpu, vk, slot);
            return placebo_export_fail(ERR_MEMORY_HANDLE_FD);
        }
        slot->memory_handle.fd = fd;
    }
#endif
    slot->has_memory = 1;
    slot->tex = pl_vulkan_wrap(gpu,
                               pl_vulkan_wrap_params(.image = slot->image,
                                                     .width = width,
                                                     .height = height,
                                                     .format = VK_FORMAT_R16G16B16A16_SFLOAT,
                                                     .usage = k_usage, ));
    if (!slot->tex) {
        placebo_export_vk_destroy_image(gpu, vk, slot);
        return placebo_export_fail(ERR_WRAP_IMAGE);
    }
    /* A wrapped image starts held by the caller. */
    slot->held = 1;
    slot->exported = 0;
    slot->width = width;
    slot->height = height;
    return 0;
}

int placebo_export_vk_ensure_sync(pl_gpu gpu, pl_vulkan vk, struct exp_slot *slot)
{
    VkFenceCreateInfo info;
    int ok;
    int i;

    if (slot->fence)
        return 0;
    ok = ensure_sem(gpu, &slot->internal_ready, 0) && ensure_sem(gpu, &slot->internal_done, 0);
    for (i = 0; ok && i < MLT_VULKAN_EXPORT_SIDES; i++)
        ok = ensure_sem(gpu, &slot->side[i].ready, 1) && ensure_sem(gpu, &slot->side[i].done, 1);
    if (!ok)
        return placebo_export_fail(ERR_EXPORT_SEMAPHORES);
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (s_procs.create_fence(vk->device, &info, NULL, &slot->fence) != VK_SUCCESS)
        return placebo_export_fail(ERR_CREATE_FENCE);
    return 0;
}

void placebo_export_vk_destroy_slot(pl_gpu gpu, pl_vulkan vk, struct exp_slot *slot)
{
    int j;

    placebo_export_vk_destroy_image(gpu, vk, slot);
    for (j = 0; j < MLT_VULKAN_EXPORT_SIDES; j++) {
        destroy_sem(gpu, &slot->side[j].ready);
        destroy_sem(gpu, &slot->side[j].done);
    }
    destroy_sem(gpu, &slot->internal_ready);
    destroy_sem(gpu, &slot->internal_done);
    if (slot->fence && s_procs.destroy_fence && vk)
        s_procs.destroy_fence(vk->device, slot->fence, NULL);
    memset(slot, 0, sizeof(*slot));
}

#endif /* PL_HAVE_VULKAN && PL_API_VER >= 362 */
