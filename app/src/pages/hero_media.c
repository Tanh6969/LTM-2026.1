/**
 * @file hero_media.c
 * @brief Video nền bằng GStreamer (appsink -> GdkTexture) hoặc trình chiếu 3 ảnh mờ dần.
 *
 * Phần này chỉ phục vụ giao diện trang chủ, không liên quan tới mạng.
 */
#include "pages/hero_media.h"

#include "ui/widgets.h"

#ifdef HAVE_GST
#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/app/gstappsink.h>

/* ========================================================================= */
/* Video nền (GStreamer)                                                     */
/* ========================================================================= */

static GtkWidget  *video_picture;
static GstElement *video_pipeline;
static guint       video_bus_watch;

/* Chạy trên main thread: thay khung hình đang hiển thị. */
static gboolean video_apply_texture(gpointer data) {
    GdkTexture *texture = data;
    if (video_picture) gtk_picture_set_paintable(GTK_PICTURE(video_picture), GDK_PAINTABLE(texture));
    g_object_unref(texture);
    return G_SOURCE_REMOVE;
}

/* Chạy trên thread của GStreamer: giải mã một khung -> chuyển sang main thread. */
static GstFlowReturn video_on_sample(GstAppSink *sink, gpointer data) {
    (void)data;
    GstSample *sample = gst_app_sink_pull_sample(sink);
    if (!sample) return GST_FLOW_OK;

    GstVideoInfo info;
    GstBuffer *buffer = gst_sample_get_buffer(sample);
    GstMapInfo map;
    if (gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) &&
        gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        GBytes *bytes = g_bytes_new(map.data, map.size);
        GdkTexture *texture = gdk_memory_texture_new(
            GST_VIDEO_INFO_WIDTH(&info), GST_VIDEO_INFO_HEIGHT(&info),
            GDK_MEMORY_R8G8B8, bytes, GST_VIDEO_INFO_PLANE_STRIDE(&info, 0));
        g_bytes_unref(bytes);
        gst_buffer_unmap(buffer, &map);
        g_main_context_invoke(NULL, video_apply_texture, texture);
    }
    gst_sample_unref(sample);
    return GST_FLOW_OK;
}

/* Hết video thì tua về đầu để lặp lại. */
static gboolean video_bus_cb(GstBus *bus, GstMessage *msg, gpointer data) {
    (void)bus; (void)data;
    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS) {
        gst_element_seek_simple(video_pipeline, GST_FORMAT_TIME,
                                GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT, 0);
    } else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *err = NULL;
        gst_message_parse_error(msg, &err, NULL);
        g_warning("GStreamer: %s", err ? err->message : "unknown error");
        g_clear_error(&err);
    }
    return TRUE;
}

/* Tìm video.mp4: biến LTM_VIDEO, hoặc app/assets/ (chạy từ app/ hoặc app/build/). */
static char *video_find_path(void) {
    const char *env = g_getenv("LTM_VIDEO");
    if (env && g_file_test(env, G_FILE_TEST_EXISTS)) return g_canonicalize_filename(env, NULL);
    const char *candidates[] = {
        "assets/video.mp4",      /* chạy từ app/ (make run) */
        "../assets/video.mp4",   /* chạy từ app/build/ (meson) */
        "app/assets/video.mp4",  /* chạy từ thư mục gốc dự án */
    };
    for (gsize i = 0; i < G_N_ELEMENTS(candidates); i++)
        if (g_file_test(candidates[i], G_FILE_TEST_EXISTS))
            return g_canonicalize_filename(candidates[i], NULL);
    return NULL;
}

static void video_start(const char *path) {
    char *uri = gst_filename_to_uri(path, NULL);
    if (!uri) return;
    video_pipeline = gst_element_factory_make("playbin", "video_player");
    if (!video_pipeline) { g_free(uri); return; }
    g_object_set(video_pipeline, "uri", uri, "flags", 1 /* chỉ video */, NULL);
    g_free(uri);

    GError *err = NULL;
    GstElement *sink_bin = gst_parse_bin_from_description(
        "videoconvert ! video/x-raw,format=RGB ! appsink name=vsink sync=true max-buffers=2 drop=true",
        TRUE, &err);
    if (!sink_bin) {
        g_warning("Không tạo được video sink: %s", err ? err->message : "?");
        g_clear_error(&err);
        gst_clear_object(&video_pipeline);
        return;
    }
    GstElement *vsink = gst_bin_get_by_name(GST_BIN(sink_bin), "vsink");
    if (vsink) {
        GstAppSinkCallbacks callbacks = {.new_sample = video_on_sample};
        gst_app_sink_set_callbacks(GST_APP_SINK(vsink), &callbacks, NULL, NULL);
        gst_object_unref(vsink);
    }
    g_object_set(video_pipeline, "video-sink", sink_bin, NULL);

    GstBus *bus = gst_element_get_bus(video_pipeline);
    video_bus_watch = gst_bus_add_watch(bus, video_bus_cb, NULL);
    gst_object_unref(bus);
    gst_element_set_state(video_pipeline, GST_STATE_PLAYING);
}

GtkWidget *hero_media_new(void) {
    video_picture = gtk_picture_new();
    gtk_picture_set_content_fit(GTK_PICTURE(video_picture), GTK_CONTENT_FIT_COVER);
    gtk_picture_set_can_shrink(GTK_PICTURE(video_picture), TRUE);
    g_object_add_weak_pointer(G_OBJECT(video_picture), (gpointer *)&video_picture);

    /* Ảnh tĩnh hiển thị ngay trong lúc video đang tải. */
    GdkTexture *fallback = gdk_texture_new_from_resource("/vn/ltm/flight/tours_background.jpg");
    gtk_picture_set_paintable(GTK_PICTURE(video_picture), GDK_PAINTABLE(fallback));
    g_object_unref(fallback);

    char *path = video_find_path();
    if (path) { video_start(path); g_free(path); }
    return video_picture;
}

GtkWidget *hero_media_controls(void) { return NULL; }

void hero_media_shutdown(void) {
    if (video_bus_watch) { g_source_remove(video_bus_watch); video_bus_watch = 0; }
    if (video_pipeline) {
        gst_element_set_state(video_pipeline, GST_STATE_NULL);
        gst_clear_object(&video_pipeline);
    }
}

#else /* !HAVE_GST */

/* ========================================================================= */
/* Trình chiếu ảnh (khi không có GStreamer)                                  */
/* ========================================================================= */

#define SLIDE_COUNT 3
#define SLIDE_SECONDS 8

static GtkWidget *slide_stack;
static GtkWidget *slide_indicator;
static guint slide_index;
static guint slide_timer;

/* Giải mã ảnh đúng kích thước hiển thị để chuyển cảnh nhẹ hơn. */
static GtkWidget *slide_picture(const char *filename) {
    char *path = g_strdup_printf("/vn/ltm/flight/%s", filename);
    GdkPixbuf *pixels = gdk_pixbuf_new_from_resource_at_scale(path, 1600, 900, TRUE, NULL);
    g_free(path);
    if (!pixels) return ui_picture(filename);

    GBytes *bytes = g_bytes_new(gdk_pixbuf_get_pixels(pixels), gdk_pixbuf_get_byte_length(pixels));
    GdkTexture *texture = gdk_memory_texture_new(
        gdk_pixbuf_get_width(pixels), gdk_pixbuf_get_height(pixels),
        gdk_pixbuf_get_has_alpha(pixels) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8,
        bytes, gdk_pixbuf_get_rowstride(pixels));
    GtkWidget *picture = gtk_picture_new_for_paintable(GDK_PAINTABLE(texture));
    gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_COVER);
    gtk_picture_set_can_shrink(GTK_PICTURE(picture), TRUE);
    g_object_unref(texture);
    g_bytes_unref(bytes);
    g_object_unref(pixels);
    return picture;
}

static void slide_step(int direction) {
    if (!slide_stack || gtk_stack_get_transition_running(GTK_STACK(slide_stack))) return;
    slide_index = (slide_index + SLIDE_COUNT + direction) % SLIDE_COUNT;
    char *name = g_strdup_printf("scene-%u", slide_index);
    gtk_stack_set_visible_child_name(GTK_STACK(slide_stack), name);
    g_free(name);
    char *number = g_strdup_printf("%02u / %02d", slide_index + 1, SLIDE_COUNT);
    gtk_label_set_text(GTK_LABEL(slide_indicator), number);
    g_free(number);
}

static gboolean slide_tick(gpointer data) {
    (void)data;
    if (!slide_stack) {
        slide_timer = 0;
        return G_SOURCE_REMOVE;
    }
    if (gtk_widget_get_mapped(slide_stack)) slide_step(1); /* chỉ chạy khi trang chủ đang hiện */
    return G_SOURCE_CONTINUE;
}

static void restart_timer(void) {
    if (slide_timer) g_source_remove(slide_timer);
    slide_timer = ui_animations_enabled() ? g_timeout_add_seconds(SLIDE_SECONDS, slide_tick, NULL) : 0;
}

static void slide_manual(GtkButton *button, gpointer data) {
    (void)button;
    slide_step(GPOINTER_TO_INT(data));
    restart_timer(); /* bấm tay thì đếm lại từ đầu */
}

GtkWidget *hero_media_new(void) {
    slide_stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(slide_stack), ui_animations_enabled()
        ? GTK_STACK_TRANSITION_TYPE_CROSSFADE : GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_stack_set_transition_duration(GTK_STACK(slide_stack), 650);
    const char *scenes[SLIDE_COUNT] = {"tours_background.jpg", "clouds-background.jpg", "bg-1.jpg"};
    for (int i = 0; i < SLIDE_COUNT; i++) {
        char *name = g_strdup_printf("scene-%d", i);
        gtk_stack_add_named(GTK_STACK(slide_stack), slide_picture(scenes[i]), name);
        g_free(name);
    }
    g_object_add_weak_pointer(G_OBJECT(slide_stack), (gpointer *)&slide_stack);
    restart_timer();
    return slide_stack;
}

GtkWidget *hero_media_controls(void) {
    GtkWidget *controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(controls, "hero-controls");
    gtk_widget_set_halign(controls, GTK_ALIGN_END);
    slide_indicator = ui_label("01 / 03", "hero-indicator");
    gtk_widget_set_valign(slide_indicator, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(controls), ui_button("‹", "hero-arrow", G_CALLBACK(slide_manual), GINT_TO_POINTER(-1)));
    gtk_box_append(GTK_BOX(controls), slide_indicator);
    gtk_box_append(GTK_BOX(controls), ui_button("›", "hero-arrow", G_CALLBACK(slide_manual), GINT_TO_POINTER(1)));
    return controls;
}

void hero_media_shutdown(void) {
    if (slide_timer) { g_source_remove(slide_timer); slide_timer = 0; }
}

#endif /* HAVE_GST */
