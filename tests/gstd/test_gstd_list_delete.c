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
/*
 * Tests for deleting a child of a GstdList while the delete is slow.
 * Deleting a pipeline stops it, and a stop takes as long as the slowest
 * element's state change; the list must stay usable for that long.
 */

#ifdef HAVE_CONFIG_H
#  include "config.h"
#endif

#include <gst/check/gstcheck.h>

#include "gstd_ideleter.h"
#include "gstd_list.h"
#include "gstd_pipeline.h"
#include "gstd_session.h"

/* Long enough for a thread that is not blocked to have finished. A
 * thread that is slower than this to start can only make a check that
 * expects it to be blocked pass too easily, never fail. */
#define TEST_SETTLE_US (200 * 1000)

/* Children with this name are held in the deleter until the gate opens */
#define SLOW_CHILD "slow"

/*
 * A deleter that stands in for the pipeline deleter. Like it, a
 * successful delete releases the reference the list held. A delete of
 * SLOW_CHILD blocks until the gate is opened, and every delete records
 * whether the list was locked around it.
 */
typedef struct _TestGatedDeleter
{
  GObject parent;
} TestGatedDeleter;

typedef struct _TestGatedDeleterClass
{
  GObjectClass parent_class;
} TestGatedDeleterClass;

static GType test_gated_deleter_get_type (void);
static void test_gated_deleter_iface_init (GstdIDeleterInterface * iface);

G_DEFINE_TYPE_WITH_CODE (TestGatedDeleter, test_gated_deleter,
    G_TYPE_OBJECT, G_IMPLEMENT_INTERFACE (GSTD_TYPE_IDELETER,
        test_gated_deleter_iface_init));

static GMutex gate_mutex;
static GCond gate_cond;
static gboolean gate_open;
/* Deletes of SLOW_CHILD that have reached the gate */
static guint slow_entered;
/* Every call to the deleter */
static guint deleter_calls;
/* The first this many deletes of SLOW_CHILD fail */
static guint slow_failures;
static gboolean locked_in_deleter;
static GstdList *watched_list;

/* TRUE if some thread, this one included, holds the list's lock */
static gboolean
list_is_locked (GstdList * list)
{
  if (!g_mutex_trylock (GST_OBJECT_GET_LOCK (list)))
    return TRUE;

  g_mutex_unlock (GST_OBJECT_GET_LOCK (list));
  return FALSE;
}

static GstdReturnCode
test_gated_deleter_delete (GstdIDeleter * iface, GstdObject * object)
{
  gboolean fail = FALSE;

  g_mutex_lock (&gate_mutex);
  deleter_calls++;
  if (list_is_locked (watched_list))
    locked_in_deleter = TRUE;

  if (g_strcmp0 (GSTD_OBJECT_NAME (object), SLOW_CHILD) == 0) {
    slow_entered++;
    g_cond_broadcast (&gate_cond);
    while (!gate_open)
      g_cond_wait (&gate_cond, &gate_mutex);

    if (slow_failures > 0) {
      slow_failures--;
      fail = TRUE;
    }
  }
  g_mutex_unlock (&gate_mutex);

  if (fail)
    return GSTD_STATE_ERROR;

  g_object_unref (object);
  return GSTD_EOK;
}

static void
test_gated_deleter_iface_init (GstdIDeleterInterface * iface)
{
  iface->delete = test_gated_deleter_delete;
}

static void
test_gated_deleter_class_init (TestGatedDeleterClass * klass)
{
}

static void
test_gated_deleter_init (TestGatedDeleter * self)
{
}

static void
add_child (GstdList * list, const gchar * name)
{
  GstdObject *child = g_object_new (GSTD_TYPE_OBJECT, "name", name, NULL);

  /* The list takes the reference */
  fail_unless (gstd_list_append_child (list, child));
}

static gboolean
has_child (GstdList * list, const gchar * name)
{
  GstdObject *child = gstd_list_find_child (list, name);

  if (!child)
    return FALSE;

  g_object_unref (child);
  return TRUE;
}

static guint
child_count (GstdList * list)
{
  guint count;

  g_object_get (list, "count", &count, NULL);
  return count;
}

/* A list holding SLOW_CHILD and "other", with the gate closed */
static GstdList *
new_gated_list (void)
{
  GstdList *list = g_object_new (GSTD_TYPE_LIST, "name", "gated",
      "node-type", GSTD_TYPE_OBJECT, NULL);

  gstd_object_set_deleter (GSTD_OBJECT (list),
      GSTD_IDELETER (g_object_new (test_gated_deleter_get_type (), NULL)));

  g_mutex_lock (&gate_mutex);
  gate_open = FALSE;
  slow_entered = 0;
  deleter_calls = 0;
  slow_failures = 0;
  locked_in_deleter = FALSE;
  watched_list = list;
  g_mutex_unlock (&gate_mutex);

  add_child (list, SLOW_CHILD);
  add_child (list, "other");

  return list;
}

static void
wait_for_slow_entered (guint count)
{
  g_mutex_lock (&gate_mutex);
  while (slow_entered < count)
    g_cond_wait (&gate_cond, &gate_mutex);
  g_mutex_unlock (&gate_mutex);
}

static void
open_gate (void)
{
  g_mutex_lock (&gate_mutex);
  gate_open = TRUE;
  g_cond_broadcast (&gate_cond);
  g_mutex_unlock (&gate_mutex);
}

static guint
get_deleter_calls (void)
{
  guint calls;

  g_mutex_lock (&gate_mutex);
  calls = deleter_calls;
  g_mutex_unlock (&gate_mutex);

  return calls;
}

typedef struct
{
  GstdList *list;
  const gchar *name;
  GstdReturnCode ret;
  gint done;
} DeleteJob;

static gpointer
delete_job_func (gpointer data)
{
  DeleteJob *job = data;

  job->ret = gstd_object_delete (GSTD_OBJECT (job->list), job->name);
  g_atomic_int_set (&job->done, TRUE);
  return NULL;
}

static GThread *
start_delete (DeleteJob * job, GstdList * list, const gchar * name)
{
  job->list = list;
  job->name = name;
  job->ret = GSTD_EOK;
  g_atomic_int_set (&job->done, FALSE);

  return g_thread_new ("delete", delete_job_func, job);
}

GST_START_TEST (test_list_delete_leaves_list_usable_while_stopping)
{
  GstdList *list = new_gated_list ();
  DeleteJob slow;
  GThread *thread;
  GstdObject *duplicate;
  GstdObject *held;
  gchar *listing = NULL;
  gboolean locked;

  thread = start_delete (&slow, list, SLOW_CHILD);
  wait_for_slow_entered (1);

  /* Checked before anything below takes the lock: with the lock held
   * across the deleter, the lookups would never return */
  g_mutex_lock (&gate_mutex);
  locked = locked_in_deleter;
  g_mutex_unlock (&gate_mutex);
  if (locked) {
    open_gate ();
    g_thread_join (thread);
    fail ("The list was locked while its deleter ran");
  }

  /* The child being deleted is still listed, and its name still taken */
  fail_unless (has_child (list, SLOW_CHILD));
  fail_unless (child_count (list) == 2);
  duplicate = g_object_new (GSTD_TYPE_OBJECT, "name", SLOW_CHILD, NULL);
  fail_if (gstd_list_append_child (list, duplicate));
  g_object_unref (duplicate);

  /* Lookups, the listing, appends and other deletes all carry on */
  fail_unless (has_child (list, "other"));
  fail_if (gstd_object_to_string (GSTD_OBJECT (list), &listing));
  fail_unless (strstr (listing, SLOW_CHILD) != NULL);
  g_free (listing);
  add_child (list, "added");
  fail_if (gstd_object_delete (GSTD_OBJECT (list), "other"));
  fail_if (has_child (list, "other"));
  fail_unless (child_count (list) == 2);
  fail_if (g_atomic_int_get (&slow.done));

  /* A lookup made during the delete keeps the child after it is gone */
  held = gstd_list_find_child (list, SLOW_CHILD);
  fail_if (NULL == held);

  open_gate ();
  g_thread_join (thread);

  fail_if (slow.ret);
  fail_if (has_child (list, SLOW_CHILD));
  fail_unless (has_child (list, "added"));
  fail_unless (child_count (list) == 1);
  fail_unless (g_strcmp0 (GSTD_OBJECT_NAME (held), SLOW_CHILD) == 0);
  g_object_unref (held);

  /* Nor was the list locked around the delete of "other" */
  g_mutex_lock (&gate_mutex);
  locked = locked_in_deleter;
  g_mutex_unlock (&gate_mutex);
  fail_if (locked);

  g_object_unref (list);
}

GST_END_TEST;

GST_START_TEST (test_list_delete_failure_keeps_child)
{
  GstdList *list = new_gated_list ();
  GstdReturnCode ret;

  open_gate ();
  g_mutex_lock (&gate_mutex);
  slow_failures = 1;
  g_mutex_unlock (&gate_mutex);

  ret = gstd_object_delete (GSTD_OBJECT (list), SLOW_CHILD);
  fail_unless (ret == GSTD_STATE_ERROR, "Expected GSTD_STATE_ERROR, got %d",
      ret);
  fail_unless (has_child (list, SLOW_CHILD));
  fail_unless (child_count (list) == 2);

  /* The child that could not be stopped can be deleted again */
  fail_if (gstd_object_delete (GSTD_OBJECT (list), SLOW_CHILD));
  fail_if (has_child (list, SLOW_CHILD));
  fail_unless (child_count (list) == 1);

  ret = gstd_object_delete (GSTD_OBJECT (list), SLOW_CHILD);
  fail_unless (ret == GSTD_NO_RESOURCE, "Expected GSTD_NO_RESOURCE, got %d",
      ret);

  g_object_unref (list);
}

GST_END_TEST;

GST_START_TEST (test_list_delete_same_child_waits_for_first)
{
  GstdList *list = new_gated_list ();
  DeleteJob first;
  DeleteJob second;
  GThread *first_thread;
  GThread *second_thread;

  first_thread = start_delete (&first, list, SLOW_CHILD);
  wait_for_slow_entered (1);

  /* The second delete must neither stop the child again nor answer
   * before the first has */
  second_thread = start_delete (&second, list, SLOW_CHILD);
  g_usleep (TEST_SETTLE_US);
  fail_if (g_atomic_int_get (&second.done));
  fail_unless (get_deleter_calls () == 1);

  open_gate ();
  g_thread_join (first_thread);
  g_thread_join (second_thread);

  fail_if (first.ret);
  fail_unless (second.ret == GSTD_NO_RESOURCE,
      "Expected GSTD_NO_RESOURCE, got %d", second.ret);
  fail_unless (get_deleter_calls () == 1);
  fail_unless (child_count (list) == 1);

  g_object_unref (list);
}

GST_END_TEST;

GST_START_TEST (test_list_delete_waiter_deletes_after_first_fails)
{
  GstdList *list = new_gated_list ();
  DeleteJob first;
  DeleteJob second;
  GThread *first_thread;
  GThread *second_thread;

  g_mutex_lock (&gate_mutex);
  slow_failures = 1;
  g_mutex_unlock (&gate_mutex);

  first_thread = start_delete (&first, list, SLOW_CHILD);
  wait_for_slow_entered (1);
  second_thread = start_delete (&second, list, SLOW_CHILD);
  g_usleep (TEST_SETTLE_US);
  fail_if (g_atomic_int_get (&second.done));

  open_gate ();
  g_thread_join (first_thread);
  g_thread_join (second_thread);

  /* The first left the child in place, so the second deleted it */
  fail_unless (first.ret == GSTD_STATE_ERROR,
      "Expected GSTD_STATE_ERROR, got %d", first.ret);
  fail_if (second.ret);
  fail_unless (get_deleter_calls () == 2);
  fail_if (has_child (list, SLOW_CHILD));
  fail_unless (child_count (list) == 1);

  g_object_unref (list);
}

GST_END_TEST;

GST_START_TEST (test_list_delete_child_counts_against_limit_until_stopped)
{
  GstdList *list = new_gated_list ();
  GstdObject *extra = g_object_new (GSTD_TYPE_OBJECT, "name", "extra", NULL);
  DeleteJob slow;
  GThread *thread;

  g_object_set (list, "max-children", 2, NULL);

  thread = start_delete (&slow, list, SLOW_CHILD);
  wait_for_slow_entered (1);

  /* Still running, so still holding its slot */
  fail_if (gstd_list_append_child (list, extra));

  open_gate ();
  g_thread_join (thread);
  fail_if (slow.ret);

  /* The list takes the reference */
  fail_unless (gstd_list_append_child (list, extra));
  fail_unless (child_count (list) == 2);

  g_object_unref (list);
}

GST_END_TEST;

typedef struct
{
  GstdList *list;
  gboolean disposed;
  gboolean locked;
  gboolean listed;
} DisposeProbe;

static void
child_disposed (gpointer data, GObject * where_the_object_was)
{
  DisposeProbe *probe = data;

  probe->disposed = TRUE;
  probe->locked = list_is_locked (probe->list);
  if (!probe->locked) {
    GST_OBJECT_LOCK (probe->list);
    probe->listed =
        g_list_find (probe->list->list, where_the_object_was) != NULL;
    GST_OBJECT_UNLOCK (probe->list);
  }
}

GST_START_TEST (test_list_delete_disposes_child_unlinked_and_unlocked)
{
  GstdList *list = new_gated_list ();
  GstdObject *child = gstd_list_find_child (list, "other");
  DisposeProbe probe = { list, FALSE, FALSE, FALSE };

  g_object_weak_ref (G_OBJECT (child), child_disposed, &probe);
  g_object_unref (child);

  fail_if (gstd_object_delete (GSTD_OBJECT (list), "other"));

  /* Disposing of a pipeline can block like stopping it, and a child that
   * is still listed can still be found: it must be gone from the list,
   * and the list unlocked, before it is disposed of */
  fail_unless (probe.disposed);
  fail_if (probe.locked);
  fail_if (probe.listed);

  g_object_unref (list);
}

GST_END_TEST;

/*
 * An element whose stop blocks until its gate opens: a pipeline holding
 * one takes that long to delete, through the real pipeline deleter.
 */
#define SLOW_STOP_ELEMENT "testslowstop"

typedef struct _TestSlowStop
{
  GstElement parent;
} TestSlowStop;

typedef struct _TestSlowStopClass
{
  GstElementClass parent_class;
} TestSlowStopClass;

static GType test_slow_stop_get_type (void);

G_DEFINE_TYPE (TestSlowStop, test_slow_stop, GST_TYPE_ELEMENT);

static gboolean stop_gate_open;
static guint stop_entered;
/* The next this many stops fail instead */
static guint stop_failures;

/* Each test that stops the element starts from a closed gate, also when
 * the tests share one process (CK_FORK=no) */
static void
close_stop_gate (void)
{
  g_mutex_lock (&gate_mutex);
  stop_gate_open = FALSE;
  stop_entered = 0;
  stop_failures = 0;
  g_mutex_unlock (&gate_mutex);
}

static void
open_stop_gate (void)
{
  g_mutex_lock (&gate_mutex);
  stop_gate_open = TRUE;
  g_cond_broadcast (&gate_cond);
  g_mutex_unlock (&gate_mutex);
}

static GstStateChangeReturn
test_slow_stop_change_state (GstElement * element, GstStateChange transition)
{
  if (transition == GST_STATE_CHANGE_PAUSED_TO_READY) {
    gboolean fail = FALSE;

    g_mutex_lock (&gate_mutex);
    stop_entered++;
    g_cond_broadcast (&gate_cond);
    while (!stop_gate_open)
      g_cond_wait (&gate_cond, &gate_mutex);
    if (stop_failures > 0) {
      stop_failures--;
      fail = TRUE;
    }
    g_mutex_unlock (&gate_mutex);

    if (fail)
      return GST_STATE_CHANGE_FAILURE;
  }

  return GST_ELEMENT_CLASS (test_slow_stop_parent_class)->change_state (element,
      transition);
}

static void
test_slow_stop_class_init (TestSlowStopClass * klass)
{
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

  gst_element_class_set_static_metadata (element_class, "Slow stop",
      "Generic", "Blocks in its stop until the test lets it go", "gstd tests");
  element_class->change_state = test_slow_stop_change_state;
}

static void
test_slow_stop_init (TestSlowStop * self)
{
}

GST_START_TEST (test_list_delete_slow_pipeline_stop_leaves_session_usable)
{
  GstdSession *session = gstd_session_new ("Slow_stop_session");
  GstdObject *pipelines = NULL;
  GstdObject *node = NULL;
  DeleteJob slow;
  GThread *thread;
  GstdReturnCode ret;
  gchar *state = NULL;
  gboolean locked;

  close_stop_gate ();
  fail_if (gstd_get_by_uri (session, "/pipelines", &pipelines));
  fail_if (gstd_object_create (pipelines, "slow_pipe", SLOW_STOP_ELEMENT));
  fail_if (gstd_object_create (pipelines, "quick_pipe", "fakesrc ! fakesink"));

  fail_if (gstd_get_by_uri (session, "/pipelines/slow_pipe/state", &node));
  fail_if (gstd_object_update (node, "playing"));
  g_clear_object (&node);

  thread = start_delete (&slow, GSTD_LIST (pipelines), "slow_pipe");
  g_mutex_lock (&gate_mutex);
  while (stop_entered < 1)
    g_cond_wait (&gate_cond, &gate_mutex);
  g_mutex_unlock (&gate_mutex);

  /* Checked first: if the list were locked, nothing below would return */
  locked = list_is_locked (GSTD_LIST (pipelines));
  if (locked) {
    open_stop_gate ();
    g_thread_join (thread);
    fail ("The pipeline list was locked while a pipeline was stopping");
  }

  /* The pipeline being deleted is still there to be read, its state
   * included, and its name is still taken */
  fail_if (gstd_get_by_uri (session, "/pipelines/slow_pipe/state", &node));
  fail_if (gstd_object_to_string (node, &state));
  fail_if (NULL == state);
  g_free (state);
  g_clear_object (&node);
  ret = gstd_object_create (pipelines, "slow_pipe", "fakesrc ! fakesink");
  fail_unless (ret == GSTD_EXISTING_RESOURCE,
      "Expected GSTD_EXISTING_RESOURCE, got %d", ret);

  /* Other pipelines can be read, created, played and deleted */
  fail_if (gstd_get_by_uri (session, "/pipelines/quick_pipe/state", &node));
  fail_if (gstd_object_update (node, "playing"));
  g_clear_object (&node);
  fail_if (gstd_object_create (pipelines, "new_pipe", "fakesrc ! fakesink"));
  fail_if (gstd_object_delete (pipelines, "quick_pipe"));
  fail_if (g_atomic_int_get (&slow.done));

  open_stop_gate ();
  g_thread_join (thread);

  fail_if (slow.ret);
  fail_if (has_child (GSTD_LIST (pipelines), "slow_pipe"));
  fail_unless (child_count (GSTD_LIST (pipelines)) == 1);

  fail_if (gstd_object_delete (pipelines, "new_pipe"));
  g_object_unref (pipelines);
  g_object_unref (session);
}

GST_END_TEST;

static void
element_freed (gpointer data, GObject * where_the_object_was)
{
  g_atomic_int_set ((gint *) data, TRUE);
}

/* Watches for the GStreamer pipeline behind /pipelines/<name> going away */
static void
watch_element (GstdSession * session, const gchar * uri, gint * freed)
{
  GstdObject *node = NULL;

  fail_if (gstd_get_by_uri (session, uri, &node));
  g_object_weak_ref (G_OBJECT (gstd_pipeline_get_element (GSTD_PIPELINE
              (node))), element_freed, freed);
  g_object_unref (node);
}

typedef struct
{
  GstdObject *node;
  const gchar *value;
  GstdReturnCode ret;
  gint done;
} UpdateJob;

static gpointer
update_job_func (gpointer data)
{
  UpdateJob *job = data;

  job->ret = gstd_object_update (job->node, job->value);
  g_atomic_int_set (&job->done, TRUE);
  return NULL;
}

/*
 * A request can hold a pipeline's state node without holding the
 * pipeline. Once the pipeline is deleted that node must not start it
 * again: nothing would list it, and nothing could stop it.
 */
GST_START_TEST (test_list_delete_closes_state_of_deleted_pipeline)
{
  GstdSession *session = gstd_session_new ("Closed_state_session");
  GstdObject *pipelines = NULL;
  GstdObject *state = NULL;
  GstdReturnCode ret;
  gint freed = FALSE;

  fail_if (gstd_get_by_uri (session, "/pipelines", &pipelines));
  fail_if (gstd_object_create (pipelines, "pipe", "fakesrc ! fakesink"));
  watch_element (session, "/pipelines/pipe", &freed);
  fail_if (gstd_get_by_uri (session, "/pipelines/pipe/state", &state));

  fail_if (gstd_object_update (state, "playing"));
  fail_if (gstd_object_delete (pipelines, "pipe"));

  ret = gstd_object_update (state, "playing");
  fail_unless (ret == GSTD_NO_RESOURCE, "Expected GSTD_NO_RESOURCE, got %d",
      ret);

  g_object_unref (state);
  fail_unless (g_atomic_int_get (&freed),
      "The deleted pipeline is still alive");

  g_object_unref (pipelines);
  g_object_unref (session);
}

GST_END_TEST;

/*
 * A pipeline that could not be stopped is not deleted, so its state must
 * stay open, and the state lock free, for whatever is tried next.
 */
GST_START_TEST (test_list_delete_failed_stop_leaves_state_open)
{
  GstdSession *session = gstd_session_new ("Failed_stop_session");
  GstdObject *pipelines = NULL;
  GstdObject *state = NULL;
  GstdReturnCode ret;
  UpdateJob play;

  close_stop_gate ();
  open_stop_gate ();
  fail_if (gstd_get_by_uri (session, "/pipelines", &pipelines));
  fail_if (gstd_object_create (pipelines, "fail_pipe", SLOW_STOP_ELEMENT));
  fail_if (gstd_get_by_uri (session, "/pipelines/fail_pipe/state", &state));
  fail_if (gstd_object_update (state, "playing"));

  g_mutex_lock (&gate_mutex);
  stop_failures = 1;
  g_mutex_unlock (&gate_mutex);

  ret = gstd_object_delete (pipelines, "fail_pipe");
  fail_unless (ret == GSTD_STATE_ERROR, "Expected GSTD_STATE_ERROR, got %d",
      ret);
  fail_unless (has_child (GSTD_LIST (pipelines), "fail_pipe"));

  /* Still a pipeline: it plays, from another thread too, so the failed
   * stop did not keep the state lock, and the next delete stops it */
  play.node = state;
  play.value = "playing";
  play.ret = GSTD_STATE_ERROR;
  g_thread_join (g_thread_new ("play", update_job_func, &play));
  fail_if (play.ret);
  fail_if (gstd_object_delete (pipelines, "fail_pipe"));
  fail_if (has_child (GSTD_LIST (pipelines), "fail_pipe"));

  g_object_unref (state);
  g_object_unref (pipelines);
  g_object_unref (session);
}

GST_END_TEST;

GST_START_TEST (test_list_delete_refuses_state_change_waiting_behind_it)
{
  GstdSession *session = gstd_session_new ("Waiting_state_session");
  GstdObject *pipelines = NULL;
  DeleteJob slow;
  UpdateJob play;
  GThread *delete_thread;
  GThread *play_thread;
  gint freed = FALSE;

  close_stop_gate ();
  fail_if (gstd_get_by_uri (session, "/pipelines", &pipelines));
  fail_if (gstd_object_create (pipelines, "slow_pipe", SLOW_STOP_ELEMENT));
  watch_element (session, "/pipelines/slow_pipe", &freed);
  fail_if (gstd_get_by_uri (session, "/pipelines/slow_pipe/state",
          &play.node));
  fail_if (gstd_object_update (play.node, "playing"));

  delete_thread = start_delete (&slow, GSTD_LIST (pipelines), "slow_pipe");
  g_mutex_lock (&gate_mutex);
  while (stop_entered < 1)
    g_cond_wait (&gate_cond, &gate_mutex);
  g_mutex_unlock (&gate_mutex);

  /* The delete is inside the stop; this play waits behind it */
  play.value = "playing";
  play.ret = GSTD_EOK;
  g_atomic_int_set (&play.done, FALSE);
  play_thread = g_thread_new ("play", update_job_func, &play);
  g_usleep (TEST_SETTLE_US);
  fail_if (g_atomic_int_get (&play.done));

  open_stop_gate ();
  g_thread_join (delete_thread);
  g_thread_join (play_thread);

  fail_if (slow.ret);
  fail_unless (play.ret == GSTD_NO_RESOURCE,
      "Expected GSTD_NO_RESOURCE, got %d", play.ret);
  fail_if (has_child (GSTD_LIST (pipelines), "slow_pipe"));

  g_object_unref (play.node);
  fail_unless (g_atomic_int_get (&freed),
      "The deleted pipeline is still alive");

  g_object_unref (pipelines);
  g_object_unref (session);
}

GST_END_TEST;

static Suite *
gstd_list_delete_suite (void)
{
  Suite *suite = suite_create ("gstd_list_delete");
  TCase *tc = tcase_create ("general");

  /* Not a check: no test is running yet */
  if (!gst_element_register (NULL, SLOW_STOP_ELEMENT, GST_RANK_NONE,
          test_slow_stop_get_type ()))
    g_error ("Could not register the " SLOW_STOP_ELEMENT " element");

  suite_add_tcase (suite, tc);
  tcase_set_timeout (tc, 30);

  tcase_add_test (tc, test_list_delete_leaves_list_usable_while_stopping);
  tcase_add_test (tc, test_list_delete_failure_keeps_child);
  tcase_add_test (tc, test_list_delete_same_child_waits_for_first);
  tcase_add_test (tc, test_list_delete_waiter_deletes_after_first_fails);
  tcase_add_test (tc,
      test_list_delete_child_counts_against_limit_until_stopped);
  tcase_add_test (tc, test_list_delete_disposes_child_unlinked_and_unlocked);
  tcase_add_test (tc,
      test_list_delete_slow_pipeline_stop_leaves_session_usable);
  tcase_add_test (tc, test_list_delete_closes_state_of_deleted_pipeline);
  tcase_add_test (tc, test_list_delete_failed_stop_leaves_state_open);
  tcase_add_test (tc, test_list_delete_refuses_state_change_waiting_behind_it);

  return suite;
}

GST_CHECK_MAIN (gstd_list_delete);
