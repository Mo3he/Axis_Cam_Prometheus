/*
 * The metric series and their Prometheus text rendering, plus the mapping
 * from event notifications to series. Only glib, so it is unit-tested on the
 * host. Not thread-safe: everything runs on the main loop.
 */
#ifndef REGISTRY_H
#define REGISTRY_H

#include <glib.h>

#include "catalog.h"

typedef enum { METRIC_GAUGE, METRIC_COUNTER } MetricType;

typedef enum { VALUE_NONE, VALUE_BOOL, VALUE_NUMBER, VALUE_STRING } ValueKind;

/* One key of an event notification. */
typedef struct {
    const char *name;
    ValueKind kind;
    gboolean boolean;
    double number;
    const char *text;
} EventValue;

typedef struct Registry Registry;

Registry *registry_new(guint max_series);
void registry_free(Registry *registry);

/* Sets a series, creating it unless the series limit is reached. labels is
 * a NULL-terminated name, value, name, value... list. owner tags the series
 * so registry_forget() can drop them together; NULL means never forgotten. */
void registry_set(Registry *registry, const char *family, MetricType type, const char *help, const char *owner,
                  const char *const *labels, double value);
/* Adds delta to a series, creating it at 0 first. */
void registry_add(Registry *registry, const char *family, MetricType type, const char *help, const char *owner,
                  const char *const *labels, double delta);
/* Drops every series with this owner. */
void registry_forget(Registry *registry, const char *owner);

/* Applies one notification of a catalog topic. The series are owned by the
 * topic's full_path. now is Unix time in seconds. */
void registry_event(Registry *registry, const CatalogTopic *topic, const EventValue *values, guint count, double now);

guint registry_series_count(const Registry *registry);
guint64 registry_series_dropped(const Registry *registry);

/* Prometheus text exposition format 0.0.4, families and series sorted. */
gchar *registry_render(const Registry *registry);

/* Prometheus label name for an event key, e.g. "sensor_name", "port". */
gchar *registry_label_name(const char *key);

#endif
