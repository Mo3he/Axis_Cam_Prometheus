#include "vapix.h"

#include <curl/curl.h>
#include <gio/gio.h>
#include <string.h>
#include <syslog.h>

/* The service account is only accepted on this loopback alias. */
#define VAPIX_HOST "127.0.0.12"
#define VAPIX_TIMEOUT 15L
#define SERVICE_ACCOUNT "prometheus-exporter"

static char *credentials;

static size_t on_data(void *contents, size_t size, size_t count, void *user_data) {
    g_string_append_len(user_data, contents, (gssize)(size * count));
    return size * count;
}

static char *fetch_credentials(gchar **error_text) {
    GError *error = NULL;
    GDBusConnection *connection = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &error);
    GVariant *result = NULL;
    char *value = NULL;

    if (connection)
        result = g_dbus_connection_call_sync(
            connection, "com.axis.HTTPConf1", "/com/axis/HTTPConf1/VAPIXServiceAccounts1",
            "com.axis.HTTPConf1.VAPIXServiceAccounts1", "GetCredentials", g_variant_new("(s)", SERVICE_ACCOUNT),
            G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL, &error);
    if (result) {
        g_variant_get(result, "(s)", &value);
        g_variant_unref(result);
    } else {
        if (error_text)
            *error_text = g_strdup_printf("no VAPIX service account: %s", error ? error->message : "unknown error");
        syslog(LOG_WARNING, "could not get VAPIX credentials: %s", error ? error->message : "unknown error");
    }
    g_clear_error(&error);
    g_clear_object(&connection);
    return value;
}

void vapix_init(void) { curl_global_init(CURL_GLOBAL_DEFAULT); }

void vapix_cleanup(void) {
    g_free(credentials);
    credentials = NULL;
    curl_global_cleanup();
}

static gchar *post_once(const char *path, const char *content_type, const char *body, long *status,
                        gchar **error_text) {
    CURL *curl = curl_easy_init();
    if (!curl) {
        *error_text = g_strdup("curl_easy_init failed");
        return NULL;
    }

    GString *response = g_string_new(NULL);
    struct curl_slist *headers = NULL;
    gchar *url = g_strdup_printf("http://%s%s", VAPIX_HOST, path);
    gchar *type_header = g_strdup_printf("Content-Type: %s", content_type);

    headers = curl_slist_append(headers, type_header);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERPWD, credentials);
    curl_easy_setopt(curl, CURLOPT_HTTPAUTH, (long)CURLAUTH_BASIC);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, VAPIX_TIMEOUT);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    CURLcode result = curl_easy_perform(curl);
    *status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    g_free(type_header);
    g_free(url);

    gchar *text = NULL;
    if (result != CURLE_OK)
        *error_text = g_strdup_printf("%s: %s", path, curl_easy_strerror(result));
    else if (*status != 200)
        *error_text = g_strdup_printf("%s: HTTP %ld", path, *status);
    else
        text = g_strdup(response->str);
    /* Not g_string_free(response, FALSE): it can inline to
     * g_string_free_and_steal(), which older AXIS OS lacks. */
    g_string_free(response, TRUE);
    return text;
}

gchar *vapix_post(const char *path, const char *content_type, const char *body, gchar **error) {
    gchar *error_text = NULL;
    long status = 0;
    gchar *text = NULL;

    if (!credentials)
        credentials = fetch_credentials(&error_text);
    if (credentials) {
        text = post_once(path, content_type, body, &status, &error_text);
        /* The service account can be rotated: fetch it again once. */
        if (!text && status == 401) {
            g_free(credentials);
            g_clear_pointer(&error_text, g_free);
            credentials = fetch_credentials(&error_text);
            if (credentials)
                text = post_once(path, content_type, body, &status, &error_text);
        }
    }

    if (error)
        *error = error_text;
    else
        g_free(error_text);
    return text;
}
