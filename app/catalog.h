/*
 * The device's event catalog, parsed from the VAPIX GetEventInstances
 * response. It tells which keys of an event are sources (labels) and which
 * are data (values), which the event itself does not. Only glib, so it is
 * unit-tested on the host.
 */
#ifndef CATALOG_H
#define CATALOG_H

#include <glib.h>

#define CATALOG_MAX_LEVELS 6

typedef enum { FIELD_BOOL, FIELD_INT, FIELD_DOUBLE, FIELD_STRING } FieldType;

typedef struct {
    char *name;
    FieldType type;
    gboolean state; /* isPropertyState: the field that carries a stateful event's state */
} CatalogField;

typedef struct {
    /* "tns1" / "tnsaxis" and name per topic level, for subscribing. */
    char *ns[CATALOG_MAX_LEVELS];
    char *names[CATALOG_MAX_LEVELS];
    int levels;
    char *path;      /* "Device/IO/Port": names only, used in labels and filters */
    char *full_path; /* "tns1:Device/tnsaxis:IO/Port": unique key */
    char *nice_name; /* nice names joined with " / " */
    gboolean property;
    GPtrArray *sources; /* CatalogField* */
    GPtrArray *data;    /* CatalogField* */
} CatalogTopic;

/* Returns CatalogTopic* for every topic that declares a message, or NULL with
 * error set. The array frees its elements. */
GPtrArray *catalog_parse(const char *xml, gssize length, GError **error);

const CatalogField *catalog_topic_field(const CatalogTopic *topic, const char *name, gboolean *is_source);

/* TRUE if path equals or is below one of the comma or newline separated
 * prefixes in list, e.g. "MQTT" excludes "MQTT/Message/Stateless". */
gboolean catalog_path_matches(const char *path, const char *list);

#endif
