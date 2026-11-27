/*
 * Blocking VAPIX reads, run on the worker thread: the event catalog, the
 * device identity and the Object Analytics counts.
 */
#ifndef COLLECT_H
#define COLLECT_H

#include <glib.h>

#include "aoa.h"

typedef struct {
    gchar *model;
    gchar *product;
    gchar *serial;
    gchar *firmware;
} DeviceInfo;

/* CatalogTopic* array, or NULL with error set. */
GPtrArray *collect_catalog(gchar **error);
/* NULL if the device did not answer. */
DeviceInfo *collect_device_info(void);
void device_info_free(DeviceInfo *info);
/* Never NULL. */
AoaResult *collect_aoa(void);

#endif
