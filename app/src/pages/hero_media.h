/**
 * @file hero_media.h
 * @brief Nền của khối hero ở trang chủ: video (nếu build có GStreamer) hoặc trình chiếu ảnh.
 */
#ifndef LTM_HERO_MEDIA_H
#define LTM_HERO_MEDIA_H

#include <gtk/gtk.h>

/** Widget nền để đặt làm child của GtkOverlay hero. */
GtkWidget *hero_media_new(void);

/** Nút ‹ 01/03 › điều khiển trình chiếu; NULL khi dùng video. */
GtkWidget *hero_media_controls(void);

/** Dừng timer/video khi thoát app. */
void hero_media_shutdown(void);

#endif /* LTM_HERO_MEDIA_H */
