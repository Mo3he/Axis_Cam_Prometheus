/*
 * Prometheus Exporter ACAP.
 *
 * Subscribes to the device's events and exposes them, together with AXIS
 * Object Analytics counts, in the Prometheus text format on 127.0.0.1:2216,
 * which the camera's reverse proxy publishes as /local/Prometheus_Exporter/
 * metrics behind its own login. Settings and status are served on
 * 127.0.0.1:2215 as /local/Prometheus_Exporter/api/ (admin only), so they
 * work on devices without /axis-cgi/param.cgi. The loopback ports must be
 * unique per device; see PARAM_CGI_FALLBACK.md.
 */

#include <axsdk/axparameter.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

#include "aoa.h"
#include "cJSON.h"
#include "collect.h"
#include "events.h"
#include "param_lines.h"
#include "registry.h"
#include "vapix.h"

#define APP_NAME "Prometheus_Exporter"
#define API_PORT 2215
#define METRICS_PORT 2216
#define MAX_REQUEST 16384
#define MAX_SERIES 20000
#define CATALOG_REFRESH_SECONDS 300
#define CATALOG_RETRY_SECONDS 15
#define AOA_TOPIC "CameraApplicationPlatform/ObjectAnalytics"

#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif

typedef struct {
    const char *name;
    const char *fallback;
    char *value;
} Parameter;

/* Must stay in sync with paramConfig in manifest.json. */
static Parameter parameters[] = {
    {"ExcludedTopics", "MQTT/Message, RecordingConfig, Media, Device/Log, AcapOnvifEvent, " AOA_TOPIC "/xinternal_data",
     NULL},
    {"AoaInterval", "15", NULL},
};

typedef enum { JOB_CATALOG, JOB_AOA } JobKind;

typedef struct {
    JobKind kind;
    gboolean want_device;
    GPtrArray *topics;
    gchar *error;
    DeviceInfo *device;
    AoaResult *aoa;
} Job;

static AXParameter *parameter_handle;
static GMainLoop *main_loop;
static Registry *registry;
static GThreadPool *worker;

static gboolean catalog_pending;
static gboolean aoa_pending;
static guint catalog_timer;
static guint aoa_timer;
static gint64 catalog_time; /* Unix seconds of the last successful read */
static gchar *catalog_error;
static gboolean have_device;

static gboolean aoa_seen; /* AOA series were exported */
static gboolean aoa_ok;
static guint aoa_scenarios;
static gint64 aoa_time;
static gchar *aoa_error;

/* ------------------------------------------------------------ parameters */

static Parameter *find_parameter(const char *name) {
    for (gsize i = 0; i < G_N_ELEMENTS(parameters); i++)
        if (g_strcmp0(parameters[i].name, name) == 0)
            return &parameters[i];
    return NULL;
}

static const char *parameter_value(const char *name) {
    Parameter *parameter = find_parameter(name);
    if (!parameter)
        return "";
    return parameter->value ? parameter->value : parameter->fallback;
}

static guint aoa_interval(void) {
    gint64 value = g_ascii_strtoll(parameter_value("AoaInterval"), NULL, 10);
    return value < 0 ? 0 : value > 3600 ? 3600 : (guint)value;
}

static void load_parameter(Parameter *parameter) {
    GError *error = NULL;
    gchar *value = NULL;

    if (ax_parameter_get(parameter_handle, parameter->name, &value, &error)) {
        g_free(parameter->value);
        parameter->value = g_strdup(value ? value : "");
        g_free(value);
    } else {
        syslog(LOG_WARNING, "read parameter %s failed: %s", parameter->name, error ? error->message : "unknown");
        if (!parameter->value)
            parameter->value = g_strdup(parameter->fallback);
    }
    g_clear_error(&error);
}

/* ---------------------------------------------------------------- worker */

static void push_job(JobKind kind) {
    Job *job = g_new0(Job, 1);
    job->kind = kind;
    job->want_device = kind == JOB_CATALOG && !have_device;
    if (kind == JOB_CATALOG)
        catalog_pending = TRUE;
    else
        aoa_pending = TRUE;
    g_thread_pool_push(worker, job, NULL);
}

static gboolean on_catalog_timer(gpointer user_data) {
    (void)user_data;
    catalog_timer = 0;
    if (!catalog_pending)
        push_job(JOB_CATALOG);
    return G_SOURCE_REMOVE;
}

static void schedule_catalog(guint seconds) {
    if (catalog_timer)
        g_source_remove(catalog_timer);
    catalog_timer = g_timeout_add_seconds(seconds, on_catalog_timer, NULL);
}

static gboolean aoa_relevant(void) { return aoa_interval() > 0 && events_catalog_has(AOA_TOPIC); }

static gboolean on_aoa_timer(gpointer user_data) {
    (void)user_data;
    if (aoa_relevant()) {
        if (!aoa_pending)
            push_job(JOB_AOA);
    } else if (aoa_seen) {
        /* Object Analytics was removed, or polling turned off. */
        registry_forget(registry, "aoa");
        aoa_seen = FALSE;
    }
    return G_SOURCE_CONTINUE;
}

static void restart_aoa_timer(void) {
    if (aoa_timer)
        g_source_remove(aoa_timer);
    aoa_timer = 0;
    guint interval = aoa_interval();
    if (interval > 0)
        aoa_timer = g_timeout_add_seconds(interval, on_aoa_timer, NULL);
    on_aoa_timer(NULL);
}

static void set_device_info(const DeviceInfo *info) {
    const char *const labels[] = {"model",      info->model, "product",      info->product, "serial",
                                  info->serial, "firmware",  info->firmware, NULL};
    registry_forget(registry, "device");
    registry_set(registry, "axis_device_info", METRIC_GAUGE, "Device identity.", "device", labels, 1);
    have_device = TRUE;
}

static void catalog_done(Job *job) {
    catalog_pending = FALSE;
    if (job->device)
        set_device_info(job->device);

    if (!job->topics) {
        if (g_strcmp0(catalog_error, job->error) != 0)
            syslog(LOG_WARNING, "reading the event catalog failed: %s", job->error ? job->error : "unknown");
        g_free(catalog_error);
        catalog_error = g_strdup(job->error ? job->error : "unknown error");
        schedule_catalog(CATALOG_RETRY_SECONDS);
        return;
    }

    gboolean first = !events_has_catalog();
    events_set_catalog(job->topics);
    job->topics = NULL;
    catalog_time = g_get_real_time() / G_USEC_PER_SEC;
    g_clear_pointer(&catalog_error, g_free);
    if (first)
        syslog(LOG_INFO, "event catalog read, %u topics exported", events_subscribed());
    schedule_catalog(CATALOG_REFRESH_SECONDS);
    if (first)
        on_aoa_timer(NULL);
}

static void aoa_done(Job *job) {
    aoa_pending = FALSE;
    if (!aoa_relevant()) {
        /* Polling was turned off while this poll ran. */
        aoa_result_free(job->aoa);
        job->aoa = NULL;
        return;
    }
    gboolean was_ok = aoa_ok || !aoa_seen;
    aoa_apply(registry, job->aoa, &aoa_ok, &aoa_scenarios, &aoa_error);
    job->aoa = NULL;
    aoa_time = g_get_real_time() / G_USEC_PER_SEC;
    aoa_seen = TRUE;
    if (was_ok && !aoa_ok)
        syslog(LOG_WARNING, "reading Object Analytics failed: %s", aoa_error ? aoa_error : "unknown");
}

static gboolean job_done(gpointer data) {
    Job *job = data;
    if (job->kind == JOB_CATALOG)
        catalog_done(job);
    else
        aoa_done(job);

    if (job->topics)
        g_ptr_array_free(job->topics, TRUE);
    device_info_free(job->device);
    g_free(job->error);
    g_free(job);
    return G_SOURCE_REMOVE;
}

static void run_job(gpointer data, gpointer user_data) {
    (void)user_data;
    Job *job = data;
    if (job->kind == JOB_CATALOG) {
        if (job->want_device)
            job->device = collect_device_info();
        job->topics = collect_catalog(&job->error);
    } else {
        job->aoa = collect_aoa();
    }
    g_idle_add(job_done, job);
}

/* ------------------------------------------------------------- rendering */

static gchar *metrics_text(void) {
    const char *const version[] = {"version", APP_VERSION, NULL};
    registry_set(registry, "axis_exporter_build_info", METRIC_GAUGE, "Exporter version.", NULL, version, 1);
    registry_set(registry, "axis_exporter_subscribed_topics", METRIC_GAUGE, "Event topics subscribed to.", NULL, NULL,
                 events_subscribed());
    registry_set(registry, "axis_exporter_catalog_last_success_timestamp_seconds", METRIC_GAUGE,
                 "Unix time the device's event catalog was last read.", NULL, NULL, (double)catalog_time);
    registry_set(registry, "axis_exporter_series_dropped_total", METRIC_COUNTER,
                 "Series not created because the series limit was reached.", NULL, NULL,
                 (double)registry_series_dropped(registry));
    registry_forget(registry, "aoa-status");
    if (aoa_seen)
        registry_set(registry, "axis_aoa_poll_success", METRIC_GAUGE,
                     "Whether the last Object Analytics poll succeeded.", "aoa-status", NULL, aoa_ok ? 1 : 0);
    return registry_render(registry);
}

/* ------------------------------------------------------------- settings */

static gchar *json_print(cJSON *json) {
    char *text = cJSON_PrintUnformatted(json);
    gchar *copy = g_strdup(text ? text : "null");
    cJSON_free(text);
    cJSON_Delete(json);
    return copy;
}

static gchar *settings_json(void) {
    cJSON *json = cJSON_CreateObject();
    for (gsize i = 0; i < G_N_ELEMENTS(parameters); i++)
        cJSON_AddStringToObject(json, parameters[i].name, parameter_value(parameters[i].name));
    return json_print(json);
}

static gchar *status_json(void) {
    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "version", APP_VERSION);

    cJSON *catalog = cJSON_AddObjectToObject(json, "catalog");
    cJSON_AddBoolToObject(catalog, "ok", events_has_catalog() && !catalog_error);
    cJSON_AddNumberToObject(catalog, "time", (double)catalog_time);
    if (catalog_error)
        cJSON_AddStringToObject(catalog, "error", catalog_error);
    cJSON_AddNumberToObject(json, "subscribed", events_subscribed());
    cJSON_AddNumberToObject(json, "series", registry_series_count(registry));
    cJSON_AddNumberToObject(json, "seriesDropped", (double)registry_series_dropped(registry));

    cJSON *aoa = cJSON_AddObjectToObject(json, "objectAnalytics");
    cJSON_AddBoolToObject(aoa, "installed", events_catalog_has(AOA_TOPIC));
    cJSON_AddBoolToObject(aoa, "polling", aoa_relevant());
    cJSON_AddBoolToObject(aoa, "ok", aoa_seen && aoa_ok);
    cJSON_AddNumberToObject(aoa, "scenarios", aoa_scenarios);
    cJSON_AddNumberToObject(aoa, "time", (double)aoa_time);
    if (aoa_seen && aoa_error)
        cJSON_AddStringToObject(aoa, "error", aoa_error);

    cJSON_AddItemToObject(json, "topics", events_catalog_json());
    return json_print(json);
}

static gchar *url_decode(const char *value, gsize length) {
    GString *out = g_string_sized_new(length);
    for (gsize i = 0; i < length; i++) {
        if (value[i] == '+') {
            g_string_append_c(out, ' ');
        } else if (value[i] == '%' && i + 2 < length && g_ascii_isxdigit(value[i + 1]) &&
                   g_ascii_isxdigit(value[i + 2])) {
            g_string_append_c(out,
                              (gchar)(g_ascii_xdigit_value(value[i + 1]) * 16 + g_ascii_xdigit_value(value[i + 2])));
            i += 2;
        } else {
            g_string_append_c(out, value[i]);
        }
    }
    gchar *decoded = g_strdup(out->str);
    g_string_free(out, TRUE);
    return decoded;
}

static void apply_parameter(const Parameter *parameter) {
    if (strcmp(parameter->name, "ExcludedTopics") == 0)
        events_set_excluded(parameter->value);
    else if (strcmp(parameter->name, "AoaInterval") == 0)
        restart_aoa_timer();
}

static void on_parameter_changed(const gchar *name, const gchar *value, gpointer user_data) {
    (void)user_data;
    const char *last = strrchr(name, '.');
    Parameter *parameter = find_parameter(last ? last + 1 : name);
    if (!parameter || g_strcmp0(parameter->value, value) == 0)
        return;
    g_free(parameter->value);
    parameter->value = g_strdup(value ? value : "");
    syslog(LOG_INFO, "parameter %s changed", parameter->name);
    apply_parameter(parameter);
}

/* Applies an application/x-www-form-urlencoded body. Returns FALSE with error
 * set if any value was rejected. */
static gboolean apply_settings_body(const char *body, GString *error) {
    gchar **pairs = g_strsplit(body ? body : "", "&", -1);
    gboolean ok = TRUE;

    for (gchar **pair = pairs; *pair; pair++) {
        gchar *separator = strchr(*pair, '=');
        if (!separator)
            continue;

        gchar *name = url_decode(*pair, (gsize)(separator - *pair));
        gchar *value = url_decode(separator + 1, strlen(separator + 1));
        gchar *clean = param_lines_clean(value);
        if (clean) {
            g_free(value);
            value = clean;
        }
        Parameter *parameter = find_parameter(name);
        GError *set_error = NULL;

        if (!parameter) {
            g_string_append_printf(error, "unknown setting %s; ", name);
            ok = FALSE;
        } else if (g_strcmp0(parameter->value, value) == 0) {
            /* No change. */
        } else if (ax_parameter_set(parameter_handle, parameter->name, value, TRUE, &set_error)) {
            g_free(parameter->value);
            parameter->value = g_strdup(value);
            apply_parameter(parameter);
        } else {
            g_string_append_printf(error, "%s: %s; ", name, set_error ? set_error->message : "rejected");
            ok = FALSE;
        }

        g_clear_error(&set_error);
        g_free(name);
        g_free(value);
    }

    g_strfreev(pairs);
    return ok;
}

/* ------------------------------------------------------------------ http */

typedef struct {
    gboolean valid;
    gboolean has_action; /* carries ACTION_HEADER */
    gchar *method;
    gchar *path;
    gchar *body;
} Request;

/* Required on every POST. HTML forms cannot set custom headers, and a
 * cross-origin fetch that does needs a CORS preflight, which the camera's web
 * server rejects, so other sites cannot change settings with an admin's
 * session. */
#define ACTION_HEADER "X-Prometheus-Action"

static gboolean has_action_header(const char *headers, gsize length) {
    gchar *lower = g_ascii_strdown(headers, (gssize)length);
    gchar *wanted = g_ascii_strdown("\r\n" ACTION_HEADER ":", -1);
    gboolean found = strstr(lower, wanted) != NULL;
    g_free(wanted);
    g_free(lower);
    return found;
}

static Request read_request(GInputStream *in) {
    Request request = {0};
    gchar *buffer = g_malloc(MAX_REQUEST);
    gsize total = 0;
    gsize header_length = 0;

    while (total < MAX_REQUEST - 1) {
        gssize got = g_input_stream_read(in, buffer + total, MAX_REQUEST - 1 - total, NULL, NULL);
        if (got <= 0)
            break;
        total += (gsize)got;
        buffer[total] = '\0';

        gchar *header_end = strstr(buffer, "\r\n\r\n");
        if (!header_end)
            continue;
        header_length = (gsize)(header_end - buffer) + 4;
        gchar *headers = g_ascii_strdown(buffer, (gssize)header_length);
        gchar *field = strstr(headers, "\r\ncontent-length:");
        glong content_length = field ? strtol(field + strlen("\r\ncontent-length:"), NULL, 10) : 0;
        g_free(headers);
        if (content_length <= 0 || total - header_length >= (gsize)content_length)
            break;
    }

    if (header_length) {
        gchar *line_end = strstr(buffer, "\r\n");
        gchar *line = g_strndup(buffer, (gsize)(line_end - buffer));
        gchar **parts = g_strsplit(line, " ", 3);
        if (parts[0] && parts[1]) {
            request.valid = TRUE;
            request.has_action = has_action_header(buffer, header_length);
            request.method = g_strdup(parts[0]);
            request.path = g_strdup(parts[1]);
            request.body = g_strndup(buffer + header_length, total - header_length);
        }
        g_strfreev(parts);
        g_free(line);
    }
    g_free(buffer);
    return request;
}

static void request_clear(Request *request) {
    g_free(request->method);
    g_free(request->path);
    g_free(request->body);
}

static void send_response(GOutputStream *out, const char *status, const char *content_type, const char *body,
                          gboolean head) {
    gsize length = strlen(body);
    gchar *header = g_strdup_printf("HTTP/1.1 %s\r\n"
                                    "Content-Type: %s\r\n"
                                    "Content-Length: %zu\r\n"
                                    "Cache-Control: no-store\r\n"
                                    "Connection: close\r\n"
                                    "\r\n",
                                    status, content_type, length);
    g_output_stream_write_all(out, header, strlen(header), NULL, NULL, NULL);
    if (!head)
        g_output_stream_write_all(out, body, length, NULL, NULL, NULL);
    g_free(header);
}

#define CONTENT_JSON "application/json"
#define CONTENT_TEXT "text/plain; charset=utf-8"
#define CONTENT_METRICS "text/plain; version=0.0.4; charset=utf-8"

static void send_json(GOutputStream *out, const char *status, gchar *json) {
    send_response(out, status, CONTENT_JSON, json, FALSE);
    g_free(json);
}

static gboolean on_api_request(GSocketService *service, GSocketConnection *connection, GObject *source,
                               gpointer user_data) {
    (void)service;
    (void)source;
    (void)user_data;
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(connection));
    Request request = read_request(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
    gboolean get = request.valid && strcmp(request.method, "GET") == 0;
    gboolean post = request.valid && strcmp(request.method, "POST") == 0;

    if (!request.valid) {
        send_response(out, "400 Bad Request", CONTENT_TEXT, "bad request\n", FALSE);
    } else if (post && !request.has_action) {
        syslog(LOG_WARNING, "rejected POST without %s header", ACTION_HEADER);
        send_response(out, "403 Forbidden", CONTENT_JSON, "{\"error\":\"missing " ACTION_HEADER " header\"}", FALSE);
    } else if (strstr(request.path, "settings") && get) {
        send_json(out, "200 OK", settings_json());
    } else if (strstr(request.path, "settings") && post) {
        GString *error = g_string_new(NULL);
        if (apply_settings_body(request.body, error)) {
            send_response(out, "200 OK", CONTENT_JSON, "{\"status\":\"ok\"}", FALSE);
        } else {
            cJSON *json = cJSON_CreateObject();
            cJSON_AddStringToObject(json, "error", error->str);
            send_json(out, "400 Bad Request", json_print(json));
        }
        g_string_free(error, TRUE);
    } else if (strstr(request.path, "status") && get) {
        send_json(out, "200 OK", status_json());
    } else if (strstr(request.path, "refresh") && post) {
        if (!catalog_pending)
            push_job(JOB_CATALOG);
        if (aoa_relevant() && !aoa_pending)
            push_job(JOB_AOA);
        send_response(out, "200 OK", CONTENT_JSON, "{\"status\":\"ok\"}", FALSE);
    } else if (get && (strcmp(request.path, "/") == 0 || g_str_has_suffix(request.path, "/api/") ||
                       g_str_has_suffix(request.path, "/api"))) {
        send_response(out, "200 OK", CONTENT_JSON,
                      "{\"endpoints\":[\"settings\",\"status\",\"refresh\"],\"metrics\":\"../metrics\"}", FALSE);
    } else {
        send_response(out, "404 Not Found", CONTENT_TEXT, "not found\n", FALSE);
    }

    request_clear(&request);
    g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
    return TRUE;
}

/* Every GET is a scrape: the reverse proxy may or may not strip the path. */
static gboolean on_metrics_request(GSocketService *service, GSocketConnection *connection, GObject *source,
                                   gpointer user_data) {
    (void)service;
    (void)source;
    (void)user_data;
    GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(connection));
    Request request = read_request(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
    gboolean head = request.valid && strcmp(request.method, "HEAD") == 0;

    if (request.valid && (head || strcmp(request.method, "GET") == 0)) {
        gchar *text = metrics_text();
        send_response(out, "200 OK", CONTENT_METRICS, text, head);
        g_free(text);
    } else {
        send_response(out, "405 Method Not Allowed", CONTENT_TEXT, "method not allowed\n", FALSE);
    }

    request_clear(&request);
    g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
    return TRUE;
}

static gboolean start_server(guint16 port, GCallback handler) {
    GError *error = NULL;
    GSocketService *service = g_socket_service_new();
    GInetAddress *address = g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    GSocketAddress *socket_address = g_inet_socket_address_new(address, port);
    gboolean added = g_socket_listener_add_address(G_SOCKET_LISTENER(service), socket_address, G_SOCKET_TYPE_STREAM,
                                                   G_SOCKET_PROTOCOL_TCP, NULL, NULL, &error);
    g_object_unref(socket_address);
    g_object_unref(address);

    if (!added) {
        /* Usually another ACAP already claimed the port, which would
         * silently forward this app's paths to that app. */
        syslog(LOG_ERR, "cannot bind 127.0.0.1:%u: %s", port, error ? error->message : "unknown error");
        g_clear_error(&error);
        g_object_unref(service);
        return FALSE;
    }
    g_signal_connect(service, "incoming", handler, NULL);
    g_socket_service_start(service);
    return TRUE;
}

/* ------------------------------------------------------------------ main */

static gboolean on_terminate(gpointer user_data) {
    (void)user_data;
    g_main_loop_quit(main_loop);
    return G_SOURCE_REMOVE;
}

int main(void) {
    GError *error = NULL;

    openlog(APP_NAME, LOG_PID, LOG_USER);

    /* First, before a library installs GLib's signal handler: a stop that arrives
     * while the app starts (AXIS OS restarts it right after an install) waits for
     * the main loop. Added later, it was lost, and AXIS OS killed the app after 90 s. */
    main_loop = g_main_loop_new(NULL, FALSE);
    g_unix_signal_add(SIGTERM, on_terminate, NULL);
    g_unix_signal_add(SIGINT, on_terminate, NULL);

    parameter_handle = ax_parameter_new(APP_NAME, &error);
    if (!parameter_handle) {
        syslog(LOG_ERR, "ax_parameter_new failed: %s", error ? error->message : "unknown error");
        g_clear_error(&error);
        return EXIT_FAILURE;
    }
    param_lines_watch(parameter_handle);
    for (gsize i = 0; i < G_N_ELEMENTS(parameters); i++) {
        load_parameter(&parameters[i]);
        if (!param_lines_register(parameter_handle, parameters[i].name, on_parameter_changed, NULL, &error))
            syslog(LOG_WARNING, "callback for %s failed: %s", parameters[i].name,
                   error ? error->message : "unknown error");
        g_clear_error(&error);
    }

    registry = registry_new(MAX_SERIES);
    vapix_init();
    if (!events_init(registry))
        return EXIT_FAILURE;
    events_set_excluded(parameter_value("ExcludedTopics"));

    if (!start_server(API_PORT, G_CALLBACK(on_api_request)) ||
        !start_server(METRICS_PORT, G_CALLBACK(on_metrics_request)))
        return EXIT_FAILURE;

    worker = g_thread_pool_new(run_job, NULL, 1, FALSE, NULL);
    push_job(JOB_CATALOG);
    restart_aoa_timer();

    syslog(LOG_INFO, "%s %s started, metrics on 127.0.0.1:%d", APP_NAME, APP_VERSION, METRICS_PORT);
    g_main_loop_run(main_loop);

    /* Exit without tearing down the event handler: freeing it unsubscribes
     * every topic synchronously on the stopped main loop, which took longer
     * than systemd's stop timeout. The process is ending anyway. */
    syslog(LOG_INFO, "%s stopping", APP_NAME);
    closelog();
    return EXIT_SUCCESS;
}
