/*
 * Local VAPIX client using the D-Bus service account, so no stored
 * credentials. Blocking: call it from the worker thread only.
 */
#ifndef VAPIX_H
#define VAPIX_H

#include <glib.h>

void vapix_init(void);
void vapix_cleanup(void);

/* POST body to a local path such as "/vapix/services" or
 * "/local/objectanalytics/control.cgi". Returns a new response body on HTTP
 * 200, otherwise NULL with error describing why (may be NULL). */
gchar *vapix_post(const char *path, const char *content_type, const char *body, gchar **error);

#endif
