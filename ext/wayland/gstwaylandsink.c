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

/**
 * SECTION:element-waylandsink
 * @title: waylandsink
 *
 *  The waylandsink is creating its own window and render the decoded video frames to that.
 *  Setup the Wayland environment as described in
 *  <ulink url="http://wayland.freedesktop.org/building.html">Wayland</ulink> home page.
 *  The current implementaion is based on weston compositor.
 *
 * ## Example pipelines
 * |[
 * gst-launch-1.0 -v videotestsrc ! waylandsink
 * ]| test the video rendering in wayland
 *
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "gstwaylandsink.h"
#include "wlvideoformat.h"
#include "wlbuffer.h"
#include "wlshmallocator.h"
#include "wllinuxdmabuf.h"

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
  PROP_FULLSCREEN,
  PROP_DISABLE_UBWC,
};

GST_DEBUG_CATEGORY (gstwayland_debug);
#define GST_CAT_DEFAULT gstwayland_debug
#if defined(USE_OMX_TARGET_VENUS)
#include <gst/ionbuf/gstionbuf_meta.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <drm/drm_fourcc.h>
#endif
#ifdef USE_GBM
#define DISABLE_SHM  //shm is only for sw dec or filter cases, for example, still image decoding, or sw video decoding like theoradec plugin case
#endif
#ifdef DISABLE_SHM
#include <media/msm_media_info.h>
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

#define WL_VIDEO_FORMATS \
    "{ BGRx, BGRA, RGBx, xBGR, xRGB, RGBA, ABGR, ARGB, RGB, BGR, " \
    "RGB16, BGR16, YUY2, YVYU, UYVY, AYUV, NV12, NV21, NV16, " \
    "YUV9, YVU9, Y41B, I420, YV12, Y42B, v308 }"

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE (WL_VIDEO_FORMATS) ";"
        GST_VIDEO_CAPS_MAKE_WITH_FEATURES (GST_CAPS_FEATURE_MEMORY_DMABUF,
            WL_VIDEO_FORMATS))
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
//For still image SW dec, previously, use shm and pool mechanism, format is BGRA.
//For BGRA, frame memory layout is same between still image SW dec and hw dec for most of cases.
//Now, use gbm instead of shm, and format is NV12(gbm not support BGRA). For most of cases, still image SW dec's
//frame memory layout isn't same as hw dec NV12. Then, using pool mechanism still need memory copy.
//So, needn't pool mechanism.
#ifndef DISABLE_SHM
static gboolean
gst_wayland_sink_propose_allocation (GstBaseSink * bsink, GstQuery * query);
#endif
static gboolean gst_wayland_sink_show_frame (GstVideoSink * bsink,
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

/* A tiny GstVideoBufferPool subclass that modify the options to remove
 * VideoAlignment. To support VideoAlignment we would need to pass the padded
 * width/height + stride and use the viewporter interface to crop, a bit like
 * we use to do with XV. It would still be quite limited. It's a bit retro,
 * hopefully there will be a better Wayland interface in the future. */

GType gst_wayland_pool_get_type (void);

typedef struct
{
  GstVideoBufferPool parent;
} GstWaylandPool;

typedef struct
{
  GstVideoBufferPoolClass parent;
} GstWaylandPoolClass;

G_DEFINE_TYPE (GstWaylandPool, gst_wayland_pool, GST_TYPE_VIDEO_BUFFER_POOL);

static const gchar **
gst_wayland_pool_get_options (GstBufferPool * pool)
{
  static const gchar *options[] = { GST_BUFFER_POOL_OPTION_VIDEO_META, NULL };
  return options;
}

static void
gst_wayland_pool_class_init (GstWaylandPoolClass * klass)
{
  GstBufferPoolClass *pool_class = GST_BUFFER_POOL_CLASS (klass);
  pool_class->get_options = gst_wayland_pool_get_options;
}

static void
gst_wayland_pool_init (GstWaylandPool * pool)
{
}
#if (defined (USE_OMX_TARGET_VENUS))
static GstIonBufFdMeta  *gst_wayland_sink_read_ionbuffd (GstWaylandSink *sink, GstBuffer * buf) {

  GstIonBufFdMeta *meta = gst_buffer_get_ionfd_meta(buf);
  if (!meta) {
    GST_ERROR_OBJECT(sink, "Unable to read ionBufFd from buffer %p.", buf);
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
  GstVideoSinkClass *gstvideosink_class;

  gobject_class = (GObjectClass *) klass;
  gstelement_class = (GstElementClass *) klass;
  gstbasesink_class = (GstBaseSinkClass *) klass;
  gstvideosink_class = (GstVideoSinkClass *) klass;

  gobject_class->set_property = gst_wayland_sink_set_property;
  gobject_class->get_property = gst_wayland_sink_get_property;
  gobject_class->finalize = GST_DEBUG_FUNCPTR (gst_wayland_sink_finalize);

  gst_element_class_add_static_pad_template (gstelement_class, &sink_template);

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
#ifndef DISABLE_SHM
  gstbasesink_class->propose_allocation =
      GST_DEBUG_FUNCPTR (gst_wayland_sink_propose_allocation);
#endif
  gstvideosink_class->show_frame =
      GST_DEBUG_FUNCPTR (gst_wayland_sink_show_frame);

  g_object_class_install_property (gobject_class, PROP_DISPLAY,
      g_param_spec_string ("display", "Wayland Display name", "Wayland "
          "display name to connect to, if not supplied via the GstContext",
          NULL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));

  g_object_class_install_property (gobject_class, PROP_FULLSCREEN,
      g_param_spec_boolean ("fullscreen", "Fullscreen",
          "Whether the surface should be made fullscreen ", FALSE,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_DISABLE_UBWC,
      g_param_spec_boolean ("disable-ubwc", "Disable UBWC",
          "Disable UBWC in the video sink",
          FALSE, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
}

static void
gst_wayland_sink_init (GstWaylandSink * sink)
{
  g_mutex_init (&sink->display_lock);
  g_mutex_init (&sink->render_lock);
  sink->swframe_manager = NULL;
  memset (&sink->render_time, 0, sizeof(struct timeval));
#ifdef DISABLE_SHM
  sink->swframe_manager = calloc(1, sizeof(swfrm_gbm_manager));
  if (sink->swframe_manager) {
    swfrm_gbm_manager* mgr = (swfrm_gbm_manager*)sink->swframe_manager;
    g_mutex_init (&mgr->status_lock);
  }
#endif
}

static void
gst_wayland_sink_set_fullscreen (GstWaylandSink * sink, gboolean fullscreen)
{
  if (fullscreen == sink->fullscreen)
    return;

  g_mutex_lock (&sink->render_lock);
  sink->fullscreen = fullscreen;
  gst_wl_window_ensure_fullscreen (sink->window, fullscreen);
  g_mutex_unlock (&sink->render_lock);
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
    case PROP_FULLSCREEN:
      GST_OBJECT_LOCK (sink);
      g_value_set_boolean (value, sink->fullscreen);
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_DISABLE_UBWC:
      GST_OBJECT_LOCK (sink);
      g_value_set_boolean (value, sink->disable_ubwc);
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
    case PROP_FULLSCREEN:
      GST_OBJECT_LOCK (sink);
      gst_wayland_sink_set_fullscreen (sink, g_value_get_boolean (value));
      GST_OBJECT_UNLOCK (sink);
      break;
    case PROP_DISABLE_UBWC:
      GST_OBJECT_LOCK (sink);
      sink->disable_ubwc = g_value_get_boolean (value);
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
  GstCaps *caps;

  sink = GST_WAYLAND_SINK (bsink);

  caps = gst_pad_get_pad_template_caps (GST_VIDEO_SINK_PAD (sink));
  caps = gst_caps_make_writable (caps);

  g_mutex_lock (&sink->display_lock);

  if (sink->display) {
    GValue shm_list = G_VALUE_INIT, dmabuf_list = G_VALUE_INIT;
    GValue value = G_VALUE_INIT;
    GArray *formats;
    gint i, ubwc_status;
    guint fmt;

    g_value_init (&shm_list, GST_TYPE_LIST);
    g_value_init (&dmabuf_list, GST_TYPE_LIST);
    // check UBWC status from graphic
    ubwc_status = is_ubwc_enabled(GBM_FORMAT_NV12,
                    GBM_BO_USAGE_UBWC_ALIGNED_QTI | GBM_BO_USAGE_HW_RENDERING_QTI,
                    0);
    /* Add corresponding shm formats */
    formats = sink->display->shm_formats;
    for (i = 0; i < formats->len; i++) {
      g_value_init (&value, G_TYPE_STRING);
      fmt = g_array_index (formats, uint32_t, i);
      g_value_set_static_string (&value, gst_wl_shm_format_to_string (fmt));
      gst_value_list_append_and_take_value (&shm_list, &value);
    }
    // Add NV12_UBWC format string
    if (ubwc_status && !sink->disable_ubwc) {
      g_value_init (&value, G_TYPE_STRING);
      g_value_set_static_string (&value,
              gst_video_format_to_string (GST_VIDEO_FORMAT_NV12_UBWC));
      gst_value_list_append_and_take_value (&shm_list, &value);
    }
    gst_structure_take_value (gst_caps_get_structure (caps, 0), "format",
        &shm_list);

    /* Add corresponding dmabuf formats */
    formats = sink->display->dmabuf_formats;
    for (i = 0; i < formats->len; i++) {
      g_value_init (&value, G_TYPE_STRING);
      fmt = g_array_index (formats, uint32_t, i);
      g_value_set_static_string (&value, gst_wl_dmabuf_format_to_string (fmt));
      gst_value_list_append_and_take_value (&dmabuf_list, &value);
    }

    gst_structure_take_value (gst_caps_get_structure (caps, 1), "format",
        &dmabuf_list);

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


static GstBufferPool *
gst_wayland_create_pool (GstWaylandSink * sink, GstCaps * caps)
{
  GstBufferPool *pool = NULL;
  GstStructure *structure;
  gsize size = sink->video_info.size;
  GstAllocator *alloc;

  pool = g_object_new (gst_wayland_pool_get_type (), NULL);

  structure = gst_buffer_pool_get_config (pool);
  gst_buffer_pool_config_set_params (structure, caps, size, 2, 0);

  alloc = gst_wl_shm_allocator_get ();
  gst_buffer_pool_config_set_allocator (structure, alloc, NULL);
  if (!gst_buffer_pool_set_config (pool, structure)) {
    g_object_unref (pool);
    pool = NULL;
  }
  g_object_unref (alloc);

  return pool;
}

static gboolean
gst_wayland_sink_set_caps (GstBaseSink * bsink, GstCaps * caps)
{
  GstWaylandSink *sink;
  gboolean use_dmabuf;
  GstVideoFormat format;

  sink = GST_WAYLAND_SINK (bsink);

  GST_DEBUG_OBJECT (sink, "set caps %" GST_PTR_FORMAT, caps);

  /* extract info from caps */
  if (!gst_video_info_from_caps (&sink->video_info, caps))
    goto invalid_format;

  format = GST_VIDEO_INFO_FORMAT (&sink->video_info);
  sink->video_info_changed = TRUE;

#ifndef DISABLE_SHM
  /* create a new pool for the new caps */
  if (sink->pool)
    gst_object_unref (sink->pool);
  sink->pool = gst_wayland_create_pool (sink, caps);
#endif

  use_dmabuf = gst_caps_features_contains (gst_caps_get_features (caps, 0),
      GST_CAPS_FEATURE_MEMORY_DMABUF);

  /* validate the format base on the memory type. */
  if (use_dmabuf) {
    if (!gst_wl_display_check_format_for_dmabuf (sink->display, format))
      goto unsupported_format;
  } else if (!gst_wl_display_check_format_for_shm (sink->display, format)) {
    goto unsupported_format;
  }

  sink->use_dmabuf = use_dmabuf;

  return TRUE;

invalid_format:
  {
    GST_ERROR_OBJECT (sink,
        "Could not locate image format from caps %" GST_PTR_FORMAT, caps);
    return FALSE;
  }
unsupported_format:
  {
    GST_ERROR_OBJECT (sink, "Format %s is not available on the display",
        gst_video_format_to_string (format));
    return FALSE;
  }
}
#ifndef DISABLE_SHM
static gboolean
gst_wayland_sink_propose_allocation (GstBaseSink * bsink, GstQuery * query)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (bsink);
  GstCaps *caps;
  GstBufferPool *pool = NULL;
  gboolean need_pool;
  GstAllocator *alloc;

  gst_query_parse_allocation (query, &caps, &need_pool);

  if (need_pool)
    pool = gst_wayland_create_pool (sink, caps);

  gst_query_add_allocation_pool (query, pool, sink->video_info.size, 2, 0);
  if (pool)
    g_object_unref (pool);

  alloc = gst_wl_shm_allocator_get ();
  gst_query_add_allocation_param (query, alloc, NULL);
  gst_query_add_allocation_meta (query, GST_VIDEO_META_API_TYPE, NULL);
  g_object_unref (alloc);

  return TRUE;
}
#endif

static void
frame_redraw_callback (void *data, struct wl_callback *callback, uint32_t time)
{
  GstWaylandSink *sink = data;

  GST_LOG ("frame_redraw_cb");
  g_atomic_int_set (&sink->redraw_pending, FALSE);

  wl_callback_destroy (callback);
}

static const struct wl_callback_listener frame_callback_listener = {
  frame_redraw_callback
};

static guint32
caluculate_interval_ms(struct timeval *start, struct timeval *end)
{
  return (end->tv_sec - start->tv_sec) * 1000 + (end->tv_usec - start->tv_usec) / 1000;
}

/* must be called with the render lock */
static void
render_last_buffer (GstWaylandSink * sink, gboolean redraw)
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

  struct timeval cur_render_time;
  memset (&cur_render_time, 0, sizeof(struct timeval));
  gettimeofday(&cur_render_time, NULL);
  if (G_UNLIKELY (sink->video_info_changed && !redraw)) {
    info = &sink->video_info;
    sink->video_info_changed = FALSE;
    if ((sink->render_time.tv_sec != 0) && (sink->render_time.tv_usec != 0)) {
      GST_INFO_OBJECT (sink, "latency of resolution change is %dms", caluculate_interval_ms(&sink->render_time, &cur_render_time));
    }
  }
  memcpy (&sink->render_time, &cur_render_time, sizeof(struct timeval));
  gst_wl_window_render (sink->window, wlbuffer, info);
}

static void
on_window_closed (GstWlWindow * window, gpointer user_data)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (user_data);

  /* Handle window closure by posting an error on the bus */
  GST_ELEMENT_ERROR (sink, RESOURCE, NOT_FOUND,
      ("Output window was closed"), (NULL));
}

#if (defined (USE_OMX_TARGET_VENUS))
static void
gst_wayland_sink_create_wl_buffer(GstWaylandSink *sink, GstWlBuffer *self,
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

        while((self->wlbuffer == NULL) && i < 6) {
           usleep(5000);
           i++;
        }

        if (self->wlbuffer == NULL)
          GST_WARNING_OBJECT(self, "time out while waiting for wlbuffer being created for gbm backend ");
        return;
#else
    self->wlbuffer = NULL;
    GST_ERROR_OBJECT (sink, "gbm fundamental model is missed");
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
#define GBMDEV_DEVICE_NODE "/dev/dri/renderD128"  //"/dev/dri/card0"
      mgr->gbm_node_fd = open(GBMDEV_DEVICE_NODE, O_RDWR | O_CLOEXEC);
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
gst_wayland_sink_show_frame (GstVideoSink * vsink, GstBuffer * buffer)
{
  GstWaylandSink *sink = GST_WAYLAND_SINK (vsink);
  GstBuffer *to_render;
  GstWlBuffer *wlbuffer;
  GstVideoMeta *vmeta;
  GstVideoFormat format;
  GstVideoInfo old_vinfo;
  GstMemory *mem;
  GstMemory *memory = NULL;
  GstBuffer * gbm_frame_for_sw = NULL;
  struct wl_buffer *wbuf = NULL;
  GstWlBuffer *gstwlbuf = NULL;
  gint64 key;
  GstFlowReturn ret = GST_FLOW_OK;
#if defined(USE_OMX_TARGET_VENUS)
  GstIonBufFdMeta *ionBufFdMeta;
#endif
  g_mutex_lock (&sink->render_lock);

  GST_LOG_OBJECT (sink, "render buffer %p", buffer);

  if (G_UNLIKELY (!sink->window)) {
    /* ask for window handle. Unlock render_lock while doing that because
     * set_window_handle & friends will lock it in this context */
    g_mutex_unlock (&sink->render_lock);
    gst_video_overlay_prepare_window_handle (GST_VIDEO_OVERLAY (sink));
    g_mutex_lock (&sink->render_lock);

    if (!sink->window) {
      /* if we were not provided a window, create one ourselves */
      sink->window = gst_wl_window_new_toplevel (sink->display,
          &sink->video_info, sink->fullscreen, &sink->render_lock);
      g_signal_connect_object (sink->window, "closed",
          G_CALLBACK (on_window_closed), sink, 0);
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
  if (g_atomic_int_get (&sink->redraw_pending) == TRUE) {
    GST_LOG_OBJECT (sink, "buffer %p dropped (redraw pending)", buffer);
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
    goto render;
  }

  ionBufFdMeta = gst_wayland_sink_read_ionbuffd(sink, buffer);
  if (!ionBufFdMeta) {
#ifdef DISABLE_SHM
    GST_ERROR_OBJECT (sink, "As shm is disabled, code should not go here");
    ret = GST_FLOW_ERROR;
    goto done;
#else

    /* update video info from video meta */
    mem = gst_buffer_peek_memory (buffer, 0);

    old_vinfo = sink->video_info;
    vmeta = gst_buffer_get_video_meta (buffer);
    if (vmeta) {
      gint i;

      for (i = 0; i < vmeta->n_planes; i++) {
        sink->video_info.offset[i] = vmeta->offset[i];
        sink->video_info.stride[i] = vmeta->stride[i];
      }
      sink->video_info.size = gst_buffer_get_size (buffer);
    }

    GST_LOG_OBJECT (sink, "buffer %p does not have a wl_buffer from our "
      "display, creating it", buffer);

    format = GST_VIDEO_INFO_FORMAT (&sink->video_info);
    if (gst_wl_display_check_format_for_dmabuf (sink->display, format)) {
      guint i, nb_dmabuf = 0;

      for (i = 0; i < gst_buffer_n_memory (buffer); i++)
        if (gst_is_dmabuf_memory (gst_buffer_peek_memory (buffer, i)))
          nb_dmabuf++;

      if (nb_dmabuf && (nb_dmabuf == gst_buffer_n_memory (buffer)))
        wbuf = gst_wl_linux_dmabuf_construct_wl_buffer (buffer, sink->display,
          &sink->video_info);
    }

    if (!wbuf && gst_wl_display_check_format_for_shm (sink->display, format)) {
      if (gst_buffer_n_memory (buffer) == 1 && gst_is_fd_memory (mem))
        wbuf = gst_wl_shm_memory_construct_wl_buffer (mem, sink->display,
          &sink->video_info);

      /* If nothing worked, copy into our internal pool */
      if (!wbuf) {
        GstVideoFrame src, dst;
        GstVideoInfo src_info = sink->video_info;

        /* rollback video info changes */
        sink->video_info = old_vinfo;

        /* we don't know how to create a wl_buffer directly from the provided
         * memory, so we have to copy the data to shm memory that we know how
         * to handle... */

        GST_LOG_OBJECT (sink, "buffer %p cannot have a wl_buffer, "
          "copying to wl_shm memory", buffer);

        /* sink->pool always exists (created in set_caps), but it may not
         * be active if upstream is not using it */
        if (!gst_buffer_pool_is_active (sink->pool)) {
          GstStructure *config;
          GstCaps *caps;

          config = gst_buffer_pool_get_config (sink->pool);
          gst_buffer_pool_config_get_params (config, &caps, NULL, NULL, NULL);

          /* revert back to default strides and offsets */
          gst_video_info_from_caps (&sink->video_info, caps);
          gst_buffer_pool_config_set_params (config, caps, sink->video_info.size,
            2, 0);

          /* This is a video pool, it should not fail with basic setings */
          if (!gst_buffer_pool_set_config (sink->pool, config) ||
            !gst_buffer_pool_set_active (sink->pool, TRUE))
            goto activate_failed;
        }

        ret = gst_buffer_pool_acquire_buffer (sink->pool, &to_render, NULL);
        if (ret != GST_FLOW_OK)
          goto no_buffer;

        wlbuffer = gst_buffer_get_wl_buffer (to_render);

        /* attach a wl_buffer if there isn't one yet */
        if (G_UNLIKELY (!wlbuffer)) {
          mem = gst_buffer_peek_memory (to_render, 0);
          wbuf = gst_wl_shm_memory_construct_wl_buffer (mem, sink->display,
            &sink->video_info);

          if (G_UNLIKELY (!wbuf))
            goto no_wl_buffer_shm;

          gst_buffer_add_wl_buffer (to_render, wbuf, sink->display);
        }

        if (!gst_video_frame_map (&dst, &sink->video_info, to_render,
              GST_MAP_WRITE))
          goto dst_map_failed;

        if (!gst_video_frame_map (&src, &src_info, buffer, GST_MAP_READ)) {
          gst_video_frame_unmap (&dst);
          goto src_map_failed;
        }

        gst_video_frame_copy (&dst, &src);

        gst_video_frame_unmap (&src);
        gst_video_frame_unmap (&dst);

        goto render;
      }
    }

    if (!wbuf)
      goto no_wl_buffer;

    gst_buffer_add_wl_buffer (buffer, wbuf, sink->display);
    to_render = buffer;
#endif
  }else{
    wlbuf_ops wlbufops;
    GstMemory *mem_bak = NULL;
    GST_LOG_OBJECT (sink, "buffer %p does not have a wl_buffer from our "
					"display, creating it", buffer);

    if (G_UNLIKELY (!sink->buffer_table)) {
      sink->buffer_table = g_hash_table_new_full (g_int64_hash, g_int64_equal,
					  g_free, destroy_gstwl_buffer);
    }
#ifdef USE_GBM
     /* put fd and offset into a int64 key*/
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
      if(gstwlbuf && gstwlbuf->data){
        gst_memory_map (memory, &map, GST_MAP_READ);
        if (gstwlbuf && gstwlbuf->data != map.data) {
          g_hash_table_remove (sink->buffer_table, &key);
          GST_WARNING("gstwlbuf 0x%x, gstwlbuf->data 0x%x, map.data 0x%x\n", gstwlbuf, gstwlbuf->data, map.data);
          gstwlbuf = NULL;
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
render:
  /* drop double rendering */
  if (G_UNLIKELY (to_render == sink->last_buffer)) {
    GST_LOG_OBJECT (sink, "Buffer already being rendered");
    goto done;
  }

  gst_buffer_replace (&sink->last_buffer, to_render);
  render_last_buffer (sink, FALSE);

  if (buffer != to_render) {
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
no_wl_buffer_shm:
  {
    GST_ERROR_OBJECT (sink, "could not create wl_buffer out of wl_shm memory");
    ret = GST_FLOW_ERROR;
    goto done;
  }
no_wl_buffer:
  {
    GST_ERROR_OBJECT (sink, "buffer %p cannot have a wl_buffer", buffer);
    ret = GST_FLOW_ERROR;
    goto done;
  }
activate_failed:
  {
    GST_ERROR_OBJECT (sink, "failed to activate bufferpool.");
    ret = GST_FLOW_ERROR;
    goto done;
  }
src_map_failed:
  {
    GST_ELEMENT_ERROR (sink, RESOURCE, READ,
        ("Video memory can not be read from userspace."), (NULL));
    ret = GST_FLOW_ERROR;
    goto done;
  }
dst_map_failed:
  {
    GST_ELEMENT_ERROR (sink, RESOURCE, WRITE,
        ("Video memory can not be written from userspace."), (NULL));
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
        sink->window = gst_wl_window_new_in_surface (sink->display, surface,
            &sink->render_lock);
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
    render_last_buffer (sink, TRUE);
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

#define ENABLE_GSTSINK
#ifdef ENABLE_GSTSINK
////gstgstsink.h
#ifndef __GST_GSTSINK_H__
#define __GST_GSTSINK_H__

#include <gst/gst.h>
#include <gst/video/gstvideosink.h>
#include <gst/video/video.h>


G_BEGIN_DECLS

#define GST_TYPE_GSTSINK \
  (gst_gstsink_get_type())
#define GST_GSTSINK(obj) \
  (G_TYPE_CHECK_INSTANCE_CAST((obj),GST_TYPE_GSTSINK,GstGSTSink))
#define GST_GSTSINK_CLASS(klass) \
  (G_TYPE_CHECK_CLASS_CAST((klass),GST_TYPE_GSTSINK,GstGSTSinkClass))
#define GST_IS_GSTSINK(obj) \
  (G_TYPE_CHECK_INSTANCE_TYPE((obj),GST_TYPE_GSTSINK))
#define GST_IS_FBDEVSINK_CLASS(klass) \
  (G_TYPE_CHECK_CLASS_TYPE((klass),GST_TYPE_GSTSINK))

typedef struct _GstGSTSink GstGSTSink;
typedef struct _GstGSTSinkClass GstGSTSinkClass;

typedef struct {
  int status;
  int id;
  int frame_ion_fd;
  int frame_ionmeta_fd;
  GstBuffer* last_refed_gstbuf;
}Frame_Record;

#define FRAMEBUFS_ARRAY_SZ	256
struct _GstGSTSink {
  GstVideoSink videosink;

  /*< private >*/
  int cur_width;
  int cur_height;
  int id_generator;
  int framebufs_len;
  Frame_Record framebufs[FRAMEBUFS_ARRAY_SZ];
  int last_showing;
  int bufid_return_list[FRAMEBUFS_ARRAY_SZ];
};

struct _GstGSTSinkClass {
  GstVideoSinkClass videosink_class;

};

GType gst_gstsink_get_type(void);

G_END_DECLS

#endif /* __GST_GSTSINK_H__ */


////gstgstsink.c
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

//#include "gstgstsink.h"


static GstFlowReturn gst_gstsink_show_frame (GstVideoSink * videosink,
    GstBuffer * buff);

static void gst_gstsink_finalize (GObject * object);

#define GSTSINK_VIDEO_CAPS "{ NV12, NV12_UBWC, UYVY, ARGB, RGBA, RGBA_UBWC }"

static GstStaticPadTemplate gstsink_sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS (GST_VIDEO_CAPS_MAKE (GSTSINK_VIDEO_CAPS))
    );

#define parent__class gst_gstsink_parent_class
G_DEFINE_TYPE (GstGSTSink, gst_gstsink, GST_TYPE_VIDEO_SINK);


static int search_ionmeta_fd(Frame_Record Array[], int len, int ionmeta_fd)
{
  int i;
  for (i=0;i<len;i++) {
    if (Array[i].frame_ionmeta_fd == ionmeta_fd) {
      return i;
    }
  }
  return -1;
}

static int search_id(Frame_Record Array[], int len, int id)
{
  int i;
  for (i=0;i<len;i++) {
    if (Array[i].id == id) {
      return i;
    }
  }
  return -1;
}

static int search_status(Frame_Record Array[], int len, int status)
{
  int i;
  for (i=0;i<len;i++) {
    if (Array[i].status == status) {
      return i;
    }
  }
  return -1;
}

static void generate_new_id(GstGSTSink* sink)
{
  sink->id_generator++;
  return;
}

static inline int add_frame_record(GstGSTSink *gstsink, int ion_fd, int ionmeta_fd)
{
  int idx = gstsink->framebufs_len;
  if (idx >= FRAMEBUFS_ARRAY_SZ) {
    GST_ERROR_OBJECT(gstsink, "Too many frame record, array full(sz %d), it is abnoraml!\n", FRAMEBUFS_ARRAY_SZ);
    return -1;
  }
  gstsink->framebufs[idx].id = gstsink->id_generator;
  gstsink->framebufs[idx].frame_ion_fd = ion_fd;
  gstsink->framebufs[idx].frame_ionmeta_fd = ionmeta_fd;
  gstsink->framebufs[idx].status = 0;

  generate_new_id(gstsink);
  gstsink->framebufs_len++;
  return idx;
}

static void
gst_gstsink_init (GstGSTSink * gstsink)
{
  GST_INFO_OBJECT(gstsink, "%s() is calling\n", __func__);
  gstsink->id_generator = 2000;
  gstsink->last_showing = -1;
}

#define SERVER_RET_LATENCY 3
static int srv_queue[FRAMEBUFS_ARRAY_SZ];
static int srv_queue_end = 0;
static int srv_queue_ret_end = 0;

static int communicate_server_simulate(GstGSTSink* sink, int opt, int ion_fd, int ionmeta_fd, int id, int ret_id_list[], int* p_ret_id_len)
{
  static int t = -1;
  t++;
  printf("enter %s(), t %d, opt %d, fd %d, metafd %d, id %d, w %d, h %d\n", __func__, t, opt, ion_fd, ionmeta_fd, id, sink->cur_width, sink->cur_height);
  //simulate sink sending fd/id to server
  if (opt == 1) {
    srv_queue[srv_queue_end++] = id;
    srv_queue_end = srv_queue_end % FRAMEBUFS_ARRAY_SZ;
  }else if(opt == 2) {
    srv_queue[srv_queue_end++] = id;
    srv_queue_end = srv_queue_end % FRAMEBUFS_ARRAY_SZ;
  }

  //simulate sink receiving "return list" from server
  *p_ret_id_len = 0;
  if (opt >= 1 && opt <= 3) {
    if (t >= SERVER_RET_LATENCY) {
      if (t == 60) {
        //simulate return 2 frames once
        ret_id_list[0] = srv_queue[srv_queue_ret_end++];
        srv_queue_ret_end = srv_queue_ret_end % FRAMEBUFS_ARRAY_SZ;
        *p_ret_id_len = 1;
        ret_id_list[1] = srv_queue[srv_queue_ret_end++];
        srv_queue_ret_end = srv_queue_ret_end % FRAMEBUFS_ARRAY_SZ;
        *p_ret_id_len = 2;
      }else if (t == 150){
        //simulate no return
      }else{
        ret_id_list[0] = srv_queue[srv_queue_ret_end++];
        srv_queue_ret_end = srv_queue_ret_end % FRAMEBUFS_ARRAY_SZ;
        *p_ret_id_len = 1;
      }
    }
  }else if (opt == 4){
    int tmp = 0;
    while (srv_queue_ret_end != srv_queue_end) {
      ret_id_list[tmp++] = srv_queue[srv_queue_ret_end++];
      srv_queue_ret_end = srv_queue_ret_end % FRAMEBUFS_ARRAY_SZ;
    }
    *p_ret_id_len = tmp;
  }
  printf("leave %s() opt %d, fd %d, metafd %d, id %d, ret len %d\n", __func__, opt, ion_fd, ionmeta_fd, id, *p_ret_id_len);
  return 0;
}

static int connect_server_simulate()
{
  return 0;
}

static int disconnect_server_simulate()
{
  return 0;
}

static int show_remote(GstGSTSink *gstsink, int option, int will_show, GstBuffer* buf, int ret_id_list[], int* p_ret_id_len)
{
  int ret = 0;
  //option: 0 fatal error case, do nothing, 1 transfer fd to remote, 2 transfer id to remote, 3 nothing send to remote to show, just wait remote return, 4, nothing send to remote to show, tell remote to return all frames, clean remote's internal frame list because those frame will be freed
  if (option == 1 || option == 2) {
    gstsink->framebufs[will_show].status = 1;
    gstsink->framebufs[will_show].last_refed_gstbuf = gst_buffer_ref(buf);
  }

  ret = communicate_server_simulate(gstsink, option, gstsink->framebufs[will_show].frame_ion_fd, gstsink->framebufs[will_show].frame_ionmeta_fd, gstsink->framebufs[will_show].id, ret_id_list, p_ret_id_len);
  if (option == 1 || option == 2) {
    //check whether sending suc
    if (ret < 0) {
      gstsink->framebufs[will_show].status = 0;
      gst_buffer_unref(buf);
      gstsink->framebufs[will_show].last_refed_gstbuf = NULL;
    }
  }
  return 0;
}

static int clean_frame_record_status(GstGSTSink * gstsink, int ret_id_list[], int return_list_len)
{
  int i, found, ret = 0;
  for (i=0;i<return_list_len;i++) {
    found = search_id(gstsink->framebufs, gstsink->framebufs_len, ret_id_list[i]);
    if (found < 0) {
      GST_ERROR_OBJECT(gstsink, "Could not found frame id %d (%d) in gstsink frame record array\n", ret_id_list[i], i);
      return -1;
    }
    if (gstsink->framebufs[found].status == 0) {
      GST_ERROR_OBJECT(gstsink, "Warning: frame id %d (%d) in gstsink record array[%d] already is 0\n", ret_id_list[i], i, found);
      ret = 1;
    }else{
      gstsink->framebufs[found].status = 0;
      gst_buffer_unref(gstsink->framebufs[found].last_refed_gstbuf);
      gstsink->framebufs[found].last_refed_gstbuf = NULL;
    }
  }
  GST_LOG_OBJECT(gstsink, "leave %s(), ret %d\n", __func__, ret);
  return ret;
}

static inline int free_frame_record(GstGSTSink * gstsink)
{
  gstsink->framebufs_len = 0;
  return 0;
}

static gboolean gst_gstsink_start (GstBaseSink * bsink)
{
  connect_server_simulate();
  return TRUE;
}
static gboolean gst_gstsink_stop (GstBaseSink * bsink)
{
  GstGSTSink *gstsink = GST_GSTSINK(bsink);
  int ret_len;

  GST_INFO_OBJECT(gstsink, "%s() calling, tell remote to return and free all frames\n", __func__);
  communicate_server_simulate(gstsink, 4, 0, 0, 0, gstsink->bufid_return_list, &ret_len);
  clean_frame_record_status(gstsink, gstsink->bufid_return_list, ret_len);
  free_frame_record(gstsink);

  disconnect_server_simulate();
  return TRUE;
}

static GstFlowReturn
gst_gstsink_show_frame (GstVideoSink * videosink, GstBuffer * buf)
{

  GstGSTSink *gstsink;
  GstIonBufFdMeta *frame_info;
  int found, return_list_len, show_option = 0;

  gstsink = GST_GSTSINK (videosink);
  frame_info = gst_buffer_get_ionfd_meta(buf);
  GST_INFO_OBJECT(gstsink, "%s() show frame gstbuf %p, frame_info %p\n", __func__, buf, frame_info);
  if (frame_info == NULL) {
    GST_ERROR_OBJECT(gstsink, "Can not get ionfd metainfo\n");
    return GST_FLOW_ERROR;
  }
  GST_INFO_OBJECT(gstsink, "frame ionfd %d, frame ionmeta_fd %d, sz %d\n", frame_info->fd, frame_info->meta_fd, frame_info->size);

  found = search_ionmeta_fd(gstsink->framebufs, gstsink->framebufs_len, frame_info->meta_fd);
  if (found == -1) {
    found = add_frame_record(gstsink, frame_info->fd, frame_info->meta_fd);
    if (found < 0) {
      //fatal error occur
      return GST_FLOW_ERROR;
    }
    show_option = 1;
  }else{
    if (gstsink->framebufs[found].status == 1) {
      //error handling: the frame has sent to remote and not return
      if (gstsink->framebufs[found].frame_ion_fd != frame_info->fd) {
        //it's special case, the frame_info->fd is duplicated, and it means decoder found resolution changed, need remote return all frames
        show_option = 4;
      }else if(found == gstsink->last_showing && gstsink->framebufs[found].last_refed_gstbuf == buf){
        //last frame is preroll case, and that preroll frame hasn't return
        GST_INFO_OBJECT(gstsink, "last frame is preroll case, has rendered, not render this frame\n");
        show_option = 3;
      }else{
        GST_ERROR_OBJECT(gstsink, "frame has sent to remote to show and not return, it's err case, fd %d, meta_fd %d, id %d, idx %d\n", frame_info->fd, frame_info->meta_fd, gstsink->framebufs[found].id, found);
        return GST_FLOW_ERROR;
      }
    }else{
      show_option = 2;
    }
  }

  if (show_option == 0) {
    GST_ERROR_OBJECT(gstsink, "show option is 0, fatal err\n");
    return GST_FLOW_ERROR;
  }
  show_remote(gstsink, show_option, found, buf, gstsink->bufid_return_list, &return_list_len);
  if ( 0 > clean_frame_record_status(gstsink, gstsink->bufid_return_list, return_list_len) ) {
    return GST_FLOW_ERROR;
  }
  if (gstsink->framebufs[found].status == 1) {
    gstsink->last_showing = found;
  }else{
    gstsink->last_showing = -1;//if remote server return buf immediately(for example, server do deep copy), we think server has shown last frame
  }
  if (show_option == 4) {
    free_frame_record(gstsink);
  }

  return GST_FLOW_OK;
}

static gboolean
gst_gstsink_setcaps (GstBaseSink * bsink, GstCaps * vscapslist)
{
  GstGSTSink *gstsink;
  GstStructure *structure;

  gstsink = GST_GSTSINK (bsink);

  structure = gst_caps_get_structure (vscapslist, 0);

  gst_structure_get_int (structure, "width", &gstsink->cur_width);
  gst_structure_get_int (structure, "height", &gstsink->cur_height);

  if (gstsink->framebufs_len > 0) {
    int ret_len = 0;
    GST_INFO_OBJECT(gstsink, "%s() calling, tell remote to return and free all frames\n", __func__);
    communicate_server_simulate(gstsink, 4, 0, 0, 0, gstsink->bufid_return_list, &ret_len);
    clean_frame_record_status(gstsink, gstsink->bufid_return_list, ret_len);
    free_frame_record(gstsink);
  }

  return TRUE;
}

static void
gst_gstsink_class_init (GstGSTSinkClass * klass)
{
  GObjectClass *gobject_class;
  GstElementClass *gstelement_class;
  GstBaseSinkClass *basesink_class;
  GstVideoSinkClass *videosink_class;

  gobject_class = (GObjectClass *) klass;
  gstelement_class = (GstElementClass *) klass;
  basesink_class = (GstBaseSinkClass *) klass;
  videosink_class = (GstVideoSinkClass *) klass;

  gobject_class->finalize = gst_gstsink_finalize;

  basesink_class->set_caps = GST_DEBUG_FUNCPTR (gst_gstsink_setcaps);
  basesink_class->start = GST_DEBUG_FUNCPTR (gst_gstsink_start);
  basesink_class->stop = GST_DEBUG_FUNCPTR (gst_gstsink_stop);

  videosink_class->show_frame = GST_DEBUG_FUNCPTR (gst_gstsink_show_frame);

  gst_element_class_set_static_metadata (gstelement_class, "gst video sink",
      "Sink/Video", "linux gst videosink",
      "XXX <xxx@xxx.xxx>");

  gst_element_class_add_static_pad_template (gstelement_class, &gstsink_sink_template);
}

static void
gst_gstsink_finalize (GObject * object)
{
  GstGSTSink *gstsink = GST_GSTSINK (object);

  G_OBJECT_CLASS (parent__class)->finalize (object);
}

#endif //end of ifdef ENABLE_GSTSINK


static gboolean
plugin_init (GstPlugin * plugin)
{
  GST_DEBUG_CATEGORY_INIT (gstwayland_debug, "waylandsink", 0,
      " wayland video sink");

#ifdef ENABLE_GSTSINK
  if (!gst_element_register (plugin, "gstsink", GST_RANK_NONE, GST_TYPE_GSTSINK))
    return FALSE;
#endif

  gst_wl_shm_allocator_register ();

  return gst_element_register (plugin, "waylandsink", GST_RANK_MARGINAL,
      GST_TYPE_WAYLAND_SINK);
}

GST_PLUGIN_DEFINE (GST_VERSION_MAJOR,
    GST_VERSION_MINOR,
    waylandsink,
    "Wayland Video Sink", plugin_init, VERSION, "LGPL", GST_PACKAGE_NAME,
    GST_PACKAGE_ORIGIN)
