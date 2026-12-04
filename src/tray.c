#define _GNU_SOURCE

#include "tray.h"
#include "config.h"
#include "widget-common.h"

#include <cairo.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// Global state owned by main.c
extern int verbose;
extern int buffer_scale;
extern void draw_icon(const char *path, uint32_t *data, int width, int height);

// Default tray icon edge (logical px) and the gap kept around every icon.
#define TRAY_DEFAULT_ICON 24
#define TRAY_PAD 3

#if defined(HAVE_LIBSYSTEMD) || defined(HAVE_LIBELOGIND) || defined(HAVE_BASU)
#define HAVE_SDBUS 1
#endif

#ifdef HAVE_SDBUS

#if defined(HAVE_LIBSYSTEMD)
#include <systemd/sd-bus.h>
#elif defined(HAVE_LIBELOGIND)
#include <elogind/sd-bus.h>
#else
#include <basu/sd-bus.h>
#endif

#ifdef HAVE_BASU
/* basu does not export these validation helpers; provide simple fallbacks */
static int
basu_service_name_is_valid(const char *name)
{
	if (!name || !name[0])
		return 0;
	for (const char *p = name; *p; p++) {
		if (*p == ' ' || *p == '\t' || *p == '\n')
			return 0;
	}
	return 1;
}

static int
basu_object_path_is_valid(const char *path)
{
	if (!path || path[0] != '/')
		return 0;
	for (const char *p = path; *p; p++) {
		if (*p == ' ' || *p == '\t' || *p == '\n')
			return 0;
	}
	return 1;
}

#define sd_bus_service_name_is_valid basu_service_name_is_valid
#define sd_bus_object_path_is_valid basu_object_path_is_valid
#endif

#define WATCHER_NAME "org.kde.StatusNotifierWatcher"
#define WATCHER_PATH "/StatusNotifierWatcher"
#define WATCHER_IFACE "org.kde.StatusNotifierWatcher"
#define ITEM_IFACE "org.kde.StatusNotifierItem"
#define DEFAULT_ITEM_PATH "/StatusNotifierItem"

// Largest icon pixmap we are willing to hold (edge, pixels).  Guards against
// a misbehaving client making us allocate gigabytes.
#define MAX_PIXMAP_EDGE 512

// ---------------------------------------------------------------------------
// Data model
// ---------------------------------------------------------------------------
// Lower-case alphanumeric names an item or dock app goes by, used to pair the
// two (see "Name tokens" below).
#define MAX_TOKENS 6

typedef struct {
	char *tok[MAX_TOKENS];
	int n;
} TokenSet;

typedef struct {
	int w, h;
	uint32_t *data;		   // premultiplied, native-endian ARGB32
	cairo_surface_t *surf; // wraps `data`
} Pixmap;

typedef struct TrayItem {
	char *key;	// canonical "<bus name><object path>"
	char *bus;	// bus name the item lives on (unique or well-known)
	char *path; // object path of the org.kde.StatusNotifierItem object

	sd_bus_slot *sig_slot;	 // New* signal subscription
	sd_bus_slot *props_slot; // in-flight Properties.GetAll
	int refetch;			 // a signal arrived while GetAll was in flight
	int ready;				 // first GetAll completed

	char *id;
	char *title;
	char *status; // "Passive" | "Active" | "NeedsAttention"
	char *icon_name;
	char *attn_name;
	char *theme_path;
	int item_is_menu;

	Pixmap *pix;
	int n_pix;
	Pixmap *attn_pix;
	int n_attn_pix;

	char *icon_path; // icon_name resolved to a file, or NULL
	char *attn_path;

	TokenSet tok; // names this item goes by (for dock-app badges)
	uint64_t gen; // unique per property update; 0 is never used
	int claimed;  // shown as a badge on a dock app, so not in the tray slot
} TrayItem;

static struct {
	const Config *cfg;
	sd_bus *bus;
	sd_bus_slot *vtable_slot;
	sd_bus_slot *noc_slot;
	sd_bus_slot *reg_slot;
	sd_bus_slot *unreg_slot;
	char *host_name;
	int is_watcher; // we own org.kde.StatusNotifierWatcher

	// Watcher-side registry (only meaningful while is_watcher)
	char **w_items;
	int n_w_items;
	char **w_hosts;
	int n_w_hosts;

	// Host side
	TrayItem **items; // every registered item, registration order
	int n_items;
	TrayItem **committed; // visible items in the committed layout
	int n_committed;
	TrayItem **graveyard; // removed items still referenced by `committed`
	int n_grave;

	int layout_pending;
	int repaint;

	// App badges: one slot per dock app (cfg->apps[i])
	int n_apps;
	TokenSet *app_tok;	 // names of each app
	uint64_t *drawn_sig; // gen of the item last drawn on app i (0 = none)
	uint64_t next_gen;
} T;

#define ARR_PUSH(arr, n, p)                                                    \
	do {                                                                       \
		void *_tmp = realloc((arr), ((size_t)(n) + 1) * sizeof(*(arr)));       \
		if (_tmp) {                                                            \
			(arr) = _tmp;                                                      \
			(arr)[(n)++] = (p);                                                \
		}                                                                      \
	} while (0)

static int
streq(const char *a, const char *b)
{
	if (a == b)
		return 1;
	if (!a || !b)
		return 0;
	return strcmp(a, b) == 0;
}

// ---------------------------------------------------------------------------
// Name tokens (used to pair tray items with dock apps)
//
// A token is a name reduced to lower-case letters and digits, so that
// "Telegram-Desktop", "telegram_desktop" and "TelegramDesktop" all become
// "telegramdesktop".
// ---------------------------------------------------------------------------
// Words that say nothing about *which* application an icon belongs to.
static const char *const generic_tokens[] = {"desktop", "client", "indicator",
	"applet", "statusicon", "trayicon", "application", "appindicator",
	"default", NULL};

static void
tokset_add(TokenSet *ts, const char *s, size_t len)
{
	if (!s || ts->n >= MAX_TOKENS)
		return;
	char *t = malloc(len + 1);
	if (!t)
		return;
	size_t n = 0;
	for (size_t i = 0; i < len && s[i]; i++) {
		char c = s[i];
		if (c >= 'A' && c <= 'Z')
			c = (char)(c + 32);
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
			t[n++] = c;
	}
	t[n] = '\0';

	int keep = n >= 3;
	for (int i = 0; keep && generic_tokens[i]; i++)
		if (strcmp(t, generic_tokens[i]) == 0)
			keep = 0;
	for (int i = 0; keep && i < ts->n; i++)
		if (strcmp(ts->tok[i], t) == 0)
			keep = 0;
	if (keep)
		ts->tok[ts->n++] = t;
	else
		free(t);
}

static void
tokset_clear(TokenSet *ts)
{
	for (int i = 0; i < ts->n; i++)
		free(ts->tok[i]);
	ts->n = 0;
}

// Add the file name of `path` without directory and extension
// ("/usr/share/icons/x/discord.png" -> "discord").
static void
tokset_add_basename(TokenSet *ts, const char *path)
{
	if (!path || !path[0])
		return;
	const char *base = strrchr(path, '/');
	base = base ? base + 1 : path;
	size_t len = strlen(base);
	const char *dot = strrchr(base, '.');
	if (dot && dot != base &&
		(strcmp(dot, ".png") == 0 || strcmp(dot, ".svg") == 0 ||
			strcmp(dot, ".xpm") == 0 || strcmp(dot, ".svgz") == 0))
		len = (size_t)(dot - base);
	tokset_add(ts, base, len);
}

// Names that identify the program started by an Exec= line.  Skips `env
// VAR=x` wrappers and understands `flatpak run <id>` / `snap run <name>`.
static void
tokset_add_exec(TokenSet *ts, const char *exec)
{
	if (!exec || !exec[0])
		return;
	char *dup = strdup(exec);
	if (!dup)
		return;
	char *save = NULL;
	const char *w = strtok_r(dup, " \t", &save);
	while (w &&
		(strcmp(w, "env") == 0 ||
			(strchr(w, '=') && w[0] != '-' && w[0] != '/')))
		w = strtok_r(NULL, " \t", &save);

	if (w) {
		const char *base = strrchr(w, '/');
		base = base ? base + 1 : w;
		if (strcmp(base, "flatpak") == 0 || strcmp(base, "snap") == 0) {
			const char *a;
			while ((a = strtok_r(NULL, " \t", &save)) &&
				(a[0] == '-' || strcmp(a, "run") == 0))
				;
			if (a) {
				const char *dot = strrchr(a, '.'); // com.x.Discord -> Discord
				if (dot && dot[1])
					tokset_add(ts, dot + 1, strlen(dot + 1));
				tokset_add(ts, a, strlen(a));
			}
		} else {
			tokset_add(ts, base, strlen(base));
		}
	}
	free(dup);
}

// How obviously two tokens name the same thing: 3 equal, 2 one is a prefix
// of the other, 1 one is a suffix of the other, 0 unrelated.  Prefix/suffix
// matches need the shorter token to be at least 5 characters.
static int
token_score(const char *a, const char *b)
{
	size_t la = strlen(a), lb = strlen(b);
	if (la == lb)
		return strcmp(a, b) == 0 ? 3 : 0;
	const char *s = la < lb ? a : b;
	const char *l = la < lb ? b : a;
	size_t ls = la < lb ? la : lb;
	size_t ll = la < lb ? lb : la;
	if (ls < 5)
		return 0;
	if (strncmp(l, s, ls) == 0)
		return 2;
	if (strcmp(l + (ll - ls), s) == 0)
		return 1;
	return 0;
}

// ---------------------------------------------------------------------------
// Pixmaps
// ---------------------------------------------------------------------------
static void
pixmap_free(Pixmap *p)
{
	if (p->surf)
		cairo_surface_destroy(p->surf);
	free(p->data);
	p->surf = NULL;
	p->data = NULL;
}

static void
pixmaps_free(Pixmap *arr, int n)
{
	for (int i = 0; i < n; i++)
		pixmap_free(&arr[i]);
	free(arr);
}

// SNI pixmaps are ARGB32 in network byte order (bytes A,R,G,B), not
// premultiplied.  Cairo wants native-endian premultiplied ARGB32.
static int
pixmap_from_wire(Pixmap *out, int w, int h, const uint8_t *src)
{
	size_t n = (size_t)w * (size_t)h;
	uint32_t *dst = malloc(n * sizeof(uint32_t));
	if (!dst)
		return -1;
	for (size_t i = 0; i < n; i++) {
		uint32_t a = src[i * 4 + 0], r = src[i * 4 + 1];
		uint32_t g = src[i * 4 + 2], b = src[i * 4 + 3];
		r = (r * a + 127) / 255;
		g = (g * a + 127) / 255;
		b = (b * a + 127) / 255;
		dst[i] = (a << 24) | (r << 16) | (g << 8) | b;
	}
	cairo_surface_t *s =
		cairo_image_surface_create_for_data((unsigned char *)dst,
			CAIRO_FORMAT_ARGB32, w, h, w * 4);
	if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(s);
		free(dst);
		return -1;
	}
	out->w = w;
	out->h = h;
	out->data = dst;
	out->surf = s;
	return 0;
}

// Parse the contents of an `a(iiay)` variant.  The reader must be positioned
// inside the variant container.
static int
read_pixmaps(sd_bus_message *m, Pixmap **out, int *n_out)
{
	Pixmap *arr = NULL;
	int n = 0;
	int r = sd_bus_message_enter_container(m, 'a', "(iiay)");
	if (r < 0)
		return r;

	while ((r = sd_bus_message_enter_container(m, 'r', "iiay")) > 0) {
		int32_t w = 0, h = 0;
		const void *bytes = NULL;
		size_t len = 0;

		r = sd_bus_message_read(m, "ii", &w, &h);
		if (r < 0)
			goto fail;
		r = sd_bus_message_read_array(m, 'y', &bytes, &len);
		if (r < 0)
			goto fail;
		r = sd_bus_message_exit_container(m);
		if (r < 0)
			goto fail;

		if (w <= 0 || h <= 0 || w > MAX_PIXMAP_EDGE || h > MAX_PIXMAP_EDGE ||
			len != (size_t)w * (size_t)h * 4)
			continue; // malformed entry: ignore it, keep the rest

		Pixmap p = {0};
		if (pixmap_from_wire(&p, w, h, bytes) == 0) {
			Pixmap *tmp = realloc(arr, (size_t)(n + 1) * sizeof(Pixmap));
			if (!tmp) {
				pixmap_free(&p);
				goto fail;
			}
			arr = tmp;
			arr[n++] = p;
		}
	}
	if (r < 0)
		goto fail;
	r = sd_bus_message_exit_container(m);
	if (r < 0)
		goto fail;

	*out = arr;
	*n_out = n;
	return 0;

fail:
	pixmaps_free(arr, n);
	return r < 0 ? r : -ENOMEM;
}

// ---------------------------------------------------------------------------
// Icon file lookup
// ---------------------------------------------------------------------------

// Walk an IconThemePath directory (arbitrary layout, depth <= 3) looking for
// <name>.svg / <name>.png.  SVG wins; among PNGs the one in the directory
// with the largest numeric name ("48x48", "64") wins.
static void
scan_theme_dir(const char *dir, const char *name, int depth, int dir_size,
	char **best, int *best_score)
{
	DIR *d = opendir(dir);
	if (!d)
		return;
	size_t nlen = strlen(name);
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.')
			continue;
		char p[PATH_MAX];
		if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p)
			continue;
		struct stat st;
		if (stat(p, &st) != 0)
			continue;
		if (S_ISDIR(st.st_mode)) {
			if (depth < 3) {
				int sz = (e->d_name[0] >= '0' && e->d_name[0] <= '9') ?
					atoi(e->d_name) :
					dir_size;
				scan_theme_dir(p, name, depth + 1, sz, best, best_score);
			}
			continue;
		}
		if (strncmp(e->d_name, name, nlen) != 0)
			continue;
		const char *ext = e->d_name + nlen;
		int score;
		if (strcmp(ext, ".svg") == 0)
			score = 100000;
		else if (strcmp(ext, ".png") == 0)
			score = dir_size + 1;
		else
			continue;
		if (score > *best_score) {
			free(*best);
			*best = strdup(p);
			*best_score = score;
		}
	}
	closedir(d);
}

// Turn an SNI icon name into a file path (heap-allocated), or NULL.
static char *
resolve_icon_path(const char *name, const char *theme_path)
{
	if (!name || !name[0])
		return NULL;
	if (name[0] == '/')
		return access(name, R_OK) == 0 ? strdup(name) : NULL;

	if (theme_path && theme_path[0]) {
		char *best = NULL;
		int score = -1;
		scan_theme_dir(theme_path, name, 0, 0, &best, &score);
		if (best)
			return best;
	}
	return find_best_icon_for_name(name);
}

// ---------------------------------------------------------------------------
// Item lifecycle
// ---------------------------------------------------------------------------
static void
item_free(TrayItem *it)
{
	if (!it)
		return;
	if (it->sig_slot)
		sd_bus_slot_unref(it->sig_slot);
	if (it->props_slot)
		sd_bus_slot_unref(it->props_slot);
	free(it->key);
	free(it->bus);
	free(it->path);
	free(it->id);
	free(it->title);
	free(it->status);
	free(it->icon_name);
	free(it->attn_name);
	free(it->theme_path);
	free(it->icon_path);
	free(it->attn_path);
	pixmaps_free(it->pix, it->n_pix);
	pixmaps_free(it->attn_pix, it->n_attn_pix);
	tokset_clear(&it->tok);
	free(it);
}

static int
item_visible(const TrayItem *it)
{
	if (!it->ready)
		return 0;
	if (it->status && strcmp(it->status, "Passive") == 0 &&
		!T.cfg->tray_show_passive)
		return 0;
	return 1;
}

static TrayItem *badge_item_for_app(int app_idx);

// An item that is drawn as a badge on a dock app is not repeated in the tray
// slot.  Recomputed whenever the set of items or their names change.
static void
compute_claims(void)
{
	for (int i = 0; i < T.n_items; i++)
		T.items[i]->claimed = 0;
	for (int a = 0; a < T.n_apps; a++) {
		TrayItem *it = badge_item_for_app(a);
		if (it)
			it->claimed = 1;
	}
}

// Does the item belong in the tray slot?
static int
item_in_tray(const TrayItem *it)
{
	return item_visible(it) && !it->claimed;
}

// Called whenever anything about any item changed.  Decides whether the
// change merely needs a repaint or a new bar size.
static void
state_changed(void)
{
	T.repaint = 1;
	compute_claims();

	int n = 0, differs = 0;
	for (int i = 0; i < T.n_items; i++) {
		if (!item_in_tray(T.items[i]))
			continue;
		if (n >= T.n_committed || T.committed[n] != T.items[i])
			differs = 1;
		n++;
	}
	if (n != T.n_committed)
		differs = 1;
	T.layout_pending = differs;
}

// ---------------------------------------------------------------------------
// Key parsing:  "<bus><path>"  /  "<bus>"  /  "/path" (needs the sender)
// ---------------------------------------------------------------------------
static int
parse_service(const char *service, const char *sender, char **bus_out,
	char **path_out)
{
	char *bus = NULL, *path = NULL;

	if (!service || !service[0])
		return -1;

	if (service[0] == '/') {
		if (!sender)
			return -1;
		bus = strdup(sender);
		path = strdup(service);
	} else {
		const char *slash = strchr(service, '/');
		if (slash) {
			bus = strndup(service, (size_t)(slash - service));
			path = strdup(slash);
		} else {
			bus = strdup(service);
			path = strdup(DEFAULT_ITEM_PATH);
		}
	}
	if (!bus || !path || !sd_bus_service_name_is_valid(bus) ||
		!sd_bus_object_path_is_valid(path)) {
		free(bus);
		free(path);
		return -1;
	}
	*bus_out = bus;
	*path_out = path;
	return 0;
}

static char *
make_key(const char *bus, const char *path)
{
	size_t n = strlen(bus) + strlen(path) + 1;
	char *k = malloc(n);
	if (k)
		snprintf(k, n, "%s%s", bus, path);
	return k;
}

// ---------------------------------------------------------------------------
// Host side: reading item properties
// ---------------------------------------------------------------------------
typedef struct {
	char *id, *title, *status, *icon_name, *attn_name, *theme_path;
	int item_is_menu;
	Pixmap *pix;
	int n_pix;
	Pixmap *attn_pix;
	int n_attn_pix;
} Props;

static void
props_free(Props *p)
{
	free(p->id);
	free(p->title);
	free(p->status);
	free(p->icon_name);
	free(p->attn_name);
	free(p->theme_path);
	pixmaps_free(p->pix, p->n_pix);
	pixmaps_free(p->attn_pix, p->n_attn_pix);
	memset(p, 0, sizeof *p);
}

// Read a string-typed variant (contents "s" or "o") into *dst.
static int
read_variant_string(sd_bus_message *m, const char *contents, char **dst)
{
	const char *s = NULL;
	int r = sd_bus_message_enter_container(m, 'v', contents);
	if (r < 0)
		return r;
	r = sd_bus_message_read(m, contents, &s);
	if (r < 0)
		return r;
	r = sd_bus_message_exit_container(m);
	if (r < 0)
		return r;
	free(*dst);
	*dst = strdup(s ? s : "");
	return *dst ? 0 : -ENOMEM;
}

static int
read_variant_bool(sd_bus_message *m, int *dst)
{
	int v = 0;
	int r = sd_bus_message_enter_container(m, 'v', "b");
	if (r < 0)
		return r;
	r = sd_bus_message_read(m, "b", &v);
	if (r < 0)
		return r;
	r = sd_bus_message_exit_container(m);
	if (r < 0)
		return r;
	*dst = v;
	return 0;
}

static int
read_variant_pixmaps(sd_bus_message *m, Pixmap **dst, int *n)
{
	int r = sd_bus_message_enter_container(m, 'v', "a(iiay)");
	if (r < 0)
		return r;
	Pixmap *arr = NULL;
	int cnt = 0;
	r = read_pixmaps(m, &arr, &cnt);
	if (r < 0)
		return r;
	r = sd_bus_message_exit_container(m);
	if (r < 0) {
		pixmaps_free(arr, cnt);
		return r;
	}
	pixmaps_free(*dst, *n);
	*dst = arr;
	*n = cnt;
	return 0;
}

// Parse the a{sv} reply of Properties.GetAll into `p`.
static int
parse_getall(sd_bus_message *m, Props *p)
{
	int r = sd_bus_message_enter_container(m, 'a', "{sv}");
	if (r < 0)
		return r;

	while ((r = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
		const char *name = NULL;
		const char *contents = NULL;
		char type = 0;

		r = sd_bus_message_read(m, "s", &name);
		if (r < 0)
			return r;
		r = sd_bus_message_peek_type(m, &type, &contents);
		if (r < 0)
			return r;

		if (type == 'v' && contents && strcmp(name, "Id") == 0 &&
			strcmp(contents, "s") == 0)
			r = read_variant_string(m, "s", &p->id);
		else if (type == 'v' && contents && strcmp(name, "Title") == 0 &&
			strcmp(contents, "s") == 0)
			r = read_variant_string(m, "s", &p->title);
		else if (type == 'v' && contents && strcmp(name, "Status") == 0 &&
			strcmp(contents, "s") == 0)
			r = read_variant_string(m, "s", &p->status);
		else if (type == 'v' && contents && strcmp(name, "IconName") == 0 &&
			strcmp(contents, "s") == 0)
			r = read_variant_string(m, "s", &p->icon_name);
		else if (type == 'v' && contents &&
			strcmp(name, "AttentionIconName") == 0 &&
			strcmp(contents, "s") == 0)
			r = read_variant_string(m, "s", &p->attn_name);
		else if (type == 'v' && contents &&
			strcmp(name, "IconThemePath") == 0 && strcmp(contents, "s") == 0)
			r = read_variant_string(m, "s", &p->theme_path);
		else if (type == 'v' && contents && strcmp(name, "ItemIsMenu") == 0 &&
			strcmp(contents, "b") == 0)
			r = read_variant_bool(m, &p->item_is_menu);
		else if (type == 'v' && contents && strcmp(name, "IconPixmap") == 0 &&
			strcmp(contents, "a(iiay)") == 0)
			r = read_variant_pixmaps(m, &p->pix, &p->n_pix);
		else if (type == 'v' && contents &&
			strcmp(name, "AttentionIconPixmap") == 0 &&
			strcmp(contents, "a(iiay)") == 0)
			r = read_variant_pixmaps(m, &p->attn_pix, &p->n_attn_pix);
		else
			r = sd_bus_message_skip(m, "v");
		if (r < 0)
			return r;

		r = sd_bus_message_exit_container(m);
		if (r < 0)
			return r;
	}
	if (r < 0)
		return r;
	return sd_bus_message_exit_container(m);
}

// Move `src` into *dst, returning 1 if the string content changed.
static int
swap_string(char **dst, char **src)
{
	int changed = !streq(*dst, *src);
	free(*dst);
	*dst = *src;
	*src = NULL;
	return changed;
}

static void
item_apply_props(TrayItem *it, Props *p)
{
	swap_string(&it->id, &p->id);
	swap_string(&it->title, &p->title);
	swap_string(&it->status, &p->status);
	int name_changed = swap_string(&it->icon_name, &p->icon_name);
	int attn_changed = swap_string(&it->attn_name, &p->attn_name);
	int theme_changed = swap_string(&it->theme_path, &p->theme_path);
	it->item_is_menu = p->item_is_menu;

	pixmaps_free(it->pix, it->n_pix);
	it->pix = p->pix;
	it->n_pix = p->n_pix;
	p->pix = NULL;
	p->n_pix = 0;
	pixmaps_free(it->attn_pix, it->n_attn_pix);
	it->attn_pix = p->attn_pix;
	it->n_attn_pix = p->n_attn_pix;
	p->attn_pix = NULL;
	p->n_attn_pix = 0;

	// Icon lookup walks directories; only redo it when its inputs changed
	// (animated icons re-announce themselves many times a second).
	if (!it->ready || name_changed || theme_changed) {
		free(it->icon_path);
		it->icon_path = resolve_icon_path(it->icon_name, it->theme_path);
	}
	if (!it->ready || attn_changed || theme_changed) {
		free(it->attn_path);
		it->attn_path = resolve_icon_path(it->attn_name, it->theme_path);
	}

	// Names this item goes by, and a fresh generation so app tiles showing
	// its badge notice the change.
	tokset_clear(&it->tok);
	if (it->id) {
		tokset_add(&it->tok, it->id, strlen(it->id));
		const char *dot = strrchr(it->id, '.'); // org.kde.dolphin -> dolphin
		if (dot && dot[1])
			tokset_add(&it->tok, dot + 1, strlen(dot + 1));
	}
	tokset_add_basename(&it->tok, it->icon_name);
	if (it->title)
		tokset_add(&it->tok, it->title, strlen(it->title));
	it->gen = ++T.next_gen;

	it->ready = 1;
	if (verbose >= 1)
		printf("[TRAY] item %s: id='%s' title='%s' status=%s icon='%s'%s "
			   "(%d pixmap(s))\n",
			it->key, it->id ? it->id : "", it->title ? it->title : "",
			it->status ? it->status : "?", it->icon_name ? it->icon_name : "",
			it->icon_path ? "" : " [unresolved]", it->n_pix);
}

static void item_fetch(TrayItem *it);

static int
item_getall_cb(sd_bus_message *m, void *ud, sd_bus_error *err)
{
	(void)err;
	TrayItem *it = ud;
	// The dispatcher holds its own reference while this callback runs.
	it->props_slot = sd_bus_slot_unref(it->props_slot);

	if (sd_bus_message_is_method_error(m, NULL)) {
		const sd_bus_error *e = sd_bus_message_get_error(m);
		if (verbose >= 1)
			printf("[TRAY] GetAll on %s failed: %s\n", it->key,
				e && e->message ? e->message : "?");
		return 0;
	}

	Props p = {0};
	// Items that omit optional properties get sane defaults.
	if (parse_getall(m, &p) < 0) {
		if (verbose >= 1)
			printf("[TRAY] could not parse properties of %s\n", it->key);
		props_free(&p);
		return 0;
	}
	item_apply_props(it, &p);
	props_free(&p);
	state_changed();

	if (it->refetch) {
		it->refetch = 0;
		item_fetch(it);
	}
	return 0;
}

// Ask for all properties.  Calls are coalesced: if one is already in flight
// we just remember that the data went stale and re-ask when it returns.
static void
item_fetch(TrayItem *it)
{
	if (!T.bus)
		return;
	if (it->props_slot) {
		it->refetch = 1;
		return;
	}
	int r = sd_bus_call_method_async(T.bus, &it->props_slot, it->bus, it->path,
		"org.freedesktop.DBus.Properties", "GetAll", item_getall_cb, it, "s",
		ITEM_IFACE);
	if (r < 0 && verbose >= 1)
		printf("[TRAY] GetAll call to %s failed: %s\n", it->key, strerror(-r));
}

static int
item_signal_cb(sd_bus_message *m, void *ud, sd_bus_error *err)
{
	(void)err;
	TrayItem *it = ud;
	if (verbose >= 2)
		printf("[DBG²] tray: %s from %s\n", sd_bus_message_get_member(m),
			it->key);
	// NewIcon / NewAttentionIcon / NewOverlayIcon / NewTitle / NewStatus /
	// NewToolTip: re-reading everything is simpler than tracking which.
	item_fetch(it);
	return 0;
}

// ---------------------------------------------------------------------------
// Host side: item registry
// ---------------------------------------------------------------------------
static TrayItem *
find_item(const char *key)
{
	for (int i = 0; i < T.n_items; i++)
		if (strcmp(T.items[i]->key, key) == 0)
			return T.items[i];
	return NULL;
}

static void
host_add_item(const char *service, const char *sender)
{
	char *bus = NULL, *path = NULL;
	if (parse_service(service, sender, &bus, &path) < 0) {
		if (verbose >= 1)
			printf("[TRAY] ignoring invalid item '%s'\n",
				service ? service : "");
		return;
	}
	char *key = make_key(bus, path);
	if (!key || find_item(key)) {
		free(bus);
		free(path);
		free(key);
		return; // already known
	}

	TrayItem *it = calloc(1, sizeof *it);
	if (!it) {
		free(bus);
		free(path);
		free(key);
		return;
	}
	it->key = key;
	it->bus = bus;
	it->path = path;

	char match[512];
	snprintf(match, sizeof match,
		"type='signal',sender='%s',path='%s',interface='" ITEM_IFACE "'", bus,
		path);
	int r = sd_bus_add_match(T.bus, &it->sig_slot, match, item_signal_cb, it);
	if (r < 0 && verbose >= 1)
		printf("[TRAY] cannot subscribe to %s: %s\n", key, strerror(-r));

	ARR_PUSH(T.items, T.n_items, it);
	if (verbose >= 1)
		printf("[TRAY] item registered: %s\n", key);
	item_fetch(it);
}

static int
in_committed(const TrayItem *it)
{
	for (int c = 0; c < T.n_committed; c++)
		if (T.committed[c] == it)
			return 1;
	return 0;
}

static void
host_remove_item(const char *service)
{
	char *bus = NULL, *path = NULL;
	if (parse_service(service, NULL, &bus, &path) < 0)
		return;
	char *key = make_key(bus, path);
	free(bus);
	free(path);
	if (!key)
		return;

	for (int i = 0; i < T.n_items; i++) {
		if (strcmp(T.items[i]->key, key) != 0)
			continue;
		TrayItem *it = T.items[i];
		memmove(&T.items[i], &T.items[i + 1],
			(size_t)(T.n_items - i - 1) * sizeof(TrayItem *));
		T.n_items--;

		// No more callbacks for this item from here on.
		it->sig_slot = sd_bus_slot_unref(it->sig_slot);
		it->props_slot = sd_bus_slot_unref(it->props_slot);

		if (in_committed(it))
			ARR_PUSH(T.graveyard, T.n_grave, it); // freed at next commit
		else
			item_free(it);

		if (verbose >= 1)
			printf("[TRAY] item removed: %s\n", key);
		state_changed();
		break;
	}
	free(key);
}

// Drop every item whose bus name is `name` (the peer left the bus).
static void
host_remove_by_bus(const char *name)
{
	for (int i = T.n_items - 1; i >= 0; i--) {
		if (strcmp(T.items[i]->bus, name) != 0)
			continue;
		char *key = strdup(T.items[i]->key);
		if (key) {
			host_remove_item(key);
			free(key);
		}
	}
}

// ---------------------------------------------------------------------------
// Watcher side
// ---------------------------------------------------------------------------
static int
str_list_has(char **list, int n, const char *s)
{
	for (int i = 0; i < n; i++)
		if (strcmp(list[i], s) == 0)
			return 1;
	return 0;
}

static void
w_emit_items_changed(void)
{
	sd_bus_emit_properties_changed(T.bus, WATCHER_PATH, WATCHER_IFACE,
		"RegisteredStatusNotifierItems", NULL);
}

static void
w_add_item(const char *key)
{
	if (str_list_has(T.w_items, T.n_w_items, key))
		return;
	char *copy = strdup(key);
	if (!copy)
		return;
	ARR_PUSH(T.w_items, T.n_w_items, copy);
	sd_bus_emit_signal(T.bus, WATCHER_PATH, WATCHER_IFACE,
		"StatusNotifierItemRegistered", "s", key);
	w_emit_items_changed();
}

static void
w_remove_by_bus(const char *name)
{
	size_t nlen = strlen(name);
	for (int i = T.n_w_items - 1; i >= 0; i--) {
		const char *k = T.w_items[i];
		// key = <bus><path>; the bus part ends at the first '/'
		if (strncmp(k, name, nlen) != 0 || k[nlen] != '/')
			continue;
		char *key = T.w_items[i];
		memmove(&T.w_items[i], &T.w_items[i + 1],
			(size_t)(T.n_w_items - i - 1) * sizeof(char *));
		T.n_w_items--;
		sd_bus_emit_signal(T.bus, WATCHER_PATH, WATCHER_IFACE,
			"StatusNotifierItemUnregistered", "s", key);
		free(key);
		w_emit_items_changed();
	}
}

static void
w_add_host(const char *name)
{
	if (str_list_has(T.w_hosts, T.n_w_hosts, name))
		return;
	char *copy = strdup(name);
	if (!copy)
		return;
	int first = (T.n_w_hosts == 0);
	ARR_PUSH(T.w_hosts, T.n_w_hosts, copy);
	if (first) {
		sd_bus_emit_signal(T.bus, WATCHER_PATH, WATCHER_IFACE,
			"StatusNotifierHostRegistered", NULL);
		sd_bus_emit_properties_changed(T.bus, WATCHER_PATH, WATCHER_IFACE,
			"IsStatusNotifierHostRegistered", NULL);
	}
}

static void
w_remove_host_by_bus(const char *name)
{
	for (int i = T.n_w_hosts - 1; i >= 0; i--) {
		if (strcmp(T.w_hosts[i], name) != 0)
			continue;
		free(T.w_hosts[i]);
		memmove(&T.w_hosts[i], &T.w_hosts[i + 1],
			(size_t)(T.n_w_hosts - i - 1) * sizeof(char *));
		T.n_w_hosts--;
		if (T.n_w_hosts == 0) {
			sd_bus_emit_signal(T.bus, WATCHER_PATH, WATCHER_IFACE,
				"StatusNotifierHostUnregistered", NULL);
			sd_bus_emit_properties_changed(T.bus, WATCHER_PATH, WATCHER_IFACE,
				"IsStatusNotifierHostRegistered", NULL);
		}
	}
}

static int
m_register_item(sd_bus_message *m, void *ud, sd_bus_error *err)
{
	(void)ud;
	(void)err;
	const char *service = NULL;
	int r = sd_bus_message_read(m, "s", &service);
	if (r < 0)
		return r;

	char *bus = NULL, *path = NULL;
	if (parse_service(service, sd_bus_message_get_sender(m), &bus, &path) < 0)
		return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_INVALID_ARGS,
			"Invalid StatusNotifierItem service '%s'", service);
	char *key = make_key(bus, path);
	free(bus);
	free(path);
	if (!key)
		return -ENOMEM;

	if (verbose >= 1)
		printf("[TRAY] RegisterStatusNotifierItem('%s') -> %s\n", service, key);
	w_add_item(key);
	host_add_item(key, NULL);
	free(key);
	return sd_bus_reply_method_return(m, NULL);
}

static int
m_register_host(sd_bus_message *m, void *ud, sd_bus_error *err)
{
	(void)ud;
	(void)err;
	const char *service = NULL;
	int r = sd_bus_message_read(m, "s", &service);
	if (r < 0)
		return r;
	if (!sd_bus_service_name_is_valid(service))
		return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_INVALID_ARGS,
			"Invalid StatusNotifierHost name '%s'", service);
	w_add_host(service);
	return sd_bus_reply_method_return(m, NULL);
}

static int
p_items(sd_bus *bus, const char *path, const char *interface,
	const char *property, sd_bus_message *reply, void *ud, sd_bus_error *err)
{
	(void)bus;
	(void)path;
	(void)interface;
	(void)property;
	(void)ud;
	(void)err;
	int r = sd_bus_message_open_container(reply, 'a', "s");
	if (r < 0)
		return r;
	for (int i = 0; i < T.n_w_items; i++) {
		r = sd_bus_message_append(reply, "s", T.w_items[i]);
		if (r < 0)
			return r;
	}
	return sd_bus_message_close_container(reply);
}

static int
p_host_registered(sd_bus *bus, const char *path, const char *interface,
	const char *property, sd_bus_message *reply, void *ud, sd_bus_error *err)
{
	(void)bus;
	(void)path;
	(void)interface;
	(void)property;
	(void)ud;
	(void)err;
	return sd_bus_message_append(reply, "b", T.n_w_hosts > 0);
}

static int
p_version(sd_bus *bus, const char *path, const char *interface,
	const char *property, sd_bus_message *reply, void *ud, sd_bus_error *err)
{
	(void)bus;
	(void)path;
	(void)interface;
	(void)property;
	(void)ud;
	(void)err;
	return sd_bus_message_append(reply, "i", 0);
}

static const sd_bus_vtable watcher_vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("RegisterStatusNotifierItem", "s", NULL, m_register_item,
		SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("RegisterStatusNotifierHost", "s", NULL, m_register_host,
		SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_PROPERTY("RegisteredStatusNotifierItems", "as", p_items, 0,
		SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
	SD_BUS_PROPERTY("IsStatusNotifierHostRegistered", "b", p_host_registered, 0,
		SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
	SD_BUS_PROPERTY("ProtocolVersion", "i", p_version, 0,
		SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_SIGNAL("StatusNotifierItemRegistered", "s", 0),
	SD_BUS_SIGNAL("StatusNotifierItemUnregistered", "s", 0),
	SD_BUS_SIGNAL("StatusNotifierHostRegistered", NULL, 0),
	SD_BUS_SIGNAL("StatusNotifierHostUnregistered", NULL, 0),
	SD_BUS_VTABLE_END,
};

// ---------------------------------------------------------------------------
// Watcher ownership / external watcher handling
// ---------------------------------------------------------------------------
static int
on_call_done(sd_bus_message *m, void *ud, sd_bus_error *err)
{
	(void)err;
	if (verbose >= 1 && sd_bus_message_is_method_error(m, NULL)) {
		const sd_bus_error *e = sd_bus_message_get_error(m);
		printf("[TRAY] %s failed: %s\n", (const char *)ud,
			e && e->message ? e->message : "?");
	}
	return 0;
}

static int
on_watcher_items_reply(sd_bus_message *m, void *ud, sd_bus_error *err)
{
	(void)ud;
	(void)err;
	if (sd_bus_message_is_method_error(m, NULL))
		return 0;
	if (sd_bus_message_enter_container(m, 'v', "as") < 0 ||
		sd_bus_message_enter_container(m, 'a', "s") < 0)
		return 0;
	const char *s;
	while (sd_bus_message_read(m, "s", &s) > 0)
		host_add_item(s, NULL);
	return 0;
}

// We are not the watcher: tell the real one we exist and pull its item list.
static void
register_with_external_watcher(void)
{
	if (verbose >= 1)
		printf("[TRAY] using existing StatusNotifierWatcher\n");
	sd_bus_call_method_async(T.bus, NULL, WATCHER_NAME, WATCHER_PATH,
		WATCHER_IFACE, "RegisterStatusNotifierHost", on_call_done,
		(void *)"RegisterStatusNotifierHost", "s", T.host_name);
	sd_bus_call_method_async(T.bus, NULL, WATCHER_NAME, WATCHER_PATH,
		"org.freedesktop.DBus.Properties", "Get", on_watcher_items_reply, NULL,
		"ss", WATCHER_IFACE, "RegisteredStatusNotifierItems");
}

static void
try_become_watcher(void)
{
	int r = sd_bus_request_name(T.bus, WATCHER_NAME, 0);
	if (r >= 0 || r == -EALREADY) {
		T.is_watcher = 1;
		w_add_host(T.host_name);
		// Items we learned about from a previous watcher stay visible; make
		// the registry consistent with them.
		for (int i = 0; i < T.n_items; i++)
			if (!str_list_has(T.w_items, T.n_w_items, T.items[i]->key)) {
				char *copy = strdup(T.items[i]->key);
				if (copy)
					ARR_PUSH(T.w_items, T.n_w_items, copy);
			}
		if (verbose >= 1)
			printf("[TRAY] acting as StatusNotifierWatcher\n");
	} else {
		T.is_watcher = 0;
		if (verbose >= 1 && r != -EEXIST)
			printf("[TRAY] cannot claim " WATCHER_NAME ": %s\n", strerror(-r));
	}
}

static int
on_name_owner_changed(sd_bus_message *m, void *ud, sd_bus_error *err)
{
	(void)ud;
	(void)err;
	const char *name, *old_owner, *new_owner;
	if (sd_bus_message_read(m, "sss", &name, &old_owner, &new_owner) < 0)
		return 0;

	if (strcmp(name, WATCHER_NAME) == 0) {
		const char *me = NULL;
		sd_bus_get_unique_name(T.bus, &me);
		if (new_owner[0] == '\0') {
			// The watcher went away: take over if nobody else does first.
			if (!T.is_watcher) {
				try_become_watcher();
				if (!T.is_watcher)
					register_with_external_watcher();
			}
		} else if (me && strcmp(new_owner, me) == 0) {
			T.is_watcher = 1;
		} else {
			// Someone else is (now) the watcher; re-announce ourselves.
			T.is_watcher = 0;
			register_with_external_watcher();
		}
		return 0;
	}

	if (new_owner[0] == '\0') {
		// A peer disconnected / released a name: its items and hosts are gone.
		if (T.is_watcher) {
			w_remove_by_bus(name);
			w_remove_host_by_bus(name);
		}
		host_remove_by_bus(name);
	}
	return 0;
}

static int
on_watcher_item_registered(sd_bus_message *m, void *ud, sd_bus_error *err)
{
	(void)ud;
	(void)err;
	const char *service;
	if (!T.is_watcher && sd_bus_message_read(m, "s", &service) >= 0)
		host_add_item(service, NULL);
	return 0;
}

static int
on_watcher_item_unregistered(sd_bus_message *m, void *ud, sd_bus_error *err)
{
	(void)ud;
	(void)err;
	const char *service;
	if (!T.is_watcher && sd_bus_message_read(m, "s", &service) >= 0)
		host_remove_item(service);
	return 0;
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------
// Release the bus connection and everything that hangs off it.  Items are
// left alone (callers decide what happens to them).
static void
teardown_bus(void)
{
	for (int i = 0; i < T.n_w_items; i++)
		free(T.w_items[i]);
	for (int i = 0; i < T.n_w_hosts; i++)
		free(T.w_hosts[i]);
	free(T.w_items);
	free(T.w_hosts);
	free(T.host_name);
	T.w_items = NULL;
	T.w_hosts = NULL;
	T.n_w_items = T.n_w_hosts = 0;
	T.host_name = NULL;
	T.is_watcher = 0;

	if (T.reg_slot)
		sd_bus_slot_unref(T.reg_slot);
	if (T.unreg_slot)
		sd_bus_slot_unref(T.unreg_slot);
	if (T.noc_slot)
		sd_bus_slot_unref(T.noc_slot);
	if (T.vtable_slot)
		sd_bus_slot_unref(T.vtable_slot);
	T.reg_slot = T.unreg_slot = T.noc_slot = T.vtable_slot = NULL;
	if (T.bus) {
		sd_bus_flush(T.bus);
		sd_bus_close(T.bus);
		sd_bus_unref(T.bus);
		T.bus = NULL;
	}
}

// Free everything.  Items go first so their slots are released while the
// bus still exists.
static void
reset_state(void)
{
	for (int i = 0; i < T.n_apps; i++)
		tokset_clear(&T.app_tok[i]);
	free(T.app_tok);
	free(T.drawn_sig);
	for (int i = 0; i < T.n_items; i++)
		item_free(T.items[i]);
	for (int i = 0; i < T.n_grave; i++)
		item_free(T.graveyard[i]);
	free(T.items);
	free(T.committed);
	free(T.graveyard);
	teardown_bus();
	memset(&T, 0, sizeof T);
}

int
tray_init(const Config *cfg)
{
	memset(&T, 0, sizeof T);
	T.cfg = cfg;

	int r = sd_bus_open_user(&T.bus);
	if (r < 0) {
		fprintf(stderr,
			"labar: tray disabled: cannot connect to the session "
			"bus: %s\n",
			strerror(-r));
		T.bus = NULL;
		return -1;
	}

	// Names of the dock apps, for matching against tray items.
	if (cfg->count > 0) {
		T.app_tok = calloc((size_t)cfg->count, sizeof(TokenSet));
		T.drawn_sig = calloc((size_t)cfg->count, sizeof(uint64_t));
		if (T.app_tok && T.drawn_sig) {
			T.n_apps = cfg->count;
			for (int i = 0; i < T.n_apps; i++) {
				const DesktopEntry *app = cfg->apps[i];
				if (!app)
					continue;
				if (app->name)
					tokset_add(&T.app_tok[i], app->name, strlen(app->name));
				tokset_add_exec(&T.app_tok[i], app->exec);
				tokset_add_basename(&T.app_tok[i], app->icon);
			}
		}
	}

	r = sd_bus_add_object_vtable(T.bus, &T.vtable_slot, WATCHER_PATH,
		WATCHER_IFACE, watcher_vtable, NULL);
	if (r < 0)
		goto fail;

	r = sd_bus_add_match(T.bus, &T.noc_slot,
		"type='signal',sender='org.freedesktop.DBus',"
		"path='/org/freedesktop/DBus',interface='org.freedesktop.DBus',"
		"member='NameOwnerChanged'",
		on_name_owner_changed, NULL);
	if (r < 0)
		goto fail;
	r = sd_bus_add_match(T.bus, &T.reg_slot,
		"type='signal',sender='" WATCHER_NAME "',path='" WATCHER_PATH "',"
		"interface='" WATCHER_IFACE "',member='StatusNotifierItemRegistered'",
		on_watcher_item_registered, NULL);
	if (r < 0)
		goto fail;
	r = sd_bus_add_match(T.bus, &T.unreg_slot,
		"type='signal',sender='" WATCHER_NAME "',path='" WATCHER_PATH "',"
		"interface='" WATCHER_IFACE "',member='StatusNotifierItemUnregistered'",
		on_watcher_item_unregistered, NULL);
	if (r < 0)
		goto fail;

	char host[128];
	snprintf(host, sizeof host, "org.kde.StatusNotifierHost-%d-1",
		(int)getpid());
	T.host_name = strdup(host);
	if (!T.host_name) {
		r = -ENOMEM;
		goto fail;
	}
	// Owning a unique-looking name lets the watcher notice when we exit.
	r = sd_bus_request_name(T.bus, T.host_name, 0);
	if (r < 0 && verbose >= 1)
		printf("[TRAY] cannot claim %s: %s\n", T.host_name, strerror(-r));

	try_become_watcher();
	if (!T.is_watcher)
		register_with_external_watcher();

	if (verbose >= 1)
		printf("[TRAY] initialised (%s)\n",
			T.is_watcher ? "watcher + host" : "host only");
	return 0;

fail:
	fprintf(stderr, "labar: tray disabled: D-Bus setup failed: %s\n",
		strerror(-r));
	reset_state();
	return -1;
}

void
tray_free(void)
{
	reset_state();
}

int
tray_is_active(void)
{
	return T.bus != NULL;
}

// The connection died under us: forget every item and let the bar shrink.
// Items that are part of the committed layout are parked in the graveyard
// because the bar is still drawn from them until the next commit.
static void
bus_lost(void)
{
	if (verbose >= 1)
		printf("[TRAY] D-Bus connection lost\n");
	for (int i = 0; i < T.n_items; i++) {
		TrayItem *it = T.items[i];
		it->sig_slot = sd_bus_slot_unref(it->sig_slot);
		it->props_slot = sd_bus_slot_unref(it->props_slot);
		if (in_committed(it))
			ARR_PUSH(T.graveyard, T.n_grave, it);
		else
			item_free(it);
	}
	free(T.items);
	T.items = NULL;
	T.n_items = 0;
	teardown_bus();
	state_changed();
}

int
tray_get_fd(void)
{
	return T.bus ? sd_bus_get_fd(T.bus) : -1;
}

int
tray_get_poll_events(void)
{
	if (!T.bus)
		return 0;
	int ev = sd_bus_get_events(T.bus);
	return ev < 0 ? POLLIN : ev;
}

int
tray_get_timeout_ms(void)
{
	if (!T.bus)
		return -1;
	uint64_t usec = 0;
	if (sd_bus_get_timeout(T.bus, &usec) < 0 || usec == UINT64_MAX)
		return -1;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	uint64_t now =
		(uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
	if (usec <= now)
		return 0;
	uint64_t ms = (usec - now + 999u) / 1000u;
	return ms > INT_MAX ? INT_MAX : (int)ms;
}

void
tray_process(void)
{
	if (!T.bus)
		return;
	for (;;) {
		int r = sd_bus_process(T.bus, NULL);
		if (r < 0) {
			if (verbose >= 1)
				printf("[TRAY] sd_bus_process: %s\n", strerror(-r));
			bus_lost();
			return;
		}
		if (r == 0)
			return;
	}
}

// ---------------------------------------------------------------------------
// Committed layout
// ---------------------------------------------------------------------------
int
tray_layout_pending(void)
{
	return T.layout_pending;
}

void
tray_commit_layout(void)
{
	free(T.committed);
	T.committed = NULL;
	T.n_committed = 0;
	compute_claims();
	for (int i = 0; i < T.n_items; i++)
		if (item_in_tray(T.items[i]))
			ARR_PUSH(T.committed, T.n_committed, T.items[i]);

	for (int i = 0; i < T.n_grave; i++)
		item_free(T.graveyard[i]);
	free(T.graveyard);
	T.graveyard = NULL;
	T.n_grave = 0;

	T.layout_pending = 0;
	T.repaint = 0;
	if (verbose >= 1)
		printf("[TRAY] layout committed: %d icon(s)\n", T.n_committed);
}

int
tray_take_repaint(void)
{
	int r = T.repaint;
	T.repaint = 0;
	return r;
}

int
tray_item_count(void)
{
	return T.n_committed;
}

#else /* !HAVE_SDBUS -------------------------------------------------------   \
	   */

// Built without sd-bus: keep the same API so main.c/seat.c need no #ifdefs.
int
tray_init(const Config *cfg)
{
	(void)cfg;
	fprintf(stderr, "labar: tray disabled: built without sd-bus support\n");
	return -1;
}
void
tray_free(void)
{
}
int
tray_is_active(void)
{
	return 0;
}
int
tray_get_fd(void)
{
	return -1;
}
int
tray_get_poll_events(void)
{
	return 0;
}
int
tray_get_timeout_ms(void)
{
	return -1;
}
void
tray_process(void)
{
}
int
tray_layout_pending(void)
{
	return 0;
}
void
tray_commit_layout(void)
{
}
int
tray_take_repaint(void)
{
	return 0;
}
int
tray_item_count(void)
{
	return 0;
}
int
tray_slot_length(void)
{
	return 0;
}
void
tray_draw_tile(uint32_t *data, int width, int height, const Config *cfg,
	int corner_flags)
{
	(void)data;
	(void)width;
	(void)height;
	(void)cfg;
	(void)corner_flags;
}
int
tray_item_at(double along, double cross)
{
	(void)along;
	(void)cross;
	return -1;
}
void
tray_item_click(int index, uint32_t button, int screen_x, int screen_y)
{
	(void)index;
	(void)button;
	(void)screen_x;
	(void)screen_y;
}
void
tray_item_scroll(int index, int delta, int horizontal)
{
	(void)index;
	(void)delta;
	(void)horizontal;
}
const char *
tray_item_title(int index)
{
	(void)index;
	return NULL;
}
void
tray_draw_app_badge(int app_idx, uint32_t *tile, int tile_size)
{
	(void)app_idx;
	(void)tile;
	(void)tile_size;
}
int
tray_badge_dirty(int app_idx)
{
	(void)app_idx;
	return 0;
}
int
tray_badge_at(int app_idx, double x, double y)
{
	(void)app_idx;
	(void)x;
	(void)y;
	return 0;
}
void
tray_badge_click(int app_idx, uint32_t button, int screen_x, int screen_y)
{
	(void)app_idx;
	(void)button;
	(void)screen_x;
	(void)screen_y;
}
void
tray_badge_scroll(int app_idx, int delta, int horizontal)
{
	(void)app_idx;
	(void)delta;
	(void)horizontal;
}

#endif /* HAVE_SDBUS */

#ifdef HAVE_SDBUS
// ---------------------------------------------------------------------------
// Geometry (logical pixels)
//
// Icons sit in square cells of (icon + 2*TRAY_PAD) pixels.  On a thick bar
// several rows fit across it, so the grid is filled column by column — a 64 px
// bar with 24 px icons shows two rows.  The slot's length along the bar is
// cols * cell.  Cross-axis the used rows are centred in the bar thickness.
// ---------------------------------------------------------------------------
typedef struct {
	int ipx;	// icon edge
	int cell;	// cell edge
	int rows;	// rows across the bar
	int cols;	// columns along the bar
	int n;		// icons
	int cross0; // cross-axis offset of the first row
} Geom;

static Geom
geometry(void)
{
	Geom g = {0};
	const Config *c = T.cfg;
	int thick = (c && c->icon_size > 0) ? c->icon_size : 64;
	int want =
		(c && c->tray_icon_size > 0) ? c->tray_icon_size : TRAY_DEFAULT_ICON;
	int ipx = want;
	if (ipx > thick - 2 * TRAY_PAD)
		ipx = thick - 2 * TRAY_PAD;
	if (ipx < 8)
		ipx = 8;

	g.ipx = ipx;
	g.cell = ipx + 2 * TRAY_PAD;
	g.rows = thick / g.cell;
	if (g.rows < 1)
		g.rows = 1;
	g.n = T.n_committed;
	g.cols = (g.n + g.rows - 1) / g.rows;
	int used = g.n < g.rows ? g.n : g.rows;
	g.cross0 = (thick - used * g.cell) / 2;
	return g;
}

int
tray_slot_length(void)
{
	Geom g = geometry();
	return g.cols * g.cell;
}

int
tray_item_at(double along, double cross)
{
	Geom g = geometry();
	if (g.n == 0 || along < 0 || cross < g.cross0)
		return -1;
	int col = (int)(along / g.cell);
	int row = (int)((cross - g.cross0) / g.cell);
	if (col >= g.cols || row >= g.rows)
		return -1;
	int idx = col * g.rows + row;
	return idx < g.n ? idx : -1;
}

const char *
tray_item_title(int index)
{
	if (index < 0 || index >= T.n_committed)
		return NULL;
	TrayItem *it = T.committed[index];
	if (it->title && it->title[0])
		return it->title;
	return it->id;
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------
// Send the D-Bus call a button press on `it` stands for.
static void
item_click(TrayItem *it, uint32_t button, int screen_x, int screen_y)
{
	if (!T.bus || !it)
		return;

	const char *method;
	switch (button) {
	case BTN_LEFT:
		// Items that only exist to show a menu expect it on primary click.
		method = it->item_is_menu ? "ContextMenu" : "Activate";
		break;
	case BTN_MIDDLE:
		method = "SecondaryActivate";
		break;
	case BTN_RIGHT:
		method = "ContextMenu";
		break;
	default:
		return;
	}
	if (verbose >= 1)
		printf("[TRAY] %s -> %s%s at (%d,%d)\n", method, it->bus, it->path,
			screen_x, screen_y);
	int r = sd_bus_call_method_async(T.bus, NULL, it->bus, it->path, ITEM_IFACE,
		method, on_call_done, (void *)method, "ii", screen_x, screen_y);
	if (r < 0 && verbose >= 1)
		printf("[TRAY] %s call failed: %s\n", method, strerror(-r));
}

void
tray_item_click(int index, uint32_t button, int screen_x, int screen_y)
{
	if (index < 0 || index >= T.n_committed)
		return;
	item_click(T.committed[index], button, screen_x, screen_y);
}

static void
item_scroll(TrayItem *it, int delta, int horizontal)
{
	if (!T.bus || !it || delta == 0)
		return;
	int r = sd_bus_call_method_async(T.bus, NULL, it->bus, it->path, ITEM_IFACE,
		"Scroll", on_call_done, (void *)"Scroll", "is", delta,
		horizontal ? "horizontal" : "vertical");
	if (r < 0 && verbose >= 1)
		printf("[TRAY] Scroll call failed: %s\n", strerror(-r));
}

void
tray_item_scroll(int index, int delta, int horizontal)
{
	if (index < 0 || index >= T.n_committed)
		return;
	item_scroll(T.committed[index], delta, horizontal);
}

// ---------------------------------------------------------------------------
// Rendering (physical pixels)
// ---------------------------------------------------------------------------

// Paint a placeholder for items whose icon cannot be found.
static void
draw_placeholder(cairo_t *cr, double x, double y, int px)
{
	cairo_set_source_rgba(cr, 0.75, 0.75, 0.75, 0.9);
	cairo_arc(cr, x + px / 2.0, y + px / 2.0, px * 0.38, 0,
		2 * 3.14159265358979);
	cairo_fill(cr);
}

static void
draw_file_icon(cairo_t *cr, const char *path, double x, double y, int px)
{
	uint32_t *buf = calloc((size_t)px * (size_t)px, sizeof(uint32_t));
	if (!buf)
		return;
	draw_icon(path, buf, px, px);
	cairo_surface_t *s =
		cairo_image_surface_create_for_data((unsigned char *)buf,
			CAIRO_FORMAT_ARGB32, px, px, px * 4);
	cairo_set_source_surface(cr, s, x, y);
	cairo_paint(cr);
	cairo_surface_destroy(s);
	free(buf);
}

static void
draw_pixmap_icon(cairo_t *cr, const Pixmap *pm, int n, double x, double y,
	int px)
{
	// Smallest pixmap that is at least as large as the target, else the
	// largest one available — scaling down looks better than scaling up.
	const Pixmap *best = NULL;
	for (int i = 0; i < n; i++) {
		const Pixmap *p = &pm[i];
		if (!best) {
			best = p;
		} else if (best->w < px) {
			if (p->w > best->w)
				best = p;
		} else if (p->w >= px && p->w < best->w) {
			best = p;
		}
	}
	if (!best)
		return;
	cairo_save(cr);
	cairo_translate(cr, x, y);
	cairo_scale(cr, (double)px / best->w, (double)px / best->h);
	cairo_set_source_surface(cr, best->surf, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
	cairo_paint(cr);
	cairo_restore(cr);
}

static void
draw_item(cairo_t *cr, const TrayItem *it, double x, double y, int px)
{
	int attention = it->status && strcmp(it->status, "NeedsAttention") == 0;
	const char *path = it->icon_path;
	const Pixmap *pm = it->pix;
	int npm = it->n_pix;

	if (attention && (it->attn_path || it->n_attn_pix)) {
		path = it->attn_path;
		pm = it->attn_pix;
		npm = it->n_attn_pix;
	}

	if (path)
		draw_file_icon(cr, path, x, y, px);
	else if (npm > 0)
		draw_pixmap_icon(cr, pm, npm, x, y, px);
	else
		draw_placeholder(cr, x, y, px);
}

void
tray_draw_tile(uint32_t *data, int width, int height, const Config *cfg,
	int corner_flags)
{
	if (!data || width <= 0 || height <= 0)
		return;

	cairo_surface_t *cs =
		cairo_image_surface_create_for_data((unsigned char *)data,
			CAIRO_FORMAT_ARGB32, width, height, width * 4);
	cairo_t *cr = cairo_create(cs);

	draw_tile_background(cr, width, height, cfg->tray_bg_color, corner_flags);

	int vertical =
		(cfg->position == POSITION_LEFT || cfg->position == POSITION_RIGHT);
	int scale = buffer_scale > 0 ? buffer_scale : 1;
	Geom g = geometry();

	for (int i = 0; i < g.n; i++) {
		int col = i / g.rows;
		int row = i % g.rows;
		int along = col * g.cell + TRAY_PAD;
		int cross = g.cross0 + row * g.cell + TRAY_PAD;
		double x = (vertical ? cross : along) * scale;
		double y = (vertical ? along : cross) * scale;
		draw_item(cr, T.committed[i], x, y, g.ipx * scale);
	}

	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);
}

// ---------------------------------------------------------------------------
// App badges
// ---------------------------------------------------------------------------

// The visible tray item that obviously belongs to dock app `app_idx`, or
// NULL.  Best score wins; on a tie the item that registered first.
static TrayItem *
badge_item_for_app(int app_idx)
{
	if (app_idx < 0 || app_idx >= T.n_apps || !T.cfg || !T.cfg->tray_badge_show)
		return NULL;
	// The app tile is only drawn when the app has an icon; without one there
	// is nowhere to show the badge, so the item must stay in the tray.
	const DesktopEntry *app = T.cfg->apps[app_idx];
	if (!app || !app->icon || !app->icon[0])
		return NULL;

	const TokenSet *at = &T.app_tok[app_idx];
	TrayItem *best = NULL;
	int best_score = 0;
	for (int i = 0; i < T.n_items; i++) {
		TrayItem *it = T.items[i];
		if (!item_visible(it))
			continue;
		int score = 0;
		for (int a = 0; a < at->n; a++)
			for (int t = 0; t < it->tok.n; t++) {
				int sc = token_score(at->tok[a], it->tok.tok[t]);
				if (sc > score)
					score = sc;
			}
		if (score > best_score) {
			best = it;
			best_score = score;
		}
	}
	return best;
}

// Where the badge sits inside a tile of `tile` pixels.  `unit` converts the
// configured (logical) badge size to those pixels: buffer_scale when drawing,
// 1 when hit-testing in logical pixels.
static void
badge_geometry(int tile, int unit, int *x_out, int *y_out, int *px_out)
{
	int px = T.cfg->tray_badge_size > 0 ? T.cfg->tray_badge_size * unit :
										  tile * 2 / 5;
	if (px < 8)
		px = 8;
	if (px > tile)
		px = tile;

	int margin = tile / 32;
	if (margin < 1)
		margin = 1;
	int left = margin, right = tile - px - margin;
	int top = margin, bottom = tile - px - margin;
	int mid = (tile - px) / 2;
	int x, y;
	switch (T.cfg->tray_badge_pos) {
	case TRAY_BADGE_TOP_LEFT:
		x = left;
		y = top;
		break;
	case TRAY_BADGE_CENTER:
		x = mid;
		y = mid;
		break;
	case TRAY_BADGE_BOTTOM_LEFT:
		x = left;
		y = bottom;
		break;
	case TRAY_BADGE_BOTTOM_RIGHT:
		x = right;
		y = bottom;
		break;
	case TRAY_BADGE_TOP_RIGHT:
	default:
		x = right;
		y = top;
		break;
	}
	*x_out = x;
	*y_out = y;
	*px_out = px;
}

int
tray_badge_at(int app_idx, double x, double y)
{
	if (!badge_item_for_app(app_idx))
		return 0;
	int bx, by, bpx;
	badge_geometry(T.cfg->icon_size, 1, &bx, &by, &bpx);
	return x >= bx && x < bx + bpx && y >= by && y < by + bpx;
}

void
tray_badge_click(int app_idx, uint32_t button, int screen_x, int screen_y)
{
	// Same mapping as a click on the item in the tray slot.
	item_click(badge_item_for_app(app_idx), button, screen_x, screen_y);
}

void
tray_badge_scroll(int app_idx, int delta, int horizontal)
{
	item_scroll(badge_item_for_app(app_idx), delta, horizontal);
}

int
tray_badge_dirty(int app_idx)
{
	if (app_idx < 0 || app_idx >= T.n_apps)
		return 0;
	TrayItem *it = badge_item_for_app(app_idx);
	return (it ? it->gen : 0) != T.drawn_sig[app_idx];
}

void
tray_draw_app_badge(int app_idx, uint32_t *tile, int tile_size)
{
	if (app_idx < 0 || app_idx >= T.n_apps || !tile || tile_size <= 0)
		return;

	TrayItem *it = badge_item_for_app(app_idx);
	uint64_t sig = it ? it->gen : 0;
	if (verbose >= 1 && sig != T.drawn_sig[app_idx]) {
		const DesktopEntry *app = T.cfg->apps[app_idx];
		if (it)
			printf("[TRAY] badge: '%s' <- tray item %s\n",
				app && app->name ? app->name : "?", it->key);
		else
			printf("[TRAY] badge: '%s' no longer has a tray icon\n",
				app && app->name ? app->name : "?");
	}
	T.drawn_sig[app_idx] = sig;
	if (!it)
		return;

	int scale = buffer_scale > 0 ? buffer_scale : 1;
	int x, y, px;
	badge_geometry(tile_size, scale, &x, &y, &px);

	cairo_surface_t *cs =
		cairo_image_surface_create_for_data((unsigned char *)tile,
			CAIRO_FORMAT_ARGB32, tile_size, tile_size, tile_size * 4);
	cairo_t *cr = cairo_create(cs);
	draw_item(cr, it, x, y, px);
	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);
}
#endif /* HAVE_SDBUS */
