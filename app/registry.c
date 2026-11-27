#include "registry.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char *labels; /* rendered "{a=\"b\"}" or "" */
    char *owner;
    double value;
} Series;

typedef struct {
    char *name;
    char *help;
    MetricType type;
    GHashTable *series; /* labels -> Series* */
} Family;

struct Registry {
    GHashTable *families; /* name -> Family* */
    GHashTable *states;   /* topic + source labels -> last state, for activations */
    guint count;
    guint max_series;
    guint64 dropped;
};

static void series_free(gpointer data) {
    Series *series = data;
    g_free(series->labels);
    g_free(series->owner);
    g_free(series);
}

static void family_free(gpointer data) {
    Family *family = data;
    g_free(family->name);
    g_free(family->help);
    g_hash_table_destroy(family->series);
    g_free(family);
}

Registry *registry_new(guint max_series) {
    Registry *registry = g_new0(Registry, 1);
    registry->families = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, family_free);
    registry->states = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    registry->max_series = max_series;
    return registry;
}

void registry_free(Registry *registry) {
    if (!registry)
        return;
    g_hash_table_destroy(registry->families);
    g_hash_table_destroy(registry->states);
    g_free(registry);
}

static void append_escaped(GString *out, const char *value, gboolean label) {
    for (const char *cursor = value ? value : ""; *cursor; cursor++) {
        if (*cursor == '\\')
            g_string_append(out, "\\\\");
        else if (*cursor == '\n')
            g_string_append(out, "\\n");
        else if (*cursor == '"' && label)
            g_string_append(out, "\\\"");
        else
            g_string_append_c(out, *cursor);
    }
}

static gboolean reserved_label(const char *name) {
    static const char *const reserved[] = {"topic", "field", "job", "instance", "le", "quantile", NULL};
    if (g_str_has_prefix(name, "__"))
        return TRUE;
    for (int i = 0; reserved[i]; i++)
        if (strcmp(name, reserved[i]) == 0)
            return TRUE;
    return FALSE;
}

/* snake_case, as Prometheus expects: "VideoSourceConfigurationToken" ->
 * "video_source_configuration_token", "PTZConfigurationToken" ->
 * "ptz_configuration_token", "PM2.5" -> "pm2_5". */
gchar *registry_label_name(const char *key) {
    GString *out = g_string_new(NULL);
    const char *text = key ? key : "";
    for (gsize i = 0; text[i]; i++) {
        char c = text[i];
        if (!g_ascii_isalnum(c)) {
            if (out->len && out->str[out->len - 1] != '_')
                g_string_append_c(out, '_');
            continue;
        }
        if (g_ascii_isupper(c) && i > 0 && out->len && out->str[out->len - 1] != '_') {
            char previous = text[i - 1];
            char next = text[i + 1];
            if (g_ascii_islower(previous) || g_ascii_isdigit(previous) ||
                (g_ascii_isupper(previous) && g_ascii_islower(next)))
                g_string_append_c(out, '_');
        }
        g_string_append_c(out, g_ascii_tolower(c));
    }
    while (out->len && out->str[out->len - 1] == '_')
        g_string_truncate(out, out->len - 1);
    if (out->len == 0 || g_ascii_isdigit(out->str[0]))
        g_string_prepend_c(out, '_');
    if (reserved_label(out->str))
        g_string_prepend(out, "source_");
    gchar *name = g_strdup(out->str);
    g_string_free(out, TRUE);
    return name;
}

static gchar *render_labels(const char *const *labels) {
    if (!labels || !labels[0])
        return g_strdup("");
    GString *out = g_string_new("{");
    for (int i = 0; labels[i] && labels[i + 1]; i += 2) {
        if (i)
            g_string_append_c(out, ',');
        g_string_append_printf(out, "%s=\"", labels[i]);
        append_escaped(out, labels[i + 1], TRUE);
        g_string_append_c(out, '"');
    }
    g_string_append_c(out, '}');
    gchar *text = g_strdup(out->str);
    g_string_free(out, TRUE);
    return text;
}

static Series *series_get(Registry *registry, const char *name, MetricType type, const char *help, const char *owner,
                          const char *const *labels, gboolean *created) {
    Family *family = g_hash_table_lookup(registry->families, name);
    gchar *key = render_labels(labels);
    Series *series = family ? g_hash_table_lookup(family->series, key) : NULL;

    *created = FALSE;
    if (series) {
        g_free(key);
        return series;
    }
    if (registry->count >= registry->max_series) {
        registry->dropped++;
        g_free(key);
        return NULL;
    }
    if (!family) {
        family = g_new0(Family, 1);
        family->name = g_strdup(name);
        family->help = g_strdup(help);
        family->type = type;
        family->series = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, series_free);
        g_hash_table_insert(registry->families, family->name, family);
    }
    series = g_new0(Series, 1);
    series->labels = key;
    series->owner = g_strdup(owner);
    g_hash_table_insert(family->series, series->labels, series);
    registry->count++;
    *created = TRUE;
    return series;
}

void registry_set(Registry *registry, const char *family, MetricType type, const char *help, const char *owner,
                  const char *const *labels, double value) {
    gboolean created;
    Series *series = series_get(registry, family, type, help, owner, labels, &created);
    if (series)
        series->value = value;
}

void registry_add(Registry *registry, const char *family, MetricType type, const char *help, const char *owner,
                  const char *const *labels, double delta) {
    gboolean created;
    Series *series = series_get(registry, family, type, help, owner, labels, &created);
    if (series)
        series->value += delta;
}

void registry_forget(Registry *registry, const char *owner) {
    GHashTableIter families;
    gpointer value;

    g_hash_table_iter_init(&families, registry->families);
    while (g_hash_table_iter_next(&families, NULL, &value)) {
        Family *family = value;
        GHashTableIter series;
        gpointer item;
        g_hash_table_iter_init(&series, family->series);
        while (g_hash_table_iter_next(&series, NULL, &item)) {
            if (g_strcmp0(((Series *)item)->owner, owner) == 0) {
                g_hash_table_iter_remove(&series);
                registry->count--;
            }
        }
        if (g_hash_table_size(family->series) == 0)
            g_hash_table_iter_remove(&families);
    }

    gchar *prefix = g_strconcat(owner ? owner : "", "\x1f", NULL);
    GHashTableIter states;
    gpointer key;
    g_hash_table_iter_init(&states, registry->states);
    while (g_hash_table_iter_next(&states, &key, NULL))
        if (g_str_has_prefix(key, prefix))
            g_hash_table_iter_remove(&states);
    g_free(prefix);
}

guint registry_series_count(const Registry *registry) { return registry->count; }

guint64 registry_series_dropped(const Registry *registry) { return registry->dropped; }

/* --------------------------------------------------------------- mapping */

#define MAX_LABELS 24

typedef struct {
    const char *items[MAX_LABELS * 2 + 1];
    int count;
    GPtrArray *owned;
} Labels;

static void labels_init(Labels *labels) {
    memset(labels, 0, sizeof(*labels));
    labels->owned = g_ptr_array_new_with_free_func(g_free);
}

static void labels_clear(Labels *labels) { g_ptr_array_free(labels->owned, TRUE); }

static void labels_add(Labels *labels, const char *name, const char *value) {
    if (labels->count >= MAX_LABELS)
        return;
    labels->items[labels->count * 2] = name;
    labels->items[labels->count * 2 + 1] = value ? value : "";
    labels->count++;
    labels->items[labels->count * 2] = NULL;
}

static void labels_add_owned(Labels *labels, gchar *name, gchar *value) {
    g_ptr_array_add(labels->owned, name);
    g_ptr_array_add(labels->owned, value);
    labels_add(labels, name, value);
}

static void labels_copy(Labels *to, const Labels *from) {
    labels_init(to);
    for (int i = 0; i < from->count; i++)
        labels_add(to, from->items[i * 2], from->items[i * 2 + 1]);
}

/* Shortest text that reads back as the same double: sensors report 0.3,
 * which %.17g would print as 0.29999999999999999. */
static void format_number(char *buffer, gsize size, double value) {
    g_ascii_formatd(buffer, size, "%.15g", value);
    if (g_ascii_strtod(buffer, NULL) != value)
        g_ascii_formatd(buffer, size, "%.17g", value);
}

static gchar *value_text(const EventValue *value) {
    switch (value->kind) {
    case VALUE_BOOL:
        return g_strdup(value->boolean ? "1" : "0");
    case VALUE_NUMBER: {
        char buffer[G_ASCII_DTOSTR_BUF_SIZE];
        format_number(buffer, sizeof(buffer), value->number);
        return g_strdup(buffer);
    }
    case VALUE_STRING:
        return g_strdup(value->text ? value->text : "");
    default:
        return g_strdup("");
    }
}

/* Booleans, plus strings some events use for on/off states ("active",
 * "inactive" for relays). */
static gboolean value_state(const EventValue *value, double *out) {
    static const char *const on[] = {"true", "1", "active", "on", "open", "yes", NULL};
    static const char *const off[] = {"false", "0", "inactive", "off", "closed", "no", NULL};
    if (value->kind == VALUE_BOOL) {
        *out = value->boolean ? 1 : 0;
        return TRUE;
    }
    if (value->kind != VALUE_STRING || !value->text)
        return FALSE;
    for (int i = 0; on[i]; i++)
        if (g_ascii_strcasecmp(value->text, on[i]) == 0) {
            *out = 1;
            return TRUE;
        }
    for (int i = 0; off[i]; i++)
        if (g_ascii_strcasecmp(value->text, off[i]) == 0) {
            *out = 0;
            return TRUE;
        }
    return FALSE;
}

static const EventValue *find_value(const EventValue *values, guint count, const char *name) {
    for (guint i = 0; i < count; i++)
        if (strcmp(values[i].name, name) == 0 && values[i].kind != VALUE_NONE)
            return &values[i];
    return NULL;
}

static gboolean is_data(const CatalogTopic *topic, const char *name, const CatalogField **field) {
    gboolean source = FALSE;
    *field = catalog_topic_field(topic, name, &source);
    return *field && !source;
}

/* Air quality: AXIS D6310 and other AirQualityMonitor devices. */
typedef struct {
    const char *field;
    const char *family;
    const char *help;
    const char *label;
    const char *label_value;
} AirMapping;

static const AirMapping air_mappings[] = {
    {"PM1.0", "axis_air_quality_pm_micrograms_per_cubic_meter", "Particulate matter concentration by particle size.",
     "size", "1.0"},
    {"PM2.5", "axis_air_quality_pm_micrograms_per_cubic_meter", "Particulate matter concentration by particle size.",
     "size", "2.5"},
    {"PM4.0", "axis_air_quality_pm_micrograms_per_cubic_meter", "Particulate matter concentration by particle size.",
     "size", "4.0"},
    {"PM10.0", "axis_air_quality_pm_micrograms_per_cubic_meter", "Particulate matter concentration by particle size.",
     "size", "10.0"},
    {"CO2", "axis_air_quality_co2_ppm", "Carbon dioxide concentration.", NULL, NULL},
    {"VOC", "axis_air_quality_voc_index", "Volatile organic compounds index.", NULL, NULL},
    {"NOx", "axis_air_quality_nox_index", "Nitrogen oxides index.", NULL, NULL},
    {"AQI", "axis_air_quality_index", "Air quality index.", NULL, NULL},
    {"Temperature", "axis_air_quality_temperature", "Temperature, in the unit set on the device.", NULL, NULL},
    {"Humidity", "axis_air_quality_humidity_percent", "Relative humidity.", NULL, NULL},
    {"HeatIndex", "axis_air_quality_heat_index", "Heat index, in the device's temperature unit.", NULL, NULL},
    {"Humidex", "axis_air_quality_humidex", "Humidex.", NULL, NULL},
};

static void map_air_metadata(Registry *registry, const CatalogTopic *topic, const EventValue *values, guint count,
                             const Labels *base) {
    for (guint i = 0; i < count; i++) {
        const CatalogField *field;
        if (values[i].kind != VALUE_NUMBER || !is_data(topic, values[i].name, &field))
            continue;
        const AirMapping *mapping = NULL;
        for (gsize m = 0; m < G_N_ELEMENTS(air_mappings); m++)
            if (strcmp(air_mappings[m].field, values[i].name) == 0)
                mapping = &air_mappings[m];

        Labels labels;
        labels_copy(&labels, base);
        if (mapping && mapping->label)
            labels_add(&labels, mapping->label, mapping->label_value);
        if (!mapping)
            labels_add(&labels, "measurement", values[i].name);
        registry_set(registry, mapping ? mapping->family : "axis_air_quality_value", METRIC_GAUGE,
                     mapping ? mapping->help : "Other air quality measurement.", topic->full_path, labels.items,
                     values[i].number);
        labels_clear(&labels);
    }
}

static gchar *alarm_kind(const char *name) {
    if (strcmp(name, "Alarm") == 0)
        return g_strdup("threshold");
    if (strcmp(name, "Any-Active-Events") == 0)
        return g_strdup("any");
    GString *out = g_string_new(NULL);
    for (const char *cursor = name; *cursor; cursor++)
        if (g_ascii_isalnum(*cursor))
            g_string_append_c(out, g_ascii_tolower(*cursor));
    gchar *kind = g_strdup(out->str);
    g_string_free(out, TRUE);
    return kind;
}

/* "Device1Scenario2" -> "2", "Device1ScenarioANY" -> "any". */
static gchar *aoa_scenario(const CatalogTopic *topic) {
    int device = 0, end = 0;
    if (topic->levels != 3 || strcmp(topic->names[0], "CameraApplicationPlatform") != 0 ||
        strcmp(topic->names[1], "ObjectAnalytics") != 0)
        return NULL;
    if (sscanf(topic->names[2], "Device%dScenario%n", &device, &end) != 1 || end == 0)
        return NULL;
    const char *id = topic->names[2] + end;
    if (!*id)
        return NULL;
    return g_ascii_strdown(id, -1);
}

static void map_aoa(Registry *registry, const CatalogTopic *topic, const EventValue *values, guint count,
                    const char *scenario) {
    const char *const labels[] = {"scenario", scenario, NULL};
    const EventValue *type = find_value(values, count, "scenarioType");
    gboolean occupancy = type && type->kind == VALUE_STRING && type->text && strstr(type->text, "ccupancy");

    for (guint i = 0; i < count; i++) {
        const CatalogField *field;
        double state;
        if (!is_data(topic, values[i].name, &field))
            continue;
        if (strcmp(values[i].name, "active") == 0 && value_state(&values[i], &state)) {
            registry_set(registry, "axis_aoa_scenario_active", METRIC_GAUGE,
                         "Object Analytics scenario is triggered (1) or not (0).", topic->full_path, labels, state);
        } else if (occupancy && values[i].kind == VALUE_NUMBER) {
            if (strcmp(values[i].name, "total") == 0) {
                registry_set(registry, "axis_aoa_occupancy_all", METRIC_GAUGE,
                             "Objects of any class in an Object Analytics occupancy area.", topic->full_path, labels,
                             values[i].number);
            } else {
                const char *const class_labels[] = {"scenario", scenario, "class", values[i].name, NULL};
                registry_set(registry, "axis_aoa_occupancy", METRIC_GAUGE,
                             "Objects of one class in an Object Analytics occupancy area.", topic->full_path,
                             class_labels, values[i].number);
            }
        }
    }
}

static void map_generic(Registry *registry, const CatalogTopic *topic, const EventValue *values, guint count,
                        const Labels *base) {
    for (guint i = 0; i < count; i++) {
        const CatalogField *field;
        double state;
        if (!is_data(topic, values[i].name, &field))
            continue;

        Labels labels;
        labels_copy(&labels, base);
        labels_add(&labels, "field", values[i].name);
        if (values[i].kind == VALUE_NUMBER)
            registry_set(registry, "axis_event_value", METRIC_GAUGE, "Last numeric value of an event field.",
                         topic->full_path, labels.items, values[i].number);
        else if (value_state(&values[i], &state))
            registry_set(registry, "axis_event_state", METRIC_GAUGE, "Last state of an event field, 1 or 0.",
                         topic->full_path, labels.items, state);
        labels_clear(&labels);
    }
}

void registry_event(Registry *registry, const CatalogTopic *topic, const EventValue *values, guint count, double now) {
    Labels sources;
    labels_init(&sources);
    for (guint i = 0; i < topic->sources->len; i++) {
        const CatalogField *field = g_ptr_array_index(topic->sources, i);
        const EventValue *value = find_value(values, count, field->name);
        if (value)
            labels_add_owned(&sources, registry_label_name(field->name), value_text(value));
    }

    Labels common;
    labels_init(&common);
    labels_add(&common, "topic", topic->path);
    for (int i = 0; i < sources.count; i++)
        labels_add(&common, sources.items[i * 2], sources.items[i * 2 + 1]);

    registry_add(registry, "axis_event_notifications_total", METRIC_COUNTER,
                 "Event notifications received since the app started.", topic->full_path, common.items, 1);
    registry_set(registry, "axis_event_last_timestamp_seconds", METRIC_GAUGE,
                 "Unix time of the last notification of an event.", topic->full_path, common.items, now);

    /* Count off -> on transitions of stateful events. The state delivered on
     * subscribing is not a transition. */
    if (topic->property) {
        for (guint i = 0; i < topic->data->len; i++) {
            const CatalogField *field = g_ptr_array_index(topic->data, i);
            const EventValue *value = field->state ? find_value(values, count, field->name) : NULL;
            double state;
            if (!value || !value_state(value, &state))
                continue;
            GString *state_key = g_string_new(topic->full_path);
            g_string_append_c(state_key, '\x1f');
            for (int s = 0; s < sources.count * 2; s++) {
                g_string_append(state_key, sources.items[s]);
                g_string_append_c(state_key, '\x1e');
            }
            gpointer previous;
            gboolean known = g_hash_table_lookup_extended(registry->states, state_key->str, NULL, &previous);
            registry_add(registry, "axis_event_activations_total", METRIC_COUNTER,
                         "Times a stateful event turned active since the app started.", topic->full_path, common.items,
                         known && !GPOINTER_TO_INT(previous) && state ? 1 : 0);
            g_hash_table_replace(registry->states, g_strdup(state_key->str), GINT_TO_POINTER(state ? 1 : 0));
            g_string_free(state_key, TRUE);
            break;
        }
    }

    gchar *scenario = aoa_scenario(topic);
    const EventValue *sensor = find_value(values, count, "sensor_name");
    gchar *sensor_text = sensor ? value_text(sensor) : g_strdup("");

    if (strcmp(topic->path, "AirQualityMonitor/Metadata") == 0) {
        const char *const base[] = {"sensor", sensor_text, NULL};
        Labels labels;
        labels_init(&labels);
        for (int i = 0; base[i]; i += 2)
            labels_add(&labels, base[i], base[i + 1]);
        map_air_metadata(registry, topic, values, count, &labels);
        labels_clear(&labels);
    } else if (topic->levels == 2 && strcmp(topic->names[0], "AirQualityMonitor") == 0 &&
               find_value(values, count, "active")) {
        double state;
        if (value_state(find_value(values, count, "active"), &state)) {
            gchar *kind = alarm_kind(topic->names[1]);
            const EventValue *measurement = find_value(values, count, "source");
            gchar *measurement_text = measurement ? value_text(measurement) : g_strdup("");
            const char *const labels[] = {"sensor", sensor_text, "alarm", kind, "measurement", measurement_text, NULL};
            registry_set(registry, "axis_air_quality_alarm", METRIC_GAUGE,
                         "Air quality alarm is active (1) or not (0).", topic->full_path, labels, state);
            g_free(measurement_text);
            g_free(kind);
        }
    } else if (topic->levels == 3 && strcmp(topic->names[0], "CameraApplicationPlatform") == 0 &&
               strcmp(topic->names[1], "AXISImageHealthAnalytics") == 0) {
        const EventValue *active = find_value(values, count, "active");
        double state;
        if (active && value_state(active, &state)) {
            gchar *kind = alarm_kind(topic->names[2]);
            const char *const labels[] = {"alarm", kind, NULL};
            registry_set(registry, "axis_image_health_alarm", METRIC_GAUGE,
                         "AXIS Image Health Analytics alarm is active (1) or not (0).", topic->full_path, labels,
                         state);
            g_free(kind);
        }
    } else if (scenario) {
        map_aoa(registry, topic, values, count, scenario);
    } else {
        map_generic(registry, topic, values, count, &common);
    }

    g_free(sensor_text);
    g_free(scenario);
    labels_clear(&common);
    labels_clear(&sources);
}

/* ------------------------------------------------------------- rendering */

static gint compare_strings(gconstpointer a, gconstpointer b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void append_number(GString *out, double value) {
    char buffer[G_ASCII_DTOSTR_BUF_SIZE];
    if (isnan(value))
        g_string_append(out, "NaN");
    else if (isinf(value))
        g_string_append(out, value > 0 ? "+Inf" : "-Inf");
    else if (value == floor(value) && fabs(value) < 1e15)
        g_string_append_printf(out, "%.0f", value);
    else {
        format_number(buffer, sizeof(buffer), value);
        g_string_append(out, buffer);
    }
}

gchar *registry_render(const Registry *registry) {
    GString *out = g_string_new(NULL);
    GPtrArray *names = g_ptr_array_new();
    GHashTableIter iter;
    gpointer key;

    g_hash_table_iter_init(&iter, registry->families);
    while (g_hash_table_iter_next(&iter, &key, NULL))
        g_ptr_array_add(names, key);
    g_ptr_array_sort(names, compare_strings);

    for (guint i = 0; i < names->len; i++) {
        const Family *family = g_hash_table_lookup(registry->families, g_ptr_array_index(names, i));
        g_string_append_printf(out, "# HELP %s ", family->name);
        append_escaped(out, family->help, FALSE);
        g_string_append_printf(out, "\n# TYPE %s %s\n", family->name,
                               family->type == METRIC_COUNTER ? "counter" : "gauge");

        GPtrArray *labels = g_ptr_array_new();
        g_hash_table_iter_init(&iter, family->series);
        while (g_hash_table_iter_next(&iter, &key, NULL))
            g_ptr_array_add(labels, key);
        g_ptr_array_sort(labels, compare_strings);
        for (guint j = 0; j < labels->len; j++) {
            const Series *series = g_hash_table_lookup(family->series, g_ptr_array_index(labels, j));
            g_string_append(out, family->name);
            g_string_append(out, series->labels);
            g_string_append_c(out, ' ');
            append_number(out, series->value);
            g_string_append_c(out, '\n');
        }
        g_ptr_array_free(labels, TRUE);
    }
    g_ptr_array_free(names, TRUE);

    /* Not g_string_free(out, FALSE): it can inline to
     * g_string_free_and_steal(), which older AXIS OS lacks. */
    gchar *text = g_strdup(out->str);
    g_string_free(out, TRUE);
    return text;
}
