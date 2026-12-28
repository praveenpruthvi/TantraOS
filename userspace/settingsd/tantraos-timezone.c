/*
 * tantraos-timezone: prints the time zone of this internet connection.
 *
 * Asks the web services in /etc/tantraos/timezone.conf ("lookup = URL"), in
 * order, until one answers with a zone: as the whole body ("Asia/Kolkata") or
 * in <TimeZone>...</TimeZone>. They see the phone's public address, as every
 * web site does, and nothing else. Run by tantraos-timezone.service, without
 * privileges; tantraos-settingsd checks the answer before using it.
 */
#include <libsoup/soup.h>
#include <stdio.h>
#include <string.h>

#define CONF "/etc/tantraos/timezone.conf"

static char *zone_in(const char *body)
{
	const char *tag = strstr(body, "<TimeZone>");
	const char *s = tag ? tag + strlen("<TimeZone>") : body;
	size_t n = strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_+-/");
	/* the whole body, or up to the closing tag */
	if (n < 3 || n > 63 || !memchr(s, '/', n) || (tag ? s[n] != '<' : s[n + strspn(s + n, " \r\n")] != 0))
		return NULL;
	return g_strndup(s, n);
}

static char *ask(SoupSession *session, const char *url)
{
	g_autoptr(SoupMessage) msg = soup_message_new("GET", url);
	g_autoptr(GError) err = NULL;
	char body[4096];
	gsize len = 0;
	if (!msg) {
		fprintf(stderr, "tantraos-timezone: bad address %s\n", url);
		return NULL;
	}
	g_autoptr(GInputStream) in = soup_session_send(session, msg, NULL, &err);
	if (!in || !g_input_stream_read_all(in, body, sizeof(body) - 1, &len, NULL, &err)) {
		fprintf(stderr, "tantraos-timezone: %s: %s\n", url, err->message);
		return NULL;
	}
	body[len] = 0;
	if (soup_message_get_status(msg) != SOUP_STATUS_OK) {
		fprintf(stderr, "tantraos-timezone: %s: status %u\n", url, soup_message_get_status(msg));
		return NULL;
	}
	return zone_in(body);
}

int main(void)
{
	g_autofree char *conf = NULL;
	if (!g_file_get_contents(CONF, &conf, NULL, NULL)) {
		fprintf(stderr, "tantraos-timezone: cannot read %s\n", CONF);
		return 2;
	}
	g_autoptr(SoupSession) session = soup_session_new_with_options("timeout", 15, "user-agent", "TantraOS", NULL);
	g_auto(GStrv) lines = g_strsplit(conf, "\n", -1);
	for (char **l = lines; *l; l++) {
		char *eq = strchr(*l, '=');
		if (**l == '#' || !eq || strncmp(g_strstrip(*l), "lookup", 6))
			continue;
		g_autofree char *zone = ask(session, g_strstrip(strchr(*l, '=') + 1));
		if (zone) {
			puts(zone);
			return 0;
		}
	}
	return 1;
}
