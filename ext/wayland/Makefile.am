plugin_LTLIBRARIES = libgstwaylandsink.la

BUILT_SOURCES = \
	viewporter-protocol.c \
	viewporter-client-protocol.h \
	linux-dmabuf-unstable-v1-protocol.c \
	linux-dmabuf-unstable-v1-client-protocol.h \
	fullscreen-shell-unstable-v1-protocol.c \
	fullscreen-shell-unstable-v1-client-protocol.h \
	xdg-shell-protocol.c \
	xdg-shell-client-protocol.h \
    ivi-application-protocol.c \
    ivi-application-client-protocol.h
if HAVE_GBM_BUFFER_BACKEND
BUILT_SOURCES += gbm-buffer-backend-protocol.c \
        gbm-buffer-backend-client-protocol.h
endif
libgstwaylandsink_la_SOURCES =  \
	gstwaylandsink.c \
	wlshmallocator.c \
	wlbuffer.c \
	wldisplay.c \
	wlwindow.c \
	wlvideoformat.c \
	wllinuxdmabuf.c

nodist_libgstwaylandsink_la_SOURCES = \
	viewporter-protocol.c \
	linux-dmabuf-unstable-v1-protocol.c \
	fullscreen-shell-unstable-v1-protocol.c \
	xdg-shell-protocol.c \
    ivi-application-protocol.c
if HAVE_GBM_BUFFER_BACKEND
nodist_libgstwaylandsink_la_SOURCES += gbm-buffer-backend-protocol.c
endif
libgstwaylandsink_la_CFLAGS = \
	$(GST_PLUGINS_BAD_CFLAGS) \
	$(GST_PLUGINS_BASE_CFLAGS) \
	$(GST_CFLAGS) \
	$(WAYLAND_EGL_CFLAGS)
if HAVE_GBM_BUFFER_BACKEND
libgstwaylandsink_la_CFLAGS += -DUSE_GBM
endif
libgstwaylandsink_la_LIBADD = \
	$(top_builddir)/gst-libs/gst/wayland/libgstwayland-$(GST_API_VERSION).la \
	$(GST_PLUGINS_BASE_LIBS) \
	-lgstvideo-$(GST_API_VERSION) \
	-lEGL \
        -lgbm \
        -ldrm \
	-lgstallocators-$(GST_API_VERSION) \
	$(WAYLAND_EGL_LIBS) \
	$(top_builddir)/gst-libs/gst/ionbuf/libgstionbuf-$(GST_API_VERSION).la
libgstwaylandsink_la_LDFLAGS = $(GST_PLUGIN_LDFLAGS)

noinst_HEADERS = \
	gstwaylandsink.h \
	wlshmallocator.h \
	wlbuffer.h \
	wldisplay.h \
	wlwindow.h \
	wlvideoformat.h \
	wllinuxdmabuf.h

CLEANFILES = $(BUILT_SOURCES)

.SECONDEXPANSION:

define protostability
$(if $(findstring unstable,$1),unstable,stable)
endef

define protoname
$(shell echo $1 | sed 's/\([a-z\-]\+\)-[a-z]\+-v[0-9]\+/\1/')
endef

%-protocol.c : $(WAYLAND_PROTOCOLS_DATADIR)/$$(call protostability,$$*)/$$(call protoname,$$*)/$$*.xml
	$(AM_V_GEN)$(wayland_scanner) code < $< > $@

%-client-protocol.h : $(WAYLAND_PROTOCOLS_DATADIR)/$$(call protostability,$$*)/$$(call protoname,$$*)/$$*.xml
	$(AM_V_GEN)$(wayland_scanner) client-header < $< > $@
%-protocol.c : %.xml
	$(AM_V_GEN)$(wayland_scanner) code < $< > $@

%-client-protocol.h : %.xml
	$(AM_V_GEN)$(wayland_scanner) client-header < $< > $@
