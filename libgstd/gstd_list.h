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

#ifndef __GSTD_LIST_H__
#define __GSTD_LIST_H__

#include <glib-object.h>

#include "gstd_object.h"

G_BEGIN_DECLS
/*
 * Type declaration.
 */
#define GSTD_TYPE_LIST \
  (gstd_list_get_type())
#define GSTD_LIST(obj) \
  (G_TYPE_CHECK_INSTANCE_CAST((obj),GSTD_TYPE_LIST,GstdList))
#define GSTD_LIST_CLASS(klass) \
  (G_TYPE_CHECK_CLASS_CAST((klass),GSTD_TYPE_LIST,GstdListClass))
#define GSTD_IS_LIST(obj) \
  (G_TYPE_CHECK_INSTANCE_TYPE((obj),GSTD_TYPE_LIST))
#define GSTD_IS_LIST_CLASS(klass) \
  (G_TYPE_CHECK_CLASS_TYPE((klass),GSTD_TYPE_LIST))
#define GSTD_LIST_GET_CLASS(obj) \
  (G_TYPE_INSTANCE_GET_CLASS ((obj), GSTD_TYPE_LIST, GstdListClass))
typedef struct _GstdList GstdList;
typedef struct _GstdListClass GstdListClass;

/**
 * GstdList:
 * A wrapper for the conventional list
 */
struct _GstdList
{
  GstdObject parent;

  guint count;

  /* Maximum number of children allowed in the list, 0 means unlimited.
   * Read and written under the object lock. */
  guint max_children;

  GType node_type;

  GParamFlags flags;

  GList *list;

  /* Slots held by creates whose resource is still being constructed.
   * count + reserved never exceeds max_children, so concurrent creates
   * cannot all pay the construction cost before being rejected. Read and
   * written under the object lock. */
  guint reserved;

  /* Children a delete is stopping. A delete runs its deleter without the
   * object lock, with the child still listed, so a second delete of the
   * same child waits on delete_done for the first to finish. Read and
   * written under the object lock. */
  GList *deleting;
  GCond delete_done;
};

struct _GstdListClass
{
  GstdObjectClass parent_class;
};

GType gstd_list_get_type (void);

GstdObject *gstd_list_find_child (GstdList * self, const gchar * name);

/**
 * gstd_list_create_with_property:
 * @self: the list to create the resource in
 * @name: the resource name
 * @description: the resource description, may be NULL
 * @property: the name of a writable string property of the new resource
 * @value: the value to store in @property
 *
 * Creates a resource like a `create` command would, but stores @value in
 * @property on the new object before it is published in the list, so no
 * reader of the list ever sees the resource without it. The value is set
 * directly, never through the text command language, so it is kept
 * verbatim. A resource type without such a property fails with
 * GSTD_NO_RESOURCE and nothing is created.
 *
 * Returns: GSTD_EOK on success, or the failure
 */
GstdReturnCode gstd_list_create_with_property (GstdList * self,
    const gchar * name, const gchar * description, const gchar * property,
    const gchar * value);
gboolean gstd_list_append_child (GstdList *, GstdObject * child);

G_END_DECLS
#endif // __GSTD_LIST_H__
