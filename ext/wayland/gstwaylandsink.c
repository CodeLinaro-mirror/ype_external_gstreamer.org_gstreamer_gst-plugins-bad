/* GStreamer Wayland video sink
 *
 * Copyright (C) 2011 Intel Corporation
 * Copyright (C) 2011 Sreerenj Balachandran <sreerenj.balachandran@intel.com>
 * Copyright (C) 2012 Wim Taymans <wim.taymans@gmail.com>
 * Copyright (C) 2014 Collabora Ltd.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public
 * License along with this library; if not, write to the Free
 * Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 */

/*
 * Copyright (c) 2016, The Linux Foundation. All rights reserved.
 */

/**
 * SECTION:element-waylandsink
 *
 *  The waylandsink is creating its own window and render the decoded video frames to that.
 *  Setup the Wayland environment as described in
 *  <ulink url="http://wayland.freedesktop.org/building.html">Wayland</ulink> home page.
 *  The current implementaion is based on weston compositor.
 *
 * <refsect2>
 * <title>Example pipelines</title>
 * |[
 * gst-launch-1.0 -v videotestsrc ! waylandsink
 * ]| test the video rendering in wayland
 * </refsect2>
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "gstwaylandsink.h"
#include "wlvideoformat.h"
#include "wlbuffer.h"
#include "wlshmallocator.h"

#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

#include <gst/wayland/wayland.h>
#include <gst/video/videooverlay.h>
#include <gbm_priv.h>
#include <gbm.h>
#include <msmgbm.h>
#include <media/msm_media_info.h>
#define USE_OMX_TARGET_VENUS
/* signals */
enum
{
  SIGNAL_0,
  LAST_SIGNAL
};

/* Properties */
enum
{
  PROP_0,
  PROP_DISPLAY,
  PROP_DISABLE_UBWC,
  PROP_WLWPVIEWPORT_SRC_X,
  PROP_WLWPVIEWPORT_SRC_Y,
  PROP_WLWPVIEWPORT_SRC_W,
  PROP_WLWPVIEWPORT_SRC_H,
  PROP_WLWPVIEWPORT_DST_W,
  PROP_WLWPVIEWPORT_DST_H,
};

#define WLWPVIEWPORT_SRC_X_DEFAULT 0
#define WLWPVIEWPORT_SRC_Y_DEFAULT 0
#define WLWPVIEWPORT_SRC_W_DEFAULT 0
#define WLWPVIEWPORT_SRC_H_DEFAULT 0
#define WLWPVIEWPORT_DST_W_DEFAULT 0
#define WLWPVIEWPORT_DST_H_DEFAULT 0

GST_DEBUG_CATEGORY (gstwayland_debug);
#define GST_CAT_DEFAULT gstwayland_debug
#if defined(USE_OMX_TARGET_VENUS)
#include <gst/ionbuf/gstionbuf_meta.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <drm/drm_fourcc.h>
#endif

#ifdef USE_GBM
#define DISABLE_SHM
#endif

#ifdef DISABLE_SHM
typedef struct {
  int w;
  int h;
  int bo_fd;
  int meta_fd;
  struct gbm_bo *bo;
  unsigned char* mem_cpu_addr;
  int status;//0 no alloc; 1 alloc but idle; 2 using;
  GMutex* plock;
} swfrm_gbm_item;
#define GBM_SWFRM_ARR_SZ 4
typedef struct {
  int w;
  int h;
  int gbm_node_fd;
  struct gbm_device* gbm_dev;
  GQuark swfrm_quark;
  GMutex status_lock;
  swfrm_gbm_item gbm_swfrms[GBM_SWFRM_ARR_SZ];
} swfrm_gbm_manager;
static inline void gbm_swframe_mem_destroy(swfrm_gbm_item* item)
{
  gbm_bo_destroy(item->bo);
  memset(item, 0, sizeof(swfrm_gbm_item));
  return;
}
#endif

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE
        ("{ BGRx, BGRA, RGBx, xBGR, xRGB, RGBA, ABGR, ARGB, RGB, BGR, "
            "RGB16, BGR16, YUY2, YVYU, UYVY, AYUV, NV12, NV21, NV16, "
            "YUV9, YVU9, Y41B, I420, YV12, Y42B, v308 }"))
    );

static void gst_wayland_sink_get_property (GObject * object,
    guint prop_id, GValue * value, GParamSpec * pspec);
static void gst_wayland_sink_set_property (GObject * object,
    guint prop_id, const GValue * value, GParamSpec * pspec);
static void gst_wayland_sink_finalize (GObject * object);

static GstStateChangeReturn gst_wayland_sink_change_state (GstElement * element,
    GstStateChange transition);
static void gst_wayland_sink_set_context (GstElement * element,
    GstContext * context);

static GstCaps *gst_wayland_sink_get_caps (GstBaseSink * bsink,
    GstCaps * filter);
static gboolean gst_wayland_sink_set_caps (GstBaseSink * bsink, GstCaps * caps);
static gboolean gst_wayland_sink_preroll (GstBaseSink * bsink,
    GstBuffer * buffer);

//For still image SW dec, previously, use shm and pool mechanism, format is BGRA.
//For BGRA, frame memory layout is same between still image SW dec and hw dec for most of cases.
//Now, use gbm instead of shm, and format is NV12(gbm not support BGRA). For most of cases, still image SW dec's
//frame memory layout isn't same as hw dec NV12. Then, using pool mechanism still need memory copy.
//So, needn't pool mechanism.
#ifndef DISABLE_SHM
static gboolean
gst_wayland_sink_propose_allocation (GstBaseSink * bsink, GstQuery * query);
#endif
static gboolean gst_wayland_sink_render (GstBaseSink * bsink,
    GstBuffer * buffer);

/* VideoOverlay interface */
static void gst_wayland_sink_videooverlay_init (GstVideoOverlayInterface *
    iface);
static void gst_wayland_sink_set_window_handle (GstVideoOverlay * overlay,
    guintptr handle);
static void gst_wayland_sink_set_render_rectangle (GstVideoOverlay * overlay,
    gint x, gint y, gint w, gint h);
static void gst_wayland_sink_expose (GstVideoOverlay * overlay);

/* WaylandVideo interface */
static void gst_wayland_sink_waylandvideo_init (GstWaylandVideoInterface *
    iface);
static void gst_wayland_sink_begin_geometry_change (GstWaylandVideo * video);
static void gst_wayland_sink_end_geometry_change (GstWaylandVideo * video);

#define gst_wayland_sink_parent_class parent_class
G_DEFINE_TYPE_WITH_CODE (GstWaylandSink, gst_wayland_sink, GST_TYPE_VIDEO_SINK,
    G_IMPLEMENT_INTERFACE (GST_TYPE_VIDEO_OVERLAY,
        gst_wayland_sink_videooverlay_init)
    G_IMPLEMENT_INTERFACE (GST_TYPE_WAYLAND_VIDEO,
        gst_wayland_sink_waylandvideo_init));


#if (defined (USE_OMX_TARGET_VENUS))
static GstIonBufFdMeta  *gst_wayland_sink_read_ionbuffd (GstWaylandSink *sink, GstBuffer * buf) {

  GstIonBufFdMeta *meta = gst_buffer_get_ionfd_meta(buf);
  if (!meta) {
    GST_WARNING_OBJECT(sink, "Unable to read ionBufFd from buffer %p.", buf);
    return NULL;
  }
#ifdef USE_GBM
    GST_INFO("read ion buff meta: fd %d, offset %u, size %u, ubwc %d, meta_fd %d, width %u, height %u, format %d", meta->fd, meta->offset, meta->size, meta->ubwc, meta->meta_fd, meta->width, meta->height, meta->format);
#else
    GST_INFO("read ion buff meta: fd %d, offset %u, size %u, ubwc %d", meta->fd, meta->offset, meta->size, meta->ubwc);
#endif
  return meta;
}
#endif

static void
gst_wayland_sink_class_init (GstWaylandSinkClass * klass)
{
  GObjectClass *gobject_class;
  GstElementClass *gstelement_class;
  GstBaseSinkClass *gstbasesink_class;

  gobject_class = (GObjectClass *) klass;
  gstelement_class = (GstElementClass *) klass;
  gstbasesink_class = (GstBaseSinkClass *) klass;

  gobject_class->set_property = gst_wayland_sink_set_property;
  gobject_class->get_property = gst_wayland_sink_get_property;
  gobject_class->finalize = GST_DEBUG_FUNCPTR (gst_wayland_sink_finalize);

  gst_element_class_add_pad_template (gstelement_class,
      gst_static_pad_template_get (&sink_template));

  gst_element_class_set_static_metadata (gstelement_class,
      "wayland video sink", "Sink/Video",
      "Output to wayland surface",
      "Sreerenj Balachandran <sreerenj.balachandran@intel.com>, "
      "George Kiagiadakis <george.kiagiadakis@collabora.com>");

  gstelement_class->change_state =
      GST_DEBUG_FUNCPTR (gst_wayland_sink_change_state);
  gstelement_class->set_context =
      GST_DEBUG_FUNCPTR (gst_wayland_sink_set_context);

  gstbasesink_class->get_caps = GST_DEBUG_FUNCPTR (gst_wayland_sink_get_caps);
  gstbasesink_class->set_caps = GST_DEBUG_FUNCPTR (gst_wayland_sink_set_caps);
  gstbasesink_class->preroll = GST_DEBUG_FUNCPTR (gst_wayland_sink_preroll);
#ifndef DISABLE_SHM
  gstbasesink_class->propose_allocation =
      GST_DEBUG_FUNCPTR (gst_wayland_sink_propose_allocation);
#endif
  gstbasesink_class->render = GST_DEBUG_FUNCPTR (gst_wayland_sink_render);

  g_object_class_install_property (gobject_class, PROP_DISPLAY,
      g_param_spec_string ("display", "Wayland Display name", "Wayland "
          "display name to connect to, if not supplied via the GstContext",
          NULL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_DISABLE_UBWC,
      g_param_spec_boolean ("disable-ubwc", "Disable UBWC",
          "Disable UBWC in the video sink",
          FALSE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (gobject_class, PROP_WLWPVIEWPORT_SRC_X,
      g_param_spec_int ("scaler-viewporter-src-x", "Src-x",
          "scaler or viewporter defined src_x of set_source interface",
          G_MININT, G_MAXINT, WLWPVIEWPORT_SRC_X_DEFAULT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (gobject_class, PROP_WLWPVIEWPORT_SRC_Y,
      g_param_spec_int ("scaler-viewporter-src-y", "Src-y",
          "scaler or viewporter defined src_y of set_source interface",
          G_MININT, G_MAXINT, WLWPVIEWPORT_SRC_Y_DEFAULT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (gobject_class, PROP_WLWPVIEWPORT_SRC_W,
      g_param_spec_int ("scaler-viewporter-src-w", "Src-w",
          "scaler or viewporter defined src_width of set_source interface",
          G_MININT, G_MAXINT, WLWPVIEWPORT_SRC_W_DEFAULT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (gobject_class, PROP_WLWPVIEWPORT_SRC_H,
      g_param_spec_int ("scaler-viewporter-src-h", "Src-h",
          "scaler or viewporter defined src_height of set_source interface",
          G_MININT, G_MAXINT, WLWPVIEWPORT_SRC_H_DEFAULT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (gobject_class, PROP_WLWPVIEWPORT_DST_W,
      g_param_spec_int ("scaler-viewporter-dst-w", "Dst-w",
          "scaler or viewporter defined dst_width of set_destination interface",
          G_MININT, G_MAXINT, WLWPVIEWPORT_DST_W_DEFAULT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (gobject_class, PROP_WLWPVIEWPORT_DST_H,
      g_param_spec_int ("scaler-viewporter-dst-h", "Dst-h",
          "scaler or viewporter defined dst_height of set_destination interface",
          G_MININT, G_MAXINT, WLWPVIEWPORT_DST_H_DEFAULT, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

}

static void
gst_wayland_sink_init (GstWaylandSink * sink)
{
  g_mutex_init (&sink->display_lock);
  g_mutex_init (&sink->render_lock);
  sink->swframe_manager = NULL;
#ifdef DISABLE_SHM
  sink->swframe_manager = calloc(1, sizeof(swfrm_gbm_manager));
  if (sink->swframe_manager) {
    swfrm_gbm_manager* mgr = (swfrm_gbm_manager*)sink->swframe_manager;
    g_mutex_init (&mgr->status_lock);
  }
#endif

  sink->wlwpvp_pars.src_x = WLWPVIEWPORT_SRC_X_DEFAULT;
  sink->wlwpvp_pars.src_y = WLWPVIEWPORT_SRC_Y_DEFAULT;
  sink->wlwpvp_pars.src_w = WLWPVIEWPORT_SRC_W_DEFAULT;
  sink->wlwpvp_pars.src_h = WLWPVIEWPORT_SRC_H_DEFAULT;
  sink->wlwpvp_pars.dst_w = WLWPVIEWPORT_DST_W_DEFAULT;
  sink->wlwpvp_pars.dst_h = WLWPVIEWPORT_DST_H_DEFAULT;
}

static void
gst_wayland_sink_get_property (GObject * object,
    guint prop_id, GValue * value, GParamSpec * pspec)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (object);

  switch (prop_id) {
    case PROP_DISPLAY:
      GST_OBJECT_LOCK (sink);
      g_value_set_string (value, sink->display_name);
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_DISABLE_UBWC:
      GST_OBJECT_LOCK (sink);
      g_value_set_boolean (value, sink->disable_ubwc);
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_SRC_X:
      GST_OBJECT_LOCK (sink);
      g_value_set_int (value, sink->wlwpvp_pars.src_x );
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_SRC_Y:
      GST_OBJECT_LOCK (sink);
      g_value_set_int (value, sink->wlwpvp_pars.src_y );
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_SRC_W:
      GST_OBJECT_LOCK (sink);
      g_value_set_int (value, sink->wlwpvp_pars.src_w );
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_SRC_H:
      GST_OBJECT_LOCK (sink);
      g_value_set_int (value, sink->wlwpvp_pars.src_h );
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_DST_W:
      GST_OBJECT_LOCK (sink);
      g_value_set_int (value, sink->wlwpvp_pars.dst_w );
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_DST_H:
      GST_OBJECT_LOCK (sink);
      g_value_set_int (value, sink->wlwpvp_pars.dst_h );
      GST_OBJECT_UNLOCK (sink);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
}

static void
gst_wayland_sink_set_property (GObject * object,
    guint prop_id, const GValue * value, GParamSpec * pspec)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (object);

  switch (prop_id) {
    case PROP_DISPLAY:
      GST_OBJECT_LOCK (sink);
      sink->display_name = g_value_dup_string (value);
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_DISABLE_UBWC:
      GST_OBJECT_LOCK (sink);
      sink->disable_ubwc = g_value_get_boolean (value);
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_SRC_X:
      GST_OBJECT_LOCK (sink);
      sink->wlwpvp_pars.src_x = g_value_get_int (value);
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_SRC_Y:
      GST_OBJECT_LOCK (sink);
      sink->wlwpvp_pars.src_y = g_value_get_int (value);
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_SRC_W:
      GST_OBJECT_LOCK (sink);
      sink->wlwpvp_pars.src_w = g_value_get_int (value);
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_SRC_H:
      GST_OBJECT_LOCK (sink);
      sink->wlwpvp_pars.src_h = g_value_get_int (value);
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_DST_W:
      GST_OBJECT_LOCK (sink);
      sink->wlwpvp_pars.dst_w = g_value_get_int (value);
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_WLWPVIEWPORT_DST_H:
      GST_OBJECT_LOCK (sink);
      sink->wlwpvp_pars.dst_h = g_value_get_int (value);
      GST_OBJECT_UNLOCK (sink);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
}

static void
gst_wayland_sink_finalize (GObject * object)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (object);

  GST_DEBUG_OBJECT (sink, "Finalizing the sink..");

  if (sink->last_buffer)
    gst_buffer_unref (sink->last_buffer);
    if (sink->buffer_table)
    g_hash_table_destroy(sink->buffer_table);

  if (sink->egldpy)
    eglTerminate(sink->egldpy);

  if (sink->display)
    g_object_unref (sink->display);
  if (sink->window)
    g_object_unref (sink->window);
  if (sink->pool)
    gst_object_unref (sink->pool);

  if (sink->display_name)
    g_free (sink->display_name);

  g_mutex_clear (&sink->display_lock);
  g_mutex_clear (&sink->render_lock);

#ifdef DISABLE_SHM
  if (sink->swframe_manager) {
    swfrm_gbm_manager* mgr = (swfrm_gbm_manager*)sink->swframe_manager;
    int i;
    GST_DEBUG_OBJECT(sink, "release sink swframe_manager resource begin");
    for (i =0; i < GBM_SWFRM_ARR_SZ; i++) {
      if (mgr->gbm_swfrms[i].bo_fd) {
        if (mgr->gbm_swfrms[i].status == 2) {
          GST_ERROR_OBJECT(sink, "gbm_swfrms[%d] is still using, will force release!", i);
        }
        gbm_swframe_mem_destroy(&mgr->gbm_swfrms[i]);
      }
    }
    if (mgr->gbm_dev) {
      gbm_device_destroy(mgr->gbm_dev);
      mgr->gbm_dev = NULL;
    }
    if (mgr->gbm_node_fd) {
      close(mgr->gbm_node_fd);
      mgr->gbm_node_fd = 0;
    }
    g_mutex_clear(&mgr->status_lock);
    free(sink->swframe_manager);
    sink->swframe_manager = NULL;
    GST_DEBUG_OBJECT(sink, "release sink swframe_manager resource end");
  }
#endif
  G_OBJECT_CLASS (parent_class)->finalize (object);
}

/* must be called with the display_lock */
static void
gst_wayland_sink_set_display_from_context (GstWaylandSink * sink,
    GstContext * context)
{
  struct wl_display *display;
  GError *error = NULL;

  display = gst_wayland_display_handle_context_get_handle (context);
  sink->display = gst_wl_display_new_existing (display, FALSE, &error);

  if (error) {
    GST_ELEMENT_WARNING (sink, RESOURCE, OPEN_READ_WRITE,
        ("Could not set display handle"),
        ("Failed to use the external wayland display: '%s'", error->message));
    g_error_free (error);
  }
}
#if (defined (USE_OMX_TARGET_VENUS))
static void
gst_wayland_sink_setup_egl (GstWaylandSink * sink)
{
  if (sink->display) {
    EGLDisplay egldpy;
    int major = 0, minor = 0;
    /* Setup EGL */
    egldpy = eglGetDisplay(sink->display->display);
    if (! eglInitialize(egldpy, &major, &minor)) {
      sink->egldpy = EGL_NO_DISPLAY;
      GST_ERROR_OBJECT(sink, "Failed to initialise EGLDisplay");
      return;
    }

    sink->egldpy = egldpy;

    sink->eglCreateImage =
      (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    sink->eglDestroyImage =
      (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    sink->eglCreateWaylandBufferFromImage =
      (PFNEGLCREATEWAYLANDBUFFERFROMIMAGEWL)
        eglGetProcAddress("eglCreateWaylandBufferFromImageWL");

    if (sink->eglCreateImage == NULL || sink->eglDestroyImage == NULL) {
      GST_ERROR_OBJECT(sink, "Failed to get EGL_KHR_image_base");
    }

    if (sink->eglCreateWaylandBufferFromImage == NULL) {
      GST_ERROR_OBJECT(sink,"Failed to get EGL_WL_create_wayland_buffer_from_image");
    }
  }
}
#endif

static gboolean
gst_wayland_sink_find_display (GstWaylandSink * sink)
{
  GstQuery *query;
  GstMessage *msg;
  GstContext *context = NULL;
  GError *error = NULL;
  gboolean ret = TRUE;

  g_mutex_lock (&sink->display_lock);

  if (!sink->display) {
    /* first query upstream for the needed display handle */
    query = gst_query_new_context (GST_WAYLAND_DISPLAY_HANDLE_CONTEXT_TYPE);
    if (gst_pad_peer_query (GST_VIDEO_SINK_PAD (sink), query)) {
      gst_query_parse_context (query, &context);
      gst_wayland_sink_set_display_from_context (sink, context);
    }
    gst_query_unref (query);

    if (G_LIKELY (!sink->display)) {
      /* now ask the application to set the display handle */
      msg = gst_message_new_need_context (GST_OBJECT_CAST (sink),
          GST_WAYLAND_DISPLAY_HANDLE_CONTEXT_TYPE);

      g_mutex_unlock (&sink->display_lock);
      gst_element_post_message (GST_ELEMENT_CAST (sink), msg);
      /* at this point we expect gst_wayland_sink_set_context
       * to get called and fill sink->display */
      g_mutex_lock (&sink->display_lock);

      if (!sink->display) {
        /* if the application didn't set a display, let's create it ourselves */
        GST_OBJECT_LOCK (sink);
        sink->display = gst_wl_display_new (sink->display_name, &error);
        GST_OBJECT_UNLOCK (sink);

        if (error) {
          GST_ELEMENT_WARNING (sink, RESOURCE, OPEN_READ_WRITE,
              ("Could not initialise Wayland output"),
              ("Failed to create GstWlDisplay: '%s'", error->message));
          g_error_free (error);
          ret = FALSE;
        }
      }
    }
#if (defined (USE_OMX_TARGET_VENUS))
    gst_wayland_sink_setup_egl(sink);
#endif
  }

  g_mutex_unlock (&sink->display_lock);

  return ret;
}

static GstStateChangeReturn
gst_wayland_sink_change_state (GstElement * element, GstStateChange transition)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (element);
  GstStateChangeReturn ret = GST_STATE_CHANGE_SUCCESS;

  switch (transition) {
    case GST_STATE_CHANGE_NULL_TO_READY:
      if (!gst_wayland_sink_find_display (sink))
        return GST_STATE_CHANGE_FAILURE;
      break;
    default:
      break;
  }

  ret = GST_ELEMENT_CLASS (parent_class)->change_state (element, transition);
  if (ret == GST_STATE_CHANGE_FAILURE)
    return ret;

  switch (transition) {
    case GST_STATE_CHANGE_PAUSED_TO_READY:
      gst_buffer_replace (&sink->last_buffer, NULL);
      if (sink->window) {
        if (gst_wl_window_is_toplevel (sink->window)) {
          g_clear_object (&sink->window);
        } else {
          /* remove buffer from surface, show nothing */
          gst_wl_window_render (sink->window, NULL, NULL);
        }
      }
      break;
    case GST_STATE_CHANGE_READY_TO_NULL:
      g_mutex_lock (&sink->display_lock);
      /* If we had a toplevel window, we most likely have our own connection
       * to the display too, and it is a good idea to disconnect and allow
       * potentially the application to embed us with GstVideoOverlay
       * (which requires to re-use the same display connection as the parent
       * surface). If we didn't have a toplevel window, then the display
       * connection that we have is definitely shared with the application
       * and it's better to keep it around (together with the window handle)
       * to avoid requesting them again from the application if/when we are
       * restarted (GstVideoOverlay behaves like that in other sinks)
       */
      if (sink->display && !sink->window) {     /* -> the window was toplevel */

        /* MSM8996: Egldisplay should get destroyed before clearing the display
         * object.
         */

        if (sink->egldpy) {
          eglTerminate(sink->egldpy);
          sink->egldpy = EGL_NO_DISPLAY;
        }
        g_clear_object (&sink->display);
      }
      g_mutex_unlock (&sink->display_lock);
      g_clear_object (&sink->pool);
      break;
    default:
      break;
  }

  return ret;
}

static void
gst_wayland_sink_set_context (GstElement * element, GstContext * context)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (element);

  if (gst_context_has_context_type (context,
          GST_WAYLAND_DISPLAY_HANDLE_CONTEXT_TYPE)) {
    g_mutex_lock (&sink->display_lock);
    if (G_LIKELY (!sink->display)) {
      gst_wayland_sink_set_display_from_context (sink, context);
    } else {
      GST_WARNING_OBJECT (element, "changing display handle is not supported");
      g_mutex_unlock (&sink->display_lock);
      return;
    }
    g_mutex_unlock (&sink->display_lock);
  }

  if (GST_ELEMENT_CLASS (parent_class)->set_context)
    GST_ELEMENT_CLASS (parent_class)->set_context (element, context);
}

static GstCaps *
gst_wayland_sink_get_caps (GstBaseSink * bsink, GstCaps * filter)
{
  GstWaylandSink *sink;
  GstCaps *caps, *temp;

  sink = GST_WAYLAND_SINK (bsink);

  caps = gst_pad_get_pad_template_caps (GST_VIDEO_SINK_PAD (sink));
  g_mutex_lock (&sink->display_lock);

  if (sink->display) {
    GValue list = G_VALUE_INIT;
    GValue value = G_VALUE_INIT;
    GArray *formats;
    gint i, ubwc_status, bHaveNV12 = FALSE;
    enum wl_shm_format fmt, format;
    GstVideoInfo info;
    GstStructure *structure;
    const gchar *s;
    GstVideoFormat vformat = GST_VIDEO_FORMAT_UNKNOWN;
    g_value_init (&list, GST_TYPE_LIST);
    g_value_init (&value, G_TYPE_STRING);

    // check UBWC status from graphic
    ubwc_status = is_ubwc_enabled(GBM_FORMAT_NV12,
                    GBM_BO_USAGE_UBWC_ALIGNED_QTI | GBM_BO_USAGE_HW_RENDERING_QTI,
                    0);
#if (defined (USE_OMX_TARGET_VENUS))
    /*currently display wl_shm have the capacity of BGRA,BRGX and RGB16
     *(not including NV12).so waylandsink can only support system buffer
     *(BGRA,BRGX or RGB16) and we use eglimage to support qti hw decoder
     * output buffer for workaround
     */
    formats = sink->display->shm_formats;

    for (i = 0; i < formats->len; i++) {
      fmt = g_array_index (formats, uint32_t, i);
      if(fmt == WL_SHM_FORMAT_NV12)
          bHaveNV12 = TRUE;
      g_value_set_string (&value, gst_wl_shm_format_to_string (fmt));
      gst_value_list_append_value (&list, &value);
    }
    if (!bHaveNV12) {
        g_value_set_string (&value, gst_wl_shm_format_to_string (WL_SHM_FORMAT_NV12));
        gst_value_list_append_value (&list, &value);
    }

    // Add NV12_UBWC format string
    if (ubwc_status && !sink->disable_ubwc) {
      g_value_set_string (&value,
              gst_video_format_to_string (GST_VIDEO_FORMAT_NV12_UBWC));
      gst_value_list_append_value (&list, &value);
    }
#else
    formats = sink->display->shm_formats;
    for (i = 0; i < formats->len; i++) {
      fmt = g_array_index (formats, uint32_t, i);
      g_value_set_string (&value, gst_wl_shm_format_to_string (fmt));
      gst_value_list_append_value (&list, &value);
    }

#endif
    caps = gst_caps_make_writable (caps);
    gst_structure_set_value (gst_caps_get_structure (caps, 0), "format", &list);


    GST_DEBUG_OBJECT (sink, "display caps: %" GST_PTR_FORMAT, caps);
  }

  g_mutex_unlock (&sink->display_lock);
  if (filter) {
    GstCaps *intersection;

    intersection =
        gst_caps_intersect_full (filter, caps, GST_CAPS_INTERSECT_FIRST);
    gst_caps_unref (caps);
    caps = intersection;
  }

  return caps;
}

static gboolean
gst_wayland_sink_set_caps (GstBaseSink * bsink, GstCaps * caps)
{
  GstWaylandSink *sink;
  GstBufferPool *newpool;
  GstVideoInfo info;
  enum wl_shm_format format;
  GArray *formats;
  gint i;
  GstStructure *structure;
  GstWlShmAllocator *wl_allocator;

  sink = GST_WAYLAND_SINK (bsink);

  GST_DEBUG_OBJECT (sink, "set caps %" GST_PTR_FORMAT, caps);

  /* extract info from caps */
  if (!gst_video_info_from_caps (&info, caps))
    goto invalid_format;

  format = gst_video_format_to_wl_shm_format (GST_VIDEO_INFO_FORMAT (&info));
  if ((gint) format == -1)
    goto invalid_format;

#if (!defined (USE_OMX_TARGET_VENUS))
  /* verify we support the requested format */
  formats = sink->display->shm_formats;
  for (i = 0; i < formats->len; i++) {
    if (g_array_index (formats, uint32_t, i) == format)
      break;
  }

  if (i >= formats->len)
    goto unsupported_format;
#endif

#ifndef DISABLE_SHM
  /* create a new pool for the new configuration */
  newpool = gst_video_buffer_pool_new ();
  if (!newpool)
    goto pool_failed;

  structure = gst_buffer_pool_get_config (newpool);
  gst_buffer_pool_config_set_params (structure, caps, info.size, 2, 0);
  wl_allocator = (GstWlShmAllocator *)gst_wl_shm_allocator_get ();
  if (G_LIKELY (wl_allocator)) {
    wl_allocator->info.width  = info.width;
    wl_allocator->info.height  = info.height;
    gst_buffer_pool_config_set_allocator (structure, wl_allocator,
      NULL);
  }
  else
    goto config_failed;
  if (!gst_buffer_pool_set_config (newpool, structure))
    goto config_failed;
#endif

  /* store the video info */
  sink->video_info = info;
  sink->video_info_changed = TRUE;

#ifndef DISABLE_SHM
  gst_object_replace ((GstObject **) & sink->pool, (GstObject *) newpool);
  gst_object_unref (newpool);
#endif

  return TRUE;

invalid_format:
  {
    GST_DEBUG_OBJECT (sink,
        "Could not locate image format from caps %" GST_PTR_FORMAT, caps);
    return FALSE;
  }
unsupported_format:
  {
    GST_DEBUG_OBJECT (sink, "Format %s is not available on the display",
        gst_wl_shm_format_to_string (format));
    return FALSE;
  }
pool_failed:
  {
    GST_DEBUG_OBJECT (sink, "Failed to create new pool");
    return FALSE;
  }
config_failed:
  {
    GST_DEBUG_OBJECT (bsink, "failed setting config");
    gst_object_unref (newpool);
    return FALSE;
  }
}

#ifndef DISABLE_SHM
static gboolean
gst_wayland_sink_propose_allocation (GstBaseSink * bsink, GstQuery * query)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (bsink);
  GstStructure *config;
  guint size, min_bufs, max_bufs;

  config = gst_buffer_pool_get_config (sink->pool);
  gst_buffer_pool_config_get_params (config, NULL, &size, &min_bufs, &max_bufs);

  /* we do have a pool for sure (created in set_caps),
   * so let's propose it anyway, but also propose the allocator on its own */
  gst_query_add_allocation_pool (query, sink->pool, size, min_bufs, max_bufs);
  gst_query_add_allocation_param (query, gst_wl_shm_allocator_get (), NULL);

  gst_structure_free (config);

  return TRUE;
}
#endif

static GstFlowReturn
gst_wayland_sink_preroll (GstBaseSink * bsink, GstBuffer * buffer)
{
  GST_DEBUG_OBJECT (bsink, "preroll buffer %p", buffer);
  return gst_wayland_sink_render (bsink, buffer);
}

static void
frame_redraw_callback (void *data, struct wl_callback *callback, uint32_t time)
{
  GstWaylandSink *sink = data;

  GST_LOG("frame_redraw_cb");

  g_atomic_int_set (&sink->redraw_pending, FALSE);
  wl_callback_destroy (callback);
}

static const struct wl_callback_listener frame_callback_listener = {
  frame_redraw_callback
};

/* must be called with the render lock */
static void
render_last_buffer (GstWaylandSink * sink)
{
  GstWlBuffer *wlbuffer;
  const GstVideoInfo *info = NULL;
  struct wl_surface *surface;
  struct wl_callback *callback;

  wlbuffer = gst_buffer_get_wl_buffer (sink->last_buffer);
  surface = gst_wl_window_get_wl_surface (sink->window);

  g_atomic_int_set (&sink->redraw_pending, TRUE);
  callback = wl_surface_frame (surface);
  wl_callback_add_listener (callback, &frame_callback_listener, sink);

  if (G_UNLIKELY (sink->video_info_changed)) {
    info = &sink->video_info;
    sink->video_info_changed = FALSE;
  }
  gst_wl_window_render (sink->window, wlbuffer, info);
}
#if (defined (USE_OMX_TARGET_VENUS))
static void
gst_wayland_sink_create_wl_buffer (GstWaylandSink *sink, GstWlBuffer *self,
    GstIonBufFdMeta *ionBufFdMeta)
{
  EGLImageKHR eglimg;
  struct wl_buffer *wlbuf;
  EGLint attribs[] = {
    EGL_WIDTH, 0,
    EGL_HEIGHT, 0,
    EGL_LINUX_DRM_FOURCC_EXT, DRM_FORMAT_NV12,
    EGL_DMA_BUF_PLANE0_FD_EXT, 0,
    EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
    EGL_DMA_BUF_PLANE1_FD_EXT, 0,
    EGL_DMA_BUF_PLANE1_OFFSET_EXT, 0,
    EGL_NONE};
  int w = sink->video_info.width;
  int h = sink->video_info.height;

  attribs[1]  = w;
  attribs[3]  = h;
  attribs[7]  = ionBufFdMeta->fd;
  attribs[9] = ionBufFdMeta->offset;
  attribs[11] = ionBufFdMeta->fd;
  /* MSM8996: Updated the offset with correct width allignment */
  attribs[13] = ionBufFdMeta->offset + ((w + 127) & ~127) * ((h + 31) & ~31);

  GST_DEBUG_OBJECT(sink, "create wl buffer from elg :%p fd %d size  %d, w h %d %d",
          sink->egldpy,ionBufFdMeta->fd,ionBufFdMeta->size,w ,h);

  eglimg = sink->eglCreateImage(sink->egldpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attribs);
  if (eglimg == EGL_NO_IMAGE_KHR) {
    GST_WARNING_OBJECT(sink, "failed to create EGLImage");
    if (self)
      self->wlbuffer = NULL;
  }
  wlbuf = sink->eglCreateWaylandBufferFromImage(sink->egldpy, eglimg);

  if (wlbuf)
    wl_proxy_set_queue((struct wl_proxy*)wlbuf, sink->display->queue);

  sink->eglDestroyImage(sink->egldpy, eglimg);

  if (self)
    self->wlbuffer = wlbuf;
  else if (wlbuf)
    wl_buffer_destroy (wlbuf);
}
#endif

static void
sync_callback (void *data, struct wl_callback *callback, uint32_t serial)
{
  gboolean *done = data;
  *done = TRUE;
}

static const struct wl_callback_listener sync_listener = {
  sync_callback
};

static gint
gst_wl_display_roundtrip (GstWlDisplay * self)
{
  struct wl_callback *callback;
  gint ret = 0;
  gboolean done = FALSE;

  g_return_val_if_fail (self != NULL, -1);

  /* We don't own the display, process only our queue */
  callback = wl_display_sync (self->display);
  wl_callback_add_listener (callback, &sync_listener, &done);
  wl_proxy_set_queue ((struct wl_proxy *) callback, self->queue);
  while (ret != -1 && !done)
    ret = wl_display_dispatch_queue (self->display, self->queue);
  wl_callback_destroy (callback);

  return ret;
}
static void
gbmbuf_create_succeeded(void *data, struct gbm_buffer_params *params, struct wl_buffer *new_buffer)
{
	GstWlBuffer * self = data;
	self->wlbuffer = new_buffer;
	GST_LOG(" gbmbuf_create_succeeded wl_buffer : %p",self->wlbuffer);
	gbm_buffer_params_destroy(params);
}

static void
gbmbuf_create_failed(void *data, struct gbm_buffer_params *params)
{
	GstWlBuffer * self = data;
	gbm_buffer_params_destroy(params);
}

static const struct gbm_buffer_params_listener gbmbuf_params_listener = {
	gbmbuf_create_succeeded,
	gbmbuf_create_failed
};

static void
gst_wayland_sink_create_wl_buffer_gbm (GstWaylandSink *sink,GstWlBuffer * self, GstIonBufFdMeta *ionBufFdMeta)
{
#ifdef USE_GBM
        char * depth_flag;
        int i=0;
        if (sink->display->gbmbuf) {
           struct gbm_buffer_params *params = gbm_buffer_backend_create_params(sink->display->gbmbuf);
           gbm_buffer_params_add_listener(params, &gbmbuf_params_listener, self);

           GST_DEBUG_OBJECT(self, "Fd : %d, Meta Fd : %d",ionBufFdMeta->fd, ionBufFdMeta->meta_fd);
           guint32 format = gst_video_format_to_fourcc (sink->video_info.finfo->format);
           GST_DEBUG_OBJECT(self, "width: %d, height : %d",sink->video_info.width, sink->video_info.height);
           gbm_buffer_params_create(params, ionBufFdMeta->fd, ionBufFdMeta->meta_fd,
                sink->video_info.width, sink->video_info.height,format,GBM_BUFFER_PARAMS_FLAGS_Y_INVERT);
           GST_DEBUG_OBJECT(self, "waiting for callback from gbm_buffer_params_create()");
        }
        wl_display_roundtrip (sink->display->display);

        if (gst_wl_display_roundtrip (sink->display->display) < 0) {
           GST_ERROR_OBJECT(self, "gst_wayland_sink_create_wl_buffer_gbm::Failed at wl_display_roundtrip\n");
           return;
        }

        while((self->wlbuffer == NULL) && i < 6) {
           usleep(5000);
           i++;
        }

        if (self->wlbuffer == NULL)
          GST_WARNING_OBJECT(self, "time out while waiting for wlbuffer being created for gbm backend ");
        return;
#else
        self->wlbuffer = NULL;
        GST_ERROR_OBJECT (sink, "gbm fundamental module is missed");
#endif
}

static void
destroy_gstwl_buffer(gpointer data)
{
  GstWlBuffer *gstwlbuf = (GstWlBuffer *)data;
  g_object_unref (gstwlbuf);
}

typedef struct _wlbuf_ops {
  void (*create) (GstWaylandSink *sink, GstWlBuffer * self,
                        GstIonBufFdMeta *ionBufFdMeta);
  void (*add) (GstBuffer * gstbuffer, GstWlDisplay * display,
                        GstWlBuffer * self);
  void (*set) (GstWlBuffer *self, GstBuffer * gstbuffer);
} wlbuf_ops;

#ifdef DISABLE_SHM
static int gbm_swframe_mem_alloc_map(GstWaylandSink* sink, int w, int h, int idx)
{
  swfrm_gbm_manager* mgr = (swfrm_gbm_manager*)sink->swframe_manager;
  if (mgr) {
    struct gbm_bo * bo;
    int bo_fd, meta_fd, mapsz;
    unsigned char* p;
    if (mgr->gbm_dev == NULL) {
      //first time
      mgr->gbm_node_fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
      GST_DEBUG_OBJECT(sink, "open gbm node ret %d", mgr->gbm_node_fd);
      if (mgr->gbm_node_fd <= 0) {
        GST_ERROR_OBJECT(sink, "open gbm node fail %d!", mgr->gbm_node_fd);
        mgr->gbm_node_fd = 0;
        return -1;
      }
      mgr->gbm_dev = gbm_create_device(mgr->gbm_node_fd);
      GST_DEBUG_OBJECT(sink, "gbm_create_device ret %p", mgr->gbm_dev);
      if (mgr->gbm_dev == NULL) {
        GST_ERROR_OBJECT(sink, "gbm_create_device fail %p!", mgr->gbm_dev);
        return -2;
      }
      mgr->swfrm_quark = g_quark_from_static_string ("for_swdec_buffer");
    }
    bo = gbm_bo_create(mgr->gbm_dev, w, h, GBM_FORMAT_NV12, GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
    GST_DEBUG_OBJECT(sink, "gbm_bo_create ret %p", bo);
    if (bo == NULL) {
      GST_ERROR_OBJECT(sink, "gbm_bo_create fail, %p!", bo);
      return -3;
    }
    bo_fd = gbm_bo_get_fd(bo);
    GST_DEBUG_OBJECT(sink, "gbm_bo_get_fd(%p) ret %d", bo, bo_fd);
    if (bo_fd <= 0) {
      GST_ERROR_OBJECT(sink, "gbm_bo_get_fd(%p) fail, %d!", bo, bo_fd);
      return -4;
    }
    gbm_perform(GBM_PERFORM_GET_METADATA_ION_FD, bo, &meta_fd);
    GST_DEBUG_OBJECT(sink, "gbm_perform GBM_PERFORM_GET_METADATA_ION_FD on bo %p, get meta fd %d", bo, meta_fd);
    if (meta_fd <= 0) {
      GST_ERROR_OBJECT(sink, "gbm_perform GBM_PERFORM_GET_METADATA_ION_FD on bo %p fail, %d!", bo, meta_fd);
      return -5;
    }
    mapsz = VENUS_Y_STRIDE(COLOR_FMT_NV12, w) * VENUS_Y_SCANLINES(COLOR_FMT_NV12, h) + VENUS_UV_STRIDE(COLOR_FMT_NV12, w) * VENUS_UV_SCANLINES(COLOR_FMT_NV12, h);
    p = (unsigned char*)mmap(NULL, mapsz, PROT_READ|PROT_WRITE, MAP_SHARED, bo_fd, 0);
    GST_DEBUG_OBJECT(sink, "mmap sz %d on bo fd %d ret %p", mapsz, bo_fd, p);
    if (p == NULL || p == MAP_FAILED) {
      GST_ERROR_OBJECT(sink, "mmap sz %d on bo fd %d fail, ret %p!", mapsz, bo_fd, p);
      return -6;
    }
    mgr->gbm_swfrms[idx].bo_fd = bo_fd;
    mgr->gbm_swfrms[idx].meta_fd = meta_fd;
    mgr->gbm_swfrms[idx].bo = bo;
    mgr->gbm_swfrms[idx].mem_cpu_addr = p;
    mgr->gbm_swfrms[idx].w = w;
    mgr->gbm_swfrms[idx].h = h;
    mgr->gbm_swfrms[idx].status = 1;
    GST_DEBUG_OBJECT(sink, "allocate and map on idx %d sw gbm buf suc", idx);
    return 0;
  }else{
    GST_ERROR_OBJECT(sink, "sink->swframe_manager is NULL!");
    return -10;
  }
}

static int gbm_swframe_mem_require(GstWaylandSink* sink)
{
  swfrm_gbm_manager* mgr = (swfrm_gbm_manager*)sink->swframe_manager;
  int i = 0;
  int found_1st_idle = -1, found_1st_noalloc = -1;
  if (mgr->w == 0 || mgr->h == 0) {
    GST_ERROR_OBJECT(sink, "gbm_swframe_mem_require(%p) fail as err w x h %d x %d!", sink, mgr->w, mgr->h);
    return -1;
  }
  g_mutex_lock(&mgr->status_lock);
  for (; i < GBM_SWFRM_ARR_SZ; i++) {
    if (mgr->gbm_swfrms[i].status == 1) {
      found_1st_idle = i;
      break;
    }else if (mgr->gbm_swfrms[i].status == 0 && found_1st_noalloc == -1) {
      found_1st_noalloc = i;
    }
  }
  g_mutex_unlock(&mgr->status_lock);
  if (found_1st_idle != -1) {
    if (mgr->gbm_swfrms[found_1st_idle].w == mgr->w && mgr->gbm_swfrms[found_1st_idle].h == mgr->h) {
      mgr->gbm_swfrms[found_1st_idle].status = 2;
      return found_1st_idle;
    }else{
      gbm_swframe_mem_destroy(&mgr->gbm_swfrms[found_1st_idle]);
      found_1st_noalloc = found_1st_idle;
    }
  }
  if (found_1st_noalloc != -1){
    int ret = gbm_swframe_mem_alloc_map(sink, mgr->w, mgr->h, found_1st_noalloc);
    if (ret == 0) {
      mgr->gbm_swfrms[found_1st_noalloc].status = 2;
      mgr->gbm_swfrms[found_1st_noalloc].plock = &mgr->status_lock;
      return found_1st_noalloc;
    }
  }
  GST_ERROR_OBJECT(sink, "require_gbm_swframe_buf(%p) fail!", sink);
  return -2;
}

void gbm_swframe_displayed(swfrm_gbm_item* item)
{
  g_mutex_lock(item->plock);
  item->status = 1;
  g_mutex_unlock(item->plock);
  return;
}

static GstBuffer * gbm_swframe_create(GstWaylandSink* sink, int idx)
{
  swfrm_gbm_manager* mgr = (swfrm_gbm_manager*)sink->swframe_manager;
  int mapsz = VENUS_Y_STRIDE(COLOR_FMT_NV12, mgr->w) * VENUS_Y_SCANLINES(COLOR_FMT_NV12, mgr->h) + VENUS_UV_STRIDE(COLOR_FMT_NV12, mgr->w) * VENUS_UV_SCANLINES(COLOR_FMT_NV12, mgr->h);
  GstBuffer * out_buf = gst_buffer_new();
  if (out_buf) {
    GstIonBufFdMeta *meta = NULL;
    GST_DEBUG_OBJECT(sink, "Found buffer meta: size %u, offset %u and fd %d  meta_fd %d", mapsz, 0, mgr->gbm_swfrms[idx].bo_fd, mgr->gbm_swfrms[idx].meta_fd);
    //gst_buffer_add_ionbuf_meta() is depended on USE_GBM. If not define USE_GBM, parameter list for this function is different.
    meta = gst_buffer_add_ionbuf_meta(out_buf, mgr->gbm_swfrms[idx].bo_fd, 0, mapsz, FALSE, mgr->gbm_swfrms[idx].meta_fd, 0, 0, 0);//this 0,0,0 haven't been used

    if (!meta) {
      GST_ERROR_OBJECT(sink, "Addition of ionBufInfo metadata to gbm sw frame buffer failed.\n");
      gst_buffer_unref (out_buf);
      return NULL;
    }

    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST (out_buf), mgr->swfrm_quark, &(mgr->gbm_swfrms[idx]), gbm_swframe_displayed);

    return out_buf;
  }
  GST_ERROR_OBJECT(sink, "gst_buffer_new in gbm_swframe_create ret NULL!");
  return NULL;
}

static int is_frame_from_3rdparty_sw(GstWaylandSink* sink, GstBuffer* buf)
{
  if (NULL != gst_buffer_get_ionfd_meta(buf)) {
    //for hw dec or filter, frame buf always attach ion
    return 0;
  }else{
    return 1;
  }
}

static int gbm_swframe_fill(GstWaylandSink* sink, int idx, GstBuffer* gbm_buf, GstBuffer* buf)
{
  swfrm_gbm_manager* mgr = (swfrm_gbm_manager*)sink->swframe_manager;
  int w = mgr->gbm_swfrms[idx].w;
  int h = mgr->gbm_swfrms[idx].h;
  GstVideoInfo *info = &sink->video_info;
  GstVideoFrame frame;
  guint8* src, * dst;
  int i;
  int src_stride, dst_stride;

  if (GST_VIDEO_INFO_FORMAT(info) != GST_VIDEO_FORMAT_NV12) {
    GST_ERROR_OBJECT(sink, "for gbm sw frame, source format %d(%s) not supported, only support NV12!", GST_VIDEO_INFO_FORMAT(info), GST_VIDEO_INFO_NAME(info));
    return -1;
  }

  if (gst_video_frame_map(&frame, info, buf, GST_MAP_READ)) {
    //Y plane
    dst = mgr->gbm_swfrms[idx].mem_cpu_addr;
    dst_stride = VENUS_Y_STRIDE(COLOR_FMT_NV12, w);
    src_stride = GST_VIDEO_FRAME_COMP_STRIDE(&frame, 0);
    src = GST_VIDEO_FRAME_COMP_DATA(&frame, 0);
    if (src_stride == dst_stride) {
      memcpy(dst, src, src_stride*h);
    }else{
      for (i=0;i<h;i++) {
        memcpy(dst, src, w);
        src += src_stride;
        dst += dst_stride;
      }
    }

    //UV plane
    dst = mgr->gbm_swfrms[idx].mem_cpu_addr + dst_stride*VENUS_Y_SCANLINES(COLOR_FMT_NV12, h);
    dst_stride = VENUS_UV_STRIDE(COLOR_FMT_NV12, w);
    src_stride = GST_VIDEO_FRAME_COMP_STRIDE(&frame, 1);
    src = GST_VIDEO_FRAME_COMP_DATA(&frame, 1);
    if (src_stride == dst_stride) {
      memcpy(dst, src, src_stride*h>>1);
    }else{
      for (i=0;i<(h>>1);i++) {
        memcpy(dst, src, w);
        src += src_stride;
        dst += dst_stride;
      }
    }
    gst_video_frame_unmap(&frame);
  }else{
    GST_ERROR_OBJECT(sink, "gst_video_frame_map fail in gbm_swframe_fill()!");
    return -2;
  }

  GST_BUFFER_PTS (gbm_buf) = GST_BUFFER_PTS(buf);
  GST_BUFFER_DTS (gbm_buf) = GST_BUFFER_DTS(buf);
  GST_BUFFER_DURATION (gbm_buf) = GST_BUFFER_DURATION(buf);
  return 0;
}
#endif

static GstFlowReturn
gst_wayland_sink_render (GstBaseSink * bsink, GstBuffer * buffer)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (bsink);
  GstBuffer *to_render;
  GstWlBuffer *wlbuffer;
  GstFlowReturn ret = GST_FLOW_OK;
  GstMemory *memory = NULL;
  GstBuffer * gbm_frame_for_sw = NULL;

#if defined(USE_OMX_TARGET_VENUS)
  GstIonBufFdMeta *ionBufFdMeta;
#endif

  GST_LOG_OBJECT (sink, "render buffer %p", buffer);

  g_mutex_lock (&sink->render_lock);


  if (G_UNLIKELY (!sink->window)) {
    /* ask for window handle. Unlock render_lock while doing that because
     * set_window_handle & friends will lock it in this context */
    g_mutex_unlock (&sink->render_lock);
    gst_video_overlay_prepare_window_handle (GST_VIDEO_OVERLAY (sink));
    g_mutex_lock (&sink->render_lock);

    if (!sink->window) {
      /* if we were not provided a window, create one ourselves */
      sink->window =
          gst_wl_window_new_toplevel (sink->display, &sink->video_info);
    }

    if (sink->window) {
      GST_INFO_OBJECT (sink, "assign window->p_wlwpvp_pars as %p", &sink->wlwpvp_pars);
      sink->window->p_wlwpvp_pars = &sink->wlwpvp_pars;
      //TODO: If window's lifecycle is longer than sink, window should contain an individual pars structure and do deep copy whenever pars value changing
    }
  }
  if (sink->video_info_changed)
  {
     GstVideoRectangle *render_rectangle = &sink->window->render_rectangle;
     const GstVideoInfo *info = &sink->video_info;
#ifdef DISABLE_SHM
     swfrm_gbm_manager* mgr = (swfrm_gbm_manager*)sink->swframe_manager;
     if (mgr) {
       mgr->w = info->width;
       mgr->h = info->height;
     }
#endif
     sink->window->video_width =
        gst_util_uint64_scale_int_round (info->width, info->par_n, info->par_d);
     sink->window->video_height = info->height;

     /*reset buffer table while video info change */
     if (sink->buffer_table)
         g_hash_table_remove_all(sink->buffer_table);

     /* set the initial size to be the same as the reported video size */
     if (gst_wl_window_is_toplevel (sink->window))
         gst_wl_window_set_render_rectangle (sink->window,
            render_rectangle->x, render_rectangle->y, info->width, info->height);
     else
        gst_wl_window_set_render_rectangle (sink->window,
            render_rectangle->x, render_rectangle->y, render_rectangle->w, render_rectangle->h);
  }
  /* drop buffers until we get a frame callback */
  if (g_atomic_int_get (&sink->redraw_pending) == TRUE)
  {
    GST_WARNING_OBJECT (sink,"drop buffers until we get a frame callback");
    // goto done;
  }

  /* make sure that the application has called set_render_rectangle() */
  if (G_UNLIKELY (sink->window->render_rectangle.w == 0))
    goto no_window_size;

#ifdef DISABLE_SHM
  if (sink->swframe_manager && is_frame_from_3rdparty_sw(sink, buffer)) {
    int suc = 0;
    int idx = gbm_swframe_mem_require(sink);
    if (idx >= 0) {
      gbm_frame_for_sw = gbm_swframe_create(sink, idx);
      if (gbm_frame_for_sw) {
        if (0 == gbm_swframe_fill(sink, idx, gbm_frame_for_sw, buffer)) {
          //later, render gbm_frame_for_sw instead of original buffer
          buffer = gbm_frame_for_sw;
          suc = 1;
        }
      }
    }
    if (suc == 0) {
      ret = GST_FLOW_ERROR;
      goto done;
    }
  }
#endif

  wlbuffer = gst_buffer_get_wl_buffer (buffer);

  if (G_LIKELY (wlbuffer && wlbuffer->display == sink->display)) {
    GST_LOG_OBJECT (sink, "buffer %p has a wl_buffer from our display, "
        "writing directly", buffer);
    to_render = buffer;
  } else {
     GstMemory *mem;
     struct wl_buffer *wbuf = NULL;
     GstWlBuffer *gstwlbuf = NULL;
     gint64 key;
     ionBufFdMeta = gst_wayland_sink_read_ionbuffd(sink, buffer);
     if (!ionBufFdMeta) {
#ifdef DISABLE_SHM
         GST_ERROR_OBJECT (sink, "As shm is disabled, code should not go here");
         ret = GST_FLOW_ERROR;
         goto done;
#else
         mem = gst_buffer_peek_memory (buffer, 0);

         GST_LOG_OBJECT (sink, "software buffer %p mem size %p %d", buffer,mem, mem->size);
         if (gst_is_wl_shm_memory (mem)) {
            wbuf = gst_wl_shm_memory_construct_wl_buffer (mem, sink->display,
                &sink->video_info);
         }
         if (wbuf) {
            gst_buffer_add_wl_buffer (buffer, wbuf, sink->display);
            to_render = buffer;
         } else {

            GstMapInfo src;
            /* we don't know how to create a wl_buffer directly from the provided
            * memory, so we have to copy the data to a memory that we know how
            * to handle... */

            GST_LOG_OBJECT (sink, "buffer %p cannot have a wl_buffer, "
               "copying to wl_shm memory", buffer);

            /* sink->pool always exists (created in set_caps), but it may not
             * be active if upstream is not using it */
            if (!gst_buffer_pool_is_active (sink->pool) &&
               !gst_buffer_pool_set_active (sink->pool, TRUE))
                goto activate_failed;

            ret = gst_buffer_pool_acquire_buffer (sink->pool, &to_render, NULL);
            if (ret != GST_FLOW_OK)
                goto no_buffer;

            /* the first time we acquire a buffer,
             * we need to attach a wl_buffer on it */
            wlbuffer = gst_buffer_get_wl_buffer (to_render);
            if (G_UNLIKELY (!wlbuffer)) {
                mem = gst_buffer_peek_memory (to_render, 0);
                wbuf = gst_wl_shm_memory_construct_wl_buffer (mem, sink->display,
                     &sink->video_info);
                if (G_UNLIKELY (!wbuf))
                   goto no_wl_buffer;

                gst_buffer_add_wl_buffer (to_render, wbuf, sink->display);
            }

            gst_buffer_map (buffer, &src, GST_MAP_READ);
            gst_buffer_fill (to_render, 0, src.data, src.size);
            gst_buffer_unmap (buffer, &src);
         }
#endif
     } else {
         wlbuf_ops wlbufops;
         GstMemory *mem_bak = NULL;
         GST_LOG_OBJECT (sink, "buffer %p does not have a wl_buffer from our "
                "display, creating it", buffer);

         if (G_UNLIKELY (!sink->buffer_table)) {
            sink->buffer_table = g_hash_table_new_full (g_int64_hash, g_int64_equal,
                  g_free, destroy_gstwl_buffer);
         }
         /* put fd and offset into a int64 key*/
#ifdef USE_GBM
         key = ((gint64)(ionBufFdMeta->fd & 0xFFFFFFFF) << 32) | (ionBufFdMeta->meta_fd & 0xFFFFFFFF);
         GST_LOG_OBJECT (sink, "gbm buffer %p fd %d meta_fd %d ", buffer,ionBufFdMeta->fd,ionBufFdMeta->meta_fd);
#else
         key = ((gint64)(ionBufFdMeta->fd & 0xFFFFFFFF) << 32) | (ionBufFdMeta->offset & 0xFFFFFFFF);
         GST_LOG_OBJECT (sink, "egl buffer %p fd %d offset %d ", buffer,ionBufFdMeta->fd,ionBufFdMeta->offset);
#endif
         gstwlbuf = (GstWlBuffer *) g_hash_table_lookup(sink->buffer_table, &key);
         /* the underlying memory may be changed when the new gstbuffer
          * has same fd and offset of an old gstbuffer to which a gstwlbuf
          * was related */
         if (gst_buffer_n_memory (buffer)) {
           GstMapInfo map;

           mem_bak = memory = gst_buffer_get_memory (buffer, 0);
           if (gstwlbuf && gstwlbuf->data){
             gst_memory_map (memory, &map, GST_MAP_READ);
             if (gstwlbuf && gstwlbuf->data != map.data) {
               g_hash_table_remove (sink->buffer_table, &key);
               gstwlbuf = NULL;
               GST_INFO_OBJECT(sink, "gstwlbuf 0x%x, gstwlbuf->data 0x%x, map.data 0x%x, data addr changed, need create new wl buffer\n", gstwlbuf, gstwlbuf->data, map.data);
             }
             gst_memory_unmap (memory, &map);
           }
         }
         if (memory)
           gst_memory_unref (memory);

         /* it would be better to just initiate ops once at global resource
          * registry and move related parts to wlbuffer module */
         if (sink->display->gbmbuf) {
           wlbufops.create = gst_wayland_sink_create_wl_buffer_gbm;
           wlbufops.add = gst_buffer_add_gbm_wl_buffer;
           wlbufops.set = gst_buffer_set_gbm_wl_buffer;
         } else {
           wlbufops.create = gst_wayland_sink_create_wl_buffer;
           wlbufops.add = gst_buffer_add_eglwl_buffer;
           wlbufops.set = gst_buffer_set_eglwl_buffer;
         }

         if (!gstwlbuf) {
           /* create a new wl_buffer */
           gint64 *bufkey = g_malloc(sizeof(*bufkey));
           gstwlbuf = g_object_new (GST_TYPE_WL_BUFFER, NULL);
           *bufkey = key;

           wlbufops.create (sink, gstwlbuf, ionBufFdMeta);

           if (gstwlbuf->wlbuffer) {
             wlbufops.add (buffer, sink->display, gstwlbuf);
             /* although memory pointer won't be set to NULL,
              * remove the indicated dependence */
             GstMapInfo map1;
             gst_memory_map (mem_bak, &map1, GST_MAP_READ);
             gstwlbuf->data = map1.data;
             gst_memory_unmap (mem_bak, &map1);
             g_hash_table_insert (sink->buffer_table, bufkey, gstwlbuf);
           } else {
             g_object_unref (gstwlbuf);
             if (sink->display->gbmbuf) {
               GST_WARNING_OBJECT (sink,
                 " we can not get the wl buffer in time, ignore it");
               goto done;
             } else {
               /* to do :*/
               goto no_wl_buffer;
             }
           }
         } else {
           if (gstwlbuf->used_by_compositor == TRUE) {
             /* if we render the same buffer continuously */
             GST_WARNING_OBJECT (sink,
               "the last same buffer is still in rendering (e.g. changing video rate)");
             goto done;
           } else  /* update userdata */
             wlbufops.set (gstwlbuf, buffer);
         }
         if (gstwlbuf) {
            to_render = buffer;
         } else {

          GstMapInfo src;
          /* we don't know how to create a wl_buffer directly from the provided
           * memory, so we have to copy the data to a memory that we know how
           * to handle... */

          GST_LOG_OBJECT (sink, "buffer %p cannot have a wl_buffer, "
              "copying to wl_shm memory", buffer);

          /* sink->pool always exists (created in set_caps), but it may not
           * be active if upstream is not using it */
          if (!gst_buffer_pool_is_active (sink->pool) &&
              !gst_buffer_pool_set_active (sink->pool, TRUE))
            goto activate_failed;

          ret = gst_buffer_pool_acquire_buffer (sink->pool, &to_render, NULL);
          if (ret != GST_FLOW_OK)
            goto no_buffer;

          /* the first time we acquire a buffer,
           * we need to attach a wl_buffer on it */
          wlbuffer = gst_buffer_get_wl_buffer (to_render);
          if (G_UNLIKELY (!wlbuffer)) {
            mem = gst_buffer_peek_memory (to_render, 0);
            wbuf = gst_wl_shm_memory_construct_wl_buffer (mem, sink->display,
                &sink->video_info);
            if (G_UNLIKELY (!wbuf))
              goto no_wl_buffer;

            gst_buffer_add_wl_buffer (to_render, wbuf, sink->display);
          }

          gst_buffer_map (buffer, &src, GST_MAP_READ);
          gst_buffer_fill (to_render, 0, src.data, src.size);
          gst_buffer_unmap (buffer, &src);
        }
     }
  }

  /* drop double rendering */
  if (G_UNLIKELY (to_render == sink->last_buffer)) {
    GST_LOG_OBJECT (sink, "Buffer already being rendered");
    goto done;
  }

  gst_buffer_replace (&sink->last_buffer, to_render);
  render_last_buffer (sink);

  if (buffer != to_render)
  {
        GST_WARNING_OBJECT (sink,"buffer != to_render unref!");
	gst_buffer_unref (to_render);
  }
  goto done;

no_window_size:
  {
    GST_ELEMENT_ERROR (sink, RESOURCE, WRITE,
        ("Window has no size set"),
        ("Make sure you set the size after calling set_window_handle"));
    ret = GST_FLOW_ERROR;
    goto done;
  }
no_buffer:
  {
    GST_WARNING_OBJECT (sink, "could not create buffer");
    goto done;
  }
no_wl_buffer:
  {
    GST_ERROR_OBJECT (sink, "could not create wl_buffer out of wl_shm memory");
    ret = GST_FLOW_ERROR;
    goto done;
  }
activate_failed:
  {
    GST_ERROR_OBJECT (sink, "failed to activate bufferpool.");
    ret = GST_FLOW_ERROR;
    goto done;
  }
done:
  {
    g_mutex_unlock (&sink->render_lock);
    if (gbm_frame_for_sw) {
      gst_buffer_unref(gbm_frame_for_sw);
    }
    return ret;
  }
}

static void
gst_wayland_sink_videooverlay_init (GstVideoOverlayInterface * iface)
{
  iface->set_window_handle = gst_wayland_sink_set_window_handle;
  iface->set_render_rectangle = gst_wayland_sink_set_render_rectangle;
  iface->expose = gst_wayland_sink_expose;
}

static void
gst_wayland_sink_set_window_handle (GstVideoOverlay * overlay, guintptr handle)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (overlay);
  struct wl_surface *surface = (struct wl_surface *) handle;

  g_return_if_fail (sink != NULL);

  if (sink->window != NULL) {
    GST_WARNING_OBJECT (sink, "changing window handle is not supported");
    return;
  }

  g_mutex_lock (&sink->render_lock);

  GST_DEBUG_OBJECT (sink, "Setting window handle %" GST_PTR_FORMAT,
      (void *) handle);

  g_clear_object (&sink->window);

  if (handle) {
    if (G_LIKELY (gst_wayland_sink_find_display (sink))) {
      /* we cannot use our own display with an external window handle */
      if (G_UNLIKELY (sink->display->own_display)) {
        GST_ELEMENT_ERROR (sink, RESOURCE, OPEN_READ_WRITE,
            ("Application did not provide a wayland display handle"),
            ("waylandsink cannot use an externally-supplied surface without "
                "an externally-supplied display handle. Consider providing a "
                "display handle from your application with GstContext"));
      } else {
        sink->window = gst_wl_window_new_in_surface (sink->display, surface);
      }
    } else {
      GST_ERROR_OBJECT (sink, "Failed to find display handle, "
          "ignoring window handle");
    }
  }

  g_mutex_unlock (&sink->render_lock);
}

static void
gst_wayland_sink_set_render_rectangle (GstVideoOverlay * overlay,
    gint x, gint y, gint w, gint h)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (overlay);

  g_return_if_fail (sink != NULL);

  g_mutex_lock (&sink->render_lock);
  if (!sink->window) {
    g_mutex_unlock (&sink->render_lock);
    GST_WARNING_OBJECT (sink,
        "set_render_rectangle called without window, ignoring");
    return;
  }

  GST_DEBUG_OBJECT (sink, "window geometry changed to (%d, %d) %d x %d",
      x, y, w, h);
  gst_wl_window_set_render_rectangle (sink->window, x, y, w, h);

  g_mutex_unlock (&sink->render_lock);
}

static void
gst_wayland_sink_expose (GstVideoOverlay * overlay)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (overlay);

  g_return_if_fail (sink != NULL);

  GST_DEBUG_OBJECT (sink, "expose");

  g_mutex_lock (&sink->render_lock);
  if (sink->last_buffer && g_atomic_int_get (&sink->redraw_pending) == FALSE) {
    GST_DEBUG_OBJECT (sink, "redrawing last buffer");
    render_last_buffer (sink);
  }
  g_mutex_unlock (&sink->render_lock);
}

static void
gst_wayland_sink_waylandvideo_init (GstWaylandVideoInterface * iface)
{
  iface->begin_geometry_change = gst_wayland_sink_begin_geometry_change;
  iface->end_geometry_change = gst_wayland_sink_end_geometry_change;
}

static void
gst_wayland_sink_begin_geometry_change (GstWaylandVideo * video)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (video);
  g_return_if_fail (sink != NULL);

  g_mutex_lock (&sink->render_lock);
  if (!sink->window || !sink->window->area_subsurface) {
    g_mutex_unlock (&sink->render_lock);
    GST_INFO_OBJECT (sink,
        "begin_geometry_change called without window, ignoring");
    return;
  }

  wl_subsurface_set_sync (sink->window->area_subsurface);
  g_mutex_unlock (&sink->render_lock);
}

static void
gst_wayland_sink_end_geometry_change (GstWaylandVideo * video)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (video);
  g_return_if_fail (sink != NULL);

  g_mutex_lock (&sink->render_lock);
  if (!sink->window || !sink->window->area_subsurface) {
    g_mutex_unlock (&sink->render_lock);
    GST_INFO_OBJECT (sink,
        "end_geometry_change called without window, ignoring");
    return;
  }

  wl_subsurface_set_desync (sink->window->area_subsurface);
  g_mutex_unlock (&sink->render_lock);
}

static gboolean
plugin_init (GstPlugin * plugin)
{
  GST_DEBUG_CATEGORY_INIT (gstwayland_debug, "waylandsink", 0,
      " wayland video sink");

  gst_wl_shm_allocator_register ();

  return gst_element_register (plugin, "waylandsink", GST_RANK_MARGINAL,
      GST_TYPE_WAYLAND_SINK);
}

GST_PLUGIN_DEFINE (GST_VERSION_MAJOR,
    GST_VERSION_MINOR,
    waylandsink,
    "Wayland Video Sink", plugin_init, VERSION, "LGPL", GST_PACKAGE_NAME,
    GST_PACKAGE_ORIGIN)
