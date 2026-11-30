/**
 * @file json_util.h
 * @brief Hàm đọc/ghi JSON an toàn trên json-glib.
 *
 * Các hàm đọc (json_str, json_int...) KHÔNG cảnh báo khi thiếu trường hay sai kiểu: trả về
 * "" / 0 / NULL. Nhờ vậy mã giao diện không phải kiểm tra từng trường.
 */
#ifndef LTM_JSON_UTIL_H
#define LTM_JSON_UTIL_H

#include <json-glib/json-glib.h>

/**
 * @brief Phân tích chuỗi JSON thành object.
 * @param parser_out nhận parser; người gọi phải g_object_unref(*parser_out) khi xong
 *        (object trả về sống cùng parser).
 * @return object gốc, hoặc NULL nếu JSON hỏng / không phải object (khi đó *parser_out = NULL).
 */
JsonObject *json_parse_object(const char *raw, JsonParser **parser_out);

const char *json_str(JsonObject *obj, const char *name);   /**< "" nếu thiếu */
gint64      json_int(JsonObject *obj, const char *name);   /**< nhận cả số và chuỗi số */
JsonObject *json_obj(JsonObject *obj, const char *name);   /**< NULL nếu thiếu */
JsonArray  *json_arr(JsonObject *obj, const char *name);   /**< NULL nếu thiếu */

/* ---- Tạo JSON: json_begin() -> json_add_*() -> json_finish() ---- */
JsonBuilder *json_begin(void);
void  json_add_str(JsonBuilder *b, const char *name, const char *value);
void  json_add_int(JsonBuilder *b, const char *name, gint64 value);
/** Đóng object gốc và trả về chuỗi JSON (g_free khi xong). Giải phóng luôn builder. */
char *json_finish(JsonBuilder *b);

#endif /* LTM_JSON_UTIL_H */
