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

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <gst/gst.h>

#include "gstd_state.h"

enum
{
  PROP_0,
  PROP_REFCOUNT,
  N_PROPERTIES
};

struct _GstdState
{
  GstdObject parent;

  GstState state;
  GstElement *target;

  /**
   * Reference count of pipeline play. It is incremented with pipeline_play_ref
   * and decremented with pipeline_stop_ref. When it reaches 0 the pipeline
   * is stopped.
   */
  guint refcount;

  /* Set once the pipeline has been stopped for good; no state change is
   * accepted after it. Read and written under the target's state lock. */
  gboolean closed;
};

struct _GstdStateClass
{
  GstdObjectClass parent_class;
};

#define GSTD_TYPE_STATE_ENUM (gstd_state_enum_get_type ())
static GType
gstd_state_enum_get_type (void)
{
  static GType state_enum_type = 0;
  static const GEnumValue state_types[] = {
    {GST_STATE_NULL, "NULL", "null"},
    {GST_STATE_READY, "READY", "ready"},
    {GST_STATE_PAUSED, "PAUSED", "paused"},
    {GST_STATE_PLAYING, "PLAYING", "playing"},
    {0, NULL, NULL}
  };

  if (!state_enum_type) {
    state_enum_type = g_enum_register_static ("GstdStateEnum", state_types);
  }
  return state_enum_type;
}

/* Gstd State debugging category */
GST_DEBUG_CATEGORY_STATIC (gstd_state_debug);
#define GST_CAT_DEFAULT gstd_state_debug

#define GSTD_DEBUG_DEFAULT_LEVEL GST_LEVEL_INFO

/**
 * GstdState:
 * A wrapper for the conventional state
 */

G_DEFINE_TYPE (GstdState, gstd_state, GSTD_TYPE_OBJECT);

/* VTable */
static GstdReturnCode
gstd_state_to_string (GstdObject * obj, gchar ** outstring);
static GstdReturnCode
gstd_state_update (GstdObject * object, const gchar * sstate);
static GstdReturnCode
gstd_state_change (GstdState * self, GstState state, gboolean close,
    gboolean force);
static void gstd_state_dispose (GObject * obj);
static void gstd_state_get_property (GObject *, guint, GValue *, GParamSpec *);
static GstState gstd_state_read (GstdState * state);

static void
gstd_state_class_init (GstdStateClass * klass)
{
  GObjectClass *oclass = G_OBJECT_CLASS (klass);
  GstdObjectClass *gstdc = GSTD_OBJECT_CLASS (klass);
  guint debug_color;

  oclass->dispose = gstd_state_dispose;
  oclass->get_property = gstd_state_get_property;

  gstdc->to_string = GST_DEBUG_FUNCPTR (gstd_state_to_string);
  gstdc->update = GST_DEBUG_FUNCPTR (gstd_state_update);

  /* Initialize debug category with nice colors */
  debug_color = GST_DEBUG_FG_BLACK | GST_DEBUG_BOLD | GST_DEBUG_BG_WHITE;
  GST_DEBUG_CATEGORY_INIT (gstd_state_debug, "gstdstate", debug_color,
      "Gstd State category");

  g_object_class_install_property (oclass, PROP_REFCOUNT,
      g_param_spec_int ("refcount", "Reference Count",
          "Reference count of pipeline play", 0, G_MAXINT, 0,
          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));
}

static void
gstd_state_get_property (GObject * object,
    guint property_id, GValue * value, GParamSpec * pspec)
{
  GstdState *self = GSTD_STATE (object);

  switch (property_id) {
    case PROP_REFCOUNT:
      GST_OBJECT_LOCK (self);
      GST_DEBUG_OBJECT (self, "Returning refcount %u", self->refcount);
      g_value_set_int (value, self->refcount);
      GST_OBJECT_UNLOCK (self);
      break;

    default:
      /* We don't have any other property... */
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, property_id, pspec);
      break;
  }
}

static void
gstd_state_init (GstdState * self)
{
  GST_INFO_OBJECT (self, "Initializing state");
  self->state = GST_STATE_NULL;
  self->target = NULL;
  self->refcount = 0;
  self->closed = FALSE;
}

static GstdReturnCode
gstd_state_to_string (GstdObject * obj, gchar ** outstring)
{
  GstdState *self;
  GValue value = G_VALUE_INIT;
  gchar *svalue;
  const gchar *typename;
  GstdIFormatter *formatter = g_object_new (obj->formatter_factory, NULL);

  g_return_val_if_fail (GSTD_IS_OBJECT (obj), GSTD_NULL_ARGUMENT);
  g_return_val_if_fail (outstring, GSTD_NULL_ARGUMENT);

  self = GSTD_STATE (obj);

  /* Describe each parameter using a structure */
  gstd_iformatter_begin_object (formatter);

  gstd_iformatter_set_member_name (formatter, "name");
  gstd_iformatter_set_string_value (formatter, GSTD_OBJECT_NAME (self));

  gstd_iformatter_set_member_name (formatter, "value");

  /* The state of the pipeline might have changed autonomously,
     refresh the value */
  self->state = gstd_state_read (self);

  g_value_init (&value, GSTD_TYPE_STATE_ENUM);
  g_value_set_enum (&value, self->state);
  svalue = gst_value_serialize (&value);
  gstd_iformatter_set_string_value (formatter, svalue);

  g_free (svalue);
  g_value_unset (&value);

  gstd_iformatter_set_member_name (formatter, "param");
  /* Describe the parameter specs using a structure */
  gstd_iformatter_begin_object (formatter);

  gstd_iformatter_set_member_name (formatter, "description");
  gstd_iformatter_set_string_value (formatter, "The state of the pipeline");

  typename = g_type_name (GSTD_TYPE_STATE_ENUM);
  gstd_iformatter_set_member_name (formatter, "type");
  gstd_iformatter_set_string_value (formatter, typename);

  g_value_init (&value, GSTD_TYPE_PARAM_FLAGS);
  g_value_set_flags (&value, G_PARAM_READWRITE);
  svalue = g_strdup_value_contents (&value);
  g_value_unset (&value);

  gstd_iformatter_set_member_name (formatter, "access");
  gstd_iformatter_set_string_value (formatter, svalue);

  g_free (svalue);

  /* Close parameter specs structure */
  gstd_iformatter_end_object (formatter);

  /* Close parameter structure */
  gstd_iformatter_end_object (formatter);

  gstd_iformatter_generate (formatter, outstring);

  /* Free formatter */
  g_object_unref (formatter);
  return GSTD_EOK;
}

static GstdReturnCode
gstd_state_update (GstdObject * object, const gchar * sstate)
{
  GstdState *self;
  GValue value = G_VALUE_INIT;
  GstState state;

  g_return_val_if_fail (object, GSTD_NULL_ARGUMENT);
  g_return_val_if_fail (sstate, GSTD_NULL_ARGUMENT);

  self = GSTD_STATE (object);

  g_value_init (&value, GSTD_TYPE_STATE_ENUM);
  if (!gst_value_deserialize (&value, sstate)) {
    GST_ERROR_OBJECT (self, "Unable to interpret \"%s\" as a state", sstate);
    g_value_unset (&value);
    return GSTD_BAD_VALUE;
  }

  state = g_value_get_enum (&value);
  g_value_unset (&value);

  return gstd_state_change (self, state, FALSE, FALSE);
}

GstdReturnCode
gstd_state_close (GstdState * self, gboolean force)
{
  g_return_val_if_fail (GSTD_IS_STATE (self), GSTD_NULL_ARGUMENT);

  return gstd_state_change (self, GST_STATE_NULL, TRUE, force);
}

/*
 * Changes the state of the target. With @close, a change that succeeds
 * is the last one: every later change is refused. With @force as well,
 * so is one that fails.
 *
 * A request can hold this node without holding the pipeline, and a
 * state change waits its turn on the target's state lock. Without the
 * closed flag, a change that was waiting while the pipeline was stopped
 * and deleted would then start a pipeline nothing lists any more. The
 * flag is read and written under that same lock, so a change either
 * runs before the final stop or is refused after it.
 */
static GstdReturnCode
gstd_state_change (GstdState * self, GstState state, gboolean close,
    gboolean force)
{
  GstStateChangeReturn gstret;

  GST_INFO_OBJECT (self, "Setting pipeline state to %s",
      gst_element_state_get_name (state));

  if (!self->target) {
    GST_ERROR_OBJECT (self, "Target pipeline is NULL, cannot change state");
    return GSTD_NULL_ARGUMENT;
  }

  /* Recursive: gst_element_set_state() takes it again */
  GST_STATE_LOCK (self->target);

  if (self->closed) {
    GST_STATE_UNLOCK (self->target);
    /* Closing twice is the delete followed by the pipeline's disposal */
    if (close)
      return GSTD_EOK;
    /* An ordinary outcome of a state change racing a delete */
    GST_WARNING_OBJECT (self, "The pipeline has been deleted, not setting "
        "it to %s", gst_element_state_get_name (state));
    return GSTD_NO_RESOURCE;
  }

  gstret = gst_element_set_state (self->target, state);

  if (GST_STATE_CHANGE_ASYNC == gstret) {
    GST_INFO_OBJECT (self, "State change to %s is async (will complete later)",
        gst_element_state_get_name (state));
    /* Async is OK - state change is in progress */
  }

  if (GST_STATE_CHANGE_FAILURE == gstret) {
    GstBus *bus;
    GstMessage *msg;

    GST_ERROR_OBJECT (self, "Failed to change the state of the pipeline");

    bus = gst_element_get_bus (self->target);
    if (bus) {
      msg = gst_bus_pop_filtered (bus, GST_MESSAGE_ERROR);
      if (msg) {
        GError *err = NULL;
        gchar *debug = NULL;
        gst_message_parse_error (msg, &err, &debug);
        if (err) {
          g_printerr ("gstd: State change failed: %s\n", err->message);
          GST_ERROR_OBJECT (self, "State change failed: %s (debug: %s)",
              err->message, debug ? debug : "none");
          g_error_free (err);
        } else {
          g_printerr ("gstd: State change failed (failed to parse error)\n");
        }
        g_free (debug);
        gst_message_unref (msg);
      } else {
        g_printerr ("gstd: State change failed (no error on bus)\n");
      }
      gst_object_unref (bus);
    } else {
      g_printerr ("gstd: State change failed (no bus available)\n");
    }

    if (close && force)
      self->closed = TRUE;
    GST_STATE_UNLOCK (self->target);
    return GSTD_STATE_ERROR;
  }

  self->state = state;
  if (close)
    self->closed = TRUE;
  GST_STATE_UNLOCK (self->target);

  return GSTD_EOK;
}

GstdState *
gstd_state_new (GstElement * target)
{
  GstdState *self;

  g_return_val_if_fail (target, NULL);

  self = g_object_new (GSTD_TYPE_STATE, "name", "state", NULL);
  self->target = gst_object_ref (target);

  return self;
}

static void
gstd_state_dispose (GObject * object)
{
  GstdState *self;

  self = GSTD_STATE (object);

  if (self->target) {
    gst_object_unref (self->target);
    self->target = NULL;
  }

  G_OBJECT_CLASS (gstd_state_parent_class)->dispose (object);
}

/* Timeout for state queries - 100ms is reasonable for status polling */
#define GSTD_STATE_QUERY_TIMEOUT (100 * GST_MSECOND)

static GstState
gstd_state_read (GstdState * self)
{
  GstState current;
  GstState pending;
  GstStateChangeReturn ret;

  g_return_val_if_fail (self, GST_STATE_NULL);
  g_return_val_if_fail (self->target, GST_STATE_NULL);

  ret = gst_element_get_state (self->target, &current, &pending,
      GSTD_STATE_QUERY_TIMEOUT);

  if (ret == GST_STATE_CHANGE_ASYNC) {
    GST_DEBUG_OBJECT (self, "State change still pending, current=%s pending=%s",
        gst_element_state_get_name (current),
        gst_element_state_get_name (pending));
  } else if (ret == GST_STATE_CHANGE_FAILURE) {
    GST_WARNING_OBJECT (self, "Failed to get pipeline state");
  }

  return current;
}

GstdReturnCode
gstd_state_increment_refcount (GstdState * self)
{
  g_return_val_if_fail (self, GSTD_NULL_ARGUMENT);
  GST_OBJECT_LOCK (self);
  self->refcount++;
  GST_OBJECT_UNLOCK (self);
  return GSTD_EOK;
}

GstdReturnCode
gstd_state_decrement_refcount (GstdState * self)
{
  g_return_val_if_fail (self, GSTD_NULL_ARGUMENT);
  GST_OBJECT_LOCK (self);
  if (0 < self->refcount) {
    self->refcount--;
  }
  GST_OBJECT_UNLOCK (self);
  return GSTD_EOK;
}
