/*
 * tantraos-memhog: memory stress test app (M2.6). Not on the home screen.
 *
 *   tantraos-memhog <MB> <app id>
 *
 * Opens a window, then allocates <MB> of memory 16 MB at a time and fills it
 * with random bytes (incompressible, so zram cannot make it smaller), keeping
 * the window responsive in between. The app id (also its D-Bus name on the
 * session bus, which the test pings to check responsiveness) lets several
 * copies run at once, each as its own app.
 */
#include <adwaita.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>

#define CHUNK_MB 16

static struct {
	unsigned target_mb, done_mb;
	uint64_t seed;
	GtkLabel *label;
} M;

static void fill(void *p, size_t n)
{
	uint64_t *w = p, x = M.seed;
	for (size_t i = 0; i < n / 8; i++) {
		x ^= x << 13;
		x ^= x >> 7;
		x ^= x << 17;
		w[i] = x;
	}
	M.seed = x;
}

static gboolean grow(gpointer data)
{
	(void)data;
	if (M.done_mb >= M.target_mb)
		return G_SOURCE_REMOVE;
	size_t n = (size_t)CHUNK_MB << 20;
	void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED) {
		gtk_label_set_text(M.label, "Could not allocate more memory");
		return G_SOURCE_REMOVE;
	}
	fill(p, n); /* kept until the app ends */
	M.done_mb += CHUNK_MB;
	char *t = g_strdup_printf("Memory test\n%u of %u MB in use", M.done_mb, M.target_mb);
	gtk_label_set_text(M.label, t);
	g_free(t);
	return M.done_mb < M.target_mb ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}

static void activate(GtkApplication *app, gpointer data)
{
	(void)data;
	GtkWidget *win = adw_application_window_new(app);
	GtkWidget *label = gtk_label_new("Memory test");
	gtk_label_set_justify(GTK_LABEL(label), GTK_JUSTIFY_CENTER);
	gtk_widget_add_css_class(label, "title-2");
	M.label = GTK_LABEL(label);
	adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), label);
	gtk_window_set_title(GTK_WINDOW(win), "Memory test");
	gtk_window_present(GTK_WINDOW(win));
	g_timeout_add(20, grow, NULL);
}

int main(int argc, char **argv)
{
	if (argc != 3 || !g_application_id_is_valid(argv[2])) {
		g_printerr("usage: tantraos-memhog <MB> <app id>\n");
		return 2;
	}
	M.target_mb = (unsigned)strtoul(argv[1], NULL, 10);
	M.seed = 0x9e3779b97f4a7c15ULL ^ (uint64_t)g_get_monotonic_time();
	AdwApplication *app = adw_application_new(argv[2], G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	char *args[] = { argv[0], NULL };
	int r = g_application_run(G_APPLICATION(app), 1, args);
	g_object_unref(app);
	return r;
}
