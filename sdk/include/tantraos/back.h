/*
 * Back in TantraOS apps.
 *
 * The phone's Back (the navigation bar's button, or the edge swipe in gesture
 * navigation) reaches the focused app as the XF86Back key (KEY_BACK, sent by
 * tantraos-shell). In order:
 *
 *   1. An open dialog (AdwDialog) closes. Key events inside a dialog do not
 *      pass through the window's controllers, so each dialog gets its own
 *      handler when it is shown (notify::visible-dialog).
 *   2. libadwaita's navigation views go back a page by themselves.
 *   3. What they leave reaches the window: the app goes back its own way if
 *      back() returns TRUE (the browser's page history; or pass NULL),
 *   4. else the window minimizes. The shell takes that as going home; the
 *      app keeps running, as on a phone.
 *
 * Use: tantraos_back_init(window, back) once the AdwApplicationWindow exists.
 * Part of the TantraOS SDK (sdk/README.md): #include <tantraos/back.h>
 */
#ifndef TANTRAOS_BACK_H
#define TANTRAOS_BACK_H

#include <adwaita.h>

typedef gboolean (*TantraosBackFunc)(void);

static gboolean tantraos_back_in_dialog(GtkEventControllerKey *c, guint keyval, guint code,
					GdkModifierType mods, gpointer data)
{
	(void)code;
	(void)mods;
	(void)data;
	if (keyval != GDK_KEY_Back)
		return FALSE;
	adw_dialog_close(ADW_DIALOG(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c))));
	return TRUE;
}

static void tantraos_back_dialog_shown(GObject *window, GParamSpec *pspec, gpointer data)
{
	(void)pspec;
	(void)data;
	AdwDialog *dialog = adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(window));

	if (!dialog || g_object_get_data(G_OBJECT(dialog), "tantraos-back"))
		return;
	GtkEventController *k = gtk_event_controller_key_new();
	gtk_event_controller_set_propagation_phase(k, GTK_PHASE_CAPTURE);
	g_signal_connect(k, "key-pressed", G_CALLBACK(tantraos_back_in_dialog), NULL);
	gtk_widget_add_controller(GTK_WIDGET(dialog), k);
	g_object_set_data(G_OBJECT(dialog), "tantraos-back", GINT_TO_POINTER(1));
}

static gboolean tantraos_back_cb(GtkWidget *widget, GVariant *args, gpointer data)
{
	(void)args;
	TantraosBackFunc back = (TantraosBackFunc)data;

	if (back && back())
		return TRUE;
	gtk_window_minimize(GTK_WINDOW(widget));
	return TRUE;
}

static inline void tantraos_back_init(GtkWindow *window, TantraosBackFunc back)
{
	g_signal_connect(window, "notify::visible-dialog", G_CALLBACK(tantraos_back_dialog_shown), NULL);

	/* bubble phase: after the widgets inside (navigation views) had their turn */
	GtkEventController *c = gtk_shortcut_controller_new();
	gtk_event_controller_set_propagation_phase(c, GTK_PHASE_BUBBLE);
	gtk_shortcut_controller_add_shortcut(
		GTK_SHORTCUT_CONTROLLER(c),
		gtk_shortcut_new(gtk_keyval_trigger_new(GDK_KEY_Back, 0),
				 gtk_callback_action_new(tantraos_back_cb, (gpointer)back, NULL)));
	gtk_widget_add_controller(GTK_WIDGET(window), c);
}

#endif
