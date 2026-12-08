/* D2 spike: the Settings page in GTK 4 (see ../README.md). */
#include <gtk/gtk.h>

static const char *css =
	"window { background: #f4f5f7; }"
	".page-title { font-size: 30px; font-weight: bold; margin: 24px 16px 8px 16px; }"
	".section { font-size: 15px; font-weight: bold; color: #3b5bdb; margin: 18px 16px 6px 16px; }"
	"list.card { border-radius: 14px; margin: 0 12px; background: white; }"
	"list.card > row { min-height: 64px; padding: 0 16px; }"
	".row-title { font-size: 18px; }"
	".row-subtitle { font-size: 14px; color: #6b7280; }";

static GtkWidget *add_row(GtkWidget *list, const char *title, const char *subtitle, GtkWidget *end)
{
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *l = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_widget_add_css_class(l, "row-title");
	gtk_box_append(GTK_BOX(texts), l);
	if (subtitle) {
		GtkWidget *s = gtk_label_new(subtitle);
		gtk_label_set_xalign(GTK_LABEL(s), 0);
		gtk_widget_add_css_class(s, "row-subtitle");
		gtk_box_append(GTK_BOX(texts), s);
	}
	gtk_widget_set_valign(texts, GTK_ALIGN_CENTER);
	gtk_widget_set_hexpand(texts, end == NULL || !GTK_IS_RANGE(end));
	gtk_box_append(GTK_BOX(box), texts);
	if (end) {
		gtk_widget_set_valign(end, GTK_ALIGN_CENTER);
		gtk_box_append(GTK_BOX(box), end);
	}
	gtk_list_box_append(GTK_LIST_BOX(list), box);
	return box;
}

static GtkWidget *sw(gboolean on)
{
	GtkWidget *s = gtk_switch_new();
	gtk_switch_set_active(GTK_SWITCH(s), on);
	return s;
}

static GtkWidget *slider(double v)
{
	GtkWidget *s = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 100, 1);
	gtk_range_set_value(GTK_RANGE(s), v);
	gtk_widget_set_hexpand(s, TRUE);
	return s;
}

static GtkWidget *section(GtkWidget *page, const char *name)
{
	GtkWidget *h = gtk_label_new(name);
	gtk_label_set_xalign(GTK_LABEL(h), 0);
	gtk_widget_add_css_class(h, "section");
	gtk_box_append(GTK_BOX(page), h);
	GtkWidget *list = gtk_list_box_new();
	gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
	gtk_widget_add_css_class(list, "card");
	gtk_box_append(GTK_BOX(page), list);
	return list;
}

static void activate(GtkApplication *app, gpointer data)
{
	(void)data;
	GtkCssProvider *p = gtk_css_provider_new();
	gtk_css_provider_load_from_string(p, css);
	gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(p),
						   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	GtkWidget *win = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(win), "Settings");
	gtk_window_set_default_size(GTK_WINDOW(win), 540, 1038);
	gtk_window_set_decorated(GTK_WINDOW(win), FALSE);

	GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_margin_bottom(page, 24);
	GtkWidget *t = gtk_label_new("Settings");
	gtk_label_set_xalign(GTK_LABEL(t), 0);
	gtk_widget_add_css_class(t, "page-title");
	gtk_box_append(GTK_BOX(page), t);

	GtkWidget *l = section(page, "Connections");
	add_row(l, "Wi-Fi", "Connected", sw(TRUE));
	add_row(l, "Bluetooth", NULL, sw(FALSE));
	add_row(l, "Mobile data", NULL, sw(TRUE));
	add_row(l, "Flight mode", NULL, sw(FALSE));

	l = section(page, "Display");
	add_row(l, "Brightness", NULL, slider(70));
	add_row(l, "Dark theme", NULL, sw(FALSE));
	add_row(l, "Rotation lock", NULL, sw(FALSE));
	add_row(l, "Font size", "Default", NULL);

	l = section(page, "Sound and notifications");
	add_row(l, "Volume", NULL, slider(50));
	add_row(l, "Do not disturb", NULL, sw(FALSE));
	add_row(l, "Ringtone", "Default", NULL);

	l = section(page, "Device");
	GtkWidget *bar = gtk_progress_bar_new();
	gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), 12.4 / 64);
	gtk_widget_set_size_request(bar, 140, -1);
	add_row(l, "Storage", "12.4 GB of 64 GB used", bar);
	add_row(l, "Memory", "1.2 GB free of 2 GB", NULL);
	add_row(l, "About phone", "TantraOS 0.1", NULL);

	GtkWidget *scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), page);
	gtk_window_set_child(GTK_WINDOW(win), scroll);
	gtk_window_present(GTK_WINDOW(win));
}

int main(int argc, char **argv)
{
	GtkApplication *app = gtk_application_new("org.tantraos.SpikeGtk", G_APPLICATION_NON_UNIQUE);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	int r = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return r;
}
