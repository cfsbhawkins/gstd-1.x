/*
 * This file is part of GStreamer Daemon
 * Copyright 2015-2022 Ridgerun, LLC (http://www.ridgerun.com)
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
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin St, Fifth Floor,
 * Boston, MA 02110-1301, USA.
 */

#ifndef __GSTD_STATE_H__
#define __GSTD_STATE_H__

#include "gstd_object.h"

G_BEGIN_DECLS
/*
 * Type declaration.
 */
#define GSTD_TYPE_STATE \
  (gstd_state_get_type())
#define GSTD_STATE(obj) \
  (G_TYPE_CHECK_INSTANCE_CAST((obj),GSTD_TYPE_STATE,GstdState))
#define GSTD_STATE_CLASS(klass) \
  (G_TYPE_CHECK_CLASS_CAST((klass),GSTD_TYPE_STATE,GstdStateClass))
#define GSTD_IS_STATE(obj) \
  (G_TYPE_CHECK_INSTANCE_TYPE((obj),GSTD_TYPE_STATE))
#define GSTD_IS_STATE_CLASS(klass) \
  (G_TYPE_CHECK_CLASS_TYPE((klass),GSTD_TYPE_STATE))
#define GSTD_STATE_GET_CLASS(obj) \
  (G_TYPE_INSTANCE_GET_CLASS ((obj), GSTD_TYPE_STATE, GstdStateClass))
typedef struct _GstdState GstdState;
typedef struct _GstdStateClass GstdStateClass;

GType gstd_state_get_type (void);

GstdState *gstd_state_new (GstElement * target);

/**
 * Increment the play refcount stored in the state
 *
 * \param self GstdState object
 *
 * \return GstdReturnCode
 **/
GstdReturnCode gstd_state_increment_refcount (GstdState * self);

/**
 * Decrement the play refcount stored in the state
 *
 * \param self GstdState object
 *
 * \return GstdReturnCode
 **/
GstdReturnCode gstd_state_decrement_refcount (GstdState * self);

/**
 * Stop the pipeline for good: set it to NULL and refuse every state
 * change after that. A change that was waiting for the pipeline's state
 * lock while it was closed is refused with GSTD_NO_RESOURCE instead of
 * starting a pipeline that has been deleted. Closing a closed state does
 * nothing.
 *
 * \param self GstdState object
 * \param force What to do if the stop fails. FALSE leaves the state
 * open, for a pipeline that then stays where it is. TRUE closes it
 * regardless, for a pipeline that is going away either way.
 *
 * \return GstdReturnCode
 **/
GstdReturnCode gstd_state_close (GstdState * self, gboolean force);

G_END_DECLS
#endif // __GSTD_STATE_H__
