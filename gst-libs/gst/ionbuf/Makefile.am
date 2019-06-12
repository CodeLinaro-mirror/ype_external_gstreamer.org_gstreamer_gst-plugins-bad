lib_LTLIBRARIES = libgstionbuf-@GST_API_VERSION@.la

libgstionbuf_@GST_API_VERSION@_la_SOURCES = \
	gstionbuf_meta.c

libgstionbuf_@GST_API_VERSION@includedir = \
	$(includedir)/gstreamer-@GST_API_VERSION@/gst/ionbuf

libgstionbuf_@GST_API_VERSION@include_HEADERS = \
	gstionbuf_meta.h

libgstionbuf_@GST_API_VERSION@_la_CFLAGS = \
	$(GST_PLUGINS_BAD_CFLAGS) \
	-DGST_USE_UNSTABLE_API \
        -DBUILDING_GST_IONBUF_BAD \
	$(GST_CFLAGS)
if HAVE_GBM_BUFFER_BACKEND
libgstionbuf_@GST_API_VERSION@_la_CFLAGS += -DUSE_GBM
endif
libgstionbuf_@GST_API_VERSION@_la_LIBADD = \
	$(GST_BASE_LIBS) \
	$(GST_LIBS)

libgstionbuf_@GST_API_VERSION@_la_LDFLAGS = \
	$(GST_LIB_LDFLAGS) \
	$(GST_ALL_LDFLAGS) \
	$(GST_LT_LDFLAGS)

Android.mk:  $(BUILT_SOURCES) Makefile.am
	androgenizer -:PROJECT libgstionbuf -:STATIC libgstionbuf-@GST_API_VERSION@ \
	 -:TAGS eng debug \
         -:REL_TOP $(top_srcdir) -:ABS_TOP $(abs_top_srcdir) \
	 -:SOURCES $(libgstionbuf_@GST_API_VERSION@_la_SOURCES) \
         $(built_sources) \
	 -:CFLAGS $(DEFS) $(libgstionbuf_@GST_API_VERSION@_la_CFLAGS) \
	 -:LDFLAGS $(libgstionbuf_@GST_API_VERSION@_la_LDFLAGS) \
	           $(libgstionbuf@GST_API_VERSION@_la_LIBADD) \
	           -ldl \
	 -:HEADER_TARGET gstreamer-@GST_API_VERSION@/gst/uridownloader \
	 -:HEADERS $(libgstionbufinclude_HEADERS) \
         $(built_headers) \
	 -:PASSTHROUGH LOCAL_ARM_MODE:=arm \
	> $@
