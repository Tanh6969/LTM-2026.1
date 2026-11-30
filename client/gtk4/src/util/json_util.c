/**
 * @file json_util.c
 * @brief Cài đặt các hàm JSON.
 */
#include "util/json_util.h"

#include <stdlib.h>

JsonObject *json_parse_object(const char *raw, JsonParser **parser_out) {
    *parser_out = NULL;
    if (!raw || !*raw) return NULL;

    JsonParser *parser = json_parser_new();
    if (!json_parser_load_from_data(parser, raw, -1, NULL)) {
        g_object_unref(parser);
        return NULL;
    }
    JsonNode *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        g_object_unref(parser);
        return NULL;
    }
    *parser_out = parser;
    return json_node_get_object(root);
}

/* Lấy node giá trị (không phải object/array/null) của một trường. */
static JsonNode *value_node(JsonObject *obj, const char *name) {
    if (!obj || !json_object_has_member(obj, name)) return NULL;
    JsonNode *node = json_object_get_member(obj, name);
    return (node && JSON_NODE_HOLDS_VALUE(node)) ? node : NULL;
}

const char *json_str(JsonObject *obj, const char *name) {
    JsonNode *node = value_node(obj, name);
    if (node && json_node_get_value_type(node) == G_TYPE_STRING) return json_node_get_string(node);
    return "";
}

gint64 json_int(JsonObject *obj, const char *name) {
    JsonNode *node = value_node(obj, name);
    if (!node) return 0;
    GType type = json_node_get_value_type(node);
    if (type == G_TYPE_INT64) return json_node_get_int(node);
    if (type == G_TYPE_DOUBLE) return (gint64)json_node_get_double(node);
    if (type == G_TYPE_BOOLEAN) return json_node_get_boolean(node);
    if (type == G_TYPE_STRING) return g_ascii_strtoll(json_node_get_string(node), NULL, 10);
    return 0;
}

JsonObject *json_obj(JsonObject *obj, const char *name) {
    if (!obj || !json_object_has_member(obj, name)) return NULL;
    JsonNode *node = json_object_get_member(obj, name);
    return (node && JSON_NODE_HOLDS_OBJECT(node)) ? json_node_get_object(node) : NULL;
}

JsonArray *json_arr(JsonObject *obj, const char *name) {
    if (!obj || !json_object_has_member(obj, name)) return NULL;
    JsonNode *node = json_object_get_member(obj, name);
    return (node && JSON_NODE_HOLDS_ARRAY(node)) ? json_node_get_array(node) : NULL;
}

JsonBuilder *json_begin(void) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    return b;
}

void json_add_str(JsonBuilder *b, const char *name, const char *value) {
    json_builder_set_member_name(b, name);
    json_builder_add_string_value(b, value ? value : "");
}

void json_add_int(JsonBuilder *b, const char *name, gint64 value) {
    json_builder_set_member_name(b, name);
    json_builder_add_int_value(b, value);
}

char *json_finish(JsonBuilder *b) {
    json_builder_end_object(b);
    JsonNode *root = json_builder_get_root(b);
    JsonGenerator *gen = json_generator_new();
    json_generator_set_root(gen, root);
    char *text = json_generator_to_data(gen, NULL);
    g_object_unref(gen);
    json_node_free(root);
    g_object_unref(b);
    return text;
}
