#include "aoa.h"

#include <stdarg.h>
#include <string.h>

#define OWNER "aoa"

typedef struct {
    const char *family;
    MetricType type;
    const char *help;
    gchar **labels; /* name, value, ..., NULL */
    double value;
} Sample;

struct AoaResult {
    gboolean ok;
    gchar *error;
    guint scenarios;
    GArray *samples; /* Sample */
};

static void sample_clear(gpointer data) { g_strfreev(((Sample *)data)->labels); }

static AoaResult *result_new(void) {
    AoaResult *result = g_new0(AoaResult, 1);
    result->samples = g_array_new(FALSE, TRUE, sizeof(Sample));
    g_array_set_clear_func(result->samples, sample_clear);
    return result;
}

static void add_sample(AoaResult *result, const char *family, MetricType type, const char *help, double value,
                       const char *first_label, ...) {
    GPtrArray *labels = g_ptr_array_new();
    va_list args;
    va_start(args, first_label);
    for (const char *item = first_label; item; item = va_arg(args, const char *))
        g_ptr_array_add(labels, g_strdup(item));
    va_end(args);
    g_ptr_array_add(labels, NULL);

    Sample sample = {family, type, help, (gchar **)g_ptr_array_free(labels, FALSE), value};
    g_array_append_val(result->samples, sample);
}

/* Counts are numbers, but the API documents them as strings. */
static gboolean count_value(const cJSON *item, double *out) {
    if (cJSON_IsNumber(item)) {
        *out = item->valuedouble;
        return TRUE;
    }
    if (cJSON_IsString(item) && item->valuestring && *item->valuestring) {
        char *end = NULL;
        double value = g_ascii_strtod(item->valuestring, &end);
        if (end && *end == '\0') {
            *out = value;
            return TRUE;
        }
    }
    return FALSE;
}

static void parse_occupancy(AoaResult *result, const char *scenario, const cJSON *data) {
    const cJSON *item;
    cJSON_ArrayForEach(item, data) {
        double value;
        if (!item->string || !count_value(item, &value))
            continue;
        if (strcmp(item->string, "total") == 0)
            add_sample(result, "axis_aoa_occupancy_all", METRIC_GAUGE,
                       "Objects of any class in an Object Analytics occupancy area.", value, "scenario", scenario,
                       NULL);
        else
            add_sample(result, "axis_aoa_occupancy", METRIC_GAUGE,
                       "Objects of one class in an Object Analytics occupancy area.", value, "scenario", scenario,
                       "class", item->string, NULL);
    }
}

static void parse_crossline(AoaResult *result, const char *scenario, const cJSON *data) {
    const cJSON *item;
    cJSON_ArrayForEach(item, data) {
        double value;
        if (!item->string)
            continue;
        if (g_ascii_strcasecmp(item->string, "resetTime") == 0 && cJSON_IsString(item)) {
            GDateTime *time = g_date_time_new_from_iso8601(item->valuestring, NULL);
            if (time) {
                add_sample(result, "axis_aoa_crossline_reset_timestamp_seconds", METRIC_GAUGE,
                           "Unix time the crossline counts started or were last reset.",
                           (double)g_date_time_to_unix(time), "scenario", scenario, NULL);
                g_date_time_unref(time);
            }
            continue;
        }
        if (!count_value(item, &value))
            continue;
        if (strcmp(item->string, "total") == 0)
            add_sample(result, "axis_aoa_crossline_count_all_total", METRIC_COUNTER,
                       "Objects of any class counted crossing an Object Analytics counting line.", value, "scenario",
                       scenario, NULL);
        else
            add_sample(result, "axis_aoa_crossline_count_total", METRIC_COUNTER,
                       "Objects of one class counted crossing an Object Analytics counting line.", value, "scenario",
                       scenario, "class", item->string, NULL);
    }
}

AoaResult *aoa_result_failed(const char *error) {
    AoaResult *result = result_new();
    result->error = g_strdup(error ? error : "unknown error");
    return result;
}

AoaResult *aoa_result_parse(const cJSON *configuration, GHashTable *scenario_counts) {
    AoaResult *result = result_new();
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(configuration, "data");
    const cJSON *scenarios = cJSON_GetObjectItemCaseSensitive(data, "scenarios");
    const cJSON *scenario;

    if (!cJSON_IsArray(scenarios)) {
        const cJSON *error = cJSON_GetObjectItemCaseSensitive(configuration, "error");
        const cJSON *message = cJSON_GetObjectItemCaseSensitive(error, "message");
        result->error =
            g_strdup(cJSON_IsString(message) ? message->valuestring : "unexpected getConfiguration response");
        return result;
    }

    result->ok = TRUE;
    cJSON_ArrayForEach(scenario, scenarios) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(scenario, "id");
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(scenario, "name");
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(scenario, "type");
        if (!cJSON_IsNumber(id))
            continue;

        char key[16];
        g_snprintf(key, sizeof(key), "%d", id->valueint);
        const char *type_text = cJSON_IsString(type) ? type->valuestring : "";
        result->scenarios++;
        add_sample(result, "axis_aoa_scenario_info", METRIC_GAUGE, "Object Analytics scenarios.", 1, "scenario", key,
                   "name", cJSON_IsString(name) ? name->valuestring : "", "type", type_text, NULL);

        const cJSON *response = scenario_counts ? g_hash_table_lookup(scenario_counts, key) : NULL;
        const cJSON *counts = cJSON_GetObjectItemCaseSensitive(response, "data");
        if (!cJSON_IsObject(counts))
            continue;
        if (strcmp(type_text, "occupancyInArea") == 0)
            parse_occupancy(result, key, counts);
        else if (strcmp(type_text, "crosslinecounting") == 0)
            parse_crossline(result, key, counts);
    }
    return result;
}

void aoa_apply(Registry *registry, AoaResult *result, gboolean *ok, guint *scenarios, gchar **error) {
    *ok = result->ok;
    *scenarios = result->scenarios;
    g_free(*error);
    *error = g_strdup(result->error);

    /* A failed poll keeps the last values rather than leaving a gap. */
    if (result->ok) {
        registry_forget(registry, OWNER);
        for (guint i = 0; i < result->samples->len; i++) {
            const Sample *sample = &g_array_index(result->samples, Sample, i);
            registry_set(registry, sample->family, sample->type, sample->help, OWNER,
                         (const char *const *)sample->labels, sample->value);
        }
    }

    aoa_result_free(result);
}

void aoa_result_free(AoaResult *result) {
    if (!result)
        return;
    g_array_free(result->samples, TRUE);
    g_free(result->error);
    g_free(result);
}
