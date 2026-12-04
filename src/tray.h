#ifndef TRAY_H
#define TRAY_H

#include <stdint.h>
#include "config.h"

// ---------------------------------------------------------------------------
// System tray — StatusNotifierItem (SNI) host + watcher
//
// labar talks to the *session* D-Bus through sd-bus and does two jobs:
//
//   * Watcher: claims org.kde.StatusNotifierWatcher so that applications have
//     somewhere to register their tray icons.  If another process already owns
//     that name (Plasma, another bar, snixembed ...) labar quietly becomes a
//     plain host and registers with the existing watcher instead.
//   * Host:    tracks every registered item, reads its icon/status properties,
//     and draws the visible ones into a single bar slot.
//
// The slot behaves like the other widget slots (sysinfo, net, date ...): it
// has a position in widget_order[], an optional background, and it is drawn
// into a tile that main.c blits into the shared SHM buffer.  Unlike them its
// length changes at run time, so layout changes are *committed* explicitly
// (see tray_commit_layout) — everything that sizes, draws or hit-tests the
// slot uses the committed snapshot, never the live item list.  That keeps the
// layer-surface buffer and the layout in agreement while a resize round-trip
// with the compositor is in flight.
//
// Mouse bindings (per icon):
//   Left-click   : Activate()   (ContextMenu() for items flagged ItemIsMenu)
//   Middle-click : SecondaryActivate()
//   Right-click  : ContextMenu()
//   Scroll       : Scroll(delta, orientation)
//
// Everything is compiled out (and tray_init() fails gracefully) when labar is
// built without sd-bus.  With show-tray=false tray_init() is never called, so
// the feature costs nothing at run time.
// ---------------------------------------------------------------------------

// Connect to the session bus and start the watcher/host.  Returns 0 on
// success, -1 if the tray is unavailable (no session bus, no sd-bus ...).
// `cfg` must stay valid until tray_free().
int tray_init(const Config *cfg);

// Drop every item, release the bus names and close the connection.
void tray_free(void);

// Non-zero while connected to the session bus.
int tray_is_active(void);

// --- Event-loop integration -------------------------------------------------
// Add tray_get_fd() to the poll() set with tray_get_poll_events(), cap the
// poll timeout with tray_get_timeout_ms(), and call tray_process() once per
// loop iteration.

int tray_get_fd(void);			// -1 when inactive
int tray_get_poll_events(void); // POLLIN / POLLOUT mask for the fd
int tray_get_timeout_ms(void);	// -1 = no timeout needed
void tray_process(void);		// drain pending D-Bus traffic (never blocks)

// --- Layout -----------------------------------------------------------------
// The visible item set changed and the bar must be resized.  main.c answers
// by calling tray_commit_layout() and then re-requesting the surface size.
int tray_layout_pending(void);
void tray_commit_layout(void);

// Returns 1 (once) if an icon/status changed in a way that only needs the
// tray tile repainted, not a resize.
int tray_take_repaint(void);

// Number of icons in the committed layout (0 = slot hidden).
int tray_item_count(void);

// Length of the tray slot along the bar axis, in logical pixels, for the
// committed layout.  0 when there is nothing to show.
int tray_slot_length(void);

// Render the committed layout into a width x height ARGB32 tile (physical
// pixels, premultiplied, already zeroed by the caller).  For horizontal bars
// width == tray_slot_length() * scale and height == icon_size * scale; for
// vertical bars the two are swapped.
void tray_draw_tile(uint32_t *data, int width, int height, const Config *cfg,
	int corner_flags);

// --- Input ------------------------------------------------------------------
// Map a position inside the tray slot to an icon index.  `along` is measured
// along the bar axis from the start of the slot, `cross` across the bar, both
// in logical pixels.  Returns -1 if no icon is there.
int tray_item_at(double along, double cross);

// Forward a button press (BTN_LEFT / BTN_MIDDLE / BTN_RIGHT) to the item.
// screen_x/y are the pointer position in global compositor coordinates
// (best effort — most applications only use them to place menus).
void tray_item_click(int index, uint32_t button, int screen_x, int screen_y);

// Forward a scroll.  `delta` is in 1/120 notch units (120 = one wheel click).
void tray_item_scroll(int index, int delta, int horizontal);

// Human-readable title of an item for debug output, or NULL.
const char *tray_item_title(int index);

// --- App badges -------------------------------------------------------------
// When an application in the dock also has a tray icon, that icon can be drawn
// on top of the application's own icon (config: [widget-tray] show-app-badge,
// and app-badge for the position).
//
// An item belongs to an app only if the match is obvious: names derived from
// the app (its Name, the program in Exec, its icon file name) are compared with
// the item's Id, IconName and Title.  Equal names match; otherwise one must
// start or end with the other and be at least 5 characters long
// ("discord" ~ "discord1", "telegram-desktop" ~ "TelegramDesktop").
// Apps with no match are drawn exactly as before.
//
// An item that is shown as a badge is NOT repeated in the tray slot: it is
// left out of the tray layout (the slot disappears when every item is a
// badge).  Only an app that actually has an icon can claim an item, and with
// show-app-badge=false nothing is claimed.  Because the tray icon is no longer
// in the tray, clicks and scrolling on the badge itself are forwarded to it: it
// behaves like the icon in the tray slot.  A left click elsewhere on the app's
// icon still launches the app.

// Draw the badge of dock app `app_idx` onto its already-drawn icon tile
// (tile_size x tile_size, physical pixels, premultiplied ARGB32).  Call this
// after drawing the icon and before the label.  Always call it when drawing
// an app tile, even if no badge is expected: it records what was drawn so
// tray_badge_dirty() can tell when the tile needs a repaint.
void tray_draw_app_badge(int app_idx, uint32_t *tile, int tile_size);

// 1 if the app's badge differs from what was last drawn for it (appeared,
// vanished, or the tray icon/status changed) — the app tile needs a repaint.
int tray_badge_dirty(int app_idx);

// Is the point (x, y), in logical pixels relative to the top-left of the app's
// icon tile, on that app's badge?  Always 0 when the app has no badge.
int tray_badge_at(int app_idx, double x, double y);

// Forward a press on the badge to its tray item, exactly like a press on its
// icon in the tray slot: left = Activate (ContextMenu for menu-only items),
// middle = SecondaryActivate, right = ContextMenu.
void tray_badge_click(int app_idx, uint32_t button, int screen_x, int screen_y);

// Forward a scroll over the badge (delta in 1/120 notch units).
void tray_badge_scroll(int app_idx, int delta, int horizontal);

#endif // TRAY_H
