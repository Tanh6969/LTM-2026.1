/**
 * @file ticket_export.c
 * @brief Xuất vé ra PDF: GtkWidgetPaintable → GskRenderNode → cairo PDF surface.
 */
#include "booking/ticket_export.h"

#include <cairo-pdf.h>

#include "ui/widgets.h"

#define PDF_MARGIN 28.0  /* lề trang, đơn vị point */

typedef struct {
    App *app;
    GtkWidget *source;   /* giữ ref trong lúc hộp thoại mở */
    char *pnr;
} ExportJob;

static void export_job_free(ExportJob *job) {
    g_object_unref(job->source);
    g_free(job->pnr);
    g_free(job);
}

/* Vẽ @source vào file @path. Trả FALSE và đặt @error_out nếu thất bại. */
static gboolean render_pdf(GtkWidget *source, const char *path, char **error_out) {
    int width = gtk_widget_get_width(source);
    int height = gtk_widget_get_height(source);
    if (width <= 0 || height <= 0) {
        *error_out = g_strdup("Vé chưa hiển thị trên màn hình.");
        return FALSE;
    }

    GdkPaintable *paintable = gtk_widget_paintable_new(source);
    GtkSnapshot *snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(paintable, GDK_SNAPSHOT(snapshot), width, height);
    GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
    g_object_unref(paintable);
    if (!node) {
        *error_out = g_strdup("Không chụp được nội dung vé.");
        return FALSE;
    }

    cairo_surface_t *surface = cairo_pdf_surface_create(path, width + 2 * PDF_MARGIN, height + 2 * PDF_MARGIN);
    cairo_t *cr = cairo_create(surface);
    cairo_set_source_rgb(cr, 1, 1, 1);             /* nền trắng cho bản in */
    cairo_paint(cr);
    cairo_translate(cr, PDF_MARGIN, PDF_MARGIN);
    gsk_render_node_draw(node, cr);
    cairo_show_page(cr);
    cairo_destroy(cr);
    cairo_surface_finish(surface);
    cairo_status_t status = cairo_surface_status(surface);
    cairo_surface_destroy(surface);
    gsk_render_node_unref(node);

    if (status != CAIRO_STATUS_SUCCESS) {
        *error_out = g_strdup_printf("Không ghi được file PDF (%s).", cairo_status_to_string(status));
        return FALSE;
    }
    return TRUE;
}

static void on_save_chosen(GObject *dialog, GAsyncResult *result, gpointer data) {
    ExportJob *job = data;
    GError *error = NULL;
    GFile *file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(dialog), result, &error);
    if (!file) {
        /* Khách bấm Hủy thì không báo lỗi. */
        if (error && !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED))
            app_set_status(job->app, error->message);
        g_clear_error(&error);
        export_job_free(job);
        return;
    }

    char *path = g_file_get_path(file);
    char *message = NULL;
    if (path && render_pdf(job->source, path, &message)) {
        char *name = g_file_get_basename(file);
        message = g_strdup_printf("Đã lưu vé %s vào %s.", job->pnr, name);
        g_free(name);
        GtkFileLauncher *launcher = gtk_file_launcher_new(file);
        gtk_file_launcher_launch(launcher, GTK_WINDOW(job->app->window), NULL, NULL, NULL);
        g_object_unref(launcher);
    } else if (!message) {
        message = g_strdup("Chỉ lưu được vào thư mục trên máy.");
    }
    app_set_status(job->app, message);
    g_free(message);
    g_free(path);
    g_object_unref(file);
    export_job_free(job);
}

void ticket_export_pdf(App *app, GtkWidget *source, const char *pnr) {
    ExportJob *job = g_new0(ExportJob, 1);
    job->app = app;
    job->source = g_object_ref(source);
    job->pnr = g_strdup(pnr && *pnr ? pnr : "ve");

    GtkFileDialog *dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Lưu vé điện tử");
    char *name = g_strdup_printf("Ve-%s.pdf", job->pnr);
    gtk_file_dialog_set_initial_name(dialog, name);
    g_free(name);

    GtkFileFilter *filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "PDF (*.pdf)");
    gtk_file_filter_add_suffix(filter, "pdf");
    GListStore *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    gtk_file_dialog_set_default_filter(dialog, filter);
    g_object_unref(filters);
    g_object_unref(filter);

    gtk_file_dialog_save(dialog, GTK_WINDOW(app->window), NULL, on_save_chosen, job);
    g_object_unref(dialog);
}

static void on_export_clicked(GtkButton *button, gpointer app) {
    GtkWidget *source = g_object_get_data(G_OBJECT(button), "export-source");
    if (source) ticket_export_pdf(app, source, g_object_get_data(G_OBJECT(button), "export-pnr"));
}

GtkWidget *ticket_export_button(App *app, GtkWidget *source, const char *pnr, const char *css_class) {
    GtkWidget *button = ui_button("⤓  Tải vé (PDF)", css_class, G_CALLBACK(on_export_clicked), app);
    gtk_widget_set_tooltip_text(button, "Lưu vé điện tử thành file PDF để in hoặc xuất trình khi lên máy bay.");
    g_object_set_data(G_OBJECT(button), "export-source", source);
    g_object_set_data_full(G_OBJECT(button), "export-pnr", g_strdup(pnr ? pnr : ""), g_free);
    return button;
}
