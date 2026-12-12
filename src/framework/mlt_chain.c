/**
 * \file mlt_chain.c
 * \brief link service class
 * \see mlt_chain_s
 *
 * Copyright (C) 2020-2026 Meltytech, LLC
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

#include "mlt_chain.h"
#include "mlt_factory.h"
#include "mlt_frame.h"
#include "mlt_log.h"
#include "mlt_tokeniser.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** \brief private service definition */

typedef struct
{
    int link_count;
    int link_size;
    mlt_link *links;
    mlt_producer source;
    mlt_profile source_profile;
    mlt_properties source_parameters;
    mlt_producer begin;
    mlt_link frc;
    int relink_required;
} mlt_chain_base;

/* Forward references to static methods.
*/

static int producer_get_frame(mlt_producer parent, mlt_frame_ptr frame, int index);
static int producer_probe(mlt_producer parent);
static void relink_chain(mlt_chain self);
static void chain_property_changed(mlt_service owner, mlt_chain self, char *name);
static void source_property_changed(mlt_service owner, mlt_chain self, char *name);

/** Construct a chain.
 *
 * \public \memberof mlt_chain_s
 * \return the new chain
 */

mlt_chain mlt_chain_init(mlt_profile profile)
{
    mlt_chain self = calloc(1, sizeof(struct mlt_chain_s));
    if (self != NULL) {
        mlt_producer producer = &self->parent;
        if (mlt_producer_init(producer, self) == 0) {
            mlt_properties properties = MLT_PRODUCER_PROPERTIES(producer);

            mlt_properties_set(properties, "mlt_type", "chain");
            mlt_properties_clear(properties, "resource");
            mlt_properties_clear(properties, "mlt_service");
            mlt_properties_clear(properties, "in");
            mlt_properties_clear(properties, "out");
            mlt_properties_clear(properties, "length");

            producer->get_frame = producer_get_frame;
            producer->close = (mlt_destructor) mlt_chain_close;
            producer->close_object = self;

            mlt_properties_set_data(properties, "mlt_producer_probe", producer_probe, 0, NULL, NULL);

            mlt_service_set_profile(MLT_CHAIN_SERVICE(self), profile);

            // Generate local space
            self->local = calloc(1, sizeof(mlt_chain_base));
            mlt_chain_base *base = self->local;
            base->source_profile = NULL;

            // Listen to property changes to pass along to the source
            mlt_events_listen(MLT_CHAIN_PROPERTIES(self),
                              self,
                              "property-changed",
                              (mlt_listener) chain_property_changed);
        } else {
            free(self);
            self = NULL;
        }
    }
    return self;
}

/** Set the source producer.
 *
 * \public \memberof mlt_chain_s
 * \param self a chain
 * \param source the new source producer
 */

void mlt_chain_set_source(mlt_chain self, mlt_producer source)
{
    int error = self == NULL || source == NULL;
    if (error == 0) {
        mlt_chain_base *base = self->local;
        mlt_properties source_properties = MLT_PRODUCER_PROPERTIES(source);
        int n = 0;
        int i = 0;

        // Clean up from previous source
        mlt_producer_close(base->source);
        mlt_properties_close(base->source_parameters);
        mlt_profile_close(base->source_profile);

        // Save the source producer
        base->source = source;
        mlt_properties_inc_ref(source_properties);

        // Save the native source producer frame rate
        base->source_profile = mlt_profile_clone(mlt_service_profile(MLT_CHAIN_SERVICE(self)));
        mlt_frame frame = NULL;
        if (!mlt_properties_get_int(MLT_CHAIN_PROPERTIES(self), "_consumer_project_profile")
            && (!mlt_properties_exists(source_properties, "meta.media.frame_rate_num")
                || !mlt_properties_exists(source_properties, "meta.media.frame_rate_den"))) {
            mlt_service_get_frame(MLT_PRODUCER_SERVICE(source), &frame, 0);
            mlt_frame_close(frame);
        }
        if (mlt_properties_get_int(source_properties, "meta.media.frame_rate_num") > 0
            && mlt_properties_get_int(source_properties, "meta.media.frame_rate_den") > 0) {
            base->source_profile->frame_rate_num
                = mlt_properties_get_int(source_properties, "meta.media.frame_rate_num");
            base->source_profile->frame_rate_den
                = mlt_properties_get_int(source_properties, "meta.media.frame_rate_den");
        }

        // Create a list of all parameters used by the source producer so that
        // they can be passed between the source producer and this chain.
        base->source_parameters = mlt_properties_new();
        mlt_repository repository = mlt_factory_repository();
        const char *service_name = mlt_properties_get(source_properties, "mlt_service");
        char *source_metadata_name = strdup(service_name ? service_name : "");
        // If the service name ends in "-novalidate", then drop the ending and search for the metadata of the main service.
        // E.g. "avformat-novalidate" -> "avformat"
        char *novalidate_ptr = strstr(source_metadata_name, "-novalidate");
        if (novalidate_ptr)
            *novalidate_ptr = '\0';
        mlt_properties source_metadata = mlt_repository_metadata(repository,
                                                                 mlt_service_producer_type,
                                                                 source_metadata_name);
        free(source_metadata_name);
        if (source_metadata) {
            mlt_properties params = (mlt_properties) mlt_properties_get_data(source_metadata,
                                                                             "parameters",
                                                                             NULL);
            if (params) {
                n = mlt_properties_count(params);
                for (i = 0; i < n; i++) {
                    mlt_properties param = (mlt_properties)
                        mlt_properties_get_data(params, mlt_properties_get_name(params, i), NULL);
                    char *identifier = mlt_properties_get(param, "identifier");
                    if (identifier) {
                        // Set the value to 1 to indicate the parameter exists.
                        mlt_properties_set_int(base->source_parameters, identifier, 1);
                    }
                }
            }
        }

        // Pass parameters and properties from the source producer to this chain.
        // Some properties may have been set during source initialization.
        n = mlt_properties_count(source_properties);
        mlt_events_block(MLT_CHAIN_PROPERTIES(self), self);
        for (i = 0; i < n; i++) {
            char *name = mlt_properties_get_name(source_properties, i);
            if (mlt_properties_get_int(base->source_parameters, name)
                || !strcmp(name, "mlt_service") || !strcmp(name, "_mlt_service_hidden")
                || !strcmp(name, "seekable") || !strcmp(name, "creation_time")
                || !strncmp(name, "meta.", 5)) {
                mlt_properties_pass_property(MLT_CHAIN_PROPERTIES(self), source_properties, name);
            }
        }
        // If a length has not been specified for this chain, copy in/out/length from the source producer
        if (!mlt_producer_get_length(MLT_CHAIN_PRODUCER(self))) {
            mlt_properties_set_position(MLT_CHAIN_PROPERTIES(self),
                                        "length",
                                        mlt_producer_get_length(base->source));
            mlt_producer_set_in_and_out(MLT_CHAIN_PRODUCER(self),
                                        mlt_producer_get_in(base->source),
                                        mlt_producer_get_out(base->source));
        }
        mlt_events_unblock(MLT_CHAIN_PROPERTIES(self), self);

        // Monitor property changes from the source to pass to the chain.
        mlt_events_listen(source_properties,
                          self,
                          "property-changed",
                          (mlt_listener) source_property_changed);

        // This chain will control the speed and in/out
        // The consumer saves and configures its source when playback is enabled.
        if (!mlt_properties_get_int(MLT_CHAIN_PROPERTIES(self), "_consumer_project_profile")) {
            mlt_producer_set_speed(base->source, 0.0);
            // Approximate infinite length
            mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(base->source), "length", 0x7fffffff);
            mlt_producer_set_in_and_out(base->source, 0, mlt_producer_get_length(base->source) - 1);
        }

        // Reconfigure the chain
        base->relink_required = 1;
        mlt_events_fire(MLT_CHAIN_PROPERTIES(self), "chain-changed", mlt_event_data_none());
    }
}

/** Get the source producer.
 *
 * \public \memberof mlt_chain_s
 * \param self a chain
 * \return the source producer
 */

extern mlt_producer mlt_chain_get_source(mlt_chain self)
{
    mlt_producer source = NULL;
    if (self && self->local) {
        mlt_chain_base *base = self->local;
        source = base->source;
    }
    return source;
}

/** Attach a link.
 *
 * \public \memberof mlt_chain_s
 * \param self a chain
 * \param link the link to attach
 * \return true if there was an error
 */

int mlt_chain_attach(mlt_chain self, mlt_link link)
{
    int error = self == NULL || link == NULL;
    if (error == 0) {
        int i = 0;
        mlt_chain_base *base = self->local;

        for (i = 0; error == 0 && i < base->link_count; i++)
            if (base->links[i] == link)
                error = 1;

        if (error == 0) {
            if (base->link_count == base->link_size) {
                base->link_size += 10;
                base->links = realloc(base->links, base->link_size * sizeof(mlt_link));
            }

            if (base->links != NULL) {
                mlt_properties_inc_ref(MLT_LINK_PROPERTIES(link));
                mlt_properties_set_data(MLT_LINK_PROPERTIES(link), "chain", self, 0, NULL, NULL);
                base->links[base->link_count++] = link;
                base->relink_required = 1;
                mlt_events_fire(MLT_CHAIN_PROPERTIES(self), "chain-changed", mlt_event_data_none());
            } else {
                error = 2;
            }
        }
    }
    return error;
}

/** Detach a link.
 *
 * \public \memberof mlt_chain_s
 * \param self a chain
 * \param link the link to detach
 * \return true if there was an error
 */

int mlt_chain_detach(mlt_chain self, mlt_link link)
{
    int error = self == NULL || link == NULL;
    if (error == 0) {
        int i = 0;
        mlt_chain_base *base = self->local;

        for (i = 0; i < base->link_count; i++)
            if (base->links[i] == link)
                break;

        if (i < base->link_count) {
            base->links[i] = NULL;
            for (i++; i < base->link_count; i++)
                base->links[i - 1] = base->links[i];
            base->link_count--;
            mlt_link_close(link);
            base->relink_required = 1;
            mlt_events_fire(MLT_CHAIN_PROPERTIES(self), "chain-changed", mlt_event_data_none());
        }
    }
    return error;
}

/** Get the number of links attached.
 *
 * \public \memberof mlt_chain_s
 * \param self a chain
 * \return the number of attached links or -1 if there was an error
 */

int mlt_chain_link_count(mlt_chain self)
{
    int result = -1;
    if (self) {
        mlt_chain_base *base = self->local;
        result = base->link_count;
    }
    return result;
}

/** Reorder the attached links.
 *
 * \public \memberof mlt_chain_s
 * \param self a chain
 * \param from the current index value of the link to move
 * \param to the new index value for the link specified in \p from
 * \return true if there was an error
 */

int mlt_chain_move_link(mlt_chain self, int from, int to)
{
    int error = -1;
    if (self) {
        mlt_chain_base *base = self->local;
        if (from < 0)
            from = 0;
        if (from >= base->link_count)
            from = base->link_count - 1;
        if (to < 0)
            to = 0;
        if (to >= base->link_count)
            to = base->link_count - 1;
        if (from != to && base->link_count > 1) {
            mlt_link link = base->links[from];
            int i;
            if (from > to) {
                for (i = from; i > to; i--)
                    base->links[i] = base->links[i - 1];
            } else {
                for (i = from; i < to; i++)
                    base->links[i] = base->links[i + 1];
            }
            base->links[to] = link;
            base->relink_required = 1;
            mlt_events_fire(MLT_CHAIN_PROPERTIES(self), "chain-changed", mlt_event_data_none());
            error = 0;
        }
    }
    return error;
}

/** Retrieve an attached link.
 *
 * \public \memberof mlt_chain_s
 * \param self a chain
 * \param index which one of potentially multiple links
 * \return the link or null if there was an error
 */

mlt_link mlt_chain_link(mlt_chain self, int index)
{
    mlt_link link = NULL;
    if (self != NULL) {
        mlt_chain_base *base = self->local;
        if (index >= 0 && index < base->link_count)
            link = base->links[index];
    }
    return link;
}

/** Close the chain and free its resources.
 *
 * \public \memberof mlt_chain_s
 * \param self a chain
 */

void mlt_chain_close(mlt_chain self)
{
    if (self != NULL && mlt_properties_dec_ref(MLT_CHAIN_PROPERTIES(self)) <= 0) {
        int i = 0;
        mlt_chain_base *base = self->local;
        mlt_events_block(MLT_CHAIN_PROPERTIES(self), self);
        for (i = 0; i < base->link_count; i++)
            mlt_link_close(base->links[i]);
        free(base->links);
        mlt_producer_close(base->source);
        mlt_properties_close(base->source_parameters);
        mlt_profile_close(base->source_profile);
        mlt_link_close(base->frc);
        free(base);
        self->parent.close = NULL;
        mlt_producer_close(&self->parent);
        free(self);
    }
}

/* A normalizer that already fits and pads sets _loader_no_resize so a second
   resizer is not attached. Matches producer_loader.c. */
static int chain_skips_resize(mlt_chain self, int count)
{
    for (int i = 0; i < count; i++) {
        mlt_link link = mlt_chain_link(self, i);
        if (link && mlt_properties_get_int(MLT_LINK_PROPERTIES(link), "_loader_no_resize"))
            return 1;
    }
    return 0;
}

/** Attach normalizer links.
 *
 * \public \memberof mlt_chain_s
 * \param self a chain
 */

extern void mlt_chain_attach_normalizers(mlt_chain self)
{
    if (!self)
        return;

    if (mlt_chain_link_count(self)
        && mlt_properties_get_int(MLT_LINK_PROPERTIES(mlt_chain_link(self, 0)), "_loader")) {
        // Chain already has normalizers
        return;
    }

    mlt_chain_base *base = self->local;

    // Remove any normalizer filters on the source
    for (int i = 0; i < mlt_service_filter_count(MLT_PRODUCER_SERVICE(base->source)); i++) {
        mlt_filter filter = mlt_service_filter(MLT_PRODUCER_SERVICE(base->source), i);
        if (filter && mlt_properties_get_int(MLT_FILTER_PROPERTIES(filter), "_loader") == 1) {
            mlt_service_detach(MLT_PRODUCER_SERVICE(base->source), filter);
            i--;
        }
    }

    // Remove any normalizer filters on this chain
    for (int i = 0; i < mlt_service_filter_count(MLT_CHAIN_SERVICE(self)); i++) {
        mlt_filter filter = mlt_service_filter(MLT_CHAIN_SERVICE(self), i);
        if (filter && mlt_properties_get_int(MLT_FILTER_PROPERTIES(filter), "_loader") == 1) {
            mlt_service_detach(MLT_CHAIN_SERVICE(self), filter);
            i--;
        }
    }

    static mlt_properties normalisers = NULL;

    mlt_tokeniser tokenizer = mlt_tokeniser_init();

    // We only need to load the normalising properties once
    if (normalisers == NULL) {
        char temp[PATH_MAX];
        snprintf(temp, PATH_MAX, "%s/chain_normalizers.ini", mlt_environment("MLT_DATA"));
        normalisers = mlt_properties_load(temp);
        if (normalisers)
            mlt_factory_register_for_clean_up(normalisers, (mlt_destructor) mlt_properties_close);
        else
            mlt_log_error(NULL, "Failed to load normalizers from %s\n", temp);
    }

    // Apply normalisers
    int norm_count = 0;
    for (int i = 0; i < mlt_properties_count(normalisers); i++) {
        const char *key = mlt_properties_get_name(normalisers, i);
        if (key && !strcmp(key, "resizer") && chain_skips_resize(self, norm_count))
            continue;
        char *value = mlt_properties_get_value(normalisers, i);
        mlt_tokeniser_parse_new(tokenizer, value, ",");
        for (int j = 0; j < mlt_tokeniser_count(tokenizer); j++) {
            char *id = strdup(mlt_tokeniser_get_string(tokenizer, j));
            char *arg = strchr(id, ':');
            if (arg != NULL)
                *arg++ = '\0';
            mlt_link link = mlt_factory_link(id, arg);
            free(id);
            if (link) {
                mlt_properties_set_int(MLT_LINK_PROPERTIES(link), "_loader", 1);
                mlt_chain_attach(self, link);
                mlt_chain_move_link(self, mlt_chain_link_count(self) - 1, norm_count);
                norm_count++;
                break;
            }
        }
    }

    mlt_tokeniser_close(tokenizer);
}

static int producer_get_frame(mlt_producer parent, mlt_frame_ptr frame, int index)
{
    int result = 1;
    if (parent && parent->child) {
        mlt_chain self = parent->child;
        if (self) {
            mlt_chain_base *base = self->local;
            if (base->relink_required) {
                relink_chain(self);
                base->relink_required = 0;
            }
            mlt_producer_seek(base->begin, mlt_producer_frame(parent));
            result = mlt_service_get_frame(MLT_PRODUCER_SERVICE(base->begin), frame, index);
            mlt_producer_prepare_next(parent);
        }
    }
    return result;
}

static int producer_probe(mlt_producer parent)
{
    if (parent && parent->child) {
        mlt_chain self = parent->child;
        mlt_chain_base *base = self->local;
        if (base && base->source) {
            return mlt_producer_probe(base->source);
        }
    }
    return 1;
}

static void relink_chain(mlt_chain self)
{
    mlt_chain_base *base = self->local;
    mlt_profile profile = mlt_service_profile(MLT_CHAIN_SERVICE(self));
    int i = 0;
    int frc_link = 0;

    if (!base->source) {
        return;
    }

    mlt_link_close(base->frc);
    base->frc = NULL;

    for (i = 0; i < base->link_count; i++) {
        if (mlt_properties_get_int(MLT_LINK_PROPERTIES(base->links[i]), "_frc")) {
            // A link will perform frame rate conversion.
            frc_link = 1;
            break;
        }
    }

    if (mlt_properties_get_int(MLT_PRODUCER_PROPERTIES(base->source), "static_profile")) {
        // The producer does not support changing profile
        if (!frc_link) {
            // There are no links that can convert frame rate
            double chain_fps = mlt_producer_get_fps(MLT_CHAIN_PRODUCER(self));
            double source_fps = mlt_producer_get_fps(base->source);
            if (fabs(chain_fps - source_fps) > 0.001) {
                // The link frame rate does not match the chain frame rate
                // A time remap link with no parameters can perform frame rate conversion
                base->frc = mlt_factory_link("timeremap", NULL);
            }
        }
    } else if (frc_link && base->source_profile
               && !mlt_properties_get_int(MLT_CHAIN_PROPERTIES(self), "_consumer_project_profile")) {
        // Set the producer to be in native frame rate
        mlt_service_set_profile(MLT_PRODUCER_SERVICE(base->source), base->source_profile);
    } else {
        // The producer can operate in the final frame rate.
        mlt_service_set_profile(MLT_PRODUCER_SERVICE(base->source), profile);
    }

    base->begin = base->source;
    if (base->frc) {
        mlt_link_connect_next(base->frc, base->begin, profile);
        base->begin = MLT_LINK_PRODUCER(base->frc);
    }
    for (i = 0; i < base->link_count; i++) {
        mlt_link_connect_next(base->links[i], base->begin, profile);
        base->begin = MLT_LINK_PRODUCER(base->links[i]);
    }
}

static void chain_property_changed(mlt_service owner, mlt_chain self, char *name)
{
    mlt_chain_base *base = self->local;
    if (!base->source)
        return;
    if (mlt_properties_get_int(base->source_parameters, name) || !strncmp(name, "meta.", 5)) {
        // Pass parameter changes from this chain to the encapsulated source producer.
        mlt_properties chain_properties = MLT_CHAIN_PROPERTIES(self);
        mlt_properties source_properties = MLT_PRODUCER_PROPERTIES(base->source);
        mlt_events_block(source_properties, self);
        mlt_properties_pass_property(source_properties, chain_properties, name);
        mlt_events_unblock(source_properties, self);
    }
}

static void source_property_changed(mlt_service owner, mlt_chain self, char *name)
{
    mlt_chain_base *base = self->local;
    if (mlt_properties_get_int(base->source_parameters, name) || !strncmp(name, "meta.", 5)) {
        // The source producer might change its own parameters.
        // Pass those changes to this producer.
        mlt_properties chain_properties = MLT_CHAIN_PROPERTIES(self);
        mlt_properties source_properties = MLT_PRODUCER_PROPERTIES(base->source);
        mlt_events_block(chain_properties, self);
        mlt_properties_pass_property(chain_properties, source_properties, name);
        mlt_events_unblock(chain_properties, self);
    }
}
