labar(1)

# NAME

labar - A Wayland layer-shell application bar with icons, a volume widget,
a network speed widget, a CPU/RAM usage widget, a date/time widget and a
system tray

# SYNOPSIS

*labar* [*-v*...] [*-c*] [*-V*]

# DESCRIPTION

*labar* is a minimal Wayland layer-shell bar that displays application icons and
optional widgets (volume, network speed, CPU/RAM usage, date/time, system tray).
It renders on any edge of the screen (top, bottom, left, or right) using the
*zwlr-layer-shell-v1* protocol. Icons are rendered from SVG or PNG files; the
bar reacts to mouse clicks, right-clicks, and scroll events. HiDPI displays are
supported via *wl_output.scale* (integer) and *wp_fractional_scale_v1*
(fractional). Output names and logical geometry are obtained via
*zxdg_output_manager_v1* when available.

The system tray implements the _StatusNotifierItem_ specification over the
D-Bus session bus, so applications that expose a tray icon (chat clients,
network and Bluetooth applets, ...) show up in the bar. See *SYSTEM TRAY*.

The configuration file is located at *~/.config/labar.cfg*. If it does not
exist, *labar* generates a default one on first run.

# OPTIONS

*-h, --help*
	Display the help message and exit.

*-v, --verbose*
	Increase verbosity. May be specified up to four times:

	*-v*
		Level 1 — general lifecycle messages: configuration loaded,
		bar dimensions, output scale detected, output names and
		descriptions from *zxdg_output_v1*, HiDPI scale events,
		volume changes, network interface selected, system tray events
		(watcher or host role, items registered and removed, app badges,
		bar resizes), and minute/second boundary repaints.

	*-vv*
		Level 2 — Wayland protocol details: globals bound
		(wl_seat, wl_output, wp_fractional_scale_manager_v1,
		wp_viewporter, zxdg_output_manager_v1), output logical
		geometry, surface enter/leave events, config key parsing,
		icon cache hits, tray item signals, pointer
		enter/leave/click/scroll events per slot.

	*-vvv*
		Level 3 — file I/O: every SVG and PNG open attempt (success
		and failure), icon cache store/lookup/miss/clear operations
		with path and size, icon search per application name.

	*-vvvv*
		Level 4 — high-frequency events: raw pointer motion
		coordinates on every mouse move, net and sysinfo tile render
		details, per-second samples. Use only for input debugging;
		output is very noisy.

*-c, --config*
	Open the graphical configuration editor (requires GTK4). The editor lets
	you inspect and modify all settings interactively and save them back to
	*~/.config/labar.cfg* without editing the file by hand. Widgets and the
	app-icon block can be reordered using the *▲ Up* / *▼ Down* buttons. The
	*System tray* row exposes the icon size, the passive-items switch, the
	app-badge switch (its position and size are greyed out while the switch
	is off), and the tile background.

	Each app entry's icon field includes a *▾* button that lists all
	matching icon files found across the XDG icon theme directories, and
	a *📂* button that opens a native file-chooser dialog for manual
	browsing. Selecting an entry from either updates the icon path and
	refreshes the preview immediately.

	If you close the window or click *Close* while there are unsaved
	changes, a confirmation dialog asks whether to discard them or return
	to the editor.

	Available only when *labar* is built with *-DHAVE_GTK4=1*.

*-V, --version*
	Print the version string and exit.

# CONFIGURATION

*~/.config/labar.cfg* uses an INI-style format with a *[global]* section,
optional widget sections (*[widget-sysinfo]*, *[widget-net]*, *[widget-volume]*,
*[widget-tray]*, *[widget-date]*), and an *[apps]* section. The bar order is
determined by the sequence of sections in the file; the default is: CPU/RAM
widget → net widget → app icons → volume widget → system tray → date/time
widget.

## [global] keys

*icon-size=*_N_
	Icon slot size in pixels (logical). Applies to both width and height
	of each app slot, and to the cross-axis thickness of the bar.
	Default: *64*.

*icon-spacing=*_N_
	Gap in pixels between icon slots. Default: *0*.

*exclusive-zone=*_N_
	Exclusive zone in pixels to reserve at the bar edge, preventing
	other surfaces from overlapping. Set to *0* to disable.
	Default: *64*.

*border-space=*_N_
	Distance in pixels between the bar and the screen edge. Implemented
	via *zwlr_layer_surface_v1.set_margin*; the compositor applies the
	margin only on the anchored edge. Default: *0*.

*label-mode=*_always_|_hover_|_never_
	When to show the text label overlay on icons.
	*always* draws labels permanently; *hover* shows them only while
	the pointer is over the slot; *never* disables them entirely.
	Default: *hover*.

*label-color=*_#RRGGBB_|_#RRGGBBAA_
	Label text color. Six-digit form is fully opaque; eight-digit form
	includes an alpha byte. Default: *#FFFFFF* (white, fully opaque).

*label-size=*_N_
	Label font size in points. Default: *10*.

*label-offset=*_N_
	Distance in pixels from the bottom edge of the slot to the text
	baseline. Default: *10*.

*position=*_top_|_bottom_|_left_|_right_
	Which screen edge to attach the bar to. Default: *bottom*.

*layer=*_background_|_bottom_|_top_|_overlay_
	Wayland layer-shell layer. Default: *top* (above normal windows).

*output=*_NAME_
	Name of the output (monitor) to place the bar on, as reported by
	*zxdg_output_v1.name* (e.g. *eDP-1*, *HDMI-A-1*, *DP-2*). Run
	*labar -v* to see available output names at startup. If omitted
	or empty, the compositor chooses the output automatically.
	Default: empty (compositor default).

*show-sysinfo=*_true_|_false_
	Show a CPU/RAM usage text slot. The slot renders two lines read from
	*/proc/stat* (CPU idle-time delta) and */proc/meminfo*
	(MemTotal − MemAvailable). Settings live in the *[widget-sysinfo]*
	section. Default: *true*.

*show-net=*_true_|_false_
	Show a network speed text slot. The slot renders two lines showing
	the current receive and transmit speeds read from */proc/net/dev*.
	Settings live in the *[widget-net]* section. Default: *true*.

*show-volume=*_true_|_false_
	Show a volume icon slot. The slot displays the current ALSA PCM
	level; left-click toggles mute, right-click runs the command
	configured in *[widget-volume]*, and scroll adjusts the volume.
	Default: *true*.

*show-date=*_true_|_false_
	Show a date/time text slot. The slot renders two lines of text using
	Cairo; no icon file is required. Settings live in the
	*[widget-date]* section. Default: *true*.

*show-tray=*_true_|_false_
	Show the system tray slot (StatusNotifierItem icons, see *SYSTEM TRAY*).
	The slot only takes room on the bar while at least one icon is shown.
	Settings live in the *[widget-tray]* section. With *false*, *labar* does
	not connect to the D-Bus session bus at all and claims no bus name. The
	tray is only available when *labar* was built with sd-bus support
	(libsystemd, libelogind or basu); otherwise this key has no effect.
	Default: *true*.

## [widget-sysinfo] keys

*cpu-color=*_#RRGGBB_|_#RRGGBBAA_
	Color of the CPU usage line (e.g. *CPU  42%*).
	Default: *#FFEB3B* (yellow).

*ram-color=*_#RRGGBB_|_#RRGGBBAA_
	Color of the RAM usage line (e.g. *RAM  61%*).
	Default: *#66BB6A* (green).

*size=*_N_
	Font size in points for both usage lines. Default: *14*.

*bg-color=*_#RRGGBBAA_
	Background fill color for the tile. Default: *#00000094* (black,
	42% transparent).

*exec=*_COMMAND_
	Command to run when the tile is left-clicked. Parsed and launched
	with *execvp*(3); leave empty to disable click handling.
	Default: *foot -e btop*.

*percpu=*_true_|_false_
	CPU display mode. *true* shows the busiest single core percentage,
	matching top's per-process style (one fully loaded core = 100%,
	always ≤ 100%). *false* shows the system-wide aggregate across all
	cores (one core at 100% on a 12-core machine shows ~8%).
	Default: *true*.

*show-temp=*_true_|_false_
	Show a CPU temperature line below the CPU usage line, read from the
	first *temp1_input* entry found under */sys/class/hwmon*. Set to
	*false* to hide it. Default: *true*.

*show-proc=*_true_|_false_
	Show the name of the most CPU-intensive process as a sub-line under
	the CPU usage reading, read from */proc*. Set to *false* to hide it.
	Default: *true*.

## [widget-net] keys

*iface=*_NAME_
	Network interface to monitor (e.g. *eth0*, *wlan0*). If omitted,
	*labar* auto-detects the first non-loopback interface with traffic.

*rx-color=*_#RRGGBB_|_#RRGGBBAA_
	Color of the receive (download) speed line.
	Default: *#FF3FFA* (magenta).

*tx-color=*_#RRGGBB_|_#RRGGBBAA_
	Color of the transmit (upload) speed line.
	Default: *#3AFFFD* (cyan).

*size=*_N_
	Font size in points for both speed lines. Default: *14*.

*bg-color=*_#RRGGBBAA_
	Background fill color for the tile. Default: *#00000094* (black,
	42% transparent).

## [widget-volume] keys

*exec=*_COMMAND_
	Command to run when the slot is right-clicked. Parsed and launched
	with *execvp*(3); leave empty to disable right-click handling.
	Default: *foot -e alsamixer*.

## [widget-tray] keys

*icon-size=*_N_
	Edge of each tray icon in logical pixels. Icons sit in cells of _N_ + 6
	pixels. On a thick bar several rows fit across it (a 64 px bar with the
	default 24 px icons shows two rows) and the slot grows column by column.
	The value is reduced if it does not fit in the bar thickness, and never
	goes below 8. Default: *24*.

*show-passive=*_true_|_false_
	Also show items that report *Status=Passive*. Applications use that
	status to ask not to be displayed, so they are hidden by default.
	Default: *false*.

*show-app-badge=*_true_|_false_
	When an application of the *[apps]* block also has an icon in the tray,
	draw that tray icon on top of the application's icon and do not repeat
	it in the tray slot. See *App badges*. With *false* nothing is overlaid
	and every item stays in the tray slot. Default: *true*.

*app-badge=*_top-left_|_top-right_|_center_|_bottom-left_|_bottom-right_
	Where on the application's icon the badge is drawn; only used while
	*show-app-badge* is *true*. Spellings such as *Top Left* and *top_left*
	are accepted. Older configuration files may contain *app-badge=off*: it
	is still read, as *show-app-badge=false*. Default: *bottom-right*.

*app-badge-size=*_N_
	Edge of the badge in logical pixels. *0* means 40% of *icon-size* (the
	*[global]* key). Only used while *show-app-badge* is *true*.
	Default: *0*.

*bg-color=*_#RRGGBBAA_
	Background fill color for the tray tile. Supports alpha; *#00000000* is
	fully transparent. The generated configuration uses *#00000094* (black,
	42% transparent); the built-in value when the key is absent is
	*#00000033*.

## [widget-date] keys

*format=*_FORMAT_
	*strftime*(3) format string for the upper line of the date slot.
	Default: *%a %d %B* (abbreviated weekday and day-of-month).

*color=*_#RRGGBB_|_#RRGGBBAA_
	Color of the upper date line. Default: *#68FF3A*.

*size=*_N_
	Font size in points for the upper date line. Default: *16*.

*time-format=*_FORMAT_
	*strftime*(3) format string for the lower line of the date slot.
	If the format includes *%S*, *%T*, *%X*, *%c*, or *%r*, the slot
	refreshes every second; otherwise it refreshes at each minute
	boundary. Default: *%H:%M*.

*time-color=*_#RRGGBB_|_#RRGGBBAA_
	Color of the lower time line. Default: *#FF0000*.

*time-size=*_N_
	Font size in points for the lower time line. Default: *36*.

*bg-color=*_#RRGGBBAA_
	Background fill color for the date/time tile. Supports alpha;
	*#00000000* is fully transparent. Default: *#00000094* (black,
	42% transparent).

## Widget ordering

The on-bar position of each widget and the app-icon block is determined by
the order in which their sections appear in the config file. Sections that
appear before *[apps]* are placed to the left of the app icons; sections that
appear after *[apps]* are placed to the right. Any widget whose section is
absent is appended in the default relative order.

Default order: *[widget-sysinfo]* → *[widget-net]* → *[apps]* →
*[widget-volume]* → *[widget-tray]* → *[widget-date]*.

A configuration file written before the tray existed has no *[widget-tray]*
section; the tray is then placed immediately before the date/time widget.

## Background pill

When two or more adjacent tiles all have a non-transparent *bg-color*,
*labar* merges their backgrounds into a single rounded pill: inner shared
edges are drawn as straight lines and the spacing gap between tiles is filled
with the same colour. Only the outer edges of the group receive rounded
corners. The system tray tile takes part in this like the other widgets.

## [apps] keys

Each application is defined by a consecutive block of keys inside an
*[apps]* section. Multiple applications may appear in the same section.

*name=*_NAME_
	Display name, shown as the hover label.

*icon=*_PATH_
	Full filesystem path to an SVG or PNG icon file.

*exec=*_COMMAND_
	Command executed on left-click. Parsed by *execvp*(3); *%u* and
	similar desktop-file placeholders are passed through verbatim.

*terminal=*_true_|_false_
	If *true*, the command is launched inside the terminal emulator
	defined by the *DEFAULT_TERMINAL* compile-time constant (default:
	*foot*). Default: *false*.

## Default configuration

```
[global]
exclusive-zone=64
icon-size=64
icon-spacing=0
border-space=0
label-mode=hover
label-color=#FFFFFF
label-offset=10
label-size=10
position=bottom
layer=top
# output: output name to place the bar on (empty = auto)
# output=eDP-1
output=
show-sysinfo=true
show-net=true
show-volume=true
show-date=true
show-tray=true

[widget-sysinfo]
cpu-color=#FFEB3B
ram-color=#66BB6A
size=14
bg-color=#00000094
exec=foot -e btop
percpu=true

[widget-net]
# iface=eth0
rx-color=#FF3FFA
tx-color=#3AFFFD
size=14
bg-color=#00000094

[apps]
name=Firefox
icon=/usr/share/icons/hicolor/scalable/apps/firefox.svg
exec=/usr/lib/firefox/firefox %u

name=Foot
icon=/usr/share/icons/hicolor/scalable/apps/foot.svg
exec=foot

[widget-volume]
exec=foot -e alsamixer

[widget-tray]
icon-size=24
show-passive=false
show-app-badge=true
app-badge=bottom-right
app-badge-size=0
bg-color=#00000094

[widget-date]
format=%a %d %B
color=#68FF3A
size=16
time-format=%H:%M
time-color=#FF0000
time-size=36
bg-color=#00000094
```

# ICON DISCOVERY

When generating the default configuration, *labar* searches for icons
automatically using the XDG base directory specification:

. Reads *$XDG_DATA_DIRS* (colon-separated list of data directories); falls
  back to */usr/share* if the variable is unset or empty.
. Searches the *icons/* subdirectory of each data directory recursively,
  handling both the hicolor layout (*theme/size/category/name.svg*) and the
  Breeze layout (*theme/category/size/name.svg*) transparently.
. Prioritises SVG icons (resolution-independent) over PNG icons.
. Among PNG icons, selects the largest available size.
. Writes the absolute path into the generated configuration file.

The graphical configuration editor (*-c*) uses the same search path to
populate the *▾* detected-icons list for each app entry.

Icons can also be specified manually by providing a full path in *icon=*.

# HIDPI

*labar* detects the display scale automatically:

- Integer scaling is read from *wl_output.scale* events (e.g. 2× for a
  standard HiDPI display).
- Fractional scaling is read from the *wp_fractional_scale_v1* protocol
  when the compositor advertises it (e.g. 1.5× or 1.25×). A
  *wp_viewport* corrects the logical-to-physical mapping.

Output names (e.g. *eDP-1*, *HDMI-A-1*) and logical positions are
read from the *zxdg_output_v1* listener when the compositor advertises
*zxdg_output_manager_v1*. This information is currently used for
diagnostics and verbose logging; future versions may use it to select
which output the bar is placed on.

The SHM buffer is allocated at the physical pixel resolution and
*wl_surface_set_buffer_scale* (or *wp_viewport_set_destination* for
fractional scaling) is set accordingly. The icon cache is invalidated
and the bar is redrawn whenever the scale changes, including when the bar
moves to a different monitor via *wl_surface.enter*.

# SYSTEM TRAY

When *show-tray=true* (the default), *labar* connects to the D-Bus session bus
(*DBUS_SESSION_BUS_ADDRESS*, or *$XDG_RUNTIME_DIR/bus* when it is unset) and
implements both sides of the _StatusNotifierItem_ specification, using the
*org.kde.StatusNotifierWatcher* and *org.kde.StatusNotifierItem* interface
names that KDE and nearly all applications use:

- _Watcher_: *labar* claims the well-known name *org.kde.StatusNotifierWatcher*
  so that applications have somewhere to register their icons. If another
  process already owns that name (KDE Plasma, another bar, ...), *labar* acts
  as a plain host and registers with that watcher instead; it takes the
  watcher role over if that process exits.
- _Host_: *labar* tracks every registered item, reads its properties (*Id*,
  *Title*, *Status*, *IconName*, *IconPixmap*, *IconThemePath*,
  *AttentionIconName*, *AttentionIconPixmap*, *ItemIsMenu*) and refreshes
  them whenever the item emits *NewIcon*, *NewAttentionIcon*, *NewStatus*,
  *NewTitle*, ...

If the session bus cannot be reached, or *labar* was built without sd-bus
support, the tray is disabled with a message on standard error and the rest
of the bar works normally.

## Layout

The tray is one slot that can be moved like the other widgets (see
*Widget ordering*). Icons fill its cells column by column, using as many rows
as fit across the bar, and the slot is absent while there is nothing to show;
the bar is resized as icons come and go. Items whose *Status* is *Passive* are
hidden unless *show-passive=true*; an item in the *NeedsAttention* state uses
its attention icon.

The icon is taken from the item's *IconName* (searched in its *IconThemePath*
first, then in the XDG icon directories, see *ICON DISCOVERY*) or, failing
that, from its *IconPixmap*. An icon that cannot be found is replaced by a
grey disc.

## App badges

Unless *show-app-badge=false*, if an application of the *[apps]* block also has
a tray icon, that icon is drawn on top of the application's own icon, at the
position set by *app-badge=*, so that its state (unread messages, attention,
...) is visible on the launcher. An item shown this way is *not* repeated in the
tray slot, and the slot disappears when every item is a badge. Applications
without a matching tray item are drawn as usual. An application without an
*icon=* never shows a badge, so it does not take an item out of the tray, and
with *show-app-badge=false* nothing is taken out of it.

An item is attributed to an application only when the match is obvious.
Names derived from the application (its *name=*, the program in its *exec=*
including the argument of *flatpak run* and *snap run*, and the file name of
its *icon=*) are compared, ignoring case and punctuation, with the item's
*Id*, *IconName* and *Title*. The names must be equal, or one must start or end
with the other and be at least 5 characters long: *discord* matches
*discord1*, *telegram-desktop* matches *TelegramDesktop*, *telegram* matches
*telegram-panel*. Generic words such as *desktop* or *client* are ignored.
When several items match, the closest match wins, then the one that
registered first.

An application whose tray name looks nothing like its own (for instance a
browser registering as *chrome_status_icon_1*) is not matched, and its item
stays in the tray slot.

## Limitations

- Right-click calls the item's *ContextMenu* method. It only displays a menu
  for applications that draw their own; applications that export their menu
  only through the *com.canonical.dbusmenu* interface show nothing, because
  *labar* does not render such menus.
- Tooltips are not shown.
- *labar* does not pass an XDG activation token, so a compositor with strict
  focus-stealing prevention may refuse to raise the window of an application
  activated by a click on its icon.

# MOUSE BINDINGS

*Application icons*
	Left-click launches the configured *exec* command.
	Right-click, middle-click and scroll have no binding.
	The tray badge of an application (see *App badges*) is the exception: it
	behaves like the icon in the tray slot, and a click on it does not
	launch the application. Left-click calls *Activate* on the tray item
	(*ContextMenu* for items flagged *ItemIsMenu*), middle-click calls
	*SecondaryActivate*, right-click calls *ContextMenu* and scroll calls
	*Scroll*.

*Volume slot* (when *show-volume=true*)
	Left-click toggles ALSA PCM mute.
	Right-click runs the command set by *exec=* in *[widget-volume]*
	(default: *foot -e alsamixer*); no action if *exec=* is empty.
	Scroll up/down adjusts PCM volume by 4%.

*CPU/RAM usage slot* (when *show-sysinfo=true*)
	Left-click runs the command configured with *exec=* in
	*[widget-sysinfo]* (default: *foot -e btop*); no action if
	*exec=* is empty.
	Right-click and scroll have no binding.

*Network speed slot* (when *show-net=true*)
	Display-only; no mouse bindings.

*System tray slot* (when *show-tray=true* and at least one icon is shown)
	Left-click calls *Activate* on the item under the pointer (*ContextMenu*
	for items flagged *ItemIsMenu*). Middle-click calls *SecondaryActivate*.
	Right-click calls *ContextMenu*. Scroll calls *Scroll* (vertical or
	horizontal, 120 units per wheel notch). The pointer position in
	compositor coordinates is passed along.

*Date/time slot* (when *show-date=true*)
	Left-click opens a built-in yearly calendar popup rendered
	directly on the bar. Clicking the popup closes it.
	Right-click and scroll have no binding.

# ENVIRONMENT

*HOME*
	Used to locate the configuration file at *$HOME/.config/labar.cfg*.

*XDG_DATA_DIRS*
	Colon-separated list of data directories searched for icon themes
	(*icons/* subdirectory of each entry). Falls back to */usr/share*
	when unset or empty, matching the XDG Base Directory specification.

*DBUS_SESSION_BUS_ADDRESS*, *XDG_RUNTIME_DIR*
	Used to reach the D-Bus session bus for the system tray; when the first
	is unset the bus is looked up at *$XDG_RUNTIME_DIR/bus*.

*LANG*, *LC_TIME*
	Used by *strftime*(3) to localise day and month names in the date
	slot.

# FILES

*~/.config/labar.cfg*
	User configuration file. Created automatically on first run if it
	does not exist.

*/usr/share/pixmaps/labar/*
	Default directory for volume widget icons
	(*pnmixer-high.png*, *pnmixer-medium.png*, *pnmixer-low.png*,
	*pnmixer-off.png*, *pnmixer-muted.png*).

# EXAMPLES

Run with default settings:
```
labar
```

Open the graphical configuration editor:
```
labar -c
```

Run with lifecycle logging:
```
labar -v
```

Run with Wayland protocol and config parsing details:
```
labar -vv
```

Run with full file I/O and cache tracing:
```
labar -vvv
```

Print the version:
```
labar -V
```

# SEE ALSO

*strftime*(3), *alsamixer*(1)

The StatusNotifierItem specification:
https://specifications.freedesktop.org/status-notifier-item/latest

# AUTHORS

Jacques Boscq <jacques@boscq.fr>

Source code available at https://github.com/Amodio/labar
