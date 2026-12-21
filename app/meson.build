project('ltm-flight-desktop', 'c', default_options : ['c_std=c11', 'warning_level=2'])

cc = meson.get_compiler('c')
gtk = dependency('gtk4')
json = dependency('json-glib-1.0')
threads = dependency('threads')
deps = [gtk, json, threads]
gnome = import('gnome')
resources = gnome.compile_resources('ltm-resources',
  'resources/ltm.gresource.xml',
  source_dir : 'resources')
if host_machine.system() == 'windows'
  deps += cc.find_library('ws2_32')
endif

# GStreamer video background (optional — build without if not installed)
gst     = dependency('gstreamer-1.0',       required : false)
gst_vid = dependency('gstreamer-video-1.0', required : false)
gst_app = dependency('gstreamer-app-1.0',   required : false)
if gst.found() and gst_vid.found() and gst_app.found()
  deps += [gst, gst_vid, gst_app]
  add_project_arguments('-DHAVE_GST=1', language : 'c')
  message('GStreamer found — video background enabled')
else
  message('GStreamer not found — video background disabled (slideshow fallback)')
endif

# Mỗi chức năng một file; thứ tự theo thư mục (xem bảng trong src/core/app.h).
sources = files(
  'src/main.c',
  'src/core/app.c',
  'src/net/net_client.c',
  'src/net/request.c',
  'src/util/json_util.c',
  'src/util/format.c',
  'src/ui/widgets.c',
  'src/pages/hero_media.c',
  'src/pages/home_page.c',
  'src/pages/auth_page.c',
  'src/pages/account_page.c',
  'src/pages/flights_page.c',
  'src/pages/tickets_page.c',
  'src/pages/notify_page.c',
  'src/booking/booking_draft.c',
  'src/booking/booking_flow.c',
  'src/booking/step_flight.c',
  'src/booking/step_passengers.c',
  'src/booking/step_seats.c',
  'src/booking/step_payment.c',
  'src/booking/step_done.c',
  'src/booking/ticket_view.c',
  'src/booking/ticket_export.c',
)

executable('ltm-flight',
  [sources, resources],
  include_directories : include_directories('src'),
  dependencies : deps,
  install : true)
