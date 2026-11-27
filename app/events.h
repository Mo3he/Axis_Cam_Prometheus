/*
 * One axevent subscription per catalog topic that is not excluded. Each
 * notification is read with the key types the event carries and handed to
 * the registry.
 */
#ifndef EVENTS_H
#define EVENTS_H

#include <glib.h>

#include "cJSON.h"
#include "registry.h"

gboolean events_init(Registry *registry);
void events_cleanup(void);

/* Replaces the catalog (taking ownership) and brings the subscriptions in
 * line with it and the excluded topic prefixes. */
void events_set_catalog(GPtrArray *topics);
void events_set_excluded(const char *excluded);

guint events_subscribed(void);
gboolean events_has_catalog(void);
/* TRUE if the catalog has a topic at or below path. */
gboolean events_catalog_has(const char *path);
/* Topic list for the settings page. */
cJSON *events_catalog_json(void);

#endif
