#include <gtk/gtk.h>
#include <gdk/gdk.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

#define SOCKET_PATH "/tmp/clippy.sock"

typedef struct {
	int id;
	int pinned;
	char *content;
	char *created_at;
	char *kind;
	char *mime;
	int image_size;
} ClipItem;

typedef struct {
	GtkWindow *window;
	GtkListBox *list;
	GtkLabel *status;
	GtkLabel *count_label;
	GPtrArray *items;
	char *last_sig;
	guint poll_source;
	GHashTable *thumb_cache;
} App;

static int socket_connect(void)
{
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	struct sockaddr_un addr;
	if (fd < 0) return -1;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, SOCKET_PATH, sizeof(addr.sun_path) - 1);
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static unsigned char *daemon_request_bin(const char *cmd, size_t *out_len)
{
	int fd = socket_connect();
	unsigned char *buf;
	size_t cap = 65536, len = 0;
	ssize_t n;

	if (out_len) *out_len = 0;
	if (fd < 0) return NULL;
	if (write(fd, cmd, strlen(cmd)) < 0) { close(fd); return NULL; }
	shutdown(fd, SHUT_WR);
	buf = g_malloc(cap);
	while ((n = read(fd, buf + len, cap - 1 - len)) > 0) {
		len += (size_t)n;
		if (len + 4096 >= cap) {
			size_t ncap = cap * 2;
			unsigned char *nb = g_realloc(buf, ncap);
			buf = nb;
			cap = ncap;
		}
	}
	buf[len] = '\0';
	close(fd);
	if (out_len) *out_len = len;
	return buf;
}

static char *daemon_request(const char *cmd)
{
	size_t len = 0;
	unsigned char *buf = daemon_request_bin(cmd, &len);
	(void)len;
	return (char *)buf;
}

static char *json_unescape_string(const char *s, const char **end_out)
{
	GString *g = g_string_new(NULL);
	const char *p = s;
	if (*p != '"') { g_string_free(g, TRUE); return NULL; }
	p++;
	while (*p && *p != '"') {
		if (*p == '\\' && p[1]) {
			p++;
			switch (*p) {
				case 'n': g_string_append_c(g, '\n'); break;
				case 'r': g_string_append_c(g, '\r'); break;
				case 't': g_string_append_c(g, '\t'); break;
				case '\\': g_string_append_c(g, '\\'); break;
				case '"': g_string_append_c(g, '"'); break;
				default: g_string_append_c(g, *p); break;
			}
			p++;
		} else {
			g_string_append_c(g, *p);
			p++;
		}
	}
	if (*p == '"') p++;
	if (end_out) *end_out = p;
	return g_string_free(g, FALSE);
}

static void json_get_str_field(const char *obj, const char *key, char **out)
{
	char pat[64];
	const char *p;
	const char *end = NULL;
	char *v;
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	p = strstr(obj, pat);
	if (!p) return;
	p += strlen(pat);
	while (*p == ' ') p++;
	if (*p != '"') return;
	v = json_unescape_string(p, &end);
	if (v) {
		g_free(*out);
		*out = v;
	}
}

static int json_get_int_field(const char *obj, const char *key, int def)
{
	char pat[64];
	const char *p;
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	p = strstr(obj, pat);
	if (!p) return def;
	p += strlen(pat);
	return atoi(p);
}

static void clear_items(App *app)
{
	if (!app->items) return;
	for (guint i = 0; i < app->items->len; i++) {
		ClipItem *it = g_ptr_array_index(app->items, i);
		g_free(it->content);
		g_free(it->created_at);
		g_free(it->kind);
		g_free(it->mime);
		g_free(it);
	}
	g_ptr_array_set_size(app->items, 0);
}

static void trim_thumb_cache(App *app)
{
	GHashTableIter iter;
	gpointer k, v;
	if (!app->thumb_cache || !app->items) return;
	/* remove thumbs for ids no longer present */
	g_hash_table_iter_init(&iter, app->thumb_cache);
	while (g_hash_table_iter_next(&iter, &k, &v)) {
		int id = GPOINTER_TO_INT(k);
		gboolean found = FALSE;
		for (guint i = 0; i < app->items->len && !found; i++) {
			ClipItem *it = g_ptr_array_index(app->items, i);
			if (it->id == id) found = TRUE;
		}
		if (!found) g_hash_table_iter_remove(&iter);
	}
}

static const char *find_json_object_end(const char *p)
{
	int depth = 0;
	gboolean in_str = FALSE;
	for (const char *q = p; *q; q++) {
		unsigned char c = (unsigned char)*q;
		if (in_str) {
			if (c == '\\') { if (q[1]) q++; continue; }
			if (c == '"') in_str = FALSE;
			continue;
		}
		if (c == '"') in_str = TRUE;
		else if (c == '{') depth++;
		else if (c == '}') { depth--; if (depth == 0) return q; }
	}
	return NULL;
}

static void parse_items(App *app, const char *json)
{
	const char *p = json;
	clear_items(app);
	if (!json) return;
	while ((p = strstr(p, "{\"id\":")) != NULL) {
		ClipItem *it = g_new0(ClipItem, 1);
		const char *end = find_json_object_end(p);
		char *obj;
		size_t len;
		if (!end) { g_free(it); break; }
		len = (size_t)(end - p + 1);
		obj = g_malloc(len + 1);
		memcpy(obj, p, len);
		obj[len] = '\0';
		it->id = json_get_int_field(obj, "id", 0);
		it->pinned = json_get_int_field(obj, "pinned", 0);
		it->image_size = json_get_int_field(obj, "image_size", 0);
		it->content = g_strdup("");
		it->created_at = g_strdup("");
		it->kind = g_strdup("text");
		it->mime = g_strdup("");
		json_get_str_field(obj, "content", &it->content);
		json_get_str_field(obj, "created_at", &it->created_at);
		json_get_str_field(obj, "kind", &it->kind);
		json_get_str_field(obj, "mime", &it->mime);
		g_free(obj);
		g_ptr_array_add(app->items, it);
		p = end + 1;
	}
}

static void set_status(App *app, const char *msg)
{
	gtk_label_set_text(app->status, msg ? msg : "");
}

static void rebuild_list(App *app);
static char *make_list_signature(const char *json);

static void refresh_items(App *app)
{
	char *resp = daemon_request("list 50");
	char buf[64];
	char *sig;
	if (!resp) {
		set_status(app, "Daemon not reachable. Start clippyd --daemon");
		if (app->last_sig) { g_free(app->last_sig); app->last_sig = NULL; }
		clear_items(app);
		gtk_label_set_text(app->count_label, "0 items");
		rebuild_list(app);
		return;
	}
	sig = make_list_signature(resp);
	g_free(app->last_sig);
	app->last_sig = sig;
	parse_items(app, resp);
	g_free(resp);
	trim_thumb_cache(app);
	g_snprintf(buf, sizeof(buf), "%u items", app->items->len);
	gtk_label_set_text(app->count_label, buf);
	set_status(app, "Select an item to copy");
	rebuild_list(app);
}

static gboolean poll_clipboard(gpointer user_data)
{
	App *app = user_data;
	char *resp = daemon_request("list 50");
	char *sig;
	if (!resp) {
		if (app->last_sig) {
			g_free(app->last_sig);
			app->last_sig = NULL;
			set_status(app, "Daemon not reachable. Start clippyd --daemon");
			clear_items(app);
			gtk_label_set_text(app->count_label, "0 items");
			rebuild_list(app);
		}
		return G_SOURCE_CONTINUE;
	}
	sig = make_list_signature(resp);
	if (!app->last_sig || strcmp(sig, app->last_sig) != 0) {
		char buf[64];
		g_free(app->last_sig);
		app->last_sig = sig;
		parse_items(app, resp);
		g_free(resp);
		trim_thumb_cache(app);
		g_snprintf(buf, sizeof(buf), "%u items", app->items->len);
		gtk_label_set_text(app->count_label, buf);
		set_status(app, "Select an item to copy");
		rebuild_list(app);
	} else {
		g_free(sig);
		g_free(resp);
	}
	return G_SOURCE_CONTINUE;
}

static gboolean wl_copy_bytes(const unsigned char *data, size_t len, const char *mime)
{
	GError *err = NULL;
	GSubprocess *proc;
	GBytes *bytes;
	gboolean ok = FALSE;
	GSubprocessLauncher *launcher;
	char *argv_text[] = { "wl-copy", NULL };
	char *argv_mime[] = { "wl-copy", "--type", (char *)mime, NULL };
	static const unsigned char empty = 0;

	launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
	if (mime && *mime)
		proc = g_subprocess_launcher_spawnv(launcher, (const gchar * const *)argv_mime, &err);
	else
		proc = g_subprocess_launcher_spawnv(launcher, (const gchar * const *)argv_text, &err);
	g_object_unref(launcher);
	if (!proc) {
		g_clear_error(&err);
		return FALSE;
	}
	bytes = g_bytes_new(data ? data : &empty, data ? len : 0);
	ok = g_subprocess_communicate(proc, bytes, NULL, NULL, NULL, &err);
	g_bytes_unref(bytes);
	if (!ok) {
		g_clear_error(&err);
		g_object_unref(proc);
		return FALSE;
	}
	ok = g_subprocess_get_successful(proc);
	g_object_unref(proc);
	return ok;
}

static void copy_text(App *app, const char *text)
{
	const char *t = text ? text : "";
	if (!wl_copy_bytes((const unsigned char *)t, strlen(t), "text/plain;charset=utf-8")) {
		set_status(app, "Failed to copy (wl-copy unavailable?)");
		return;
	}
	set_status(app, "Copied to clipboard");
}

static gboolean fetch_image_bytes(int id, unsigned char **out, size_t *out_size, char *mime, size_t mime_size)
{
	char cmd[64];
	unsigned char *resp;
	size_t len = 0;
	char *nl;
	char *size_str;
	int img_size = 0;

	*out = NULL; *out_size = 0;
	g_snprintf(cmd, sizeof(cmd), "getimg %d", id);
	resp = daemon_request_bin(cmd, &len);
	if (!resp) return FALSE;
	if (len < 5 || memcmp(resp, "OK ", 3) != 0) { g_free(resp); return FALSE; }
	nl = memchr(resp, '\n', len);
	if (!nl) { g_free(resp); return FALSE; }
	*nl = '\0';
	/* header: OK <mime> <size> */
	{
		char *p = (char *)resp + 3;
		char *sp = strchr(p, ' ');
		if (sp) {
			*sp = '\0';
			if (mime && mime_size > 0) g_strlcpy(mime, p, mime_size);
			size_str = sp + 1;
			img_size = atoi(size_str);
		}
	}
	{
		size_t header_len = (size_t)((unsigned char *)nl - resp + 1);
		if (img_size <= 0 || header_len + (size_t)img_size > len) { g_free(resp); return FALSE; }
		*out = g_malloc((size_t)img_size);
		memcpy(*out, resp + header_len, (size_t)img_size);
		*out_size = (size_t)img_size;
	}
	g_free(resp);
	return TRUE;
}

static void copy_image_item(App *app, ClipItem *it)
{
	unsigned char *data = NULL;
	size_t size = 0;
	char mime[128] = "image/png";

	if (!fetch_image_bytes(it->id, &data, &size, mime, sizeof(mime))) {
		set_status(app, "Failed to load image");
		return;
	}
	if (!wl_copy_bytes(data, size, mime[0] ? mime : "image/png")) {
		g_free(data);
		set_status(app, "Failed to copy image (wl-copy unavailable?)");
		return;
	}
	g_free(data);
	set_status(app, "Image copied to clipboard");
}

static void run_item_cmd(App *app, ClipItem *it, const char *fmt)
{
	char cmd[64];
	char *resp;
	if (!it) return;
	g_snprintf(cmd, sizeof(cmd), fmt, it->id);
	resp = daemon_request(cmd);
	g_free(resp);
	refresh_items(app);
}

static void on_copy_clicked(GtkButton *btn, gpointer user_data)
{
	App *app = g_object_get_data(G_OBJECT(btn), "app");
	ClipItem *it = g_object_get_data(G_OBJECT(btn), "item");
	(void)user_data;
	if (!it) return;
	if (g_strcmp0(it->kind, "image") == 0)
		copy_image_item(app, it);
	else
		copy_text(app, it->content);
	run_item_cmd(app, it, "promote %d");
}

static void on_pin_clicked(GtkButton *btn, gpointer user_data)
{
	App *app = g_object_get_data(G_OBJECT(btn), "app");
	ClipItem *it = g_object_get_data(G_OBJECT(btn), "item");
	(void)user_data;
	if (!it) return;
	run_item_cmd(app, it, it->pinned ? "unpin %d" : "pin %d");
}

static void on_delete_clicked(GtkButton *btn, gpointer user_data)
{
	App *app = g_object_get_data(G_OBJECT(btn), "app");
	ClipItem *it = g_object_get_data(G_OBJECT(btn), "item");
	(void)user_data;
	if (!it) return;
	run_item_cmd(app, it, "delete %d");
}

static void on_hover_enter(GtkEventControllerMotion *c, double x, double y, gpointer user_data)
{
	(void)c; (void)x; (void)y;
	gtk_widget_set_opacity(GTK_WIDGET(user_data), 1.0);
	gtk_widget_set_sensitive(GTK_WIDGET(user_data), TRUE);
}

static void on_hover_leave(GtkEventControllerMotion *c, gpointer user_data)
{
	(void)c;
	gtk_widget_set_opacity(GTK_WIDGET(user_data), 0.0);
	gtk_widget_set_sensitive(GTK_WIDGET(user_data), FALSE);
}

static char *make_list_signature(const char *json)
{
	/* cheap signature: length + first/last ids + first content hashes */
	unsigned long h = 5381;
	size_t len = json ? strlen(json) : 0;
	if (!json) return g_strdup("0:0");
	for (size_t i = 0; i < len; i++) {
		h = ((h << 5) + h) + (unsigned char)json[i];
		/* sample to keep it cheap */
		if (len > 4096 && i > 1024 && i < len - 1024) { i = len - 1024; continue; }
	}
	return g_strdup_printf("%zu:%lu", len, h);
}

static void make_preview(char *out, size_t out_size, const char *src)
{
	size_t i = 0, j = 0;
	if (!src) src = "";
	while (src[i] && isspace((unsigned char)src[i])) i++;
	for (; src[i] && j + 1 < out_size; i++) {
		unsigned char c = (unsigned char)src[i];
		if (c == '\n' || c == '\r' || c == '\t') {
			if (j > 0 && out[j - 1] == ' ') continue;
			out[j++] = ' ';
		} else {
			out[j++] = (char)c;
		}
	}
	while (j > 0 && out[j - 1] == ' ') j--;
	out[j] = '\0';
}

static gboolean parse_hex_color(const char *s, GdkRGBA *c)
{
	char buf[32];
	size_t n = 0;
	unsigned int r=0,g=0,b=0,a=255;
	if (!s) return FALSE;
	while (*s && isspace((unsigned char)*s)) s++;
	if (*s == '#') s++;
	while (s[n] && (isxdigit((unsigned char)s[n])) && n < 16) { buf[n] = s[n]; n++; }
	buf[n] = '\0';
	while (s[n] && isspace((unsigned char)s[n])) n++;
	if (s[n] != '\0') return FALSE;
	if (strlen(buf) == 3) {
		if (sscanf(buf, "%1x%1x%1x", &r, &g, &b) != 3) return FALSE;
		r*=17; g*=17; b*=17;
	} else if (strlen(buf) == 6) {
		if (sscanf(buf, "%2x%2x%2x", &r, &g, &b) != 3) return FALSE;
	} else if (strlen(buf) == 8) {
		if (sscanf(buf, "%2x%2x%2x%2x", &r, &g, &b, &a) != 4) return FALSE;
	} else {
		return FALSE;
	}
	c->red = r / 255.0; c->green = g / 255.0; c->blue = b / 255.0; c->alpha = a / 255.0;
	return TRUE;
}

static gboolean parse_rgb_color(const char *s, GdkRGBA *c)
{
	float r=0,g=0,b=0,a=1.0f;
	int ri,gi,bi;
	char rest[8] = {0};
	if (!s) return FALSE;
	while (*s && isspace((unsigned char)*s)) s++;
	if (g_ascii_strncasecmp(s, "rgba(", 5) == 0) {
		if (sscanf(s, "rgba(%d , %d , %d , %f%7s", &ri, &gi, &bi, &a, rest) >= 4) {
			r=ri/255.f; g=gi/255.f; b=bi/255.f; c->red=r; c->green=g; c->blue=b; c->alpha=a; return (r>=0&&r<=1&&g>=0&&g<=1&&b>=0&&b<=1&&a>=0&&a<=1);
		}
	} else if (g_ascii_strncasecmp(s, "rgb(", 4) == 0) {
		if (sscanf(s, "rgb(%d , %d , %d%7s", &ri, &gi, &bi, rest) >= 3) {
			r=ri/255.f; g=gi/255.f; b=bi/255.f; c->red=r; c->green=g; c->blue=b; c->alpha=1.0; return (r>=0&&r<=1&&g>=0&&g<=1&&b>=0&&b<=1);
		}
	}
	return FALSE;
}

static gboolean parse_color_value(const char *s, GdkRGBA *out)
{
	char t[128];
	size_t i = 0, j = 0;
	if (!s) return FALSE;
	while (s[i] && isspace((unsigned char)s[i])) i++;
	while (s[i] && j + 1 < sizeof(t)) t[j++] = s[i++];
	while (j > 0 && isspace((unsigned char)t[j-1])) j--;
	t[j] = '\0';
	if (t[0] == '#') return parse_hex_color(t, out);
	if (g_ascii_strncasecmp(t, "rgb(", 4) == 0 || g_ascii_strncasecmp(t, "rgba(", 5) == 0) return parse_rgb_color(t, out);
	/* bare hex like "ff00aa" */
	if (strlen(t) == 6 || strlen(t) == 3 || strlen(t) == 8) {
		gboolean allhex = TRUE;
		for (size_t k=0;k<strlen(t);k++) if (!isxdigit((unsigned char)t[k])) { allhex = FALSE; break; }
		if (allhex) { char tmp[40]; g_snprintf(tmp, sizeof(tmp), "#%s", t); return parse_hex_color(tmp, out); }
	}
	return FALSE;
}

static void draw_color_swatch(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer user_data)
{
	GdkRGBA *c = user_data;
	(void)area;
	/* checkerboard for alpha */
	if (c->alpha < 1.0) {
		for (int y=0;y<height;y+=6) {
			for (int x=0;x<width;x+=6) {
				gboolean light = (((x/6)+(y/6)) % 2) == 0;
				if (light) cairo_set_source_rgb(cr, 0.85, 0.85, 0.85);
				else cairo_set_source_rgb(cr, 0.65, 0.65, 0.65);
				cairo_rectangle(cr, x, y, 6, 6);
				cairo_fill(cr);
			}
		}
	}
	gdk_cairo_set_source_rgba(cr, c);
	cairo_rectangle(cr, 0, 0, width, height);
	cairo_fill(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, 0.25);
	cairo_rectangle(cr, 0.5, 0.5, width - 1, height - 1);
	cairo_stroke(cr);
}

static GtkWidget *make_color_swatch(const char *text)
{
	GdkRGBA *c = g_new0(GdkRGBA, 1);
	GtkWidget *area;
	if (!parse_color_value(text, c)) { g_free(c); return NULL; }
	area = gtk_drawing_area_new();
	gtk_widget_set_size_request(area, 36, 36);
	gtk_widget_set_valign(area, GTK_ALIGN_CENTER);
	gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), draw_color_swatch, c, g_free);
	return area;
}

static GtkWidget *make_image_thumb(App *app, ClipItem *it)
{
	unsigned char *data = NULL;
	size_t size = 0;
	char mime[128] = "image/png";
	GdkTexture *texture = NULL;
	GtkWidget *picture;
	GtkWidget *frame;

	if (app->thumb_cache)
		texture = g_hash_table_lookup(app->thumb_cache, GINT_TO_POINTER(it->id));
	if (texture) {
		g_object_ref(texture);
	} else {
		char *tmp_path = NULL;
		int fd;
		GError *err = NULL;

		if (!fetch_image_bytes(it->id, &data, &size, mime, sizeof(mime)))
			return NULL;
		fd = g_file_open_tmp("clippy-img-XXXXXX", &tmp_path, &err);
		if (fd < 0) {
			g_clear_error(&err);
			g_free(data);
			return NULL;
		}
		if (write(fd, data, size) >= 0) {
			GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(tmp_path, 96, 72, TRUE, NULL);
			if (!pb) pb = gdk_pixbuf_new_from_file_at_scale(tmp_path, 96, 72, FALSE, NULL);
			if (pb) {
				GdkPixbuf *rgba = gdk_pixbuf_add_alpha(pb, FALSE, 0, 0, 0);
				GdkPixbuf *src = rgba ? rgba : pb;
				int w = gdk_pixbuf_get_width(src);
				int h = gdk_pixbuf_get_height(src);
				int stride = gdk_pixbuf_get_rowstride(src);
				gsize len = (gsize)h * (gsize)stride;
				GBytes *bytes = g_bytes_new(gdk_pixbuf_get_pixels(src), len);
				texture = gdk_memory_texture_new(w, h, GDK_MEMORY_R8G8B8A8, bytes, (gsize)stride);
				g_bytes_unref(bytes);
				if (rgba) g_object_unref(rgba);
				g_object_unref(pb);
			}
		}
		close(fd);
		unlink(tmp_path);
		g_free(tmp_path);
		g_free(data);
		if (!texture) return NULL;
		if (app->thumb_cache)
			g_hash_table_insert(app->thumb_cache, GINT_TO_POINTER(it->id), g_object_ref(texture));
	}

	picture = gtk_picture_new_for_paintable(GDK_PAINTABLE(texture));
	g_object_unref(texture);
	gtk_picture_set_can_shrink(GTK_PICTURE(picture), TRUE);
	gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_COVER);
	gtk_widget_set_size_request(picture, 48, 36);
	gtk_widget_set_hexpand(picture, FALSE);
	gtk_widget_set_vexpand(picture, FALSE);
	gtk_widget_set_halign(picture, GTK_ALIGN_START);
	gtk_widget_set_valign(picture, GTK_ALIGN_CENTER);

	frame = gtk_frame_new(NULL);
	gtk_widget_set_size_request(frame, 48, 36);
	gtk_widget_set_hexpand(frame, FALSE);
	gtk_widget_set_vexpand(frame, FALSE);
	gtk_widget_set_halign(frame, GTK_ALIGN_START);
	gtk_widget_set_valign(frame, GTK_ALIGN_CENTER);
	gtk_widget_set_overflow(frame, GTK_OVERFLOW_HIDDEN);
	gtk_frame_set_child(GTK_FRAME(frame), picture);
	return frame;
}

static void rebuild_list(App *app)
{
	GtkWidget *child;
	while ((child = gtk_widget_get_first_child(GTK_WIDGET(app->list))) != NULL)
		gtk_list_box_remove(app->list, child);

	if (app->items->len == 0) {
		GtkWidget *empty = gtk_label_new("No clipboard history yet");
		gtk_widget_add_css_class(empty, "dim-label");
		gtk_widget_set_margin_top(empty, 24);
		gtk_widget_set_margin_bottom(empty, 24);
		gtk_list_box_append(app->list, empty);
		return;
	}

	for (guint i = 0; i < app->items->len; i++) {
		ClipItem *it = g_ptr_array_index(app->items, i);
		GtkWidget *row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
		GtkWidget *main_btn = gtk_button_new();
		GtkWidget *text_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
		GtkWidget *title = gtk_label_new(NULL);
		GtkWidget *meta = gtk_label_new(NULL);
		GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
		GtkWidget *pin_btn = gtk_button_new_from_icon_name(it->pinned ? "starred-symbolic" : "non-starred-symbolic");
		GtkWidget *del_btn = gtk_button_new_from_icon_name("user-trash-symbolic");
		GtkEventController *motion = gtk_event_controller_motion_new();
		GtkWidget *leading = NULL;
		char preview[180];
		char meta_buf[96];

		if (g_strcmp0(it->kind, "image") == 0) {
			leading = make_image_thumb(app, it);
		} else {
			leading = make_color_swatch(it->content);
		}

		if (g_strcmp0(it->kind, "image") == 0)
			g_snprintf(preview, sizeof(preview), "Image (%s)", it->mime && it->mime[0] ? it->mime : "image");
		else
			make_preview(preview, sizeof(preview), it->content);
		gtk_label_set_text(GTK_LABEL(title), preview[0] ? preview : "(empty)");
		gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
		gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
		gtk_label_set_single_line_mode(GTK_LABEL(title), TRUE);

		if (g_strcmp0(it->kind, "image") == 0)
			g_snprintf(meta_buf, sizeof(meta_buf), "%s%d bytes", it->pinned ? "Pinned • " : "", it->image_size);
		else
			g_snprintf(meta_buf, sizeof(meta_buf), "%s%s", it->pinned ? "Pinned • " : "", (leading ? "Color" : "Text"));
		gtk_label_set_text(GTK_LABEL(meta), meta_buf);
		gtk_label_set_xalign(GTK_LABEL(meta), 0.0f);
		gtk_widget_add_css_class(meta, "dim-label");

		gtk_box_append(GTK_BOX(text_box), title);
		gtk_box_append(GTK_BOX(text_box), meta);
		gtk_widget_set_hexpand(text_box, TRUE);
		gtk_widget_set_valign(text_box, GTK_ALIGN_CENTER);

		{
			GtkWidget *content_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
			if (leading) gtk_box_append(GTK_BOX(content_row), leading);
			gtk_box_append(GTK_BOX(content_row), text_box);
			gtk_button_set_child(GTK_BUTTON(main_btn), content_row);
		}
		gtk_widget_add_css_class(main_btn, "flat");
		gtk_widget_set_hexpand(main_btn, TRUE);
		gtk_button_set_has_frame(GTK_BUTTON(main_btn), FALSE);
		g_object_set_data(G_OBJECT(main_btn), "app", app);
		g_object_set_data(G_OBJECT(main_btn), "item", it);
		g_signal_connect(main_btn, "clicked", G_CALLBACK(on_copy_clicked), NULL);

		gtk_widget_add_css_class(pin_btn, "flat");
		gtk_widget_add_css_class(del_btn, "flat");
		gtk_widget_set_tooltip_text(pin_btn, it->pinned ? "Unpin" : "Pin");
		gtk_widget_set_tooltip_text(del_btn, "Delete");
		gtk_widget_set_valign(actions, GTK_ALIGN_CENTER);
		gtk_widget_set_opacity(actions, 0.0);
		gtk_widget_set_sensitive(actions, FALSE);

		g_object_set_data(G_OBJECT(pin_btn), "app", app);
		g_object_set_data(G_OBJECT(pin_btn), "item", it);
		g_object_set_data(G_OBJECT(del_btn), "app", app);
		g_object_set_data(G_OBJECT(del_btn), "item", it);
		g_signal_connect(pin_btn, "clicked", G_CALLBACK(on_pin_clicked), NULL);
		g_signal_connect(del_btn, "clicked", G_CALLBACK(on_delete_clicked), NULL);
		gtk_box_append(GTK_BOX(actions), pin_btn);
		gtk_box_append(GTK_BOX(actions), del_btn);

		gtk_widget_set_margin_top(row_box, 6);
		gtk_widget_set_margin_bottom(row_box, 6);
		gtk_widget_set_margin_start(row_box, 8);
		gtk_widget_set_margin_end(row_box, 8);
		gtk_box_append(GTK_BOX(row_box), main_btn);
		gtk_box_append(GTK_BOX(row_box), actions);

		g_signal_connect(motion, "enter", G_CALLBACK(on_hover_enter), actions);
		g_signal_connect(motion, "leave", G_CALLBACK(on_hover_leave), actions);
		gtk_widget_add_controller(row_box, motion);

		gtk_list_box_append(app->list, row_box);
	}
}

static gboolean on_key_pressed(GtkEventControllerKey *controller, guint keyval, guint keycode, GdkModifierType state, gpointer user_data)
{
	App *app = user_data;
	(void)controller; (void)keycode; (void)state;
	if (keyval == GDK_KEY_Escape) {
		gtk_window_close(app->window);
		return TRUE;
	}
	return FALSE;
}

static void activate(GtkApplication *gapp, gpointer user_data)
{
	App *app = user_data;
	GtkWidget *root;
	GtkWidget *header;
	GtkWidget *title;
	GtkWidget *subtitle_box;
	GtkWidget *scroller;
	GtkWidget *footer;
	GtkEventController *key_controller;

	app->window = GTK_WINDOW(gtk_application_window_new(gapp));
	gtk_window_set_title(app->window, "Clippy");
	gtk_window_set_default_size(app->window, 460, 420);

	root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

	header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	gtk_widget_set_margin_top(header, 12);
	gtk_widget_set_margin_bottom(header, 12);
	gtk_widget_set_margin_start(header, 12);
	gtk_widget_set_margin_end(header, 12);

	subtitle_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	title = gtk_label_new("Clipboard History");
	gtk_widget_add_css_class(title, "title-3");
	gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
	app->count_label = GTK_LABEL(gtk_label_new("0 items"));
	gtk_label_set_xalign(app->count_label, 0.0f);
	gtk_widget_add_css_class(GTK_WIDGET(app->count_label), "dim-label");
	gtk_box_append(GTK_BOX(subtitle_box), title);
	gtk_box_append(GTK_BOX(subtitle_box), GTK_WIDGET(app->count_label));
	gtk_widget_set_hexpand(subtitle_box, TRUE);

	gtk_box_append(GTK_BOX(header), subtitle_box);

	app->list = GTK_LIST_BOX(gtk_list_box_new());
	gtk_list_box_set_selection_mode(app->list, GTK_SELECTION_NONE);
	gtk_widget_add_css_class(GTK_WIDGET(app->list), "boxed-list");

	scroller = gtk_scrolled_window_new();
	gtk_widget_set_vexpand(scroller, TRUE);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), GTK_WIDGET(app->list));
	gtk_widget_set_margin_start(scroller, 12);
	gtk_widget_set_margin_end(scroller, 12);
	gtk_widget_set_margin_bottom(scroller, 8);

	footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_set_margin_start(footer, 12);
	gtk_widget_set_margin_end(footer, 12);
	gtk_widget_set_margin_bottom(footer, 10);
	app->status = GTK_LABEL(gtk_label_new("Ready"));
	gtk_label_set_xalign(app->status, 0.0f);
	gtk_label_set_ellipsize(app->status, PANGO_ELLIPSIZE_END);
	gtk_widget_add_css_class(GTK_WIDGET(app->status), "dim-label");
	gtk_box_append(GTK_BOX(footer), GTK_WIDGET(app->status));

	gtk_box_append(GTK_BOX(root), header);
	gtk_box_append(GTK_BOX(root), scroller);
	gtk_box_append(GTK_BOX(root), footer);
	gtk_window_set_child(app->window, root);

	key_controller = gtk_event_controller_key_new();
	g_signal_connect(key_controller, "key-pressed", G_CALLBACK(on_key_pressed), app);
	gtk_widget_add_controller(GTK_WIDGET(app->window), key_controller);

	gtk_window_present(app->window);
	refresh_items(app);
	/* seed signature so first poll doesn't redraw */
	{
		char *resp = daemon_request("list 50");
		if (resp) { app->last_sig = make_list_signature(resp); g_free(resp); }
	}
	app->poll_source = g_timeout_add(1500, poll_clipboard, app);
}

int main(int argc, char **argv)
{
	App app = {0};
	GtkApplication *gapp;
	int status;
	app.items = g_ptr_array_new();
	app.thumb_cache = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_object_unref);
	gapp = gtk_application_new("com.clippy.gui", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(gapp, "activate", G_CALLBACK(activate), &app);
	status = g_application_run(G_APPLICATION(gapp), argc, argv);
	clear_items(&app);
	if (app.thumb_cache) g_hash_table_destroy(app.thumb_cache);
	g_ptr_array_free(app.items, TRUE);
	g_object_unref(gapp);
	return status;
}
