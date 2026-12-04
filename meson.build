project('labar', 'c',
  version: '1.7.1',
  default_options: [
    'prefix=/usr',
    'c_std=c11',
    'warning_level=3',
    'b_sanitize=address,undefined',  # ASan/LSan/UBSan -> on by default
    ]
)

cc = meson.get_compiler('c')

add_project_arguments(
  '-DVERSION="' + meson.project_name() + ' ' + meson.project_version() + '"',
  language: 'c'
)

# GTK4 for the --config graphical configuration window (optional)
gtk4_dep = dependency('gtk4', required: false)

# sd-bus for the system tray (StatusNotifierItem watcher/host).  Any of the
# three implementations works; without one the tray is compiled out and
# show-tray in the config has no effect.
sdbus_dep = dependency('libsystemd', required: false)
if sdbus_dep.found()
  add_project_arguments('-DHAVE_LIBSYSTEMD=1', language: 'c')
else
  sdbus_dep = dependency('libelogind', required: false)
  if sdbus_dep.found()
    add_project_arguments('-DHAVE_LIBELOGIND=1', language: 'c')
  else
    sdbus_dep = dependency('basu', required: false)
    if sdbus_dep.found()
      add_project_arguments('-DHAVE_BASU=1', language: 'c')
    endif
  endif
endif
if sdbus_dep.found()
  message('sd-bus found — system tray enabled')
else
  message('sd-bus not found (libsystemd/libelogind/basu) — system tray disabled')
endif

# GTK4 is lazily loaded (to save ~80MB in "normal" mode, not using --config)
add_project_arguments(
  '-DLABAR_LIB_DIR="' + (get_option('prefix') / get_option('libdir') / 'labar') + '"',
  language: 'c'
)

# Volume icons installed to /usr/share/pixmaps/labar/ by default
pixmap_dir = get_option('prefix') / get_option('datadir') / 'pixmaps' / 'labar'
add_project_arguments(
  '-DVOLUME_PIXMAP_DIR="' + pixmap_dir + '"',
  language: 'c'
)

if gtk4_dep.found()
  add_project_arguments('-DHAVE_GTK4=1', language: 'c')
  # Export main executable symbols so liblabar-config.so can resolve them
  add_project_link_arguments('-rdynamic', language: 'c')
  # GTK4 headers are not -Wpedantic-clean (trailing semicolons in GLib macros).
  # Suppress the warning project-wide; it only surfaces when GTK4 is present.
  add_project_arguments('-Wno-pedantic', language: 'c')
  message('GTK4 found — building --config window')
else
  message('GTK4 not found — --config window disabled')
endif

# Forbid {Address,Leak,UndefinedBehavior}Sanitizers in release build
if get_option('buildtype') == 'release'
  if get_option('b_sanitize') != 'none'
    error('ASan/LSan/UBSan are not meant to be used in production')
  endif
  # Strip the binary
  add_project_link_arguments('-s', language: 'c')
endif

sources = [
  'src/main.c',
  'src/config.c',
  'src/exec.c',
  'src/seat.c',
  'src/cache.c',
  'src/widget-common.c',
  'src/widget-volume.c',
  'src/widget-date.c',
  'src/calendar-popup.c',
  'src/widget-net.c',
  'src/widget-sysinfo.c',
  'src/tray.c',
]

deps = [
  dependency('wayland-client'),
  dependency('wayland-protocols'),
  dependency('cairo'),
  dependency('librsvg-2.0'),
  dependency('alsa'),
]

if sdbus_dep.found()
  deps += sdbus_dep
endif

if gtk4_dep.found()
  shared_library(
    'labar-config',
    'src/config-window.c',
    dependencies: [gtk4_dep, cc.find_library('m', required: true)],
    link_args : ['-Wl,--allow-shlib-undefined'],
    override_options : ['b_lundef=false'],
    install: true,
    install_dir : get_option('prefix') / get_option('libdir') / 'labar',
  )
  deps += cc.find_library('dl', required: true)
  # config-window.c is no longer in sources[]
endif

# Build wayland-protocols code (generated from XML)
subdir('protocols')
deps += wl_protocols

# Documentation (man page)
subdir('doc')

# Uses pixmap_dir
subdir('pixmaps')

# Main executable
executable(
  meson.project_name(),
  sources,
  dependencies: deps,
  install: true,
)
