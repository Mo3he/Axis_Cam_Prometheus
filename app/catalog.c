#include "catalog.h"

#include <string.h>

#define NS_ONVIF "http://www.onvif.org/ver10/topics"
#define NS_AXIS "http://www.axis.com/2009/event/topics"

typedef enum { FRAME_OTHER, FRAME_TOPICSET, FRAME_TOPIC, FRAME_MESSAGE, FRAME_SOURCE, FRAME_DATA } FrameKind;

typedef struct {
    GHashTable *prefixes; /* prefix -> namespace URI, from every xmlns:* seen */
    GArray *frames;       /* FrameKind per open element */
    int in_topicset;
    char *ns[CATALOG_MAX_LEVELS + 1];
    char *names[CATALOG_MAX_LEVELS + 1];
    char *nice[CATALOG_MAX_LEVELS + 1];
    int levels;
    int skipped_levels; /* nesting deeper than CATALOG_MAX_LEVELS */
    CatalogTopic *current;
    int in_message;
    FrameKind section;
    GPtrArray *topics;
    GHashTable *seen; /* full_path */
} Parser;

static void field_free(gpointer data) {
    CatalogField *field = data;
    g_free(field->name);
    g_free(field);
}

static void topic_free(gpointer data) {
    CatalogTopic *topic = data;
    for (int i = 0; i < topic->levels; i++) {
        g_free(topic->ns[i]);
        g_free(topic->names[i]);
    }
    g_free(topic->path);
    g_free(topic->full_path);
    g_free(topic->nice_name);
    g_ptr_array_free(topic->sources, TRUE);
    g_ptr_array_free(topic->data, TRUE);
    g_free(topic);
}

static const char *local_name(const char *name) {
    const char *colon = strchr(name, ':');
    return colon ? colon + 1 : name;
}

static const char *attribute(const char **names, const char **values, const char *wanted) {
    for (int i = 0; names[i]; i++)
        if (strcmp(local_name(names[i]), wanted) == 0 && strncmp(names[i], "xmlns", 5) != 0)
            return values[i];
    return NULL;
}

static FieldType field_type(const char *type) {
    const char *name = local_name(type ? type : "");
    if (strcmp(name, "boolean") == 0)
        return FIELD_BOOL;
    if (strcmp(name, "double") == 0 || strcmp(name, "float") == 0 || strcmp(name, "decimal") == 0)
        return FIELD_DOUBLE;
    if (strcmp(name, "int") == 0 || strcmp(name, "integer") == 0 || strcmp(name, "long") == 0 ||
        strcmp(name, "short") == 0 || strcmp(name, "byte") == 0 || g_str_has_prefix(name, "unsigned") ||
        g_str_has_suffix(name, "Integer"))
        return FIELD_INT;
    return FIELD_STRING;
}

/* Topic namespaces are written as tns1/tnsaxis whatever prefix the document
 * uses; an unprefixed level inherits its parent's, as the device does. */
static char *topic_namespace(Parser *parser, const char *element) {
    const char *colon = strchr(element, ':');
    if (!colon)
        return parser->levels > 0 ? g_strdup(parser->ns[parser->levels - 1]) : NULL;

    char *prefix = g_strndup(element, (gsize)(colon - element));
    const char *uri = g_hash_table_lookup(parser->prefixes, prefix);
    char *ns;
    if (g_strcmp0(uri, NS_ONVIF) == 0)
        ns = g_strdup("tns1");
    else if (g_strcmp0(uri, NS_AXIS) == 0)
        ns = g_strdup("tnsaxis");
    else
        ns = g_strdup(prefix);
    g_free(prefix);
    return ns;
}

static void push_frame(Parser *parser, FrameKind kind) { g_array_append_val(parser->frames, kind); }

static void begin_message(Parser *parser, const char **names, const char **values) {
    if (parser->current || parser->levels == 0 || parser->skipped_levels)
        return;

    GString *path = g_string_new(NULL);
    GString *full = g_string_new(NULL);
    GString *nice = g_string_new(NULL);
    for (int i = 0; i < parser->levels; i++) {
        if (i) {
            g_string_append_c(path, '/');
            g_string_append_c(full, '/');
        }
        g_string_append(path, parser->names[i]);
        g_string_append_printf(full, "%s:%s", parser->ns[i], parser->names[i]);
        /* Levels without a nice name use their topic name, except the root
         * (e.g. CameraApplicationPlatform), which adds nothing. */
        const char *label = parser->nice[i] ? parser->nice[i] : i > 0 ? parser->names[i] : NULL;
        if (label) {
            if (nice->len)
                g_string_append(nice, " / ");
            g_string_append(nice, label);
        }
    }

    if (g_hash_table_contains(parser->seen, full->str)) {
        g_string_free(path, TRUE);
        g_string_free(full, TRUE);
        g_string_free(nice, TRUE);
        return;
    }

    CatalogTopic *topic = g_new0(CatalogTopic, 1);
    topic->levels = parser->levels;
    for (int i = 0; i < parser->levels; i++) {
        topic->ns[i] = g_strdup(parser->ns[i]);
        topic->names[i] = g_strdup(parser->names[i]);
    }
    topic->path = g_strdup(path->str);
    topic->full_path = g_strdup(full->str);
    topic->nice_name = g_strdup(nice->len ? nice->str : path->str);
    topic->property = g_strcmp0(attribute(names, values, "isProperty"), "true") == 0;
    topic->sources = g_ptr_array_new_with_free_func(field_free);
    topic->data = g_ptr_array_new_with_free_func(field_free);
    parser->current = topic;

    g_string_free(path, TRUE);
    g_string_free(full, TRUE);
    g_string_free(nice, TRUE);
}

static void on_start(GMarkupParseContext *context, const char *element, const char **names, const char **values,
                     gpointer user_data, GError **error) {
    (void)context;
    (void)error;
    Parser *parser = user_data;
    const char *local = local_name(element);

    for (int i = 0; names[i]; i++)
        if (g_str_has_prefix(names[i], "xmlns:"))
            g_hash_table_replace(parser->prefixes, g_strdup(names[i] + 6), g_strdup(values[i]));

    if (!parser->in_topicset) {
        if (strcmp(local, "TopicSet") == 0) {
            parser->in_topicset = 1;
            push_frame(parser, FRAME_TOPICSET);
        } else {
            push_frame(parser, FRAME_OTHER);
        }
        return;
    }

    if (parser->in_message || strcmp(local, "MessageInstance") == 0) {
        if (strcmp(local, "MessageInstance") == 0) {
            if (!parser->in_message++)
                begin_message(parser, names, values);
            push_frame(parser, FRAME_MESSAGE);
        } else if (strcmp(local, "SourceInstance") == 0) {
            parser->section = FRAME_SOURCE;
            push_frame(parser, FRAME_SOURCE);
        } else if (strcmp(local, "DataInstance") == 0) {
            parser->section = FRAME_DATA;
            push_frame(parser, FRAME_DATA);
        } else {
            if (strcmp(local, "SimpleItemInstance") == 0 && parser->current &&
                (parser->section == FRAME_SOURCE || parser->section == FRAME_DATA)) {
                const char *name = attribute(names, values, "Name");
                if (name && *name) {
                    CatalogField *field = g_new0(CatalogField, 1);
                    field->name = g_strdup(name);
                    field->type = field_type(attribute(names, values, "Type"));
                    field->state = g_strcmp0(attribute(names, values, "isPropertyState"), "true") == 0;
                    g_ptr_array_add(parser->section == FRAME_SOURCE ? parser->current->sources : parser->current->data,
                                    field);
                }
            }
            push_frame(parser, FRAME_OTHER);
        }
        return;
    }

    /* Any other element inside the topic set is a topic level. */
    if (parser->levels >= CATALOG_MAX_LEVELS || parser->skipped_levels) {
        parser->skipped_levels++;
        push_frame(parser, FRAME_TOPIC);
        return;
    }
    char *ns = topic_namespace(parser, element);
    if (!ns) {
        parser->skipped_levels++;
        push_frame(parser, FRAME_TOPIC);
        return;
    }
    parser->ns[parser->levels] = ns;
    parser->names[parser->levels] = g_strdup(local);
    parser->nice[parser->levels] = g_strdup(attribute(names, values, "NiceName"));
    parser->levels++;
    push_frame(parser, FRAME_TOPIC);
}

static void on_end(GMarkupParseContext *context, const char *element, gpointer user_data, GError **error) {
    (void)context;
    (void)element;
    (void)error;
    Parser *parser = user_data;
    if (parser->frames->len == 0)
        return;

    FrameKind kind = g_array_index(parser->frames, FrameKind, parser->frames->len - 1);
    g_array_set_size(parser->frames, parser->frames->len - 1);

    switch (kind) {
    case FRAME_TOPICSET:
        parser->in_topicset = 0;
        break;
    case FRAME_TOPIC:
        if (parser->skipped_levels) {
            parser->skipped_levels--;
        } else if (parser->levels > 0) {
            parser->levels--;
            g_clear_pointer(&parser->ns[parser->levels], g_free);
            g_clear_pointer(&parser->names[parser->levels], g_free);
            g_clear_pointer(&parser->nice[parser->levels], g_free);
        }
        break;
    case FRAME_MESSAGE:
        if (--parser->in_message > 0)
            break;
        if (parser->current) {
            g_hash_table_add(parser->seen, g_strdup(parser->current->full_path));
            g_ptr_array_add(parser->topics, parser->current);
            parser->current = NULL;
        }
        parser->section = FRAME_OTHER;
        break;
    case FRAME_SOURCE:
    case FRAME_DATA:
        parser->section = FRAME_OTHER;
        break;
    default:
        break;
    }
}

GPtrArray *catalog_parse(const char *xml, gssize length, GError **error) {
    static const GMarkupParser callbacks = {on_start, on_end, NULL, NULL, NULL};
    Parser parser = {0};
    parser.prefixes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    parser.frames = g_array_new(FALSE, FALSE, sizeof(FrameKind));
    parser.topics = g_ptr_array_new_with_free_func(topic_free);
    parser.seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

    GMarkupParseContext *context = g_markup_parse_context_new(&callbacks, 0, &parser, NULL);
    gboolean ok =
        g_markup_parse_context_parse(context, xml, length, error) && g_markup_parse_context_end_parse(context, error);
    g_markup_parse_context_free(context);

    if (parser.current)
        topic_free(parser.current);
    for (int i = 0; i < parser.levels; i++) {
        g_free(parser.ns[i]);
        g_free(parser.names[i]);
        g_free(parser.nice[i]);
    }
    g_hash_table_destroy(parser.prefixes);
    g_hash_table_destroy(parser.seen);
    g_array_free(parser.frames, TRUE);

    if (!ok) {
        g_ptr_array_free(parser.topics, TRUE);
        return NULL;
    }
    return parser.topics;
}

const CatalogField *catalog_topic_field(const CatalogTopic *topic, const char *name, gboolean *is_source) {
    for (guint i = 0; i < topic->sources->len; i++) {
        const CatalogField *field = g_ptr_array_index(topic->sources, i);
        if (strcmp(field->name, name) == 0) {
            if (is_source)
                *is_source = TRUE;
            return field;
        }
    }
    for (guint i = 0; i < topic->data->len; i++) {
        const CatalogField *field = g_ptr_array_index(topic->data, i);
        if (strcmp(field->name, name) == 0) {
            if (is_source)
                *is_source = FALSE;
            return field;
        }
    }
    return NULL;
}

gboolean catalog_path_matches(const char *path, const char *list) {
    gboolean match = FALSE;
    gchar **entries = g_strsplit_set(list ? list : "", ",\n", -1);
    for (gchar **entry = entries; *entry && !match; entry++) {
        gchar *prefix = g_strstrip(*entry);
        gsize length = strlen(prefix);
        while (length && prefix[length - 1] == '/')
            prefix[--length] = '\0';
        if (!length)
            continue;
        match = strncmp(path, prefix, length) == 0 && (path[length] == '\0' || path[length] == '/');
    }
    g_strfreev(entries);
    return match;
}
