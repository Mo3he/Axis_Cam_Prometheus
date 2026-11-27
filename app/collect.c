#include "collect.h"

#include <string.h>

#include "cJSON.h"
#include "catalog.h"
#include "vapix.h"

#define AOA_PATH "/local/objectanalytics/control.cgi"

static const char GET_EVENT_INSTANCES[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\"><s:Body>"
    "<GetEventInstances xmlns=\"http://www.axis.com/vapix/ws/event1\"/></s:Body></s:Envelope>";

GPtrArray *collect_catalog(gchar **error) {
    gchar *xml = vapix_post("/vapix/services", "application/soap+xml; charset=utf-8", GET_EVENT_INSTANCES, error);
    if (!xml)
        return NULL;

    GError *parse_error = NULL;
    GPtrArray *topics = catalog_parse(xml, -1, &parse_error);
    if (!topics && error)
        *error =
            g_strdup_printf("cannot parse the event catalog: %s", parse_error ? parse_error->message : "unknown error");
    g_clear_error(&parse_error);
    g_free(xml);
    return topics;
}

static gchar *property(const cJSON *list, const char *name) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(list, name);
    return g_strdup(cJSON_IsString(item) ? item->valuestring : "");
}

DeviceInfo *collect_device_info(void) {
    gchar *text = vapix_post("/axis-cgi/basicdeviceinfo.cgi", "application/json",
                             "{\"apiVersion\":\"1.0\",\"method\":\"getAllProperties\"}", NULL);
    cJSON *json = text ? cJSON_Parse(text) : NULL;
    const cJSON *list =
        cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(json, "data"), "propertyList");
    DeviceInfo *info = NULL;

    if (cJSON_IsObject(list)) {
        info = g_new0(DeviceInfo, 1);
        info->model = property(list, "ProdNbr");
        info->product = property(list, "ProdFullName");
        info->serial = property(list, "SerialNumber");
        info->firmware = property(list, "Version");
    }
    cJSON_Delete(json);
    g_free(text);
    return info;
}

void device_info_free(DeviceInfo *info) {
    if (!info)
        return;
    g_free(info->model);
    g_free(info->product);
    g_free(info->serial);
    g_free(info->firmware);
    g_free(info);
}

static cJSON *aoa_call(const char *method, int scenario, gchar **error) {
    gchar *body = scenario > 0 ? g_strdup_printf("{\"apiVersion\":\"1.2\",\"method\":\"%s\","
                                                 "\"params\":{\"scenario\":%d}}",
                                                 method, scenario)
                               : g_strdup_printf("{\"apiVersion\":\"1.2\",\"method\":\"%s\"}", method);
    gchar *text = vapix_post(AOA_PATH, "application/json", body, error);
    cJSON *json = text ? cJSON_Parse(text) : NULL;
    if (text && !json && error)
        *error = g_strdup_printf("%s: invalid JSON", method);
    g_free(text);
    g_free(body);
    return json;
}

AoaResult *collect_aoa(void) {
    gchar *error = NULL;
    cJSON *configuration = aoa_call("getConfiguration", 0, &error);
    if (!configuration) {
        AoaResult *result = aoa_result_failed(error ? error : "getConfiguration failed");
        g_free(error);
        return result;
    }

    GHashTable *counts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)cJSON_Delete);
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(configuration, "data");
    const cJSON *scenario;
    cJSON_ArrayForEach(scenario, cJSON_GetObjectItemCaseSensitive(data, "scenarios")) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(scenario, "id");
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(scenario, "type");
        const char *method = NULL;
        if (!cJSON_IsNumber(id) || !cJSON_IsString(type))
            continue;
        if (strcmp(type->valuestring, "occupancyInArea") == 0)
            method = "getOccupancy";
        else if (strcmp(type->valuestring, "crosslinecounting") == 0)
            method = "getAccumulatedCounts";
        if (!method)
            continue;
        gchar *count_error = NULL;
        cJSON *response = aoa_call(method, id->valueint, &count_error);
        g_free(count_error);
        if (response)
            g_hash_table_insert(counts, g_strdup_printf("%d", id->valueint), response);
    }

    AoaResult *result = aoa_result_parse(configuration, counts);
    g_hash_table_destroy(counts);
    cJSON_Delete(configuration);
    g_free(error);
    return result;
}
