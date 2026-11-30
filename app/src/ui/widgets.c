/**
 * @file widgets.c
 * @brief Cài đặt các widget dùng chung.
 */
#include "ui/widgets.h"

GtkWidget *ui_label(const char *text, const char *css_class) {
    GtkWidget *label = gtk_label_new(text ? text : "");
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    if (css_class) gtk_widget_add_css_class(label, css_class);
    return label;
}

GtkWidget *ui_button(const char *text, const char *css_class, GCallback callback, gpointer data) {
    GtkWidget *button = gtk_button_new_with_label(text);
    if (css_class) gtk_widget_add_css_class(button, css_class);
    if (callback) g_signal_connect(button, "clicked", callback, data);
    return button;
}

GtkWidget *ui_field(GtkWidget *parent, const char *title, const char *placeholder,
                    GtkWidget **entry_out, gboolean password) {
    GtkWidget *group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_hexpand(group, TRUE);
    gtk_box_append(GTK_BOX(group), ui_label(title, "field-caption"));

    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), placeholder);
    gtk_entry_set_visibility(GTK_ENTRY(entry), !password);
    gtk_widget_add_css_class(entry, "form-entry");
    gtk_box_append(GTK_BOX(group), entry);

    if (parent) gtk_box_append(GTK_BOX(parent), group);
    *entry_out = entry;
    return group;
}

GtkWidget *ui_card(const char *css_class, int spacing) {
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, spacing);
    if (css_class) gtk_widget_add_css_class(card, css_class);
    return card;
}

GtkWidget *ui_spacer(void) {
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    return spacer;
}

GtkWidget *ui_key_value(const char *key, const char *value, const char *value_css, GtkWidget **value_out) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_append(GTK_BOX(row), ui_label(key, "muted"));
    gtk_box_append(GTK_BOX(row), ui_spacer());
    GtkWidget *val = ui_label(value, value_css ? value_css : "kv-value");
    gtk_label_set_xalign(GTK_LABEL(val), 1);
    gtk_box_append(GTK_BOX(row), val);
    if (value_out) *value_out = val;
    return row;
}

GtkWidget *ui_picture(const char *resource_name) {
    char *path = g_strdup_printf("/vn/ltm/flight/%s", resource_name);
    GtkWidget *picture = gtk_picture_new_for_resource(path);
    gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_COVER);
    gtk_picture_set_can_shrink(GTK_PICTURE(picture), TRUE);
    g_free(path);
    return picture;
}

GtkWidget *ui_icon(const char *name, gboolean white) {
    char *path = g_strdup_printf("/vn/ltm/flight/icon-%s%s.svg", name, white ? "-white" : "");
    GtkWidget *image = gtk_image_new_from_resource(path);
    gtk_widget_set_valign(image, GTK_ALIGN_CENTER);
    g_free(path);
    return image;
}

GtkWidget *ui_icon_text(const char *icon, gboolean white, const char *text, const char *css_class) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(box), ui_icon(icon, white));
    GtkWidget *label = ui_label(text, css_class);
    gtk_label_set_wrap(GTK_LABEL(label), FALSE);
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), label);
    return box;
}

void ui_clear_box(GtkWidget *box) {
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(box)) != NULL)
        gtk_box_remove(GTK_BOX(box), child);
}

gboolean ui_animations_enabled(void) {
    gboolean enabled = TRUE;
    GtkSettings *settings = gtk_settings_get_default();
    if (settings) g_object_get(settings, "gtk-enable-animations", &enabled, NULL);
    return enabled;
}
