/**
 * @file json_util.c
 * @brief Cài đặt các hàm JSON.
 *
 * Vai trò: lớp mỏng bọc json-glib cho toàn app.
 *   - Đọc: payload JSON của mọi response/push đi qua json_parse_object(), sau đó các trang
 *     lấy trường bằng json_str/json_int/json_obj/json_arr. Các hàm này "khoan dung": thiếu
 *     trường, sai kiểu hay obj == NULL đều trả giá trị rỗng thay vì cảnh báo/crash, vì dữ
 *     liệu đến từ mạng không thể tin tuyệt đối.
 *   - Ghi: request được dựng bằng json_begin() → json_add_*() → json_finish(), ra chuỗi
 *     g_malloc mà net_request() nhận quyền sở hữu.
 *
 * Quy tắc bộ nhớ: JsonObject trả về từ json_parse_object thuộc về parser; con trỏ chuỗi từ
 * json_str trỏ vào bên trong cây JSON. Chỉ dùng chúng trước khi g_object_unref(parser).
 *
 * Biên dịch: cần json-glib-1.0 (pkg-config --cflags --libs json-glib-1.0).
 */
#include "util/json_util.h"  /* khai báo các hàm; kéo theo <json-glib/json-glib.h>: JsonParser,
                              * JsonBuilder, JsonGenerator, JsonNode, JsonObject, JsonArray */

#include <stdlib.h>          /* hiện chưa dùng hàm nào trực tiếp */

/*
 * Phân tích chuỗi JSON @p raw và trả về object gốc.
 * [OUT] parser_out: nhận parser đang giữ cây JSON; người gọi g_object_unref khi xong.
 *                   Luôn được gán NULL trước, nên khi thất bại người gọi kiểm tra
 *                   `if (parser) g_object_unref(parser)` là đủ.
 * Kết quả: object gốc; NULL nếu raw rỗng, JSON hỏng, hoặc gốc là mảng/giá trị đơn.
 */
JsonObject *json_parse_object(const char *raw, JsonParser **parser_out) {
    *parser_out = NULL;
    if (!raw || !*raw) return NULL;  /* Response lỗi mạng hoặc push rỗng: không có gì để đọc. */

    JsonParser *parser = json_parser_new();
    /* -1: độ dài tính bằng strlen. Bỏ qua GError vì người gọi chỉ cần biết thành công hay không. */
    if (!json_parser_load_from_data(parser, raw, -1, NULL)) {
        g_object_unref(parser);
        return NULL;
    }
    JsonNode *root = json_parser_get_root(parser);
    /* Giao thức quy ước payload luôn là object {...}; gốc khác thì coi như không hợp lệ. */
    if (!root || !JSON_NODE_HOLDS_OBJECT(root)) {
        g_object_unref(parser);
        return NULL;
    }
    *parser_out = parser;  /* Giao parser cho người gọi: object chỉ sống chừng nào parser sống. */
    return json_node_get_object(root);
}

/*
 * Lấy node giá trị đơn (chuỗi/số/bool) của trường @p name.
 * Kết quả: NULL nếu obj NULL, thiếu trường, hoặc trường là object/array/null — các hàm
 * json_str/json_int dựa vào đây để không gọi nhầm json_node_get_* trên kiểu khác
 * (json-glib sẽ in cảnh báo critical nếu gọi sai kiểu).
 */
static JsonNode *value_node(JsonObject *obj, const char *name) {
    if (!obj || !json_object_has_member(obj, name)) return NULL;
    JsonNode *node = json_object_get_member(obj, name);
    return (node && JSON_NODE_HOLDS_VALUE(node)) ? node : NULL;
}

/*
 * Đọc trường chuỗi.
 * Kết quả: con trỏ vào chuỗi bên trong cây JSON (không g_free); "" nếu thiếu hoặc không
 * phải chuỗi (vd. số). Trả "" thay vì NULL để người gọi dùng thẳng *s, printf("%s") an toàn.
 */
const char *json_str(JsonObject *obj, const char *name) {
    JsonNode *node = value_node(obj, name);
    if (node && json_node_get_value_type(node) == G_TYPE_STRING) return json_node_get_string(node);
    return "";
}

/*
 * Đọc trường số nguyên, chấp nhận nhiều kiểu vì server (Go) có thể gửi số tiền dạng số
 * hoặc chuỗi tùy endpoint:
 *   số nguyên → giữ nguyên; số thực → cắt phần thập phân; bool → 1/0;
 *   chuỗi "123" → 123 (chuỗi không phải số → 0).
 * Kết quả: 0 nếu thiếu trường hoặc kiểu khác.
 */
gint64 json_int(JsonObject *obj, const char *name) {
    JsonNode *node = value_node(obj, name);
    if (!node) return 0;
    GType type = json_node_get_value_type(node);
    if (type == G_TYPE_INT64) return json_node_get_int(node);
    if (type == G_TYPE_DOUBLE) return (gint64)json_node_get_double(node);
    if (type == G_TYPE_BOOLEAN) return json_node_get_boolean(node);
    /* g_ascii_strtoll không phụ thuộc locale, cơ số 10. */
    if (type == G_TYPE_STRING) return g_ascii_strtoll(json_node_get_string(node), NULL, 10);
    return 0;
}

/* Đọc trường object con. Kết quả: object (thuộc cây JSON, không giải phóng); NULL nếu
 * thiếu hoặc không phải object. Kết quả NULL vẫn truyền tiếp vào json_str... được. */
JsonObject *json_obj(JsonObject *obj, const char *name) {
    if (!obj || !json_object_has_member(obj, name)) return NULL;
    JsonNode *node = json_object_get_member(obj, name);
    return (node && JSON_NODE_HOLDS_OBJECT(node)) ? json_node_get_object(node) : NULL;
}

/* Đọc trường mảng. Kết quả: mảng (thuộc cây JSON); NULL nếu thiếu hoặc không phải mảng,
 * nên người gọi cần kiểm tra NULL trước khi json_array_get_length. */
JsonArray *json_arr(JsonObject *obj, const char *name) {
    if (!obj || !json_object_has_member(obj, name)) return NULL;
    JsonNode *node = json_object_get_member(obj, name);
    return (node && JSON_NODE_HOLDS_ARRAY(node)) ? json_node_get_array(node) : NULL;
}

/* Bắt đầu dựng một object JSON gốc "{". Mọi json_add_* sau đó thêm trường vào object này
 * (hoặc vào object/mảng con nếu người gọi tự begin_object/begin_array). */
JsonBuilder *json_begin(void) {
    JsonBuilder *b = json_builder_new();
    json_builder_begin_object(b);
    return b;
}

/* Thêm trường chuỗi "name": "value". value NULL được ghi thành "" để server luôn nhận
 * kiểu chuỗi, không phải null. */
void json_add_str(JsonBuilder *b, const char *name, const char *value) {
    json_builder_set_member_name(b, name);
    json_builder_add_string_value(b, value ? value : "");
}

/* Thêm trường số nguyên "name": value. */
void json_add_int(JsonBuilder *b, const char *name, gint64 value) {
    json_builder_set_member_name(b, name);
    json_builder_add_int_value(b, value);
}

/*
 * Đóng object gốc "}", sinh chuỗi JSON gọn (không xuống dòng) và giải phóng builder.
 * Kết quả: chuỗi g_malloc, người gọi g_free hoặc giao thẳng cho net_request().
 * Sau hàm này không được dùng lại @p b.
 */
char *json_finish(JsonBuilder *b) {
    json_builder_end_object(b);
    JsonNode *root = json_builder_get_root(b);  /* Trả về bản sao: phải json_node_free. */
    JsonGenerator *gen = json_generator_new();
    json_generator_set_root(gen, root);
    char *text = json_generator_to_data(gen, NULL);
    g_object_unref(gen);
    json_node_free(root);
    g_object_unref(b);
    return text;
}
