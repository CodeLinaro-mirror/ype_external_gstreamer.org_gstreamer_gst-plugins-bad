ionbuf_sources = [
  'gstionbuf_meta.c',
]
ionbuf_headers = [
  'gstionbuf_meta.h',
]
install_headers(ionbuf_headers, subdir : 'gstreamer-1.0/gst/ionbuf')

gstionbuf = library('gstionbuf-' + api_version,
  ionbuf_sources,
  c_args : gst_plugins_bad_args + ['-DGST_USE_UNSTABLE_API', '-DBUILDING_GST_IONBUF_BAD'],
  include_directories : [configinc, libsinc],
  version : libversion,
  soversion : soversion,
  darwin_versions : osxversion,
  install : true,
  dependencies : [gstbase_dep],
)

gstionbuf_dep = declare_dependency(link_with : gstionbuf,
  include_directories : [libsinc],
  dependencies : [gstbase_dep])
