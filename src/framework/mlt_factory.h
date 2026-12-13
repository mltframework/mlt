/**
 * \file mlt_factory.h
 * \brief the factory method interfaces
 *
 * Copyright (C) 2003-2021 Meltytech, LLC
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

#ifndef MLT_FACTORY_H
#define MLT_FACTORY_H

#include "mlt_export.h"
#include "mlt_profile.h"
#include "mlt_repository.h"
#include "mlt_types.h"

/**
 * \envvar \em MLT_PRODUCER the name of a default producer often used by other services, defaults to "loader"
 * \envvar \em MLT_CONSUMER the name of a default consumer, defaults to "sdl2" followed by "sdl"
 * \envvar \em MLT_TEST_CARD the name of a producer or file to be played when nothing is available (all tracks blank)
 * \envvar \em MLT_DATA overrides the default full path to the MLT and module supplemental data files, defaults to \p PREFIX_DATA
 * \envvar \em MLT_PROFILE selects the default mlt_profile_s, defaults to "dv_pal"
 * \envvar \em MLT_REPOSITORY overrides the default location of the plugin modules, defaults to \p PREFIX_LIB.
 * MLT_REPOSITORY is ignored on Windows and OS X relocatable builds.
 * \envvar \em MLT_PRESETS_PATH overrides the default full path to the properties preset files, defaults to \p MLT_DATA/presets
 * \envvar \em MLT_REPOSITORY_DENY colon separated list of modules to skip. Example: libmltplus:libmltavformat:libmltfrei0r
 * In case both qt5 and qt6 modules are found and none of both is blocked by MLT_REPOSITORY_DENY, qt6 will be blocked
 * \event \em producer-create-request fired when mlt_factory_producer is called;
 *   the event data is a pointer to mlt_factory_event_data
 * \event \em producer-create-done fired when a producer registers itself;
 *	 the event data is a pointer to mlt_factory_event_data
 * \event \em filter-create-request fired when mlt_factory_filter is called;
 *   the event data is a pointer to mlt_factory_event_data
 * \event \em filter-create-done fired when a filter registers itself;
 *   the event data is a pointer to mlt_factory_event_data
 * \event \em transition-create-request fired when mlt_factory_transition is called;
 *   the event data is a pointer to mlt_factory_event_data
 * \event \em transition-create-done fired when a transition registers itself;
 *   the event data is a pointer to mlt_factory_event_data
 * \event \em consumer-create-request fired when mlt_factory_consumer is called;
 *   the event data is a pointer to mlt_factory_event_data
 * \event \em consumer-create-done fired when a consumer registers itself;
 *   the event data is a pointer to mlt_factory_event_data
 * \event \em link-create-request fired when mlt_factory_link is called;
 *   the event data is a pointer to mlt_factory_event_data
 * \event \em link-create-done fired when a link registers itself;
 *   the event data is a pointer to mlt_factory_event_data
 */

MLT_EXPORT mlt_repository mlt_factory_init(const char *directory);
MLT_EXPORT mlt_repository mlt_factory_repository();
MLT_EXPORT const char *mlt_factory_directory();
MLT_EXPORT char *mlt_environment(const char *name);
MLT_EXPORT int mlt_environment_set(const char *name, const char *value);
MLT_EXPORT mlt_properties mlt_factory_event_object();
MLT_EXPORT mlt_producer mlt_factory_producer(mlt_profile profile,
                                             const char *service,
                                             const void *resource);
MLT_EXPORT mlt_filter mlt_factory_filter(mlt_profile profile,
                                         const char *service,
                                         const void *input);
MLT_EXPORT mlt_link mlt_factory_link(const char *service, const void *input);
MLT_EXPORT mlt_transition mlt_factory_transition(mlt_profile profile,
                                                 const char *service,
                                                 const void *input);
MLT_EXPORT mlt_consumer mlt_factory_consumer(mlt_profile profile,
                                             const char *service,
                                             const void *input);
MLT_EXPORT void mlt_factory_register_for_clean_up(void *ptr, mlt_destructor destructor);
MLT_EXPORT void mlt_factory_close();

/** The process-wide properties object.
 *
 * Modules publish entries here for other modules. These four are retrieved
 * with mlt_properties_get_data().
 *
 * \properties \em mlt.convert.vulkan an mlt_convert_image that turns an
 * mlt_image_vulkan frame into a CPU image. The placebo module sets it when it
 * loads, and mlt_frame_get_image calls it.
 * \properties \em placebo.vulkan an mlt_properties holding the shared Vulkan
 * device. The placebo module sets it after the device is created and removes
 * it before the device is destroyed. The Vulkan handles are not owned. It is
 * absent when the GPU is not Vulkan.
 * Data keys of that object, read with mlt_properties_get_data(): instance
 * (VkInstance), phys_dev (VkPhysicalDevice), device (VkDevice), get_proc_addr
 * (PFN_vkGetInstanceProcAddr; when the device uses internally synchronized
 * queues and vkGetDeviceQueue2 is available, this wraps the loader so that
 * call receives the queue-creation flag), features (VkPhysicalDeviceFeatures2),
 * inst_extensions, dev_extensions, lock_queue, unlock_queue, lock_ctx,
 * export_api (mlt_vulkan_export_api; see mlt_vulkan_export.h), and, on Apple
 * when that display render exists, metal_display (mlt_vulkan_display_api; see
 * mlt_vulkan_metal.h).
 * Integer keys of that object, read with mlt_properties_get_int():
 * nb_inst_extensions, nb_dev_extensions, queue_graphics_index,
 * queue_graphics_count, queue_compute_index, queue_compute_count,
 * queue_transfer_index, queue_transfer_count, queue_decode_index,
 * queue_decode_count, queue_encode_index, queue_encode_count.
 * queue_decode_index and queue_encode_index are -1 when the device has no
 * queue of that kind.
 * \properties \em placebo.resolution_scale parameters that change with the
 * consumer resolution, loaded from placebo/resolution_scale.yml
 * \properties \em avformat.vulkan_metal a pointer to mlt_vulkan_metal_api. The
 * avformat module publishes it on Apple when a Vulkan image can be copied onto
 * a CVPixelBuffer. image_to_pixbuf retains that buffer, and the caller releases
 * it. See mlt_vulkan_metal.h.
 */

MLT_EXPORT mlt_properties mlt_global_properties();

/** The event data for all factory-related events */

typedef struct
{
    const char *name;  /**< the name of the service requested */
    const void *input; /**< an argument supplied to initialize the service, typically a string */
    void *service;     /**< the service being created */
} mlt_factory_event_data;

#endif
