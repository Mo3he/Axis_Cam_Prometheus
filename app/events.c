#include "events.h"

#include <axsdk/axevent.h>
#include <gio/gio.h>
#include <string.h>
#include <syslog.h>

typedef struct {
    CatalogTopic *topic; /* owned by the current catalog; NULL once inactive */
    gchar *signature;
    guint id;
    gboolean active;
} Subscription;

static AXEventHandler *handler;
static Registry *registry;
static GPtrArray *catalog;        /* CatalogTopic* */
static GHashTable *subscriptions; /* full_path -> Subscription* */
static gchar *excluded;

/* Changes in a topic's declaration need a fresh subscription and series. */
static gchar *topic_signature(const CatalogTopic *topic) {
    GString *out = g_string_new(topic->full_path);
    g_string_append_printf(out, "|%d", topic->property);
    for (guint i = 0; i < topic->sources->len; i++) {
        const CatalogField *field = g_ptr_array_index(topic->sources, i);
        g_string_append_printf(out, "|s:%s:%d", field->name, field->type);
    }
    for (guint i = 0; i < topic->data->len; i++) {
        const CatalogField *field = g_ptr_array_index(topic->data, i);
        g_string_append_printf(out, "|d:%s:%d:%d", field->name, field->type, field->state);
    }
    gchar *signature = g_strdup(out->str);
    g_string_free(out, TRUE);
    return signature;
}

/* Data keys normally have no namespace, but some ACAPs declare them in one. */
static const char *const key_namespaces[] = {NULL, "tnsaxis", "tns1"};

static gboolean read_value(const AXEventKeyValueSet *set, const char *key, EventValue *out) {
    AXEventValueType type = AX_VALUE_TYPE_INT;
    const char *ns = NULL;
    gboolean found = FALSE;
    out->name = key;
    out->kind = VALUE_NONE;
    for (gsize i = 0; i < G_N_ELEMENTS(key_namespaces) && !found; i++) {
        ns = key_namespaces[i];
        found = ax_event_key_value_set_get_value_type(set, key, ns, &type, NULL);
    }
    if (!found)
        return FALSE;

    switch (type) {
    case AX_VALUE_TYPE_BOOL: {
        gboolean value;
        if (!ax_event_key_value_set_get_boolean(set, key, ns, &value, NULL))
            return FALSE;
        out->kind = VALUE_BOOL;
        out->boolean = value;
        return TRUE;
    }
    case AX_VALUE_TYPE_INT: {
        gint value;
        if (!ax_event_key_value_set_get_integer(set, key, ns, &value, NULL))
            return FALSE;
        out->kind = VALUE_NUMBER;
        out->number = value;
        return TRUE;
    }
    case AX_VALUE_TYPE_DOUBLE: {
        gdouble value;
        if (!ax_event_key_value_set_get_double(set, key, ns, &value, NULL))
            return FALSE;
        out->kind = VALUE_NUMBER;
        out->number = value;
        return TRUE;
    }
    case AX_VALUE_TYPE_STRING: {
        gchar *value = NULL;
        if (!ax_event_key_value_set_get_string(set, key, ns, &value, NULL))
            return FALSE;
        out->kind = VALUE_STRING;
        out->text = value; /* freed by the caller */
        return TRUE;
    }
    default:
        syslog(LOG_DEBUG, "event key %s has unsupported type %d", key, (int)type);
        return FALSE;
    }
}

static void on_event(guint id, AXEvent *event, gpointer user_data) {
    (void)id;
    Subscription *subscription = user_data;
    if (!subscription->active || !subscription->topic) {
        ax_event_free(event);
        return;
    }

    const CatalogTopic *topic = subscription->topic;
    const AXEventKeyValueSet *set = ax_event_get_key_value_set(event);
    guint total = topic->sources->len + topic->data->len;
    EventValue *values = g_new0(EventValue, total ? total : 1);
    guint count = 0;

    for (guint i = 0; i < total; i++) {
        const CatalogField *field = i < topic->sources->len ? g_ptr_array_index(topic->sources, i)
                                                            : g_ptr_array_index(topic->data, i - topic->sources->len);
        if (read_value(set, field->name, &values[count]))
            count++;
    }

    registry_event(registry, topic, values, count, (double)g_get_real_time() / G_USEC_PER_SEC);

    for (guint i = 0; i < count; i++)
        if (values[i].kind == VALUE_STRING)
            g_free((gchar *)values[i].text);
    g_free(values);
    ax_event_free(event);
}

/* AXIS OS 11.11 lacks ax_event_handler_unsubscribe_and_notify(), and a
 * strong reference would stop the app from starting there (undefined
 * symbol). Without it, the blocking ax_event_handler_unsubscribe() runs on a
 * worker thread while the main loop keeps running, which it needs to
 * finish; the callback then runs on the main loop as with the newer API. */
#pragma weak ax_event_handler_unsubscribe_and_notify

typedef struct {
    AXEventHandler *handler;
    guint subscription;
    AXUnsubscribeCompleteCallback callback;
    gpointer user_data;
} LegacyUnsubscribe;

static void legacy_unsubscribe_worker(GTask *task, gpointer source, gpointer data, GCancellable *cancellable) {
    (void)source;
    (void)cancellable;
    LegacyUnsubscribe *request = data;
    GError *error = NULL;
    if (ax_event_handler_unsubscribe(request->handler, request->subscription, &error))
        g_task_return_boolean(task, TRUE);
    else if (error)
        g_task_return_error(task, error);
    else
        g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "unsubscribe failed");
}

static void legacy_unsubscribe_done(GObject *source, GAsyncResult *result, gpointer user_data) {
    (void)source;
    (void)user_data;
    LegacyUnsubscribe *request = g_task_get_task_data(G_TASK(result));
    GError *error = NULL;
    g_task_propagate_boolean(G_TASK(result), &error);
    request->callback(request->subscription, request->user_data, error);
}

static gboolean unsubscribe_and_notify(AXEventHandler *events, guint subscription,
                                       AXUnsubscribeCompleteCallback callback, gpointer user_data, GError **error) {
    if (ax_event_handler_unsubscribe_and_notify)
        return ax_event_handler_unsubscribe_and_notify(events, subscription, callback, user_data, error);
    LegacyUnsubscribe *request = g_new(LegacyUnsubscribe, 1);
    request->handler = events;
    request->subscription = subscription;
    request->callback = callback;
    request->user_data = user_data;
    GTask *task = g_task_new(NULL, NULL, legacy_unsubscribe_done, NULL);
    g_task_set_task_data(task, request, g_free);
    g_task_run_in_thread(task, legacy_unsubscribe_worker);
    g_object_unref(task);
    return TRUE;
}

static void on_unsubscribed(guint id, gpointer user_data, GError *error) {
    (void)id;
    if (error) {
        syslog(LOG_WARNING, "unsubscribing from an event failed: %s", error->message);
        g_error_free(error);
    }
    g_free(user_data);
}

/* Not ax_event_handler_unsubscribe(): it blocks on the default main context,
 * which this runs in. */
static void subscription_stop(Subscription *subscription) {
    GError *error = NULL;
    subscription->active = FALSE;
    subscription->topic = NULL;
    g_clear_pointer(&subscription->signature, g_free);
    if (!unsubscribe_and_notify(handler, subscription->id, on_unsubscribed, subscription, &error)) {
        /* It may still deliver events: keep the inactive token. */
        syslog(LOG_WARNING, "unsubscribing from an event failed: %s", error ? error->message : "unknown error");
        g_clear_error(&error);
    }
}

static void subscription_start(CatalogTopic *topic) {
    AXEventKeyValueSet *set = ax_event_key_value_set_new();
    GError *error = NULL;
    gboolean ok = TRUE;

    for (int level = 0; level < topic->levels && ok; level++) {
        char key[16];
        g_snprintf(key, sizeof(key), "topic%d", level);
        ok = ax_event_key_value_set_add_key_value(set, key, topic->ns[level], topic->names[level], AX_VALUE_TYPE_STRING,
                                                  &error);
    }

    Subscription *subscription = g_new0(Subscription, 1);
    subscription->topic = topic;
    subscription->signature = topic_signature(topic);
    subscription->active = TRUE;

    const char *const labels[] = {"topic", topic->path, "name", topic->nice_name, NULL};
    registry_set(registry, "axis_event_topic_info", METRIC_GAUGE, "Exported event topics and their names.",
                 topic->full_path, labels, 1);

    if (ok)
        ok = ax_event_handler_subscribe(handler, set, &subscription->id, on_event, subscription, &error);
    if (ok) {
        g_hash_table_insert(subscriptions, g_strdup(topic->full_path), subscription);
    } else {
        syslog(LOG_WARNING, "subscribing to %s failed: %s", topic->full_path, error ? error->message : "unknown error");
        registry_forget(registry, topic->full_path);
        g_free(subscription->signature);
        g_free(subscription);
    }
    g_clear_error(&error);
    ax_event_key_value_set_free(set);
}

static gboolean topic_wanted(const CatalogTopic *topic) { return !catalog_path_matches(topic->path, excluded); }

static void reconcile(void) {
    GHashTable *wanted = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; catalog && i < catalog->len; i++) {
        CatalogTopic *topic = g_ptr_array_index(catalog, i);
        if (topic_wanted(topic))
            g_hash_table_insert(wanted, topic->full_path, topic);
    }

    /* Drop subscriptions that are gone, excluded or redeclared; keep the
     * rest, pointed at the new catalog's copy of their topic. */
    GHashTableIter iter;
    gpointer key, value;
    g_hash_table_iter_init(&iter, subscriptions);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
        Subscription *subscription = value;
        CatalogTopic *topic = g_hash_table_lookup(wanted, key);
        gchar *signature = topic ? topic_signature(topic) : NULL;
        if (topic && g_strcmp0(signature, subscription->signature) == 0) {
            subscription->topic = topic;
            const char *const labels[] = {"topic", topic->path, "name", topic->nice_name, NULL};
            registry_set(registry, "axis_event_topic_info", METRIC_GAUGE, "Exported event topics and their names.",
                         topic->full_path, labels, 1);
        } else {
            registry_forget(registry, key);
            subscription_stop(subscription);
            g_hash_table_iter_remove(&iter);
        }
        g_free(signature);
    }

    g_hash_table_iter_init(&iter, wanted);
    while (g_hash_table_iter_next(&iter, &key, &value))
        if (!g_hash_table_contains(subscriptions, key))
            subscription_start(value);

    g_hash_table_destroy(wanted);
}

gboolean events_init(Registry *target) {
    registry = target;
    subscriptions = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    handler = ax_event_handler_new();
    if (!handler) {
        syslog(LOG_ERR, "could not create the event handler");
        return FALSE;
    }
    return TRUE;
}

void events_set_catalog(GPtrArray *topics) {
    GPtrArray *previous = catalog;
    catalog = topics;
    reconcile();
    /* Freed last: subscriptions pointed into it until reconcile() moved them. */
    if (previous)
        g_ptr_array_free(previous, TRUE);
}

void events_set_excluded(const char *value) {
    g_free(excluded);
    excluded = g_strdup(value ? value : "");
    if (catalog)
        reconcile();
}

guint events_subscribed(void) { return subscriptions ? g_hash_table_size(subscriptions) : 0; }

gboolean events_has_catalog(void) { return catalog != NULL; }

gboolean events_catalog_has(const char *path) {
    for (guint i = 0; catalog && i < catalog->len; i++) {
        const CatalogTopic *topic = g_ptr_array_index(catalog, i);
        if (catalog_path_matches(topic->path, path))
            return TRUE;
    }
    return FALSE;
}

static const char *type_name(FieldType type) {
    switch (type) {
    case FIELD_BOOL:
        return "bool";
    case FIELD_INT:
        return "int";
    case FIELD_DOUBLE:
        return "double";
    default:
        return "string";
    }
}

static cJSON *fields_json(const GPtrArray *fields) {
    cJSON *list = cJSON_CreateArray();
    for (guint i = 0; i < fields->len; i++) {
        const CatalogField *field = g_ptr_array_index(fields, i);
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "name", field->name);
        cJSON_AddStringToObject(item, "type", type_name(field->type));
        cJSON_AddItemToArray(list, item);
    }
    return list;
}

cJSON *events_catalog_json(void) {
    cJSON *list = cJSON_CreateArray();
    for (guint i = 0; catalog && i < catalog->len; i++) {
        const CatalogTopic *topic = g_ptr_array_index(catalog, i);
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "path", topic->path);
        cJSON_AddStringToObject(item, "name", topic->nice_name);
        cJSON_AddBoolToObject(item, "stateful", topic->property);
        cJSON_AddBoolToObject(item, "excluded", !topic_wanted(topic));
        cJSON_AddBoolToObject(item, "subscribed", g_hash_table_contains(subscriptions, topic->full_path));
        cJSON_AddItemToObject(item, "sources", fields_json(topic->sources));
        cJSON_AddItemToObject(item, "data", fields_json(topic->data));
        cJSON_AddItemToArray(list, item);
    }
    return list;
}

void events_cleanup(void) {
    if (subscriptions) {
        GHashTableIter iter;
        gpointer value;
        g_hash_table_iter_init(&iter, subscriptions);
        while (g_hash_table_iter_next(&iter, NULL, &value))
            ((Subscription *)value)->active = FALSE;
        g_hash_table_destroy(subscriptions);
        subscriptions = NULL;
    }
    if (handler)
        ax_event_handler_free(handler);
    handler = NULL;
    if (catalog)
        g_ptr_array_free(catalog, TRUE);
    catalog = NULL;
    g_free(excluded);
    excluded = NULL;
}
