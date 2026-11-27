#include <glib.h>
#include <stdio.h>
#include <string.h>

#include "aoa.h"
#include "cJSON.h"
#include "catalog.h"
#include "registry.h"

static int failures;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition);                              \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static void check_contains(const char *text, const char *wanted, int line) {
    if (!strstr(text, wanted)) {
        fprintf(stderr, "test_exporter.c:%d: missing line: %s\n--- output ---\n%s\n", line, wanted, text);
        failures++;
    }
}

static void check_absent(const char *text, const char *unwanted, int line) {
    if (strstr(text, unwanted)) {
        fprintf(stderr, "test_exporter.c:%d: unexpected: %s\n--- output ---\n%s\n", line, unwanted, text);
        failures++;
    }
}

#define CONTAINS(text, wanted) check_contains(text, wanted, __LINE__)
#define ABSENT(text, unwanted) check_absent(text, unwanted, __LINE__)

static GPtrArray *load_catalog(const char *dir, const char *name) {
    gchar *path = g_build_filename(dir, name, NULL);
    gchar *xml = NULL;
    gsize length = 0;
    GError *error = NULL;
    GPtrArray *topics = NULL;

    if (g_file_get_contents(path, &xml, &length, &error))
        topics = catalog_parse(xml, (gssize)length, &error);
    if (!topics)
        fprintf(stderr, "%s: %s\n", path, error ? error->message : "no topics");
    g_clear_error(&error);
    g_free(xml);
    g_free(path);
    return topics;
}

static const CatalogTopic *find_topic(GPtrArray *topics, const char *path) {
    for (guint i = 0; topics && i < topics->len; i++) {
        const CatalogTopic *topic = g_ptr_array_index(topics, i);
        if (strcmp(topic->path, path) == 0)
            return topic;
    }
    fprintf(stderr, "topic not in catalog: %s\n", path);
    failures++;
    return NULL;
}

static EventValue boolean(const char *name, gboolean value) {
    return (EventValue){.name = name, .kind = VALUE_BOOL, .boolean = value};
}

static EventValue number(const char *name, double value) {
    return (EventValue){.name = name, .kind = VALUE_NUMBER, .number = value};
}

static EventValue text(const char *name, const char *value) {
    return (EventValue){.name = name, .kind = VALUE_STRING, .text = value};
}

static void test_catalog(const char *dir) {
    GPtrArray *d6310 = load_catalog(dir, "event-instances-d6310.xml");
    GPtrArray *p3288 = load_catalog(dir, "event-instances-p3288.xml");
    CHECK(d6310 && d6310->len > 20);
    CHECK(p3288 && p3288->len > 20);

    const CatalogTopic *metadata = find_topic(d6310, "AirQualityMonitor/Metadata");
    if (metadata) {
        gboolean source = FALSE;
        const CatalogField *field;
        CHECK(strcmp(metadata->full_path, "tnsaxis:AirQualityMonitor/tnsaxis:Metadata") == 0);
        CHECK(!metadata->property);
        field = catalog_topic_field(metadata, "sensor_name", &source);
        CHECK(field && source && field->type == FIELD_STRING);
        field = catalog_topic_field(metadata, "PM2.5", &source);
        CHECK(field && !source && field->type == FIELD_DOUBLE);
        field = catalog_topic_field(metadata, "CO2", &source);
        CHECK(field && !source && field->type == FIELD_INT);
    }

    const CatalogTopic *alarm = find_topic(d6310, "AirQualityMonitor/Alarm");
    if (alarm) {
        CHECK(alarm->property);
        CHECK(alarm->sources->len == 2);
        const CatalogField *active = catalog_topic_field(alarm, "active", NULL);
        CHECK(active && active->state && active->type == FIELD_BOOL);
    }

    const CatalogTopic *blur = find_topic(p3288, "CameraApplicationPlatform/AXISImageHealthAnalytics/Blur");
    if (blur) {
        CHECK(strcmp(blur->full_path,
                     "tnsaxis:CameraApplicationPlatform/tnsaxis:AXISImageHealthAnalytics/tnsaxis:Blur") == 0);
        CHECK(blur->property);
        CHECK(strstr(blur->nice_name, "Image Health Analytics - Blur") != NULL);
    }

    /* Levels without a nice name fall back to their topic name. */
    const CatalogTopic *audit = find_topic(p3288, "Device/Log/Audit");
    if (audit)
        CHECK(strcmp(audit->nice_name, "Device / Log / Audit") == 0);

    /* ONVIF root with an Axis child level. */
    const CatalogTopic *port = find_topic(p3288, "Device/IO/Port");
    if (port) {
        CHECK(strcmp(port->ns[0], "tns1") == 0);
        CHECK(strcmp(port->ns[1], "tnsaxis") == 0);
    }

    const CatalogTopic *occupancy = find_topic(p3288, "CameraApplicationPlatform/ObjectAnalytics/Device1Scenario2");
    if (occupancy) {
        const CatalogField *total = catalog_topic_field(occupancy, "total", NULL);
        CHECK(total && total->type == FIELD_INT);
    }

    if (d6310)
        g_ptr_array_free(d6310, TRUE);
    if (p3288)
        g_ptr_array_free(p3288, TRUE);
}

static void test_path_matches(void) {
    CHECK(catalog_path_matches("MQTT/Message/Stateless", "Media, MQTT"));
    CHECK(catalog_path_matches("Media", "Media"));
    CHECK(catalog_path_matches("Device/IO/Port", "Device/IO/"));
    CHECK(!catalog_path_matches("MediaClip/Playing", "Media"));
    CHECK(!catalog_path_matches("Device/IO/Port", ""));
    CHECK(catalog_path_matches("RecordingConfig/CreateRecording", "Media\nRecordingConfig"));
}

static void test_air_quality(const char *dir) {
    GPtrArray *topics = load_catalog(dir, "event-instances-d6310.xml");
    Registry *registry = registry_new(1000);
    const CatalogTopic *metadata = find_topic(topics, "AirQualityMonitor/Metadata");
    const CatalogTopic *vaping = find_topic(topics, "AirQualityMonitor/Vaping");
    const CatalogTopic *alarm = find_topic(topics, "AirQualityMonitor/Alarm");

    if (metadata && vaping && alarm) {
        EventValue reading[] = {text("sensor_name", "D6310"), number("PM2.5", 3.25), number("PM1.0", 0.3),
                                number("PM10.0", 7),          number("CO2", 612),    number("Temperature", 21.5),
                                number("Humidity", 40.1),     number("AQI", 18)};
        EventValue vape[] = {text("sensor_name", "D6310"), boolean("active", TRUE)};
        EventValue threshold[] = {text("source", "CO2"), text("sensor_name", "D6310"), boolean("active", FALSE)};
        registry_event(registry, metadata, reading, G_N_ELEMENTS(reading), 1000);
        registry_event(registry, vaping, vape, G_N_ELEMENTS(vape), 1001);
        registry_event(registry, alarm, threshold, G_N_ELEMENTS(threshold), 1002);

        gchar *out = registry_render(registry);
        CONTAINS(out, "# TYPE axis_air_quality_pm_micrograms_per_cubic_meter gauge\n");
        CONTAINS(out, "axis_air_quality_pm_micrograms_per_cubic_meter{sensor=\"D6310\",size=\"2.5\"} 3.25\n");
        CONTAINS(out, "axis_air_quality_pm_micrograms_per_cubic_meter{sensor=\"D6310\",size=\"10.0\"} 7\n");
        /* Shortest form, not 0.29999999999999999. */
        CONTAINS(out, "axis_air_quality_pm_micrograms_per_cubic_meter{sensor=\"D6310\",size=\"1.0\"} 0.3\n");
        CONTAINS(out, "axis_air_quality_co2_ppm{sensor=\"D6310\"} 612\n");
        CONTAINS(out, "axis_air_quality_temperature{sensor=\"D6310\"} 21.5\n");
        CONTAINS(out, "axis_air_quality_index{sensor=\"D6310\"} 18\n");
        CONTAINS(out, "axis_air_quality_alarm{sensor=\"D6310\",alarm=\"vaping\",measurement=\"\"} 1\n");
        CONTAINS(out, "axis_air_quality_alarm{sensor=\"D6310\",alarm=\"threshold\",measurement=\"CO2\"} 0\n");
        CONTAINS(out, "axis_event_last_timestamp_seconds{topic=\"AirQualityMonitor/Metadata\","
                      "sensor_name=\"D6310\"} 1000\n");
        /* Profiled topics are not repeated as generic values. */
        ABSENT(out, "axis_event_value{topic=\"AirQualityMonitor/Metadata\"");
        g_free(out);
    }

    registry_free(registry);
    if (topics)
        g_ptr_array_free(topics, TRUE);
}

static void test_image_health_activations(const char *dir) {
    GPtrArray *topics = load_catalog(dir, "event-instances-p3288.xml");
    Registry *registry = registry_new(1000);
    const CatalogTopic *block = find_topic(topics, "CameraApplicationPlatform/AXISImageHealthAnalytics/Block");
    const CatalogTopic *any =
        find_topic(topics, "CameraApplicationPlatform/AXISImageHealthAnalytics/Any-Active-Events");
    const char *activations = "axis_event_activations_total{topic=\"CameraApplicationPlatform/"
                              "AXISImageHealthAnalytics/Block\"} ";

    if (block && any) {
        EventValue on[] = {boolean("active", TRUE)};
        EventValue off[] = {boolean("active", FALSE)};

        /* The state delivered on subscribing is not an activation. */
        registry_event(registry, block, on, 1, 1);
        gchar *out = registry_render(registry);
        CONTAINS(out, "axis_image_health_alarm{alarm=\"block\"} 1\n");
        CONTAINS(out, "# TYPE axis_event_activations_total counter\n");
        gchar *line = g_strconcat(activations, "0\n", NULL);
        CONTAINS(out, line);
        g_free(line);
        g_free(out);

        registry_event(registry, block, on, 1, 2);
        registry_event(registry, block, off, 1, 3);
        registry_event(registry, block, on, 1, 4);
        registry_event(registry, any, on, 1, 4);
        out = registry_render(registry);
        line = g_strconcat(activations, "1\n", NULL);
        CONTAINS(out, line);
        g_free(line);
        CONTAINS(out, "axis_image_health_alarm{alarm=\"any\"} 1\n");
        CONTAINS(out, "axis_event_notifications_total{topic=\"CameraApplicationPlatform/"
                      "AXISImageHealthAnalytics/Block\"} 4\n");
        g_free(out);

        /* Forgetting a topic drops its series and its remembered state. */
        registry_forget(registry, block->full_path);
        out = registry_render(registry);
        ABSENT(out, "alarm=\"block\"");
        g_free(out);
        registry_event(registry, block, on, 1, 5);
        out = registry_render(registry);
        line = g_strconcat(activations, "0\n", NULL);
        CONTAINS(out, line);
        g_free(line);
        g_free(out);
    }

    registry_free(registry);
    if (topics)
        g_ptr_array_free(topics, TRUE);
}

static void test_object_analytics(const char *dir) {
    GPtrArray *topics = load_catalog(dir, "event-instances-p3288.xml");
    Registry *registry = registry_new(1000);
    const CatalogTopic *occupancy = find_topic(topics, "CameraApplicationPlatform/ObjectAnalytics/Device1Scenario2");
    const CatalogTopic *motion = find_topic(topics, "CameraApplicationPlatform/ObjectAnalytics/Device1Scenario1");
    const CatalogTopic *any = find_topic(topics, "CameraApplicationPlatform/ObjectAnalytics/Device1ScenarioANY");

    if (occupancy && motion && any) {
        EventValue count[] = {text("scenarioType", "occupancyInArea"), text("triggerTime", "2026-11-27T19:00:00Z"),
                              number("total", 3), number("human", 2), text("scenario", "Scenario 2")};
        EventValue triggered[] = {text("scenarioType", "motion"), text("classTypes", "human"), text("objectId", "1234"),
                                  boolean("active", TRUE)};
        registry_event(registry, occupancy, count, G_N_ELEMENTS(count), 10);
        registry_event(registry, motion, triggered, G_N_ELEMENTS(triggered), 11);
        registry_event(registry, any, triggered + 1, 3, 11);

        gchar *out = registry_render(registry);
        CONTAINS(out, "axis_aoa_occupancy{scenario=\"2\",class=\"human\"} 2\n");
        CONTAINS(out, "axis_aoa_occupancy_all{scenario=\"2\"} 3\n");
        CONTAINS(out, "axis_aoa_scenario_active{scenario=\"1\"} 1\n");
        CONTAINS(out, "axis_aoa_scenario_active{scenario=\"any\"} 1\n");
        /* Object ids and trigger times would make a series per object. */
        ABSENT(out, "1234");
        ABSENT(out, "triggerTime");
        g_free(out);
    }

    registry_free(registry);
    if (topics)
        g_ptr_array_free(topics, TRUE);
}

static void test_generic(const char *dir) {
    GPtrArray *topics = load_catalog(dir, "event-instances-p3288.xml");
    Registry *registry = registry_new(1000);
    const CatalogTopic *port = find_topic(topics, "Device/IO/Port");
    const CatalogTopic *relay = find_topic(topics, "Device/Trigger/Relay");
    const CatalogTopic *storage = find_topic(topics, "Storage/Alert");

    if (port && relay && storage) {
        EventValue input[] = {number("port", 1), boolean("state", TRUE)};
        EventValue relay_state[] = {text("RelayToken", "0"), text("LogicalState", "inactive")};
        EventValue disk[] = {text("disk_id", "SD_\"DISK\""), number("temperature", 41), boolean("alert", FALSE),
                             number("wear", 3), number("overall_health", 0)};
        registry_event(registry, port, input, G_N_ELEMENTS(input), 1);
        registry_event(registry, relay, relay_state, G_N_ELEMENTS(relay_state), 1);
        registry_event(registry, storage, disk, G_N_ELEMENTS(disk), 1);

        gchar *out = registry_render(registry);
        CONTAINS(out, "axis_event_state{topic=\"Device/IO/Port\",port=\"1\",field=\"state\"} 1\n");
        CONTAINS(out, "axis_event_state{topic=\"Device/Trigger/Relay\",relay_token=\"0\",field=\"LogicalState\"} 0\n");
        CONTAINS(out, "axis_event_value{topic=\"Storage/Alert\",disk_id=\"SD_\\\"DISK\\\"\",field=\"wear\"} 3\n");
        CONTAINS(out, "axis_event_state{topic=\"Storage/Alert\",disk_id=\"SD_\\\"DISK\\\"\",field=\"alert\"} 0\n");
        g_free(out);
    }

    static const char *const names[][2] = {
        {"PM2.5", "pm2_5"},
        {"VideoSourceConfigurationToken", "video_source_configuration_token"},
        {"PTZConfigurationToken", "ptz_configuration_token"},
        {"device-prefix", "device_prefix"},
        {"sensor_name", "sensor_name"},
        {"Topic", "source_topic"},
    };
    gchar *name;
    for (gsize i = 0; i < G_N_ELEMENTS(names); i++) {
        name = registry_label_name(names[i][0]);
        if (strcmp(name, names[i][1]) != 0) {
            fprintf(stderr, "label name %s -> %s, expected %s\n", names[i][0], name, names[i][1]);
            failures++;
        }
        g_free(name);
    }
    name = registry_label_name("topic");
    CHECK(strcmp(name, "source_topic") == 0);
    g_free(name);
    name = registry_label_name("1st");
    CHECK(strcmp(name, "_1st") == 0);
    g_free(name);

    registry_free(registry);
    if (topics)
        g_ptr_array_free(topics, TRUE);
}

static void test_aoa_poll(void) {
    cJSON *configuration = cJSON_Parse("{\"data\":{\"scenarios\":["
                                       "{\"id\":1,\"name\":\"Door\",\"type\":\"crosslinecounting\"},"
                                       "{\"id\":2,\"name\":\"Lobby\",\"type\":\"occupancyInArea\"},"
                                       "{\"id\":3,\"name\":\"Fence\",\"type\":\"fence\"}]}}");
    GHashTable *counts = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, (GDestroyNotify)cJSON_Delete);
    /* The API documents counts as strings; devices send numbers. */
    g_hash_table_insert(counts, "1",
                        cJSON_Parse("{\"data\":{\"resetTime\":\"2026-11-27T19:00:00.000+0100\","
                                    "\"timeStamp\":\"2026-11-27T20:00:00Z\",\"total\":\"12\",\"human\":9,"
                                    "\"car\":\"3\"}}"));
    g_hash_table_insert(counts, "2", cJSON_Parse("{\"data\":{\"timestamp\":\"x\",\"total\":4,\"human\":4}}"));

    Registry *registry = registry_new(100);
    gboolean ok = FALSE;
    guint scenarios = 0;
    gchar *error = NULL;
    aoa_apply(registry, aoa_result_parse(configuration, counts), &ok, &scenarios, &error);
    CHECK(ok);
    CHECK(scenarios == 3);
    CHECK(error == NULL);

    gchar *out = registry_render(registry);
    CONTAINS(out, "# TYPE axis_aoa_crossline_count_total counter\n");
    CONTAINS(out, "axis_aoa_crossline_count_total{scenario=\"1\",class=\"human\"} 9\n");
    CONTAINS(out, "axis_aoa_crossline_count_total{scenario=\"1\",class=\"car\"} 3\n");
    CONTAINS(out, "axis_aoa_crossline_count_all_total{scenario=\"1\"} 12\n");
    CONTAINS(out, "axis_aoa_crossline_reset_timestamp_seconds{scenario=\"1\"} 1795802400\n");
    CONTAINS(out, "axis_aoa_occupancy{scenario=\"2\",class=\"human\"} 4\n");
    CONTAINS(out, "axis_aoa_occupancy_all{scenario=\"2\"} 4\n");
    CONTAINS(out, "axis_aoa_scenario_info{scenario=\"3\",name=\"Fence\",type=\"fence\"} 1\n");
    ABSENT(out, "timeStamp");
    g_free(out);

    /* A failed poll keeps the last values. */
    aoa_apply(registry, aoa_result_failed("timeout"), &ok, &scenarios, &error);
    CHECK(!ok);
    CHECK(error && strcmp(error, "timeout") == 0);
    out = registry_render(registry);
    CONTAINS(out, "axis_aoa_occupancy_all{scenario=\"2\"} 4\n");
    g_free(out);

    /* A scenario removed from the configuration disappears. */
    cJSON *smaller = cJSON_Parse("{\"data\":{\"scenarios\":[{\"id\":3,\"name\":\"Fence\",\"type\":\"fence\"}]}}");
    aoa_apply(registry, aoa_result_parse(smaller, NULL), &ok, &scenarios, &error);
    out = registry_render(registry);
    ABSENT(out, "scenario=\"2\"");
    ABSENT(out, "scenario=\"1\"");
    g_free(out);

    g_free(error);
    cJSON_Delete(smaller);
    cJSON_Delete(configuration);
    g_hash_table_destroy(counts);
    registry_free(registry);
}

static void test_series_limit(void) {
    Registry *registry = registry_new(2);
    const char *const a[] = {"n", "a", NULL};
    const char *const b[] = {"n", "b", NULL};
    const char *const c[] = {"n", "c", NULL};
    registry_set(registry, "x", METRIC_GAUGE, "help", NULL, a, 1);
    registry_set(registry, "x", METRIC_GAUGE, "help", NULL, b, 2);
    registry_set(registry, "x", METRIC_GAUGE, "help", NULL, c, 3);
    registry_set(registry, "x", METRIC_GAUGE, "help", NULL, a, 4);
    CHECK(registry_series_count(registry) == 2);
    CHECK(registry_series_dropped(registry) == 1);
    gchar *out = registry_render(registry);
    CONTAINS(out, "x{n=\"a\"} 4\n");
    ABSENT(out, "n=\"c\"");
    g_free(out);
    registry_free(registry);
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "tests/fixtures";
    test_catalog(dir);
    test_path_matches();
    test_air_quality(dir);
    test_image_health_activations(dir);
    test_object_analytics(dir);
    test_generic(dir);
    test_aoa_poll();
    test_series_limit();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all tests passed\n");
    return 0;
}
