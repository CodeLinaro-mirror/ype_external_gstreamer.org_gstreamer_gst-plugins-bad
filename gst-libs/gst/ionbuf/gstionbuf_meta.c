/*
 * Copyright (c) 2016-2017, 2019, The Linux Foundation. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above
 *       copyright notice, this list of conditions and the following
 *       disclaimer in the documentation and/or other materials provided
 *       with the distribution.
 *     * Neither the name of The Linux Foundation nor the names of its
 *       contributors may be used to endorse or promote products derived
 *       from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
 * OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 * (IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 */

#include "gstionbuf_meta.h"

GType
gst_ionBufFd_meta_api_get_type (void)
{
  static volatile GType type;
  static const gchar *tags[] = { GST_META_TAG_VIDEO_STR,
      GST_META_TAG_MEMORY_STR, NULL };
  if (g_once_init_enter (&type)) {
    GType _type = gst_meta_api_type_register ("ION_BUF_FD_META_API", tags);
    g_once_init_leave (&type, _type);
  }
  return type;
}

/* initialize HEAD of list of GstMeta items */
static gboolean
ionBufFd_meta_init (GstMeta * meta, gpointer params, GstBuffer * buffer)
{
  GstIonBufFdMeta *newmeta = (GstIonBufFdMeta *) meta;
  newmeta->fd = 0;              /* dangerous: stdin */
  newmeta->offset = 0;
  newmeta->size = 0;
  newmeta->ubwc = 0;

#ifdef USE_GBM
  newmeta->meta_fd = 0;
  newmeta->width = 0;
  newmeta->height = 0;
  newmeta->format=0;
#endif

  return TRUE;
}

static void
ionBufFd_meta_free (GstMeta * meta, GstBuffer * buffer)
{
  return;
}

static gboolean
ionBufFd_meta_transform (GstBuffer * transbuf, GstMeta * meta,
    GstBuffer * buffer, GQuark type, gpointer data)
{
  GstIonBufFdMeta *newmeta = (GstIonBufFdMeta *) meta;
  gst_buffer_add_ionbuf_meta (transbuf, newmeta->fd, newmeta->offset,
#ifdef USE_GBM
                newmeta->size, newmeta->ubwc, newmeta->meta_fd, newmeta->width, newmeta->height, newmeta->format);
#else
                newmeta->size, newmeta->ubwc);
#endif
  return TRUE;
}

const GstMetaInfo *
gst_ionBufFd_meta_get_info (void)
{
  static const GstMetaInfo *meta_info = NULL;

  if (g_once_init_enter (&meta_info)) {
    const GstMetaInfo *mi =
        gst_meta_register (ION_BUF_FD_META_API_TYPE, "ionBufFdMeta",
        sizeof (GstIonBufFdMeta), ionBufFd_meta_init, ionBufFd_meta_free,
        ionBufFd_meta_transform);
    g_once_init_leave (&meta_info, mi);
  }
  return meta_info;
}

/******************************************************************************
 * gst_buffer_add_ionbuf_meta:
 * Updating the MSM8996 IONBuferFd "fd" type to "int" as per the changes made
 * in the msm-omx video decoder.
 ******************************************************************************/
GstIonBufFdMeta *
gst_buffer_add_ionbuf_meta (GstBuffer * buffer, int fd,
#ifdef USE_GBM
                  unsigned int offset, unsigned int size, gboolean ubwc, int meta_fd, unsigned int width, unsigned int height, unsigned int format)
#else
                  unsigned int offset, unsigned int size, gboolean ubwc)
#endif
{
  GstIonBufFdMeta *meta;

  g_return_val_if_fail (GST_IS_BUFFER (buffer), NULL);

  meta =
      (GstIonBufFdMeta *) gst_buffer_add_meta (buffer, ION_BUF_FD_META_INFO,
      NULL);
  meta->fd = fd;
  meta->offset = offset;
  meta->size = size;

  meta->ubwc = ubwc;

#ifdef USE_GBM
  meta->meta_fd = meta_fd;
  meta->width = width;
  meta->height = height;
  meta->format = format;
  //added

  GST_DEBUG("Adding ionBufFd metadata fd %d, offset %u, size %u, ubwc %d, meta_fd %d, width %u, height %u, format %d", fd, offset,
       size, ubwc, meta_fd, width, height, format);
#else
  GST_DEBUG("Adding ionBufFd metadata fd %d, offset %u, size %u, ubwc %d", fd, offset,
          size, ubwc);
#endif

  return meta;
}
