/* GStreamer Wayland video sink
 *
 * Copyright (C) 2011 Intel Corporation
 * Copyright (C) 2011 Sreerenj Balachandran <sreerenj.balachandran@intel.com>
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

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "wlwindow.h"
#include "wlshmallocator.h"
#include "wlbuffer.h"

GST_DEBUG_CATEGORY_EXTERN (gstwayland_debug);
#define GST_CAT_DEFAULT gstwayland_debug

G_DEFINE_TYPE (GstWlWindow, gst_wl_window, G_TYPE_OBJECT);

static void gst_wl_window_finalize (GObject * gobject);

static void
handle_ping (void *data, struct wl_shell_surface *shell_surface,
    uint32_t serial)
{
  wl_shell_surface_pong (shell_surface, serial);
}

static void
handle_configure (void *data, struct wl_shell_surface *shell_surface,
    uint32_t edges, int32_t width, int32_t height)
{
}

static void
handle_popup_done (void *data, struct wl_shell_surface *shell_surface)
{
}

static const struct wl_shell_surface_listener shell_surface_listener = {
  handle_ping,
  handle_configure,
  handle_popup_done
};

static void
handle_ivi_surface_configure(void *data, struct ivi_surface *ivi_surface,
    int32_t width, int32_t height)
{
}

static const struct ivi_surface_listener ivi_surface_listener = {
  handle_ivi_surface_configure,
};

static void
gst_wl_window_class_init (GstWlWindowClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  gobject_class->finalize = gst_wl_window_finalize;
}

static void
gst_wl_window_init (GstWlWindow * self)
{
}

static void
gst_wl_window_finalize (GObject * gobject)
{
  GstWlWindow *self = GST_WL_WINDOW (gobject);

  if (self->display->ivi_application) {
    ivi_surface_destroy(self->ivi_surface);
    ivi_application_destroy(self->display->ivi_application);
  }

  if (self->shell_surface) {
    wl_shell_surface_destroy (self->shell_surface);
  }

  if (self->video_viewport_wp)
    wp_viewport_destroy (self->video_viewport_wp);
  if (self->video_viewport)
    wl_viewport_destroy (self->video_viewport);

  wl_subsurface_destroy (self->video_subsurface);
  wl_surface_destroy (self->video_surface);

  if (self->area_subsurface) {
    wl_subsurface_destroy (self->area_subsurface);
  }

  if (self->area_viewport_wp)
    wp_viewport_destroy (self->area_viewport_wp);
  if (self->area_viewport)
    wl_viewport_destroy (self->area_viewport);

  wl_surface_destroy (self->area_surface);

  g_clear_object (&self->display);

  G_OBJECT_CLASS (gst_wl_window_parent_class)->finalize (gobject);
}

static GstWlWindow *
gst_wl_window_new_internal (GstWlDisplay * display)
{
  GstWlWindow *window;
  GstVideoInfo info;
  GstBuffer *buf;
  GstMapInfo mapinfo;
  struct wl_buffer *wlbuf;
  GstWlBuffer *gwlbuf;
  struct wl_region *region;

  window = g_object_new (GST_TYPE_WL_WINDOW, NULL);
  window->display = g_object_ref (display);

  window->area_surface = wl_compositor_create_surface (display->compositor);
  window->video_surface = wl_compositor_create_surface (display->compositor);

  wl_proxy_set_queue ((struct wl_proxy *) window->area_surface, display->queue);
  wl_proxy_set_queue ((struct wl_proxy *) window->video_surface,
      display->queue);

  /* embed video_surface in area_surface */
  window->video_subsurface =
      wl_subcompositor_get_subsurface (display->subcompositor,
      window->video_surface, window->area_surface);
  wl_subsurface_set_desync (window->video_subsurface);

  if (display->viewporter) {
    window->area_viewport_wp = wp_viewporter_get_viewport (display->viewporter,
        window->area_surface);
    window->video_viewport_wp = wp_viewporter_get_viewport (display->viewporter,
        window->video_surface);
  } else if (display->scaler) {
    window->area_viewport = wl_scaler_get_viewport (display->scaler,
        window->area_surface);
    window->video_viewport = wl_scaler_get_viewport (display->scaler,
        window->video_surface);
  }

  /* do not accept input */
  region = wl_compositor_create_region (display->compositor);
  wl_surface_set_input_region (window->area_surface, region);
  wl_region_destroy (region);

  region = wl_compositor_create_region (display->compositor);
  wl_surface_set_input_region (window->video_surface, region);
  wl_region_destroy (region);

  return window;
}

GstWlWindow *
gst_wl_window_new_toplevel (GstWlDisplay * display, const GstVideoInfo * info)
{
  GstWlWindow *window;

  window = gst_wl_window_new_internal (display);

  if (display->ivi_application) {
    /* set the initial size to be the same as the reported video size */
    window->render_rectangle.x = 0;
    window->render_rectangle.y = 0;
    window->render_rectangle.w =
        gst_util_uint64_scale_int_round (info->width, info->par_n, info->par_d);
    window->render_rectangle.h = info->height;

    uint32_t id_ivisurf = IVI_SURFACE_ID + (uint32_t)getpid();
    window->ivi_surface =
        ivi_application_surface_create(display->ivi_application,
                                       id_ivisurf, window->area_surface);

    if (window->ivi_surface) {
      ivi_surface_add_listener(window->ivi_surface,
                               &ivi_surface_listener, window);
    } else {
      GST_ERROR ("Unable to get ivi_surface");

      g_object_unref (window);
      return NULL;
    }
  }
  else {
    /* go toplevel */
    window->shell_surface = wl_shell_get_shell_surface (display->shell,
      window->area_surface);

    if (window->shell_surface) {
      wl_shell_surface_add_listener (window->shell_surface,
          &shell_surface_listener, window);
      wl_shell_surface_set_toplevel (window->shell_surface);
    } else {
      GST_ERROR ("Unable to get wl_shell_surface");

      g_object_unref (window);
      return NULL;
    }
  }
  return window;
}

GstWlWindow *
gst_wl_window_new_in_surface (GstWlDisplay * display,
    struct wl_surface * parent)
{
  GstWlWindow *window;
  window = gst_wl_window_new_internal (display);

  /* embed in parent */
  window->area_subsurface =
      wl_subcompositor_get_subsurface (display->subcompositor,
      window->area_surface, parent);
  wl_subsurface_set_desync (window->area_subsurface);

  return window;
}

GstWlDisplay *
gst_wl_window_get_display (GstWlWindow * window)
{
  g_return_val_if_fail (window != NULL, NULL);

  return g_object_ref (window->display);
}

struct wl_surface *
gst_wl_window_get_wl_surface (GstWlWindow * window)
{
  g_return_val_if_fail (window != NULL, NULL);

  return window->video_surface;
}

gboolean
gst_wl_window_is_toplevel (GstWlWindow * window)
{
  g_return_val_if_fail (window != NULL, FALSE);

  return (window->shell_surface != NULL);
}

static void
gst_wl_window_resize_video_surface (GstWlWindow * window, gboolean commit)
{
  GstVideoRectangle src = { 0, };
  GstVideoRectangle dst = { 0, };
  GstVideoRectangle res;
  struct wl_region *region;

  /* center the video_subsurface inside area_subsurface */
  src.w = window->video_width;
  src.h = window->video_height;
  dst.w = window->render_rectangle.w;
  dst.h = window->render_rectangle.h;

  if (window->video_viewport_wp) {
    gst_video_sink_center_rect (src, dst, &res, TRUE);

    if (IS_WLWPVIEWPORT_SET_SOURCE_PAR_VALID(window->p_wlwpvp_pars)) {
      GST_INFO ("Calling wp_viewport_set_source for video %p, %d, %d, %d, %d", window->video_viewport_wp, window->p_wlwpvp_pars->src_x, window->p_wlwpvp_pars->src_y, window->p_wlwpvp_pars->src_w, window->p_wlwpvp_pars->src_h);
      wp_viewport_set_source (window->video_viewport_wp, wl_fixed_from_int(window->p_wlwpvp_pars->src_x), wl_fixed_from_int(window->p_wlwpvp_pars->src_y), wl_fixed_from_int(window->p_wlwpvp_pars->src_w), wl_fixed_from_int(window->p_wlwpvp_pars->src_h));
    }

    if (IS_WLWPVIEWPORT_SET_DESTINATION_PAR_VALID(window->p_wlwpvp_pars)) {
      GST_INFO ("Calling wp_viewport_set_destination for video %p, %d, %d", window->video_viewport_wp, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
      wp_viewport_set_destination (window->video_viewport_wp, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
    }else
      wp_viewport_set_destination (window->video_viewport_wp, res.w, res.h);
  } else if (window->video_viewport) {
    gst_video_sink_center_rect (src, dst, &res, TRUE);

    if (IS_WLWPVIEWPORT_SET_SOURCE_PAR_VALID(window->p_wlwpvp_pars)) {
      GST_INFO ("Calling wl_viewport_set_source for video %p, %d, %d, %d, %d", window->video_viewport, window->p_wlwpvp_pars->src_x, window->p_wlwpvp_pars->src_y, window->p_wlwpvp_pars->src_w, window->p_wlwpvp_pars->src_h);
      wl_viewport_set_source (window->video_viewport, wl_fixed_from_int(window->p_wlwpvp_pars->src_x), wl_fixed_from_int(window->p_wlwpvp_pars->src_y), wl_fixed_from_int(window->p_wlwpvp_pars->src_w), wl_fixed_from_int(window->p_wlwpvp_pars->src_h));
    }

    if (IS_WLWPVIEWPORT_SET_DESTINATION_PAR_VALID(window->p_wlwpvp_pars)) {
      GST_INFO ("Calling wl_viewport_set_destination for video %p, %d, %d", window->video_viewport, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
      wl_viewport_set_destination (window->video_viewport, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
    }else
      wl_viewport_set_destination (window->video_viewport, res.w, res.h);
  } else {
    gst_video_sink_center_rect (src, dst, &res, FALSE);
  }

  wl_subsurface_set_position (window->video_subsurface, res.x, res.y);

  region = wl_compositor_create_region (window->display->compositor);
  wl_region_add (region, 0, 0, res.w, res.h);
  wl_surface_set_opaque_region (window->video_surface, region);
  wl_region_destroy (region);

  if (commit) {
    if (IS_WLWPVIEWPORT_SET_DESTINATION_PAR_VALID(window->p_wlwpvp_pars)) {
      GST_INFO ("Calling wl_surface_damage for dst scaled video surface %p %d %d", window->video_surface, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
      wl_surface_damage (window->video_surface, 0, 0, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
    }else{
      GST_INFO ("Calling wl_surface_damage for video surface %p %d %d", window->video_surface, res.w, res.h);
      wl_surface_damage (window->video_surface, 0, 0, res.w, res.h);
    }
    wl_surface_commit (window->video_surface);
  }

  if (gst_wl_window_is_toplevel (window)) {
    region = wl_compositor_create_region (window->display->compositor);
    wl_region_add (region, 0, 0, window->render_rectangle.w,
        window->render_rectangle.h);
    wl_surface_set_input_region (window->area_surface, region);
    wl_region_destroy (region);
  }

  /* this is saved for use in wl_surface_damage */
  if (IS_WLWPVIEWPORT_SET_DESTINATION_PAR_VALID(window->p_wlwpvp_pars)) {
    window->surface_width = window->p_wlwpvp_pars->dst_w;
    window->surface_height = window->p_wlwpvp_pars->dst_h;
  }else{
    window->surface_width = res.w;
    window->surface_height = res.h;
  }
}

void
gst_wl_window_render (GstWlWindow * window, GstWlBuffer * buffer,
    const GstVideoInfo * info)
{
  if (G_UNLIKELY (info)) {
    window->video_width =
        gst_util_uint64_scale_int_round (info->width, info->par_n, info->par_d);
    window->video_height = info->height;

    wl_subsurface_set_sync (window->video_subsurface);
    gst_wl_window_resize_video_surface (window, FALSE);
  }

  if (G_LIKELY (buffer))
    gst_wl_buffer_attach (buffer, window->video_surface);
  else
    wl_surface_attach (window->video_surface, NULL, 0, 0);
  wl_surface_damage (window->video_surface, 0, 0, window->surface_width,
      window->surface_height);
  wl_surface_commit (window->video_surface);

  if (G_UNLIKELY (info)) {
    /* commit also the parent (area_surface) in order to change
     * the position of the video_subsurface */
    wl_surface_damage (window->area_surface, 0, 0, window->area_surface_width,
        window->area_surface_height);
    wl_surface_commit (window->area_surface);
    wl_subsurface_set_desync (window->video_subsurface);
  }

  wl_display_flush (window->display->display);
}

/* Update the buffer used to draw black borders. When we have viewporter
 * or scaler support, this is a scaled up 1x1 image, and without we need
 * an black image the size of the rendering areay. */
static void
gst_wl_window_update_borders (GstWlWindow * window)
{
  GstVideoFormat format;
  GstVideoInfo info;
  gint width, height;
  GstBuffer *buf;
  struct wl_buffer *wlbuf;
  GstWlBuffer *gwlbuf;
  GstAllocator *alloc;

  if (window->no_border_update)
    return;

  if (window->display->viewporter || window->display->scaler) {
    width = height = 1;
    window->no_border_update = TRUE;
  } else {
    width = window->render_rectangle.w;
    height = window->render_rectangle.h;
  }

  /* we want WL_SHM_FORMAT_XRGB8888 */
#if G_BYTE_ORDER == G_BIG_ENDIAN
  format = GST_VIDEO_FORMAT_xRGB;
#else
  format = GST_VIDEO_FORMAT_BGRx;
#endif

  /* draw the area_subsurface */
  gst_video_info_set_format (&info, format, width, height);

  alloc = gst_wl_shm_allocator_get ();

  buf = gst_buffer_new_allocate (alloc, info.size, NULL);
  gst_buffer_memset (buf, 0, 0, info.size);
  wlbuf =
    gst_wl_shm_memory_construct_wl_buffer (gst_buffer_peek_memory (buf, 0),
        window->display, &info);
  gwlbuf = gst_buffer_add_wl_buffer (buf, wlbuf, window->display);
  gst_wl_buffer_attach (gwlbuf, window->area_surface);

  /* at this point, the GstWlBuffer keeps the buffer
   * alive and will free it on wl_buffer::release */
  gst_buffer_unref (buf);
  g_object_unref (alloc);
}

void
gst_wl_window_set_render_rectangle (GstWlWindow * window, gint x, gint y,
    gint w, gint h)
{
  g_return_if_fail (window != NULL);

  window->render_rectangle.x = x;
  window->render_rectangle.y = y;
  window->render_rectangle.w = w;
  window->render_rectangle.h = h;



  /* position the area inside the parent - needs a parent commit to apply */
  if (window->area_subsurface)
    wl_subsurface_set_position (window->area_subsurface, x, y);

  /* change the size of the area */
  if (window->area_viewport_wp) {
    if (IS_WLWPVIEWPORT_SET_DESTINATION_PAR_VALID(window->p_wlwpvp_pars)) {
      GST_INFO ("Calling wp_viewport_set_destination for area %p, %d, %d", window->area_viewport_wp, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
      wp_viewport_set_destination (window->area_viewport_wp, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
    }else
      wp_viewport_set_destination (window->area_viewport_wp, w, h);
  } else if (window->area_viewport) {
    if (IS_WLWPVIEWPORT_SET_DESTINATION_PAR_VALID(window->p_wlwpvp_pars)) {
      GST_INFO ("Calling wl_viewport_set_destination for area %p, %d, %d", window->area_viewport, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
      wl_viewport_set_destination (window->area_viewport, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
    }else
      wl_viewport_set_destination (window->area_viewport, w, h);
  }

  gst_wl_window_update_borders (window);

  if (window->video_width != 0) {
    wl_subsurface_set_sync (window->video_subsurface);
    gst_wl_window_resize_video_surface (window, TRUE);
  }

  if (IS_WLWPVIEWPORT_SET_DESTINATION_PAR_VALID(window->p_wlwpvp_pars)) {
    GST_INFO ("Calling wl_surface_damage for dst scaled area surface %p, %d, %d", window->area_surface, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
    wl_surface_damage (window->area_surface, 0, 0, window->p_wlwpvp_pars->dst_w, window->p_wlwpvp_pars->dst_h);
    window->area_surface_width = window->p_wlwpvp_pars->dst_w;
    window->area_surface_height = window->p_wlwpvp_pars->dst_h;
  }else{
    GST_INFO ("Calling wl_surface_damage for area surface %p, %d, %d", window->area_surface, w, h);
    wl_surface_damage (window->area_surface, 0, 0, w, h);
    window->area_surface_width = w;
    window->area_surface_height = h;
  }
  wl_surface_commit (window->area_surface);

  if (window->video_width != 0)
    wl_subsurface_set_desync (window->video_subsurface);
}
