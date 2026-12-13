/*
 * videotoolbox_vulkan.m -- CVPixelBuffer import and export on MoltenVK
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

#include "videotoolbox_vulkan.h"

#include "common.h"
#include "vulkan_image.h"

#import <CoreVideo/CoreVideo.h>
#import <Metal/Metal.h>
#import <TargetConditionals.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#if HAVE_FFMPEG_VULKAN_QF

#ifndef VK_USE_PLATFORM_METAL_EXT
#define VK_USE_PLATFORM_METAL_EXT
#endif
#include "vulkan_video.h"

#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_videotoolbox.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>

#define VT_VK_PLANES 4
#define VT_VK_SLOTS 4

typedef struct
{
    OSType cv_fmt;
    enum AVPixelFormat sw_fmt;
    int nb_planes;
    MTLPixelFormat mtl[2];
    VkFormat vk[2];
    /* Logical formats written into AVVulkanFramesContext after init.
       10-bit biplanar samples are 10 bits in the high bits of 16.
       install_vulkan_frame maps these to an R16 view and sets bit_shift. */
    VkFormat describe[2];
} vt_vk_format;

static const vt_vk_format vt_vk_formats[] = {
    {kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
     AV_PIX_FMT_NV12,
     2,
     {MTLPixelFormatR8Unorm, MTLPixelFormatRG8Unorm},
     {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM},
     {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM}},
    {kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
     AV_PIX_FMT_NV12,
     2,
     {MTLPixelFormatR8Unorm, MTLPixelFormatRG8Unorm},
     {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM},
     {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM}},
    {kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange,
     AV_PIX_FMT_P010,
     2,
     {MTLPixelFormatR16Unorm, MTLPixelFormatRG16Unorm},
     {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM},
     {VK_FORMAT_R10X6_UNORM_PACK16, VK_FORMAT_R10X6G10X6_UNORM_2PACK16}},
    {kCVPixelFormatType_420YpCbCr10BiPlanarFullRange,
     AV_PIX_FMT_P010,
     2,
     {MTLPixelFormatR16Unorm, MTLPixelFormatRG16Unorm},
     {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM},
     {VK_FORMAT_R10X6_UNORM_PACK16, VK_FORMAT_R10X6G10X6_UNORM_2PACK16}},
    {kCVPixelFormatType_32BGRA,
     AV_PIX_FMT_BGRA,
     1,
     {MTLPixelFormatBGRA8Unorm, MTLPixelFormatInvalid},
     {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_UNDEFINED},
     {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_UNDEFINED}},
    {kCVPixelFormatType_64RGBAHalf,
     AV_PIX_FMT_RGBAF16,
     1,
     {MTLPixelFormatRGBA16Float, MTLPixelFormatInvalid},
     {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_UNDEFINED},
     {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_UNDEFINED}},
};

typedef struct
{
    PFN_vkGetDeviceProcAddr get_device_proc;
    PFN_vkExportMetalObjectsEXT export_metal;
    PFN_vkCreateImage create_image;
    PFN_vkDestroyImage destroy_image;
    PFN_vkCreateSemaphore create_semaphore;
    PFN_vkDestroySemaphore destroy_semaphore;
    PFN_vkSignalSemaphore signal_semaphore;
    PFN_vkGetDeviceQueue get_device_queue;
    PFN_vkCreateCommandPool create_command_pool;
    PFN_vkDestroyCommandPool destroy_command_pool;
    PFN_vkAllocateCommandBuffers allocate_command_buffers;
    PFN_vkFreeCommandBuffers free_command_buffers;
    PFN_vkBeginCommandBuffer begin_command_buffer;
    PFN_vkEndCommandBuffer end_command_buffer;
    PFN_vkCmdPipelineBarrier cmd_pipeline_barrier;
    PFN_vkCmdCopyImage cmd_copy_image;
    PFN_vkQueueSubmit queue_submit;
    PFN_vkCreateFence create_fence;
    PFN_vkDestroyFence destroy_fence;
    PFN_vkResetFences reset_fences;
    PFN_vkResetCommandBuffer reset_command_buffer;
    PFN_vkWaitForFences wait_for_fences;
} vt_vk_procs;

struct avformat_vt_vulkan
{
    AVBufferRef *device;
    vt_vk_procs vk;
    CVMetalTextureCacheRef textures;
    int unsupported;
    int logged_fail;
    int logged_import;
    struct
    {
        int width;
        int height;
        enum AVPixelFormat sw_fmt;
        AVBufferRef *frames;
    } slots[VT_VK_SLOTS];
    int nslots;
};

typedef struct
{
    VkDevice device;
    vt_vk_procs vk;
    VkImage images[VT_VK_PLANES];
    VkSemaphore semaphores[VT_VK_PLANES];
    CVMetalTextureRef textures[VT_VK_PLANES];
    CVPixelBufferRef pixbuf;
    int nb_planes;
    AVBufferRef *device_ref;
} vt_vk_owner;

static const vt_vk_format *format_for_cv(OSType cv_fmt)
{
    size_t i;

    for (i = 0; i < sizeof(vt_vk_formats) / sizeof(vt_vk_formats[0]); i++) {
        if (vt_vk_formats[i].cv_fmt == cv_fmt)
            return &vt_vk_formats[i];
    }
    return NULL;
}

static const vt_vk_format *format_for_sw(enum AVPixelFormat sw_fmt)
{
    size_t i;

    for (i = 0; i < sizeof(vt_vk_formats) / sizeof(vt_vk_formats[0]); i++) {
        if (vt_vk_formats[i].sw_fmt == sw_fmt)
            return &vt_vk_formats[i];
    }
    return NULL;
}

static int fail_import(avformat_vt_vulkan *cache, int err, const char *why)
{
    if (cache && !cache->logged_fail) {
        cache->logged_fail = 1;
        mlt_log_warning(NULL, "VideoToolbox Vulkan import failed (%s): %d\n", why, err);
    }
    return err;
}

int avformat_vulkan_has_metal_objects(AVBufferRef *device)
{
    AVHWDeviceContext *hw;
    AVVulkanDeviceContext *vk;
    int i;

    if (!device || !device->data)
        return 0;
    hw = (AVHWDeviceContext *) device->data;
    if (hw->type != AV_HWDEVICE_TYPE_VULKAN)
        return 0;
    vk = hw->hwctx;
    if (!vk || !vk->enabled_dev_extensions)
        return 0;
    for (i = 0; i < vk->nb_enabled_dev_extensions; i++) {
        if (vk->enabled_dev_extensions[i]
            && !strcmp(vk->enabled_dev_extensions[i], VK_EXT_METAL_OBJECTS_EXTENSION_NAME))
            return 1;
    }
    return 0;
}

static AVVulkanDeviceContext *vulkan_ctx(AVBufferRef *device)
{
    AVHWDeviceContext *hw;

    if (!device || !device->data)
        return NULL;
    hw = (AVHWDeviceContext *) device->data;
    if (hw->type != AV_HWDEVICE_TYPE_VULKAN)
        return NULL;
    return hw->hwctx;
}

static int graphics_family(const AVVulkanDeviceContext *vk, uint32_t *family)
{
    int i;

    for (i = 0; i < vk->nb_qf; i++) {
        if ((vk->qf[i].flags & VK_QUEUE_GRAPHICS_BIT) && vk->qf[i].num > 0) {
            *family = vk->qf[i].idx;
            return 0;
        }
    }
    return -1;
}

static int sharing_families(const AVVulkanDeviceContext *vk, uint32_t *families, int max_families)
{
    int i;
    int count = 0;

    for (i = 0; i < vk->nb_qf && count < max_families; i++) {
        int seen = 0;
        int j;
        uint32_t idx;

        if (vk->qf[i].num <= 0)
            continue;
        idx = vk->qf[i].idx;
        for (j = 0; j < count; j++) {
            if (families[j] == idx)
                seen = 1;
        }
        if (!seen)
            families[count++] = idx;
    }
    return count;
}

static void device_lock(AVBufferRef *device)
{
    AVHWDeviceContext *hw = (AVHWDeviceContext *) device->data;
    AVVulkanDeviceContext *vk = hw->hwctx;
    uint32_t family = 0;

#if FF_API_VULKAN_SYNC_QUEUES
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
    if (vk->lock_queue) {
        graphics_family(vk, &family);
        vk->lock_queue(hw, family, 0);
    }
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#else
    (void) hw;
    (void) vk;
    (void) family;
#endif
}

static void device_unlock(AVBufferRef *device)
{
    AVHWDeviceContext *hw = (AVHWDeviceContext *) device->data;
    AVVulkanDeviceContext *vk = hw->hwctx;
    uint32_t family = 0;

#if FF_API_VULKAN_SYNC_QUEUES
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
    if (vk->unlock_queue) {
        graphics_family(vk, &family);
        vk->unlock_queue(hw, family, 0);
    }
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#else
    (void) hw;
    (void) vk;
    (void) family;
#endif
}

static int load_procs(AVVulkanDeviceContext *vk, vt_vk_procs *procs)
{
    PFN_vkGetDeviceProcAddr get_dev;

    memset(procs, 0, sizeof(*procs));
    if (!vk->get_proc_addr || !vk->act_dev)
        return AVERROR(ENOSYS);
    get_dev = (PFN_vkGetDeviceProcAddr) vk->get_proc_addr(vk->inst, "vkGetDeviceProcAddr");
    if (!get_dev)
        return AVERROR(ENOSYS);
    procs->get_device_proc = get_dev;
#define LOAD(field, name) \
    procs->field = (PFN_##name) get_dev(vk->act_dev, #name); \
    if (!procs->field) \
        return AVERROR(ENOSYS);
    LOAD(export_metal, vkExportMetalObjectsEXT)
    LOAD(create_image, vkCreateImage)
    LOAD(destroy_image, vkDestroyImage)
    LOAD(create_semaphore, vkCreateSemaphore)
    LOAD(destroy_semaphore, vkDestroySemaphore)
    LOAD(signal_semaphore, vkSignalSemaphore)
    LOAD(get_device_queue, vkGetDeviceQueue)
    LOAD(create_command_pool, vkCreateCommandPool)
    LOAD(destroy_command_pool, vkDestroyCommandPool)
    LOAD(allocate_command_buffers, vkAllocateCommandBuffers)
    LOAD(free_command_buffers, vkFreeCommandBuffers)
    LOAD(begin_command_buffer, vkBeginCommandBuffer)
    LOAD(end_command_buffer, vkEndCommandBuffer)
    LOAD(cmd_pipeline_barrier, vkCmdPipelineBarrier)
    LOAD(cmd_copy_image, vkCmdCopyImage)
    LOAD(queue_submit, vkQueueSubmit)
    LOAD(create_fence, vkCreateFence)
    LOAD(destroy_fence, vkDestroyFence)
    LOAD(reset_fences, vkResetFences)
    LOAD(reset_command_buffer, vkResetCommandBuffer)
    LOAD(wait_for_fences, vkWaitForFences)
#undef LOAD
    return 0;
}

static void release_owner(void *opaque, uint8_t *data)
{
    vt_vk_owner *owner = opaque;
    int i;

    if (!owner)
        return;
    if (owner->device_ref)
        device_lock(owner->device_ref);
    for (i = 0; i < owner->nb_planes; i++) {
        if (owner->images[i] && owner->vk.destroy_image)
            owner->vk.destroy_image(owner->device, owner->images[i], NULL);
        if (owner->semaphores[i] && owner->vk.destroy_semaphore)
            owner->vk.destroy_semaphore(owner->device, owner->semaphores[i], NULL);
    }
    if (owner->device_ref)
        device_unlock(owner->device_ref);
    for (i = 0; i < owner->nb_planes; i++) {
        if (owner->textures[i])
            CFRelease(owner->textures[i]);
    }
    if (owner->pixbuf)
        CVPixelBufferRelease(owner->pixbuf);
    av_buffer_unref(&owner->device_ref);
    av_free(data);
    free(owner);
}

/* FFmpeg's default lock uses a mutex in AVVkFrame.internal. These frames are
   not pool images, so the frames context must not take that lock. */
static void vt_noop_lock(struct AVHWFramesContext *fc, AVVkFrame *vkf)
{
    (void) fc;
    (void) vkf;
}

static AVBufferRef *frames_for(avformat_vt_vulkan *cache,
                               const vt_vk_format *fmt,
                               int coded_w,
                               int coded_h)
{
    AVBufferRef *ref;
    AVHWFramesContext *hwfc;
    AVVulkanFramesContext *vkfc;
    int err;
    int i;

    for (i = 0; i < cache->nslots; i++) {
        if (cache->slots[i].width == coded_w && cache->slots[i].height == coded_h
            && cache->slots[i].sw_fmt == fmt->sw_fmt)
            return cache->slots[i].frames;
    }

    ref = av_hwframe_ctx_alloc(cache->device);
    if (!ref)
        return NULL;
    hwfc = (AVHWFramesContext *) ref->data;
    hwfc->format = AV_PIX_FMT_VULKAN;
    hwfc->sw_format = fmt->sw_fmt;
    hwfc->width = coded_w;
    hwfc->height = coded_h;
    vkfc = hwfc->hwctx;
    /* Leave format[0] unset so init probes the per-plane formats. Presetting
       it makes the probe check the multiplane format, which MoltenVK rejects. */
    vkfc->flags = AV_VK_FRAME_FLAG_DISABLE_MULTIPLANE;
    vkfc->lock_frame = vt_noop_lock;
    vkfc->unlock_frame = vt_noop_lock;
    err = av_hwframe_ctx_init(ref);
    if (err < 0) {
        av_buffer_unref(&ref);
        mlt_log_warning(NULL, "VideoToolbox Vulkan frames init failed: %d\n", err);
        return NULL;
    }
    /* The imported images are sampled and copied. Drop usages FFmpeg added
       for its own pool images so the exported description matches. */
    vkfc->usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                  | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    vkfc->img_flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    for (i = 0; i < fmt->nb_planes; i++)
        vkfc->format[i] = fmt->describe[i];

    if (cache->nslots == VT_VK_SLOTS) {
        av_buffer_unref(&cache->slots[0].frames);
        memmove(&cache->slots[0], &cache->slots[1], sizeof(cache->slots[0]) * (VT_VK_SLOTS - 1));
        cache->nslots--;
    }
    cache->slots[cache->nslots].width = coded_w;
    cache->slots[cache->nslots].height = coded_h;
    cache->slots[cache->nslots].sw_fmt = fmt->sw_fmt;
    cache->slots[cache->nslots].frames = ref;
    cache->nslots++;
    return ref;
}

static int ensure_device(avformat_vt_vulkan *cache)
{
    AVVulkanDeviceContext *vk;
    VkExportMetalDeviceInfoEXT metal_device;
    VkExportMetalObjectsInfoEXT metal_info;
    CVReturn cv_err;
    int err;

    if (cache->unsupported)
        return AVERROR(ENOSYS);
    if (cache->device && cache->textures)
        return 0;

    cache->device = avformat_vulkan_adopt_placebo(0, 0);
    if (!cache->device || !avformat_vulkan_has_metal_objects(cache->device)) {
        av_buffer_unref(&cache->device);
        cache->unsupported = 1;
        return fail_import(cache, AVERROR(ENOSYS), "shared device has no VK_EXT_metal_objects");
    }
    vk = vulkan_ctx(cache->device);
    err = load_procs(vk, &cache->vk);
    if (err < 0) {
        cache->unsupported = 1;
        return fail_import(cache, err, "Vulkan device procs");
    }

    memset(&metal_device, 0, sizeof(metal_device));
    memset(&metal_info, 0, sizeof(metal_info));
    metal_device.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_DEVICE_INFO_EXT;
    metal_info.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
    metal_info.pNext = &metal_device;
    device_lock(cache->device);
    cache->vk.export_metal(vk->act_dev, &metal_info);
    device_unlock(cache->device);
    if (!metal_device.mtlDevice) {
        cache->unsupported = 1;
        return fail_import(cache, AVERROR_EXTERNAL, "export Metal device");
    }
    cv_err = CVMetalTextureCacheCreate(kCFAllocatorDefault,
                                       NULL,
                                       metal_device.mtlDevice,
                                       NULL,
                                       &cache->textures);
    if (cv_err != kCVReturnSuccess || !cache->textures) {
        cache->unsupported = 1;
        return fail_import(cache, AVERROR_EXTERNAL, "Metal texture cache");
    }
    return 0;
}

static int create_imported_image(const vt_vk_procs *procs,
                                 const AVVulkanDeviceContext *vk,
                                 CVMetalTextureCacheRef textures,
                                 CVPixelBufferRef pixbuf,
                                 const vt_vk_format *fmt,
                                 int plane,
                                 int width,
                                 int height,
                                 VkImage *image,
                                 CVMetalTextureRef *texture)
{
    CVReturn cv_err;
    VkImportMetalTextureInfoEXT import_info;
    VkImageCreateInfo create_info;
    uint32_t families[8];
    int family_count;
    VkResult result;

    *image = VK_NULL_HANDLE;
    *texture = NULL;
    cv_err = CVMetalTextureCacheCreateTextureFromImage(kCFAllocatorDefault,
                                                       textures,
                                                       pixbuf,
                                                       NULL,
                                                       fmt->mtl[plane],
                                                       (size_t) width,
                                                       (size_t) height,
                                                       (size_t) plane,
                                                       texture);
    if (cv_err != kCVReturnSuccess || !*texture || !CVMetalTextureGetTexture(*texture)) {
        if (*texture)
            CFRelease(*texture);
        *texture = NULL;
        return AVERROR_EXTERNAL;
    }

    memset(&import_info, 0, sizeof(import_info));
    import_info.sType = VK_STRUCTURE_TYPE_IMPORT_METAL_TEXTURE_INFO_EXT;
    import_info.plane = VK_IMAGE_ASPECT_PLANE_0_BIT;
    import_info.mtlTexture = (MTLTexture_id) CVMetalTextureGetTexture(*texture);

    family_count = sharing_families(vk, families, 8);
    memset(&create_info, 0, sizeof(create_info));
    create_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    create_info.pNext = &import_info;
    create_info.imageType = VK_IMAGE_TYPE_2D;
    create_info.format = fmt->vk[plane];
    create_info.extent.width = (uint32_t) width;
    create_info.extent.height = (uint32_t) height;
    create_info.extent.depth = 1;
    create_info.mipLevels = 1;
    create_info.arrayLayers = 1;
    create_info.samples = VK_SAMPLE_COUNT_1_BIT;
    create_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    create_info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                        | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    create_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (family_count > 1) {
        create_info.sharingMode = VK_SHARING_MODE_CONCURRENT;
        create_info.queueFamilyIndexCount = (uint32_t) family_count;
        create_info.pQueueFamilyIndices = families;
    } else {
        create_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
    result = procs->create_image(vk->act_dev, &create_info, NULL, image);
    if (result != VK_SUCCESS || !*image) {
        CFRelease(*texture);
        *texture = NULL;
        *image = VK_NULL_HANDLE;
        return AVERROR_EXTERNAL;
    }
    return 0;
}

static int signal_timeline(const vt_vk_procs *procs,
                           VkDevice device,
                           VkSemaphore sem,
                           uint64_t value)
{
    VkSemaphoreSignalInfo info;

    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
    info.semaphore = sem;
    info.value = value;
    if (procs->signal_semaphore(device, &info) != VK_SUCCESS)
        return AVERROR_EXTERNAL;
    return 0;
}

avformat_vt_vulkan *avformat_vt_vulkan_new(void)
{
    return calloc(1, sizeof(avformat_vt_vulkan));
}

void avformat_vt_vulkan_close(avformat_vt_vulkan *cache)
{
    int i;

    if (!cache)
        return;
    for (i = 0; i < cache->nslots; i++)
        av_buffer_unref(&cache->slots[i].frames);
    if (cache->textures) {
        CVMetalTextureCacheFlush(cache->textures, 0);
        CFRelease(cache->textures);
    }
    av_buffer_unref(&cache->device);
    free(cache);
}

int avformat_vt_frame_to_vulkan(avformat_vt_vulkan *cache, AVFrame *vt_frame, AVFrame **vulkan_out)
{
    CVPixelBufferRef pixbuf;
    const vt_vk_format *fmt;
    const AVPixFmtDescriptor *desc;
    AVBufferRef *frames;
    AVVulkanDeviceContext *vk;
    AVFrame *frame = NULL;
    AVVkFrame *vkf = NULL;
    vt_vk_owner *owner = NULL;
    int coded_w;
    int coded_h;
    int vis_w;
    int vis_h;
    int err = 0;
    int i;

    if (vulkan_out)
        *vulkan_out = NULL;
    if (!cache || !vt_frame || !vulkan_out)
        return AVERROR(EINVAL);
    if (vt_frame->format != AV_PIX_FMT_VIDEOTOOLBOX || !vt_frame->data[3])
        return fail_import(cache, AVERROR(EINVAL), "not a VideoToolbox frame");

    err = ensure_device(cache);
    if (err < 0)
        return err;

    pixbuf = (CVPixelBufferRef) vt_frame->data[3];
    if (!CVPixelBufferGetIOSurface(pixbuf))
        return fail_import(cache, AVERROR(EINVAL), "pixel buffer has no IOSurface");
    fmt = format_for_cv(CVPixelBufferGetPixelFormatType(pixbuf));
    if (!fmt)
        return fail_import(cache, AVERROR(ENOTSUP), "unsupported pixel format");
    desc = av_pix_fmt_desc_get(fmt->sw_fmt);
    if (!desc)
        return fail_import(cache, AVERROR(ENOTSUP), "unsupported software format");

    coded_w = (int) CVPixelBufferGetWidth(pixbuf);
    coded_h = (int) CVPixelBufferGetHeight(pixbuf);
    vis_w = vt_frame->width > 0 ? vt_frame->width : coded_w;
    vis_h = vt_frame->height > 0 ? vt_frame->height : coded_h;
    if (coded_w < 1 || coded_h < 1 || vis_w < 1 || vis_h < 1
        || vt_frame->crop_left + vis_w > coded_w || vt_frame->crop_top + vis_h > coded_h)
        return fail_import(cache, AVERROR(EINVAL), "pixel buffer size");

    frames = frames_for(cache, fmt, coded_w, coded_h);
    if (!frames)
        return fail_import(cache, AVERROR(ENOMEM), "frames context");
    vk = vulkan_ctx(cache->device);

    vkf = av_vk_frame_alloc();
    frame = av_frame_alloc();
    owner = calloc(1, sizeof(*owner));
    if (!vkf || !frame || !owner) {
        err = AVERROR(ENOMEM);
        goto done;
    }
    owner->device = vk->act_dev;
    owner->vk = cache->vk;
    owner->nb_planes = fmt->nb_planes;
    owner->pixbuf = CVPixelBufferRetain(pixbuf);
    owner->device_ref = av_buffer_ref(cache->device);
    if (!owner->device_ref) {
        err = AVERROR(ENOMEM);
        goto done;
    }

    CVMetalTextureCacheFlush(cache->textures, 0);
    device_lock(cache->device);
    vkf->tiling = VK_IMAGE_TILING_OPTIMAL;
    for (i = 0; i < fmt->nb_planes; i++) {
        int plane_w = i == 0 ? coded_w : AV_CEIL_RSHIFT(coded_w, desc->log2_chroma_w);
        int plane_h = i == 0 ? coded_h : AV_CEIL_RSHIFT(coded_h, desc->log2_chroma_h);
        int cv_w = CVPixelBufferIsPlanar(pixbuf)
                       ? (int) CVPixelBufferGetWidthOfPlane(pixbuf, (size_t) i)
                       : coded_w;
        int cv_h = CVPixelBufferIsPlanar(pixbuf)
                       ? (int) CVPixelBufferGetHeightOfPlane(pixbuf, (size_t) i)
                       : coded_h;
        VkSemaphoreCreateInfo sem_info;
        VkSemaphoreTypeCreateInfo sem_type;
        uint32_t families[8];
        int family_count;

        if (cv_w != plane_w || cv_h != plane_h) {
            err = AVERROR(EINVAL);
            break;
        }
        err = create_imported_image(&cache->vk,
                                    vk,
                                    cache->textures,
                                    pixbuf,
                                    fmt,
                                    i,
                                    plane_w,
                                    plane_h,
                                    &owner->images[i],
                                    &owner->textures[i]);
        if (err < 0)
            break;

        memset(&sem_type, 0, sizeof(sem_type));
        sem_type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
        sem_type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        memset(&sem_info, 0, sizeof(sem_info));
        sem_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        sem_info.pNext = &sem_type;
        if (cache->vk.create_semaphore(vk->act_dev, &sem_info, NULL, &owner->semaphores[i])
            != VK_SUCCESS) {
            err = AVERROR_EXTERNAL;
            break;
        }
        err = signal_timeline(&cache->vk, vk->act_dev, owner->semaphores[i], 1);
        if (err < 0)
            break;

        family_count = sharing_families(vk, families, 8);
        vkf->img[i] = owner->images[i];
        vkf->sem[i] = owner->semaphores[i];
        vkf->sem_value[i] = 1;
        vkf->layout[i] = VK_IMAGE_LAYOUT_GENERAL;
        vkf->access[i] = 0;
        vkf->queue_family[i] = family_count == 1 ? families[0] : VK_QUEUE_FAMILY_IGNORED;
    }
    device_unlock(cache->device);
    if (err < 0)
        goto done;

    frame->buf[0] = av_buffer_create((uint8_t *) vkf, sizeof(*vkf), release_owner, owner, 0);
    if (!frame->buf[0]) {
        err = AVERROR(ENOMEM);
        goto done;
    }
    owner = NULL;
    vkf = NULL;
    frame->data[0] = frame->buf[0]->data;
    frame->format = AV_PIX_FMT_VULKAN;
    frame->width = vis_w;
    frame->height = vis_h;
    if (av_frame_copy_props(frame, vt_frame) < 0) {
        err = AVERROR(ENOMEM);
        goto done;
    }
    frame->format = AV_PIX_FMT_VULKAN;
    frame->width = vis_w;
    frame->height = vis_h;
    frame->crop_left = vt_frame->crop_left;
    frame->crop_top = vt_frame->crop_top;
    frame->crop_right = coded_w - vis_w - vt_frame->crop_left;
    frame->crop_bottom = coded_h - vis_h - vt_frame->crop_top;
    frame->hw_frames_ctx = av_buffer_ref(frames);
    if (!frame->hw_frames_ctx) {
        err = AVERROR(ENOMEM);
        goto done;
    }
    if (!cache->logged_import) {
        cache->logged_import = 1;
        mlt_log_info(NULL,
                     "Imported VideoToolbox picture as a Vulkan texture (%dx%d %s)\n",
                     vis_w,
                     vis_h,
                     av_get_pix_fmt_name(fmt->sw_fmt));
    }
    *vulkan_out = frame;
    return 0;

done:
    if (owner) {
        device_lock(cache->device);
        for (i = 0; i < VT_VK_PLANES; i++) {
            if (owner->images[i])
                cache->vk.destroy_image(vk->act_dev, owner->images[i], NULL);
            if (owner->semaphores[i])
                cache->vk.destroy_semaphore(vk->act_dev, owner->semaphores[i], NULL);
        }
        device_unlock(cache->device);
        for (i = 0; i < VT_VK_PLANES; i++) {
            if (owner->textures[i])
                CFRelease(owner->textures[i]);
        }
        if (owner->pixbuf)
            CVPixelBufferRelease(owner->pixbuf);
        av_buffer_unref(&owner->device_ref);
        free(owner);
    }
    av_free(vkf);
    av_frame_free(&frame);
    return fail_import(cache, err < 0 ? err : AVERROR_EXTERNAL, "import");
}

static void release_cv_buffer(void *opaque, uint8_t *data)
{
    (void) opaque;
    if (data)
        CVPixelBufferRelease((CVPixelBufferRef) data);
}

static int copy_sw_to_pixbuf(const AVFrame *sw, CVPixelBufferRef pixbuf)
{
    const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get((enum AVPixelFormat) sw->format);
    int planar = CVPixelBufferIsPlanar(pixbuf);
    size_t planes = planar ? CVPixelBufferGetPlaneCount(pixbuf) : 1;
    size_t i;

    if (CVPixelBufferLockBaseAddress(pixbuf, 0) != kCVReturnSuccess)
        return AVERROR_EXTERNAL;
    for (i = 0; i < planes && i < AV_NUM_DATA_POINTERS; i++) {
        uint8_t *dst;
        const uint8_t *src = sw->data[i];
        size_t dst_stride;
        size_t height;
        int src_stride = sw->linesize[i];
        int row_bytes;
        size_t row;
        int chroma = desc && (i == 1 || i == 2);

        if (planar) {
            dst = CVPixelBufferGetBaseAddressOfPlane(pixbuf, i);
            dst_stride = CVPixelBufferGetBytesPerRowOfPlane(pixbuf, i);
            height = CVPixelBufferGetHeightOfPlane(pixbuf, i);
        } else {
            dst = CVPixelBufferGetBaseAddress(pixbuf);
            dst_stride = CVPixelBufferGetBytesPerRow(pixbuf);
            height = CVPixelBufferGetHeight(pixbuf);
        }
        if (!dst || !src || src_stride <= 0)
            continue;
        row_bytes = av_image_get_linesize((enum AVPixelFormat) sw->format, sw->width, (int) i);
        if (row_bytes < 0 || row_bytes > src_stride)
            row_bytes = src_stride;
        if ((size_t) row_bytes > dst_stride)
            row_bytes = (int) dst_stride;
        if (desc) {
            int rows = AV_CEIL_RSHIFT(sw->height, chroma ? desc->log2_chroma_h : 0);
            if (rows > 0 && (size_t) rows < height)
                height = (size_t) rows;
        }
        for (row = 0; row < height; row++)
            memcpy(dst + row * dst_stride,
                   src + (size_t) row * (size_t) src_stride,
                   (size_t) row_bytes);
    }
    CVPixelBufferUnlockBaseAddress(pixbuf, 0);
    return 0;
}

static int download_to_pixbuf(const AVFrame *vulkan, CVPixelBufferRef pixbuf)
{
    AVFrame *sw = av_frame_alloc();
    int err;

    if (!sw)
        return AVERROR(ENOMEM);
    sw->format = AV_PIX_FMT_NONE;
    sw->width = vulkan->width;
    sw->height = vulkan->height;
    err = av_hwframe_transfer_data(sw, vulkan, 0);
    if (err >= 0)
        err = copy_sw_to_pixbuf(sw, pixbuf);
    av_frame_free(&sw);
    return err;
}

static void barrier_image(const vt_vk_procs *procs,
                          VkCommandBuffer cmd,
                          VkImage image,
                          VkImageLayout old_layout,
                          VkImageLayout new_layout,
                          VkAccessFlags src_access,
                          VkAccessFlags dst_access)
{
    VkImageMemoryBarrier barrier;

    memset(&barrier, 0, sizeof(barrier));
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = src_access;
    barrier.dstAccessMask = dst_access;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    procs->cmd_pipeline_barrier(cmd,
                                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT,
                                0,
                                0,
                                NULL,
                                0,
                                NULL,
                                1,
                                &barrier);
}

static VkDevice s_cmd_device;
static uint32_t s_cmd_family;
static VkCommandPool s_cmd_pool;
static VkCommandBuffer s_cmd_buffer;
static VkFence s_cmd_fence;
static vt_vk_procs s_cmd_procs;
static pthread_mutex_t s_cmd_mutex = PTHREAD_MUTEX_INITIALIZER;

static VkDevice s_texture_device;
static CVMetalTextureCacheRef s_texture_cache;
static pthread_mutex_t s_texture_mutex = PTHREAD_MUTEX_INITIALIZER;

static AVBufferRef *s_preview_device;
static pthread_mutex_t s_preview_device_mutex = PTHREAD_MUTEX_INITIALIZER;
static AVBufferRef *s_preview_frames;
static pthread_mutex_t s_preview_frames_mutex = PTHREAD_MUTEX_INITIALIZER;

static void destroy_copy_commands(const vt_vk_procs *procs)
{
    if (s_cmd_device && procs) {
        if (s_cmd_pool && procs->destroy_command_pool)
            procs->destroy_command_pool(s_cmd_device, s_cmd_pool, NULL);
        if (s_cmd_fence && procs->destroy_fence)
            procs->destroy_fence(s_cmd_device, s_cmd_fence, NULL);
    }
    s_cmd_pool = VK_NULL_HANDLE;
    s_cmd_buffer = VK_NULL_HANDLE;
    s_cmd_fence = VK_NULL_HANDLE;
    s_cmd_device = VK_NULL_HANDLE;
    memset(&s_cmd_procs, 0, sizeof(s_cmd_procs));
}

/* Called by placebo before pl_vulkan_destroy(), while the VkDevice is still alive. */
void avformat_vt_vulkan_device_cleanup(void)
{
    pthread_mutex_lock(&s_cmd_mutex);
    destroy_copy_commands(&s_cmd_procs);
    pthread_mutex_unlock(&s_cmd_mutex);

    pthread_mutex_lock(&s_texture_mutex);
    if (s_texture_cache) {
        CVMetalTextureCacheFlush(s_texture_cache, 0);
        CFRelease(s_texture_cache);
        s_texture_cache = NULL;
    }
    s_texture_device = VK_NULL_HANDLE;
    pthread_mutex_unlock(&s_texture_mutex);

    pthread_mutex_lock(&s_preview_frames_mutex);
    av_buffer_unref(&s_preview_frames);
    pthread_mutex_unlock(&s_preview_frames_mutex);

    pthread_mutex_lock(&s_preview_device_mutex);
    av_buffer_unref(&s_preview_device);
    pthread_mutex_unlock(&s_preview_device_mutex);
}

static int copy_commands(const vt_vk_procs *procs,
                         VkDevice device,
                         uint32_t family,
                         VkCommandBuffer *cmd)
{
    if (!procs->reset_command_buffer || !procs->reset_fences)
        return AVERROR(ENOSYS);
    if (s_cmd_pool) {
        if (s_cmd_device != device) {
            /* The old VkDevice may already be gone; never call into it. */
            s_cmd_pool = VK_NULL_HANDLE;
            s_cmd_buffer = VK_NULL_HANDLE;
            s_cmd_fence = VK_NULL_HANDLE;
            s_cmd_device = VK_NULL_HANDLE;
            memset(&s_cmd_procs, 0, sizeof(s_cmd_procs));
        } else if (s_cmd_family != family) {
            destroy_copy_commands(procs);
        }
    }
    if (!s_cmd_pool) {
        VkCommandPoolCreateInfo pool_info;
        VkCommandBufferAllocateInfo alloc_info;
        VkFenceCreateInfo fence_info;

        memset(&pool_info, 0, sizeof(pool_info));
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT
                          | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool_info.queueFamilyIndex = family;
        if (procs->create_command_pool(device, &pool_info, NULL, &s_cmd_pool) != VK_SUCCESS)
            return AVERROR_EXTERNAL;
        s_cmd_device = device;
        s_cmd_family = family;
        s_cmd_procs = *procs;
        memset(&alloc_info, 0, sizeof(alloc_info));
        alloc_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        alloc_info.commandPool = s_cmd_pool;
        alloc_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc_info.commandBufferCount = 1;
        if (procs->allocate_command_buffers(device, &alloc_info, &s_cmd_buffer) != VK_SUCCESS) {
            destroy_copy_commands(procs);
            return AVERROR_EXTERNAL;
        }
        memset(&fence_info, 0, sizeof(fence_info));
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (procs->create_fence(device, &fence_info, NULL, &s_cmd_fence) != VK_SUCCESS) {
            destroy_copy_commands(procs);
            return AVERROR_EXTERNAL;
        }
    }
    if (procs->reset_fences(device, 1, &s_cmd_fence) != VK_SUCCESS
        || procs->reset_command_buffer(s_cmd_buffer, 0) != VK_SUCCESS)
        return AVERROR_EXTERNAL;
    *cmd = s_cmd_buffer;
    return 0;
}

static int gpu_copy_to_pixbuf(AVBufferRef *device,
                              const vt_vk_procs *procs,
                              CVMetalTextureCacheRef textures,
                              AVFrame *vulkan,
                              CVPixelBufferRef pixbuf,
                              const vt_vk_format *fmt)
{
    AVHWFramesContext *hwfc;
    AVVulkanFramesContext *vkfc;
    AVVkFrame *vkf;
    AVVulkanDeviceContext *vk;
    const AVPixFmtDescriptor *desc;
    VkImage dest_images[VT_VK_PLANES];
    CVMetalTextureRef dest_textures[VT_VK_PLANES];
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkSemaphore wait_sems[VT_VK_PLANES];
    uint64_t wait_values[VT_VK_PLANES];
    VkPipelineStageFlags wait_stages[VT_VK_PLANES];
    VkImageLayout src_layout[VT_VK_PLANES];
    uint32_t family = 0;
    int planes;
    int i;
    int err = 0;
    int locked = 0;

    memset(dest_images, 0, sizeof(dest_images));
    memset(dest_textures, 0, sizeof(dest_textures));
    if (!vulkan->hw_frames_ctx || !vulkan->data[0])
        return AVERROR(EINVAL);
    hwfc = (AVHWFramesContext *) vulkan->hw_frames_ctx->data;
    vkfc = hwfc->hwctx;
    vkf = (AVVkFrame *) vulkan->data[0];
    vk = vulkan_ctx(device);
    desc = av_pix_fmt_desc_get(fmt->sw_fmt);
    if (!vk || !vkfc || !vkf || !desc)
        return AVERROR(EINVAL);
    if (hwfc->device_ctx
        && ((AVVulkanDeviceContext *) hwfc->device_ctx->hwctx)->act_dev != vk->act_dev)
        return AVERROR(EINVAL);
    planes = av_pix_fmt_count_planes(hwfc->sw_format);
    if (planes != fmt->nb_planes || planes > VT_VK_PLANES)
        return AVERROR(ENOTSUP);
    if ((vkfc->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0)
        return AVERROR(ENOTSUP);
    if (graphics_family(vk, &family) < 0)
        return AVERROR(ENOSYS);
    for (i = 0; i < planes; i++) {
        if (!vkf->img[i] || !vkf->sem[i]
            || (vkfc->format[i] != fmt->vk[i] && vkfc->format[i] != fmt->describe[i]))
            return AVERROR(ENOTSUP);
        /* A layout change would have to be published on the source semaphore.
           Leave that frame alone and download it instead. */
        if (vkf->layout[i] != VK_IMAGE_LAYOUT_GENERAL
            && vkf->layout[i] != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
            return AVERROR(ENOTSUP);
        if (vkf->queue_family[i] != VK_QUEUE_FAMILY_IGNORED && vkf->queue_family[i] != family)
            return AVERROR(ENOTSUP);
    }

    device_lock(device);
    locked = 1;
    for (i = 0; i < planes; i++) {
        int shift_w = i == 0 ? 0 : desc->log2_chroma_w;
        int shift_h = i == 0 ? 0 : desc->log2_chroma_h;
        int plane_w = AV_CEIL_RSHIFT(vulkan->width, shift_w);
        int plane_h = AV_CEIL_RSHIFT(vulkan->height, shift_h);
        int off_x = AV_CEIL_RSHIFT(vulkan->crop_left, shift_w);
        int off_y = AV_CEIL_RSHIFT(vulkan->crop_top, shift_h);
        int src_w = AV_CEIL_RSHIFT(hwfc->width, shift_w);
        int src_h = AV_CEIL_RSHIFT(hwfc->height, shift_h);
        int cv_w;
        int cv_h;

        if (CVPixelBufferIsPlanar(pixbuf)) {
            cv_w = (int) CVPixelBufferGetWidthOfPlane(pixbuf, (size_t) i);
            cv_h = (int) CVPixelBufferGetHeightOfPlane(pixbuf, (size_t) i);
        } else {
            cv_w = (int) CVPixelBufferGetWidth(pixbuf);
            cv_h = (int) CVPixelBufferGetHeight(pixbuf);
        }
        if (plane_w < 1 || plane_h < 1 || cv_w != plane_w || cv_h != plane_h
            || off_x + plane_w > src_w || off_y + plane_h > src_h) {
            err = AVERROR(ENOTSUP);
            goto done;
        }
        err = create_imported_image(procs,
                                    vk,
                                    textures,
                                    pixbuf,
                                    fmt,
                                    i,
                                    plane_w,
                                    plane_h,
                                    &dest_images[i],
                                    &dest_textures[i]);
        if (err < 0)
            goto done;
        src_layout[i] = (VkImageLayout) vkf->layout[i];
    }

    /* The command mutex is held through the fence wait so another thread cannot
       reset this command buffer. The device lock is dropped before the wait.
       Do not take the device lock while the command mutex is held. */
    pthread_mutex_lock(&s_cmd_mutex);
    err = copy_commands(procs, vk->act_dev, family, &cmd);
    if (err < 0) {
        pthread_mutex_unlock(&s_cmd_mutex);
        goto done;
    }
    {
        VkCommandBufferBeginInfo begin_info;

        memset(&begin_info, 0, sizeof(begin_info));
        begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (procs->begin_command_buffer(cmd, &begin_info) != VK_SUCCESS) {
            err = AVERROR_EXTERNAL;
            pthread_mutex_unlock(&s_cmd_mutex);
            goto done;
        }
        for (i = 0; i < planes; i++) {
            int shift_w = i == 0 ? 0 : desc->log2_chroma_w;
            int shift_h = i == 0 ? 0 : desc->log2_chroma_h;
            VkImageCopy region;

            barrier_image(procs,
                          cmd,
                          dest_images[i],
                          VK_IMAGE_LAYOUT_UNDEFINED,
                          VK_IMAGE_LAYOUT_GENERAL,
                          0,
                          VK_ACCESS_TRANSFER_WRITE_BIT);
            memset(&region, 0, sizeof(region));
            region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.srcSubresource.layerCount = 1;
            region.srcOffset.x = AV_CEIL_RSHIFT(vulkan->crop_left, shift_w);
            region.srcOffset.y = AV_CEIL_RSHIFT(vulkan->crop_top, shift_h);
            region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.dstSubresource.layerCount = 1;
            region.extent.width = (uint32_t) AV_CEIL_RSHIFT(vulkan->width, shift_w);
            region.extent.height = (uint32_t) AV_CEIL_RSHIFT(vulkan->height, shift_h);
            region.extent.depth = 1;
            procs->cmd_copy_image(cmd,
                                  vkf->img[i],
                                  src_layout[i],
                                  dest_images[i],
                                  VK_IMAGE_LAYOUT_GENERAL,
                                  1,
                                  &region);
            wait_sems[i] = vkf->sem[i];
            wait_values[i] = vkf->sem_value[i];
            wait_stages[i] = VK_PIPELINE_STAGE_TRANSFER_BIT;
        }
        if (procs->end_command_buffer(cmd) != VK_SUCCESS) {
            err = AVERROR_EXTERNAL;
            pthread_mutex_unlock(&s_cmd_mutex);
            goto done;
        }
        procs->get_device_queue(vk->act_dev, family, 0, &queue);
        {
            VkTimelineSemaphoreSubmitInfo timeline;
            VkSubmitInfo submit;

            memset(&timeline, 0, sizeof(timeline));
            timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
            timeline.waitSemaphoreValueCount = (uint32_t) planes;
            timeline.pWaitSemaphoreValues = wait_values;
            memset(&submit, 0, sizeof(submit));
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.pNext = &timeline;
            submit.waitSemaphoreCount = (uint32_t) planes;
            submit.pWaitSemaphores = wait_sems;
            submit.pWaitDstStageMask = wait_stages;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &cmd;
            if (procs->queue_submit(queue, 1, &submit, s_cmd_fence) != VK_SUCCESS) {
                err = AVERROR_EXTERNAL;
                pthread_mutex_unlock(&s_cmd_mutex);
                goto done;
            }
        }
    }
    device_unlock(device);
    locked = 0;
    if (procs->wait_for_fences(vk->act_dev, 1, &s_cmd_fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
        err = AVERROR_EXTERNAL;
    pthread_mutex_unlock(&s_cmd_mutex);

done:
    if (!locked)
        device_lock(device);
    for (i = 0; i < planes; i++) {
        if (dest_images[i])
            procs->destroy_image(vk->act_dev, dest_images[i], NULL);
    }
    device_unlock(device);
    for (i = 0; i < VT_VK_PLANES; i++) {
        if (dest_textures[i])
            CFRelease(dest_textures[i]);
    }
    CVMetalTextureCacheFlush(textures, 0);
    return err;
}

static CVPixelBufferPoolRef s_pixbuf_pool;
static int s_pool_width;
static int s_pool_height;
static OSType s_pool_format;
static pthread_mutex_t s_pool_mutex = PTHREAD_MUTEX_INITIALIZER;

static CVPixelBufferRef create_pixbuf(int width, int height, OSType cv_fmt)
{
    CVPixelBufferRef pixbuf = NULL;

    pthread_mutex_lock(&s_pool_mutex);
    if (!s_pixbuf_pool || s_pool_width != width || s_pool_height != height
        || s_pool_format != cv_fmt) {
        CFMutableDictionaryRef attrs;
        CFDictionaryRef iosurface;
        CFNumberRef width_num;
        CFNumberRef height_num;
        CFNumberRef format_num;
        int format_value = (int) cv_fmt;

        if (s_pixbuf_pool)
            CFRelease(s_pixbuf_pool);
        s_pixbuf_pool = NULL;
        width_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &width);
        height_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &height);
        format_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &format_value);
        attrs = CFDictionaryCreateMutable(kCFAllocatorDefault,
                                          0,
                                          &kCFTypeDictionaryKeyCallBacks,
                                          &kCFTypeDictionaryValueCallBacks);
        iosurface = CFDictionaryCreate(kCFAllocatorDefault,
                                       NULL,
                                       NULL,
                                       0,
                                       &kCFTypeDictionaryKeyCallBacks,
                                       &kCFTypeDictionaryValueCallBacks);
        if (attrs && iosurface && width_num && height_num && format_num) {
            CFDictionarySetValue(attrs, kCVPixelBufferWidthKey, width_num);
            CFDictionarySetValue(attrs, kCVPixelBufferHeightKey, height_num);
            CFDictionarySetValue(attrs, kCVPixelBufferPixelFormatTypeKey, format_num);
            CFDictionarySetValue(attrs, kCVPixelBufferIOSurfacePropertiesKey, iosurface);
            CFDictionarySetValue(attrs, kCVPixelBufferMetalCompatibilityKey, kCFBooleanTrue);
            if (CVPixelBufferPoolCreate(kCFAllocatorDefault, NULL, attrs, &s_pixbuf_pool)
                == kCVReturnSuccess) {
                s_pool_width = width;
                s_pool_height = height;
                s_pool_format = cv_fmt;
            } else {
                s_pixbuf_pool = NULL;
            }
        }
        if (width_num)
            CFRelease(width_num);
        if (height_num)
            CFRelease(height_num);
        if (format_num)
            CFRelease(format_num);
        if (iosurface)
            CFRelease(iosurface);
        if (attrs)
            CFRelease(attrs);
    }
    if (s_pixbuf_pool
        && CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, s_pixbuf_pool, &pixbuf)
               != kCVReturnSuccess)
        pixbuf = NULL;
    pthread_mutex_unlock(&s_pool_mutex);
    if (pixbuf && !CVPixelBufferGetIOSurface(pixbuf)) {
        CVPixelBufferRelease(pixbuf);
        return NULL;
    }
    return pixbuf;
}

static CVMetalTextureCacheRef texture_cache_for(AVBufferRef *device, const vt_vk_procs *procs)
{
    AVVulkanDeviceContext *vk = vulkan_ctx(device);
    VkExportMetalDeviceInfoEXT metal_device;
    VkExportMetalObjectsInfoEXT metal_info;
    CVMetalTextureCacheRef textures = NULL;

    if (!vk)
        return NULL;
    /* Callers overlap (preview and encode). Each returned cache is retained
       for that call. The global pointer keeps its own retain, so a device
       change can drop the global cache without freeing one still in use. */
    pthread_mutex_lock(&s_texture_mutex);
    if (s_texture_cache && s_texture_device == vk->act_dev) {
        CFRetain(s_texture_cache);
        textures = s_texture_cache;
        pthread_mutex_unlock(&s_texture_mutex);
        return textures;
    }
    if (s_texture_cache) {
        CVMetalTextureCacheFlush(s_texture_cache, 0);
        CFRelease(s_texture_cache);
    }
    s_texture_cache = NULL;
    s_texture_device = VK_NULL_HANDLE;
    pthread_mutex_unlock(&s_texture_mutex);

    memset(&metal_device, 0, sizeof(metal_device));
    memset(&metal_info, 0, sizeof(metal_info));
    metal_device.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_DEVICE_INFO_EXT;
    metal_info.sType = VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT;
    metal_info.pNext = &metal_device;
    device_lock(device);
    procs->export_metal(vk->act_dev, &metal_info);
    device_unlock(device);
    if (!metal_device.mtlDevice)
        return NULL;
    if (CVMetalTextureCacheCreate(kCFAllocatorDefault, NULL, metal_device.mtlDevice, NULL, &textures)
        != kCVReturnSuccess)
        return NULL;
    pthread_mutex_lock(&s_texture_mutex);
    if (s_texture_cache && s_texture_device == vk->act_dev) {
        CFRelease(textures);
        CFRetain(s_texture_cache);
        textures = s_texture_cache;
    } else {
        if (s_texture_cache) {
            CVMetalTextureCacheFlush(s_texture_cache, 0);
            CFRelease(s_texture_cache);
        }
        s_texture_cache = textures;
        s_texture_device = vk->act_dev;
        CFRetain(textures);
    }
    pthread_mutex_unlock(&s_texture_mutex);
    return textures;
}

int avformat_vulkan_frame_to_vt(AVBufferRef *device,
                                AVFrame *vulkan,
                                int full_range,
                                AVFrame **vt_out)
{
    AVHWFramesContext *hwfc;
    const vt_vk_format *fmt;
    vt_vk_procs procs;
    CVPixelBufferRef pixbuf = NULL;
    CVMetalTextureCacheRef textures = NULL;
    AVFrame *out = NULL;
    enum AVPixelFormat sw;
    int full;
    uint32_t cv_fmt;
    int err = 0;
    static int logged_cpu;

    if (vt_out)
        *vt_out = NULL;
    if (!device || !vulkan || !vt_out || vulkan->format != AV_PIX_FMT_VULKAN
        || !vulkan->hw_frames_ctx || vulkan->width < 1 || vulkan->height < 1)
        return AVERROR(EINVAL);
    if (!avformat_vulkan_has_metal_objects(device))
        return AVERROR(ENOSYS);

    hwfc = (AVHWFramesContext *) vulkan->hw_frames_ctx->data;
    sw = hwfc->sw_format;
    full = vulkan->color_range == AVCOL_RANGE_JPEG
           || (vulkan->color_range != AVCOL_RANGE_MPEG && full_range);
    cv_fmt = av_map_videotoolbox_format_from_pixfmt2(sw, full);
    if (!cv_fmt && sw == AV_PIX_FMT_RGBAF16)
        cv_fmt = kCVPixelFormatType_64RGBAHalf;
    if (!cv_fmt)
        return AVERROR(ENOTSUP);
    pixbuf = create_pixbuf(vulkan->width, vulkan->height, cv_fmt);
    if (!pixbuf)
        return AVERROR_EXTERNAL;

    fmt = format_for_sw(sw);
    if (fmt && load_procs(vulkan_ctx(device), &procs) == 0) {
        textures = texture_cache_for(device, &procs);
        if (textures)
            err = gpu_copy_to_pixbuf(device, &procs, textures, vulkan, pixbuf, fmt);
        else
            err = AVERROR(ENOSYS);
    } else {
        err = AVERROR(ENOTSUP);
    }
    if (textures)
        CFRelease(textures);
    if (err < 0) {
        if (!logged_cpu) {
            logged_cpu = 1;
            mlt_log_warning(NULL,
                            "Vulkan frame was downloaded; GPU copy onto the CVPixelBuffer was not "
                            "available\n");
        }
        err = download_to_pixbuf(vulkan, pixbuf);
        if (err < 0)
            goto fail;
    }
    out = av_frame_alloc();
    if (!out) {
        err = AVERROR(ENOMEM);
        goto fail;
    }
    out->buf[0] = av_buffer_create((uint8_t *) pixbuf, sizeof(pixbuf), release_cv_buffer, NULL, 0);
    if (!out->buf[0]) {
        err = AVERROR(ENOMEM);
        goto fail;
    }
    pixbuf = NULL;
    out->data[3] = out->buf[0]->data;
    out->format = AV_PIX_FMT_VIDEOTOOLBOX;
    out->width = vulkan->width;
    out->height = vulkan->height;
    if (av_frame_copy_props(out, vulkan) < 0) {
        err = AVERROR(ENOMEM);
        goto fail;
    }
    out->format = AV_PIX_FMT_VIDEOTOOLBOX;
    out->width = vulkan->width;
    out->height = vulkan->height;
    if (vulkan->color_range == AVCOL_RANGE_UNSPECIFIED)
        out->color_range = full ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
    av_vt_pixbuf_set_attachments(NULL, (CVPixelBufferRef) out->data[3], out);
    *vt_out = out;
    return 0;

fail:
    if (pixbuf)
        CVPixelBufferRelease(pixbuf);
    av_frame_free(&out);
    return err;
}

static AVBufferRef *preview_device(void)
{
    mlt_properties published = mlt_properties_get_data(mlt_global_properties(),
                                                       "placebo.vulkan",
                                                       NULL);
    void *device = published ? mlt_properties_get_data(published, "device", NULL) : NULL;
    AVBufferRef *ref = NULL;

    if (!device)
        return NULL;
    pthread_mutex_lock(&s_preview_device_mutex);
    if (s_preview_device) {
        AVVulkanDeviceContext *vk = ((AVHWDeviceContext *) s_preview_device->data)->hwctx;
        if (!vk || vk->act_dev != (VkDevice) device)
            av_buffer_unref(&s_preview_device);
    }
    if (!s_preview_device)
        s_preview_device = avformat_vulkan_adopt_placebo(0, 0);
    if (s_preview_device)
        ref = av_buffer_ref(s_preview_device);
    pthread_mutex_unlock(&s_preview_device_mutex);
    return ref;
}

/* The wrapped display image is not allocated from this pool. The context only
   describes the copy, so one context is reused until the size or format changes. */
static int preview_frames(
    AVBufferRef *device, const mlt_vulkan_image *image, int coded_w, int coded_h, AVBufferRef **out)
{
    AVVulkanDeviceContext *vk = vulkan_ctx(device);
    VkFormat format = (VkFormat) image->planes[0].format;
    int err = 0;

    *out = NULL;
    if (!vk)
        return AVERROR(EINVAL);
    pthread_mutex_lock(&s_preview_frames_mutex);
    if (s_preview_frames) {
        AVHWFramesContext *hwfc = (AVHWFramesContext *) s_preview_frames->data;
        AVVulkanFramesContext *vkfc = hwfc->hwctx;
        AVVulkanDeviceContext *cached = hwfc->device_ctx ? hwfc->device_ctx->hwctx : NULL;

        if (!cached || cached->act_dev != vk->act_dev || hwfc->width != coded_w
            || hwfc->height != coded_h || !vkfc || vkfc->format[0] != format)
            av_buffer_unref(&s_preview_frames);
    }
    if (!s_preview_frames) {
        AVHWFramesContext *hwfc;
        AVVulkanFramesContext *vkfc;

        err = avformat_vulkan_alloc_input_frames(device, image, coded_w, coded_h, &s_preview_frames);
        if (err < 0) {
            pthread_mutex_unlock(&s_preview_frames_mutex);
            return err;
        }
        hwfc = (AVHWFramesContext *) s_preview_frames->data;
        vkfc = hwfc->hwctx;
        vkfc->format[0] = format;
        vkfc->usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    *out = av_buffer_ref(s_preview_frames);
    pthread_mutex_unlock(&s_preview_frames_mutex);
    if (!*out)
        return AVERROR(ENOMEM);
    return 0;
}

static int image_to_pixbuf(mlt_vulkan_image *image, void **pixbuf)
{
    AVBufferRef *device;
    AVBufferRef *frames = NULL;
    AVFrame *frame = NULL;
    AVFrame *vt = NULL;
    vulkan_wrap_owner *owner = NULL;
    int coded_w = 0;
    int coded_h = 0;
    int err;
    static int logged;

    if (pixbuf)
        *pixbuf = NULL;
    if (!image || !pixbuf || image->nb_planes < 1 || !image->planes[0].image)
        return AVERROR(EINVAL);
    device = preview_device();
    if (!device)
        return AVERROR(ENOSYS);
    if (!avformat_vulkan_has_metal_objects(device)) {
        av_buffer_unref(&device);
        return AVERROR(ENOSYS);
    }

    avformat_vulkan_coded_size(image, &coded_w, &coded_h);
    err = preview_frames(device, image, coded_w, coded_h, &frames);
    if (err < 0) {
        av_buffer_unref(&device);
        return err;
    }
    err = avformat_vulkan_wrap_image(image, frames, AVCOL_SPC_RGB, 1, &frame, &owner);
    if (err < 0)
        goto done;
    err = avformat_vulkan_frame_to_vt(device, frame, 1, &vt);
    if (err < 0 || !vt || !vt->data[3]) {
        if (err >= 0)
            err = AVERROR(EINVAL);
        goto done;
    }
    CVPixelBufferRetain((CVPixelBufferRef) vt->data[3]);
    *pixbuf = vt->data[3];
    if (!logged) {
        logged = 1;
        mlt_log_info(NULL,
                     "Vulkan preview copied a %dx%d picture onto a CVPixelBuffer\n",
                     vt->width,
                     vt->height);
    }
    err = 0;

done:
    av_frame_free(&vt);
    avformat_vulkan_release_input_frame(frame, owner, image);
    av_buffer_unref(&frames);
    av_buffer_unref(&device);
    return err;
}

#endif /* HAVE_FFMPEG_VULKAN_QF */

#if !HAVE_FFMPEG_VULKAN_QF

avformat_vt_vulkan *avformat_vt_vulkan_new(void)
{
    return NULL;
}

void avformat_vt_vulkan_close(avformat_vt_vulkan *cache)
{
    (void) cache;
}

int avformat_vulkan_has_metal_objects(struct AVBufferRef *device)
{
    (void) device;
    return 0;
}

int avformat_vt_frame_to_vulkan(avformat_vt_vulkan *cache,
                                struct AVFrame *vt_frame,
                                struct AVFrame **vulkan_out)
{
    (void) cache;
    (void) vt_frame;
    if (vulkan_out)
        *vulkan_out = NULL;
    return AVERROR(ENOSYS);
}

int avformat_vulkan_frame_to_vt(struct AVBufferRef *device,
                                struct AVFrame *vulkan,
                                int full_range,
                                struct AVFrame **vt_out)
{
    (void) device;
    (void) vulkan;
    (void) full_range;
    if (vt_out)
        *vt_out = NULL;
    return AVERROR(ENOSYS);
}

static int image_to_pixbuf(mlt_vulkan_image *image, void **pixbuf)
{
    (void) image;
    if (pixbuf)
        *pixbuf = NULL;
    return AVERROR(ENOSYS);
}

void avformat_vt_vulkan_device_cleanup(void) {}

#endif

static const mlt_vulkan_metal_api s_metal_api = {
    .size = sizeof(mlt_vulkan_metal_api),
    .image_to_pixbuf = image_to_pixbuf,
};

const mlt_vulkan_metal_api *avformat_vulkan_metal_api(void)
{
#if HAVE_FFMPEG_VULKAN_QF
    return &s_metal_api;
#else
    return NULL;
#endif
}
