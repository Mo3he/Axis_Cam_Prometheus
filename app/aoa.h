/*
 * AXIS Object Analytics counts read over its API: occupancy for "Occupancy
 * in area" scenarios (events only report changes, so this provides the
 * current value) and accumulated counts for "Crossline counting" scenarios,
 * which no event carries.
 */
#ifndef AOA_H
#define AOA_H

#include <glib.h>

#include "cJSON.h"
#include "registry.h"

typedef struct AoaResult AoaResult;

/* Parses the responses of one poll (see collect.c), never NULL.
 * scenario_counts maps a scenario id to its getOccupancy or
 * getAccumulatedCounts response (cJSON*). */
AoaResult *aoa_result_parse(const cJSON *configuration, GHashTable *scenario_counts);
/* For a poll that could not read the configuration. */
AoaResult *aoa_result_failed(const char *error);

void aoa_result_free(AoaResult *result);

/* Main loop: replaces the previous poll's series. Frees the result. */
void aoa_apply(Registry *registry, AoaResult *result, gboolean *ok, guint *scenarios, gchar **error);

#endif
