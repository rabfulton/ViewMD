#include "editor.h"
#include "app.h"
#include "config.h"
#include "markdown.h"
#include <string.h>

#define VIEWMD_TABLE_IMAGE_WIDGETS_DATA "viewmd-table-image-widgets"
#define VIEWMD_IMAGE_ORIG_SCALE_DATA "viewmd-image-orig-scale"
#define VIEWMD_REMOTE_IMAGE_MAX_BYTES (10 * 1024 * 1024)
#define VIEWMD_REMOTE_IMAGE_CACHE_MAX 128

static gboolean on_button_release(GtkWidget *widget, GdkEventButton *event,
                                  gpointer user_data);
static gboolean on_motion_notify(GtkWidget *widget, GdkEventMotion *event,
                                 gpointer user_data);
static gboolean on_leave_notify(GtkWidget *widget, GdkEventCrossing *event,
                                gpointer user_data);
static void on_text_view_destroyed(GtkWidget *widget, gpointer user_data);
static void on_text_view_parent_set(GtkWidget *widget,
                                    GtkWidget *previous_parent,
                                    gpointer user_data);
static void apply_markdown(MarkydEditor *self);
static void schedule_markdown_apply(MarkydEditor *self);
static void render_image_widgets(MarkydEditor *self);
static void render_table_widgets(MarkydEditor *self);
static void refresh_image_widget_scales(MarkydEditor *self);
static gboolean resolve_image_source_path(MarkydEditor *self, const gchar *src,
                                          gchar **out_path);
static gboolean markyd_editor_open_link(MarkydEditor *self, const gchar *uri);
static void on_text_view_size_allocate(GtkWidget *widget, GtkAllocation *allocation,
                                       gpointer user_data);
static void on_text_view_scale_factor_changed(GObject *object, GParamSpec *pspec,
                                              gpointer user_data);

static gchar *get_url_from_iter_tags(GtkTextIter *iter) {
  GSList *tags;
  gchar *url = NULL;

  if (!iter) {
    return NULL;
  }

  tags = gtk_text_iter_get_tags(iter);
  for (GSList *node = tags; node != NULL; node = node->next) {
    GtkTextTag *tag = GTK_TEXT_TAG(node->data);
    const gchar *stored =
        (const gchar *)g_object_get_data(G_OBJECT(tag), VIEWMD_LINK_URL_DATA);
    if (stored && stored[0] != '\0') {
      url = g_strdup(stored);
      break;
    }
  }
  g_slist_free(tags);
  return url;
}

static gboolean get_link_url_at_iter(GtkTextBuffer *buffer, GtkTextIter *at,
                                     gchar **out_url) {
  GtkTextIter hit;

  if (!buffer || !at || !out_url) {
    return FALSE;
  }
  *out_url = NULL;

  hit = *at;
  *out_url = get_url_from_iter_tags(&hit);
  if (*out_url) {
    return TRUE;
  }

  hit = *at;
  if (gtk_text_iter_backward_char(&hit)) {
    *out_url = get_url_from_iter_tags(&hit);
    if (*out_url) {
      return TRUE;
    }
  }

  hit = *at;
  if (gtk_text_iter_forward_char(&hit)) {
    *out_url = get_url_from_iter_tags(&hit);
    if (*out_url) {
      return TRUE;
    }
  }

  return FALSE;
}

static gboolean scroll_to_markdown_anchor(MarkydEditor *self,
                                          const gchar *fragment) {
  gchar *mark_name;
  GtkTextMark *mark;

  if (!self || !self->buffer || !fragment) {
    return FALSE;
  }

  if (fragment[0] == '\0') {
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(self->buffer, &start);
    gtk_text_buffer_place_cursor(self->buffer, &start);
    gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(self->text_view), &start, 0.2,
                                 FALSE, 0.0, 0.0);
    return TRUE;
  }

  mark_name = markdown_anchor_mark_name(fragment);
  mark = gtk_text_buffer_get_mark(self->buffer, mark_name);
  g_free(mark_name);
  if (!mark) {
    return FALSE;
  }

  {
    GtkTextIter at;
    gtk_text_buffer_get_iter_at_mark(self->buffer, &at, mark);
    gtk_text_buffer_place_cursor(self->buffer, &at);
  }
  gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(self->text_view), mark, 0.2, FALSE,
                               0.0, 0.0);
  return TRUE;
}

static void set_gdk_window_link_cursor(GdkWindow *win, gboolean active) {
  if (!win) {
    return;
  }

  if (active) {
    GdkDisplay *display = gdk_window_get_display(win);
    GdkCursor *cursor = gdk_cursor_new_from_name(display, "pointer");
    if (!cursor) {
      cursor = gdk_cursor_new_for_display(display, GDK_HAND2);
    }
    gdk_window_set_cursor(win, cursor);
    if (cursor) {
      g_object_unref(cursor);
    }
  } else {
    gdk_window_set_cursor(win, NULL);
  }
}

static void set_link_cursor(MarkydEditor *self, gboolean active) {
  GdkWindow *win = gtk_text_view_get_window(GTK_TEXT_VIEW(self->text_view),
                                            GTK_TEXT_WINDOW_TEXT);
  set_gdk_window_link_cursor(win, active);
}

static void cancel_remote_image_fetches(MarkydEditor *self) {
  if (!self || !self->remote_image_cancellable) {
    return;
  }
  g_cancellable_cancel(self->remote_image_cancellable);
  g_clear_object(&self->remote_image_cancellable);
}

static void apply_markdown(MarkydEditor *self) {
  if (!self || !self->buffer || !self->text_view) {
    return;
  }

  cancel_remote_image_fetches(self);
  self->remote_image_cancellable = g_cancellable_new();

  self->updating_tags = TRUE;
  markdown_apply_tags(self->buffer,
                      self->source_content ? self->source_content : "");
  render_image_widgets(self);
  render_table_widgets(self);
  refresh_image_widget_scales(self);
  self->updating_tags = FALSE;
}

static gchar *build_local_image_path(MarkydEditor *self, const gchar *src) {
  if (g_path_is_absolute(src)) {
    return g_strdup(src);
  }
  const gchar *current_path = markyd_app_get_current_path(self->app);
  if (current_path && current_path[0] != '\0') {
    gchar *dir = g_path_get_dirname(current_path);
    gchar *path = g_build_filename(dir, src, NULL);
    g_free(dir);
    return path;
  }
  return g_strdup(src);
}

static gboolean resolve_image_source_path(MarkydEditor *self, const gchar *src,
                                          gchar **out_path) {
  gchar *path = NULL;

  if (out_path) {
    *out_path = NULL;
  }
  if (!self || !src || src[0] == '\0' || !out_path) {
    return FALSE;
  }

  if (g_uri_parse_scheme(src) != NULL) {
    if (g_str_has_prefix(src, "file://")) {
      path = g_filename_from_uri(src, NULL, NULL);
    } else {
      return FALSE;
    }
  } else {
    path = build_local_image_path(self, src);
    if (path && !g_file_test(path, G_FILE_TEST_EXISTS) && strchr(src, '%') != NULL) {
      gchar *unescaped = g_uri_unescape_string(src, NULL);
      if (unescaped) {
        gchar *alt_path = build_local_image_path(self, unescaped);
        g_free(unescaped);
        if (alt_path && g_file_test(alt_path, G_FILE_TEST_EXISTS)) {
          g_free(path);
          path = alt_path;
        } else {
          g_free(alt_path);
        }
      }
    }
  }

  if (!path) {
    return FALSE;
  }
  if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
    g_free(path);
    return FALSE;
  }

  *out_path = path;
  return TRUE;
}

static gint get_image_max_width(MarkydEditor *self) {
  GtkAllocation alloc;
  gint width = 0;

  if (!self || !self->text_view) {
    return 0;
  }

  if (self->scroll_parent) {
    gtk_widget_get_allocation(self->scroll_parent, &alloc);
    if (alloc.width > 1) {
      width = alloc.width;
    }
  }
  if (width <= 1) {
    gtk_widget_get_allocation(self->text_view, &alloc);
    width = alloc.width;
  }

  width = width - gtk_text_view_get_left_margin(GTK_TEXT_VIEW(self->text_view)) -
          gtk_text_view_get_right_margin(GTK_TEXT_VIEW(self->text_view)) - 24;
  return MAX(width, 64);
}

static gint get_table_max_width(MarkydEditor *self) {
  GtkAllocation alloc;
  gint width = 0;

  if (!self || !self->text_view) {
    return 0;
  }

  if (self->scroll_parent) {
    gtk_widget_get_allocation(self->scroll_parent, &alloc);
    if (alloc.width > 1) {
      width = alloc.width;
    }
  }
  if (width <= 1) {
    gtk_widget_get_allocation(self->text_view, &alloc);
    width = alloc.width;
  }
  if (width <= 1) {
    return 0;
  }

  width = width - gtk_text_view_get_left_margin(GTK_TEXT_VIEW(self->text_view)) -
          gtk_text_view_get_right_margin(GTK_TEXT_VIEW(self->text_view)) - 24;
  return MAX(width, 64);
}

static gint get_table_image_max_width(MarkydEditor *self, guint col_count,
                                      guint images_in_cell) {
  gint doc_width = get_image_max_width(self);
  guint cols = MAX(col_count, 1);
  guint imgs = MAX(images_in_cell, 1);
  /* Account for table grid margins (16px) and per-column cell padding + borders. */
  gint overhead = 16 + (gint)cols * 18;
  gint col_width = (doc_width - overhead) / (gint)cols;
  gint cell_spacing = (gint)(imgs - 1) * 6;
  gint img_width = (col_width - cell_spacing) / (gint)imgs;
  return MAX(img_width, 32);
}

static void scale_image_widget(GtkWidget *widget, gint max_width) {
  GtkWidget *image;
  GdkPixbuf *orig;
  gint ow;
  gint oh;
  gint orig_scale;
  gint nat_w;
  gint nat_h;
  gint logical_w;
  gint logical_h;
  gint scale;
  gint last_w;
  gint last_scale;

  if (!widget || max_width <= 0) {
    return;
  }

  image = g_object_get_data(G_OBJECT(widget), "viewmd-image-widget-child");
  orig = g_object_get_data(G_OBJECT(widget), "viewmd-image-orig-pixbuf");
  if (!GTK_IS_IMAGE(image) || !GDK_IS_PIXBUF(orig)) {
    return;
  }

  ow = gdk_pixbuf_get_width(orig);
  oh = gdk_pixbuf_get_height(orig);
  if (ow <= 0 || oh <= 0) {
    return;
  }

  orig_scale = GPOINTER_TO_INT(
      g_object_get_data(G_OBJECT(orig), VIEWMD_IMAGE_ORIG_SCALE_DATA));
  if (orig_scale < 1) {
    orig_scale = 1;
  }

  nat_w = MAX((ow + orig_scale / 2) / orig_scale, 1);
  nat_h = MAX((oh + orig_scale / 2) / orig_scale, 1);

  logical_w = MIN(nat_w, max_width);
  logical_h = (logical_w < nat_w)
                  ? MAX((gint)(((gdouble)nat_h * (gdouble)logical_w) /
                               (gdouble)nat_w),
                        1)
                  : nat_h;

  scale = gtk_widget_get_scale_factor(image);
  if (scale < 1) {
    scale = 1;
  }

  last_w = GPOINTER_TO_INT(
      g_object_get_data(G_OBJECT(widget), "viewmd-image-scaled-width"));
  last_scale = GPOINTER_TO_INT(
      g_object_get_data(G_OBJECT(widget), "viewmd-image-scaled-scale"));
  if (logical_w == last_w && scale == last_scale) {
    return;
  }

  if (scale > 1 && (orig_scale > 1 || ow > logical_w)) {
    gint phys_w = MAX(logical_w * scale, 1);
    gint phys_h = MAX(logical_h * scale, 1);
    GdkPixbuf *source_pb = orig;
    GdkPixbuf *scaled = NULL;

    if (phys_w != ow || phys_h != oh) {
      scaled = gdk_pixbuf_scale_simple(orig, phys_w, phys_h, GDK_INTERP_BILINEAR);
      if (scaled) {
        source_pb = scaled;
      }
    }

    cairo_surface_t *surface = gdk_cairo_surface_create_from_pixbuf(
        source_pb, scale, gtk_widget_get_window(image));
    if (surface) {
      gtk_image_set_from_surface(GTK_IMAGE(image), surface);
      cairo_surface_destroy(surface);
    } else {
      gtk_image_set_from_pixbuf(GTK_IMAGE(image), source_pb);
    }
    if (scaled) {
      g_object_unref(scaled);
    }
  } else if (logical_w != ow || logical_h != oh) {
    GdkPixbuf *scaled = gdk_pixbuf_scale_simple(orig, logical_w, logical_h,
                                                GDK_INTERP_BILINEAR);
    gtk_image_set_from_pixbuf(GTK_IMAGE(image), scaled);
    if (scaled) {
      g_object_unref(scaled);
    }
  } else {
    gtk_image_set_from_pixbuf(GTK_IMAGE(image), orig);
  }

  g_object_set_data(G_OBJECT(widget), "viewmd-image-scaled-width",
                    GINT_TO_POINTER(logical_w));
  g_object_set_data(G_OBJECT(widget), "viewmd-image-scaled-scale",
                    GINT_TO_POINTER(scale));
}

static void refresh_image_widget_scales(MarkydEditor *self) {
  GtkTextIter iter;
  GtkTextIter end;
  gint max_width;

  if (!self || !self->buffer) {
    return;
  }

  max_width = get_image_max_width(self);
  gint table_max_width = get_table_max_width(self);
  gtk_text_buffer_get_bounds(self->buffer, &iter, &end);
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor &&
        g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_ANCHOR_DATA) != NULL) {
      GtkWidget *image_widget =
          g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_WIDGET_DATA);
      if (image_widget) {
        scale_image_widget(image_widget, max_width);
      }
    } else if (anchor &&
               g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_ANCHOR_DATA) != NULL) {
      GtkWidget *table =
          g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_WIDGET_DATA);
      if (table) {
        markdown_table_widget_set_max_width(table, table_max_width);
      }
      GPtrArray *table_images =
          table ? g_object_get_data(G_OBJECT(table), VIEWMD_TABLE_IMAGE_WIDGETS_DATA)
                : NULL;
      if (table_images) {
        for (guint i = 0; i < table_images->len; i++) {
          GtkWidget *slot = g_ptr_array_index(table_images, i);
          guint col_count = GPOINTER_TO_UINT(
              g_object_get_data(G_OBJECT(slot), VIEWMD_TABLE_IMAGE_COL_COUNT_DATA));
          guint cell_images = GPOINTER_TO_UINT(
              g_object_get_data(G_OBJECT(slot), VIEWMD_TABLE_IMAGE_CELL_IMAGES_DATA));
          gint slot_max_width =
              get_table_image_max_width(self, col_count, cell_images);
          scale_image_widget(slot, slot_max_width);
        }
      }
    }
    gtk_text_iter_forward_char(&iter);
  }
}

static gboolean on_linked_image_enter(GtkWidget *widget,
                                      GdkEventCrossing *event,
                                      gpointer user_data) {
  (void)widget;
  (void)user_data;
  if (event && event->window) {
    set_gdk_window_link_cursor(event->window, TRUE);
  }
  return FALSE;
}

static gboolean on_linked_image_leave(GtkWidget *widget,
                                      GdkEventCrossing *event,
                                      gpointer user_data) {
  (void)widget;
  (void)user_data;
  if (event && event->window) {
    set_gdk_window_link_cursor(event->window, FALSE);
  }
  return FALSE;
}

static gboolean on_linked_image_button_press(GtkWidget *widget,
                                             GdkEventButton *event,
                                             gpointer user_data) {
  (void)widget;
  (void)user_data;
  return (event && event->button == 1);
}

static gboolean on_linked_image_button_release(GtkWidget *widget,
                                               GdkEventButton *event,
                                               gpointer user_data) {
  MarkydEditor *self = (MarkydEditor *)user_data;
  const gchar *href;
  GtkAllocation alloc;

  if (!self || !self->text_view || !widget || !event || event->button != 1) {
    return FALSE;
  }

  gtk_widget_get_allocation(widget, &alloc);
  if (event->x < 0 || event->y < 0 ||
      event->x >= alloc.width || event->y >= alloc.height) {
    return TRUE;
  }

  href = g_object_get_data(G_OBJECT(widget), VIEWMD_IMAGE_HREF_DATA);
  if (href && href[0] != '\0') {
    return markyd_editor_open_link(self, href);
  }
  return FALSE;
}

static gboolean is_remote_http_url(const gchar *src) {
  if (!src) {
    return FALSE;
  }
  return g_ascii_strncasecmp(src, "http://", 7) == 0 ||
         g_ascii_strncasecmp(src, "https://", 8) == 0;
}

static void attach_pixbuf_to_event_box(GtkWidget *event_box, GdkPixbuf *orig,
                                       gint max_width) {
  GtkWidget *existing;
  GtkWidget *image;

  if (!event_box || !GDK_IS_PIXBUF(orig)) {
    return;
  }

  existing = gtk_bin_get_child(GTK_BIN(event_box));
  if (existing) {
    gtk_container_remove(GTK_CONTAINER(event_box), existing);
  }

  image = gtk_image_new();
  gtk_container_add(GTK_CONTAINER(event_box), image);
  g_object_set_data(G_OBJECT(event_box), "viewmd-image-widget-child", image);
  g_object_set_data_full(G_OBJECT(event_box), "viewmd-image-orig-pixbuf",
                         g_object_ref(orig), g_object_unref);
  g_object_set_data(G_OBJECT(event_box), "viewmd-image-scaled-width",
                    GINT_TO_POINTER(0));
  g_object_set_data(G_OBJECT(event_box), "viewmd-image-scaled-scale",
                    GINT_TO_POINTER(0));
  scale_image_widget(event_box, max_width);
  gtk_widget_show(image);
}

typedef struct {
  gint scale;
  gboolean scaled_vector;
} PixbufLoaderScaleCtx;

static void on_pixbuf_loader_size_prepared(GdkPixbufLoader *loader, gint width,
                                           gint height, gpointer user_data) {
  PixbufLoaderScaleCtx *ctx = (PixbufLoaderScaleCtx *)user_data;
  GdkPixbufFormat *format;

  if (!ctx || ctx->scale <= 1 || width <= 0 || height <= 0) {
    return;
  }

  format = gdk_pixbuf_loader_get_format(loader);
  if (format && gdk_pixbuf_format_is_scalable(format)) {
    gdk_pixbuf_loader_set_size(loader, width * ctx->scale, height * ctx->scale);
    ctx->scaled_vector = TRUE;
  }
}

static GdkPixbuf *pixbuf_from_data_for_scale(const guchar *data, gsize len,
                                             gint scale) {
  GdkPixbufLoader *loader;
  PixbufLoaderScaleCtx ctx = {MAX(scale, 1), FALSE};
  GdkPixbuf *pixbuf = NULL;
  GError *err = NULL;

  if (!data || len == 0) {
    return NULL;
  }

  loader = gdk_pixbuf_loader_new();
  if (ctx.scale > 1) {
    g_signal_connect(loader, "size-prepared",
                     G_CALLBACK(on_pixbuf_loader_size_prepared), &ctx);
  }

  if (gdk_pixbuf_loader_write(loader, data, len, &err) &&
      gdk_pixbuf_loader_close(loader, &err)) {
    GdkPixbuf *loaded = gdk_pixbuf_loader_get_pixbuf(loader);
    if (loaded) {
      pixbuf = gdk_pixbuf_apply_embedded_orientation(loaded);
      if (pixbuf && ctx.scaled_vector) {
        g_object_set_data(G_OBJECT(pixbuf), VIEWMD_IMAGE_ORIG_SCALE_DATA,
                          GINT_TO_POINTER(ctx.scale));
      }
    }
  } else {
    g_clear_error(&err);
    gdk_pixbuf_loader_close(loader, NULL);
  }
  g_object_unref(loader);
  return pixbuf;
}

static GdkPixbuf *pixbuf_from_bytes(GBytes *bytes, gint scale) {
  gsize len = 0;
  const guchar *data;

  if (!bytes) {
    return NULL;
  }

  data = g_bytes_get_data(bytes, &len);
  return pixbuf_from_data_for_scale(data, len, scale);
}

static GdkPixbuf *pixbuf_from_file_for_scale(const gchar *path, gint scale) {
  if (!path) {
    return NULL;
  }
  if (scale <= 1) {
    GError *err = NULL;
    GdkPixbuf *loaded = gdk_pixbuf_new_from_file(path, &err);
    if (!loaded) {
      g_clear_error(&err);
      return NULL;
    }
    GdkPixbuf *orig = gdk_pixbuf_apply_embedded_orientation(loaded);
    g_object_unref(loaded);
    return orig;
  }

  gchar *contents = NULL;
  gsize len = 0;
  GError *err = NULL;
  if (!g_file_get_contents(path, &contents, &len, &err)) {
    g_clear_error(&err);
    return NULL;
  }
  GdkPixbuf *orig = pixbuf_from_data_for_scale((const guchar *)contents, len, scale);
  g_free(contents);
  return orig;
}

typedef struct {
  MarkydEditor *editor;
  GtkWidget *event_box; /* Weak pointer; cleared automatically on widget destroy. */
  gchar *url;
  GCancellable *cancellable;
  gboolean is_table_image;
  guint col_count;
  guint cell_images;
} RemoteImageRequest;

static void remote_image_request_free(RemoteImageRequest *req) {
  if (!req) {
    return;
  }
  if (req->event_box) {
    g_object_remove_weak_pointer(G_OBJECT(req->event_box),
                                 (gpointer *)&req->event_box);
    req->event_box = NULL;
  }
  g_clear_object(&req->cancellable);
  g_free(req->url);
  g_free(req);
}

static void fetch_remote_image_thread(GTask *task, gpointer source_object,
                                      gpointer task_data,
                                      GCancellable *cancellable) {
  const gchar *url = (const gchar *)task_data;
  const gchar *argv[] = {
      "curl",
      "-fsSL",
      "--proto",
      "=http,https",
      "--proto-redir",
      "=http,https",
      "--max-time",
      "10",
      "--max-redirs",
      "5",
      "--max-filesize",
      "10485760",
      "--",
      url,
      NULL,
  };
  GError *error = NULL;
  GSubprocess *proc;
  GInputStream *stdout_pipe;
  GByteArray *buf;
  guint8 chunk[16384];
  gboolean too_large = FALSE;
  gboolean read_failed = FALSE;

  (void)source_object;

  if (!url || g_cancellable_is_cancelled(cancellable)) {
    g_task_return_pointer(task, NULL, NULL);
    return;
  }

  proc = g_subprocess_newv(
      argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
      &error);
  if (!proc) {
    g_clear_error(&error);
    g_task_return_pointer(task, NULL, NULL);
    return;
  }

  stdout_pipe = g_subprocess_get_stdout_pipe(proc);
  buf = g_byte_array_new();

  while (!g_cancellable_is_cancelled(cancellable)) {
    gssize n = g_input_stream_read(stdout_pipe, chunk, sizeof(chunk),
                                   cancellable, &error);
    if (n < 0) {
      read_failed = TRUE;
      g_clear_error(&error);
      break;
    }
    if (n == 0) {
      break;
    }
    if (buf->len + (gsize)n > VIEWMD_REMOTE_IMAGE_MAX_BYTES) {
      too_large = TRUE;
      break;
    }
    g_byte_array_append(buf, chunk, (guint)n);
  }

  if (too_large || read_failed || g_cancellable_is_cancelled(cancellable)) {
    g_subprocess_force_exit(proc);
    g_subprocess_wait(proc, NULL, NULL);
    g_byte_array_unref(buf);
    g_object_unref(proc);
    g_task_return_pointer(task, NULL, NULL);
    return;
  }

  if (!g_subprocess_wait_check(proc, cancellable, &error) || buf->len == 0) {
    g_clear_error(&error);
    g_byte_array_unref(buf);
    g_object_unref(proc);
    g_task_return_pointer(task, NULL, NULL);
    return;
  }

  g_object_unref(proc);
  g_task_return_pointer(task, g_byte_array_free_to_bytes(buf),
                        (GDestroyNotify)g_bytes_unref);
}

static void on_remote_image_fetched(GObject *source_object, GAsyncResult *result,
                                    gpointer user_data) {
  RemoteImageRequest *req = (RemoteImageRequest *)user_data;
  GError *error = NULL;
  GBytes *bytes;

  (void)source_object;

  bytes = g_task_propagate_pointer(G_TASK(result), &error);
  g_clear_error(&error);

  /* Check cancellation before dereferencing req->editor (editor may be freed). */
  if (!bytes || g_cancellable_is_cancelled(req->cancellable) || !req->event_box ||
      !config || !config->load_remote_images) {
    if (bytes) {
      g_bytes_unref(bytes);
    }
    remote_image_request_free(req);
    return;
  }

  gint scale = gtk_widget_get_scale_factor(req->event_box);
  GdkPixbuf *orig = pixbuf_from_bytes(bytes, scale);
  g_bytes_unref(bytes);

  if (orig) {
    MarkydEditor *self = req->editor;
    if (self->remote_image_cache) {
      if (g_hash_table_size(self->remote_image_cache) >=
          VIEWMD_REMOTE_IMAGE_CACHE_MAX) {
        g_hash_table_remove_all(self->remote_image_cache);
      }
      g_hash_table_replace(self->remote_image_cache, g_strdup(req->url),
                           g_object_ref(orig));
    }

    gint max_width = req->is_table_image
                         ? get_table_image_max_width(self, req->col_count,
                                                     req->cell_images)
                         : get_image_max_width(self);
    attach_pixbuf_to_event_box(req->event_box, orig, max_width);
    g_object_unref(orig);
  }

  remote_image_request_free(req);
}

static void fetch_remote_image_async(MarkydEditor *self, GtkWidget *event_box,
                                     const gchar *url) {
  RemoteImageRequest *req;
  GTask *task;

  if (!self || !event_box || !url || !self->remote_image_cancellable) {
    return;
  }

  req = g_new0(RemoteImageRequest, 1);
  req->editor = self;
  req->event_box = event_box;
  g_object_add_weak_pointer(G_OBJECT(req->event_box),
                            (gpointer *)&req->event_box);
  req->url = g_strdup(url);
  req->cancellable = g_object_ref(self->remote_image_cancellable);
  req->is_table_image =
      (g_object_get_data(G_OBJECT(event_box), VIEWMD_TABLE_IMAGE_SLOT_DATA) != NULL);
  if (req->is_table_image) {
    req->col_count = GPOINTER_TO_UINT(
        g_object_get_data(G_OBJECT(event_box), VIEWMD_TABLE_IMAGE_COL_COUNT_DATA));
    req->cell_images = GPOINTER_TO_UINT(
        g_object_get_data(G_OBJECT(event_box), VIEWMD_TABLE_IMAGE_CELL_IMAGES_DATA));
  }

  task = g_task_new(NULL, req->cancellable, on_remote_image_fetched, req);
  g_task_set_task_data(task, g_strdup(url), g_free);
  g_task_run_in_thread(task, fetch_remote_image_thread);
  g_object_unref(task);
}

static void populate_image_container(MarkydEditor *self, GtkWidget *event_box,
                                     const gchar *src, const gchar *alt,
                                     const gchar *href, gint max_width,
                                     gfloat fallback_xalign) {
  gchar *path = NULL;
  gboolean loaded_image = FALSE;
  gboolean should_fetch_remote = FALSE;

  if (!self || !event_box) {
    return;
  }

  if (resolve_image_source_path(self, src, &path)) {
    gint scale = self->text_view ? gtk_widget_get_scale_factor(self->text_view) : 1;
    GdkPixbuf *orig = pixbuf_from_file_for_scale(path, scale);
    if (orig) {
      attach_pixbuf_to_event_box(event_box, orig, max_width);
      g_object_unref(orig);
      loaded_image = TRUE;
    }
    g_free(path);
  } else if (config && config->load_remote_images && is_remote_http_url(src)) {
    GdkPixbuf *cached = self->remote_image_cache
                            ? g_hash_table_lookup(self->remote_image_cache, src)
                            : NULL;
    if (cached) {
      attach_pixbuf_to_event_box(event_box, cached, max_width);
      loaded_image = TRUE;
    } else {
      should_fetch_remote = TRUE;
    }
  }

  if (!loaded_image) {
    const gchar *text = (alt && alt[0] != '\0') ? alt : (src ? src : "");
    GtkWidget *fallback = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(fallback), fallback_xalign);
    gtk_label_set_yalign(GTK_LABEL(fallback), 0.5f);
    if (href && href[0] != '\0') {
      gchar *escaped = g_markup_escape_text(text, -1);
      gchar *markup =
          g_strdup_printf("<span underline=\"single\">%s</span>", escaped);
      gtk_label_set_markup(GTK_LABEL(fallback), markup);
      g_free(markup);
      g_free(escaped);
    } else {
      gtk_label_set_text(GTK_LABEL(fallback), text);
    }
    gtk_style_context_add_class(gtk_widget_get_style_context(fallback),
                                "dim-label");
    gtk_container_add(GTK_CONTAINER(event_box), fallback);

    if (should_fetch_remote) {
      fetch_remote_image_async(self, event_box, src);
    }
  }

  if (href && href[0] != '\0') {
    if (g_object_get_data(G_OBJECT(event_box), VIEWMD_IMAGE_HREF_DATA) == NULL) {
      g_object_set_data_full(G_OBJECT(event_box), VIEWMD_IMAGE_HREF_DATA,
                             g_strdup(href), g_free);
    }
    if (alt && alt[0] != '\0') {
      gchar *tooltip = g_strdup_printf("%s\n%s", alt, href);
      gtk_widget_set_tooltip_text(event_box, tooltip);
      g_free(tooltip);
    } else {
      gtk_widget_set_tooltip_text(event_box, href);
    }
    gtk_widget_add_events(event_box, GDK_ENTER_NOTIFY_MASK |
                                         GDK_LEAVE_NOTIFY_MASK |
                                         GDK_BUTTON_PRESS_MASK |
                                         GDK_BUTTON_RELEASE_MASK);
    g_signal_connect(event_box, "enter-notify-event",
                     G_CALLBACK(on_linked_image_enter), self);
    g_signal_connect(event_box, "leave-notify-event",
                     G_CALLBACK(on_linked_image_leave), self);
    g_signal_connect(event_box, "button-press-event",
                     G_CALLBACK(on_linked_image_button_press), self);
    g_signal_connect(event_box, "button-release-event",
                     G_CALLBACK(on_linked_image_button_release), self);
  } else if (alt && alt[0] != '\0') {
    gtk_widget_set_tooltip_text(event_box, alt);
  }
}

static void render_image_widgets(MarkydEditor *self) {
  GtkTextIter iter;
  GtkTextIter end;
  gint max_width;

  if (!self || !self->buffer || !self->text_view) {
    return;
  }

  max_width = get_image_max_width(self);
  gtk_text_buffer_get_bounds(self->buffer, &iter, &end);
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor &&
        g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_ANCHOR_DATA) != NULL) {
      GtkWidget *image_widget =
          g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_WIDGET_DATA);
      if (!image_widget) {
        const gchar *src =
            g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_SRC_DATA);
        const gchar *alt =
            g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_ALT_DATA);
        const gchar *href =
            g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_HREF_DATA);
        GtkWidget *event_box = gtk_event_box_new();
        gtk_event_box_set_visible_window(GTK_EVENT_BOX(event_box), FALSE);
        gtk_widget_set_halign(event_box, GTK_ALIGN_START);
        populate_image_container(self, event_box, src, alt, href, max_width,
                                 0.0f);
        image_widget = event_box;

        gtk_text_view_add_child_at_anchor(GTK_TEXT_VIEW(self->text_view),
                                          image_widget, anchor);
        gtk_widget_show_all(image_widget);
        g_object_set_data(G_OBJECT(anchor), VIEWMD_IMAGE_WIDGET_DATA, image_widget);
      } else {
        scale_image_widget(image_widget, max_width);
      }
    }
    gtk_text_iter_forward_char(&iter);
  }
}

static gboolean scroll_to_footnote_cell(MarkydEditor *self, GtkTextMark *mark,
                                        GtkTextIter *iter) {
  if (!g_object_get_data(G_OBJECT(mark), VIEWMD_FOOTNOTE_TABLE_REF_DATA))
    return FALSE;
  GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(iter);
  GtkWidget *table = anchor ? g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_WIDGET_DATA) : NULL;
  if (!table)
    return FALSE;
  GList *children = gtk_container_get_children(GTK_CONTAINER(table));
  GtkWidget *grid = children ? children->data : NULL;
  g_list_free(children);
  if (!GTK_IS_GRID(grid))
    return FALSE;
  gint row = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(mark), VIEWMD_TABLE_CELL_ROW_DATA));
  gint col = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(mark), VIEWMD_TABLE_CELL_COL_DATA));
  GtkWidget *cell = gtk_grid_get_child_at(GTK_GRID(grid), col, row);
  GtkWidget *scroll = gtk_widget_get_ancestor(self->text_view, GTK_TYPE_SCROLLED_WINDOW);
  gint x, y;
  if (!cell || !scroll || !gtk_widget_translate_coordinates(cell, scroll, 0, 0, &x, &y))
    return FALSE;
  GtkAdjustment *vadj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(self->text_view));
  GtkAdjustment *hadj = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(self->text_view));
  gtk_adjustment_set_value(vadj, MAX(0, gtk_adjustment_get_value(vadj) + y -
                                        gtk_adjustment_get_page_size(vadj) / 4));
  gtk_adjustment_clamp_page(hadj, gtk_adjustment_get_value(hadj) + x,
      gtk_adjustment_get_value(hadj) + x + gtk_widget_get_allocated_width(cell));
  return TRUE;
}

gboolean markyd_editor_follow_footnote(MarkydEditor *self, const gchar *uri) {
  if (!g_str_has_prefix(uri, "viewmd-footnote:"))
    return FALSE;
  GtkTextMark *mark = gtk_text_buffer_get_mark(self->buffer, uri);
  if (mark) {
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_mark(self->buffer, &iter, mark);
    gtk_text_buffer_place_cursor(self->buffer, &iter);
    if (!scroll_to_footnote_cell(self, mark, &iter))
      gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(self->text_view), mark, 0.2,
                                   FALSE, 0.0, 0.0);
  }
  return TRUE;
}

static gboolean on_table_link_activate(GtkLabel *label, const gchar *uri,
                                       gpointer data) {
  (void)label;
  return markyd_editor_open_link(data, uri);
}

static gfloat gtk_align_to_xalign(GtkAlign align) {
  if (align == GTK_ALIGN_END) {
    return 1.0f;
  }
  if (align == GTK_ALIGN_CENTER) {
    return 0.5f;
  }
  return 0.0f;
}

static void populate_table_widgets(GtkWidget *widget, MarkydEditor *self,
                                   GPtrArray *table_images) {
  if (g_object_get_data(G_OBJECT(widget), VIEWMD_TABLE_IMAGE_SLOT_DATA) != NULL) {
    const gchar *src = g_object_get_data(G_OBJECT(widget), VIEWMD_IMAGE_SRC_DATA);
    const gchar *alt = g_object_get_data(G_OBJECT(widget), VIEWMD_IMAGE_ALT_DATA);
    const gchar *href =
        g_object_get_data(G_OBJECT(widget), VIEWMD_IMAGE_HREF_DATA);
    guint col_count = GPOINTER_TO_UINT(
        g_object_get_data(G_OBJECT(widget), VIEWMD_TABLE_IMAGE_COL_COUNT_DATA));
    guint cell_images = GPOINTER_TO_UINT(
        g_object_get_data(G_OBJECT(widget), VIEWMD_TABLE_IMAGE_CELL_IMAGES_DATA));
    gint slot_max_width = get_table_image_max_width(self, col_count, cell_images);
    gfloat fallback_xalign = gtk_align_to_xalign(gtk_widget_get_halign(widget));

    populate_image_container(self, widget, src, alt, href, slot_max_width,
                             fallback_xalign);
    if (table_images) {
      g_ptr_array_add(table_images, widget);
    }
    return;
  }

  if (GTK_IS_LABEL(widget)) {
    gtk_label_set_track_visited_links(GTK_LABEL(widget), FALSE);
    g_signal_connect(widget, "activate-link",
                     G_CALLBACK(on_table_link_activate), self);
  } else if (GTK_IS_CONTAINER(widget)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
    for (GList *item = children; item; item = item->next)
      populate_table_widgets(item->data, self, table_images);
    g_list_free(children);
  }
}

static void render_table_widgets(MarkydEditor *self) {
  GtkTextIter iter;
  GtkTextIter end;

  if (!self || !self->buffer || !self->text_view) {
    return;
  }

  gint table_max_width = get_table_max_width(self);
  gtk_text_buffer_get_bounds(self->buffer, &iter, &end);
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor &&
        g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_ANCHOR_DATA) != NULL) {
      GtkWidget *table =
          g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_WIDGET_DATA);
      if (!table) {
        table = markdown_create_table_widget(anchor);
        if (table) {
          markdown_table_widget_set_max_width(table, table_max_width);
          GPtrArray *table_images = g_ptr_array_new();
          populate_table_widgets(table, self, table_images);
          if (table_images->len > 0) {
            g_object_set_data_full(G_OBJECT(table), VIEWMD_TABLE_IMAGE_WIDGETS_DATA,
                                   table_images,
                                   (GDestroyNotify)g_ptr_array_unref);
          } else {
            g_ptr_array_unref(table_images);
          }
          gtk_text_view_add_child_at_anchor(GTK_TEXT_VIEW(self->text_view), table,
                                            anchor);
          gtk_widget_show_all(table);
          g_object_set_data(G_OBJECT(anchor), VIEWMD_TABLE_WIDGET_DATA, table);
        }
      }
    }
    gtk_text_iter_forward_char(&iter);
  }
}

static gboolean restore_scroll_idle(gpointer user_data) {
  MarkydEditor *self = user_data;
  self->scroll_restore_id = 0;
  if (self->text_view && self->buffer) {
    GtkTextIter end;
    GdkRectangle location;
    /* Validate the new layout before clamping to its scrollable extent. */
    gtk_text_buffer_get_end_iter(self->buffer, &end);
    gtk_text_view_get_iter_location(GTK_TEXT_VIEW(self->text_view), &end, &location);
    GtkAdjustment *hadj = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(self->text_view));
    GtkAdjustment *vadj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(self->text_view));
    gtk_adjustment_set_value(hadj, self->reload_hscroll);
    gtk_adjustment_set_value(vadj, self->reload_vscroll);
  }
  return G_SOURCE_REMOVE;
}

static gboolean apply_markdown_idle(gpointer user_data) {
  MarkydEditor *self = (MarkydEditor *)user_data;
  self->markdown_idle_id = 0;
  apply_markdown(self);
  if (self->preserve_scroll) {
    self->preserve_scroll = FALSE;
    self->scroll_restore_id =
        g_idle_add_full(G_PRIORITY_LOW, restore_scroll_idle, self, NULL);
  }
  return G_SOURCE_REMOVE;
}

static void schedule_markdown_apply(MarkydEditor *self) {
  if (!self || self->updating_tags || self->markdown_idle_id != 0) {
    return;
  }

  self->markdown_idle_id =
      g_idle_add_full(G_PRIORITY_LOW, apply_markdown_idle, self, NULL);
}

void markyd_editor_refresh(MarkydEditor *self) { schedule_markdown_apply(self); }

static void on_text_view_style_updated(GtkWidget *widget, gpointer data) {
  MarkydEditor *self = data;
  if (!self->buffer)
    return;
  GtkTextTag *tag = gtk_text_tag_table_lookup(
      gtk_text_buffer_get_tag_table(self->buffer), VIEWMD_FOOTNOTE_REFERENCE_TAG);
  if (!tag)
    return;
  PangoContext *context = gtk_widget_get_pango_context(widget);
  PangoFontMetrics *metrics = pango_context_get_metrics(context,
      pango_context_get_font_description(context), pango_context_get_language(context));
  /* Rise is in Pango units. Following the actual font metrics also handles DPI
   * changes, font selection and Ctrl+wheel zoom without rerendering the text. */
  gint rise = MAX(PANGO_SCALE, (gint)(pango_font_metrics_get_ascent(metrics) * 0.45));
  pango_font_metrics_unref(metrics);
  g_object_set(tag, "rise", rise, NULL);
}

MarkydEditor *markyd_editor_new(MarkydApp *app) {
  MarkydEditor *self = g_new0(MarkydEditor, 1);

  self->app = app;
  self->source_content = g_strdup("");
  self->updating_tags = FALSE;
  self->markdown_idle_id = 0;
  self->remote_image_cache =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);

  self->text_view = gtk_text_view_new();
  g_object_add_weak_pointer(G_OBJECT(self->text_view),
                            (gpointer *)&self->text_view);
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(self->text_view),
                              GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(self->text_view), 16);
  gtk_text_view_set_right_margin(GTK_TEXT_VIEW(self->text_view), 16);
  gtk_text_view_set_top_margin(GTK_TEXT_VIEW(self->text_view), 16);
  gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(self->text_view), 16);
  gtk_text_view_set_editable(GTK_TEXT_VIEW(self->text_view), FALSE);
  gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(self->text_view), FALSE);

  self->buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(self->text_view));
  markdown_init_tags(self->buffer);
  g_signal_connect(self->text_view, "style-updated",
                   G_CALLBACK(on_text_view_style_updated), self);
  on_text_view_style_updated(self->text_view, self);

  gtk_widget_add_events(self->text_view, GDK_POINTER_MOTION_MASK |
                                            GDK_LEAVE_NOTIFY_MASK |
                                            GDK_BUTTON_RELEASE_MASK);
  g_signal_connect(self->text_view, "button-release-event",
                   G_CALLBACK(on_button_release), self);
  g_signal_connect(self->text_view, "motion-notify-event",
                   G_CALLBACK(on_motion_notify), self);
  g_signal_connect(self->text_view, "leave-notify-event",
                   G_CALLBACK(on_leave_notify), self);
  g_signal_connect(self->text_view, "destroy",
                   G_CALLBACK(on_text_view_destroyed), self);
  g_signal_connect(self->text_view, "parent-set",
                   G_CALLBACK(on_text_view_parent_set), self);
  g_signal_connect_after(self->text_view, "size-allocate",
                         G_CALLBACK(on_text_view_size_allocate), self);
  g_signal_connect(self->text_view, "notify::scale-factor",
                   G_CALLBACK(on_text_view_scale_factor_changed), self);

  return self;
}

static void disconnect_scroll_parent(MarkydEditor *self) {
  if (!self || !self->scroll_parent) {
    return;
  }
  g_signal_handlers_disconnect_by_data(self->scroll_parent, self);
  g_object_remove_weak_pointer(G_OBJECT(self->scroll_parent),
                               (gpointer *)&self->scroll_parent);
  self->scroll_parent = NULL;
}

static void on_text_view_parent_set(GtkWidget *widget,
                                    GtkWidget *previous_parent,
                                    gpointer user_data) {
  MarkydEditor *self = (MarkydEditor *)user_data;
  GtkWidget *parent;

  (void)previous_parent;
  if (!self || !widget) {
    return;
  }

  disconnect_scroll_parent(self);
  parent = gtk_widget_get_parent(widget);
  if (parent && GTK_IS_SCROLLED_WINDOW(parent)) {
    self->scroll_parent = parent;
    g_object_add_weak_pointer(G_OBJECT(self->scroll_parent),
                              (gpointer *)&self->scroll_parent);
    g_signal_connect_after(self->scroll_parent, "size-allocate",
                           G_CALLBACK(on_text_view_size_allocate), self);
  }
}

static void on_text_view_size_allocate(GtkWidget *widget, GtkAllocation *allocation,
                                       gpointer user_data) {
  MarkydEditor *self = (MarkydEditor *)user_data;
  (void)widget;
  (void)allocation;
  refresh_image_widget_scales(self);
}

static void on_text_view_scale_factor_changed(GObject *object, GParamSpec *pspec,
                                              gpointer user_data) {
  MarkydEditor *self = (MarkydEditor *)user_data;
  (void)object;
  (void)pspec;
  refresh_image_widget_scales(self);
}

static void on_text_view_destroyed(GtkWidget *widget, gpointer user_data) {
  /* GtkTextView clears its buffer on dispose and then sets text targets.
     It is no longer a drop destination after we unset it, which would warn;
     mark it as one again while the widget is still alive. */
  gtk_drag_dest_set(widget, 0, NULL, 0, 0);

  MarkydEditor *self = (MarkydEditor *)user_data;
  if (!self) {
    return;
  }
  cancel_remote_image_fetches(self);
  disconnect_scroll_parent(self);
  self->text_view = NULL;
  self->buffer = NULL;
  if (self->scroll_restore_id) {
    g_source_remove(self->scroll_restore_id);
    self->scroll_restore_id = 0;
  }
  if (self->markdown_idle_id != 0) {
    g_source_remove(self->markdown_idle_id);
    self->markdown_idle_id = 0;
  }
}

void markyd_editor_free(MarkydEditor *self) {
  if (!self) {
    return;
  }
  if (self->scroll_restore_id) {
    g_source_remove(self->scroll_restore_id);
  }
  cancel_remote_image_fetches(self);
  disconnect_scroll_parent(self);
  if (self->text_view) {
    /* The window may destroy the text view after this editor is freed.
       All view handlers carry this editor as user data, so disconnect them
       before freeing. */
    g_signal_handlers_disconnect_by_data(self->text_view, self);
    g_object_remove_weak_pointer(G_OBJECT(self->text_view),
                                 (gpointer *)&self->text_view);
    self->text_view = NULL;
  }
  if (self->markdown_idle_id != 0) {
    g_source_remove(self->markdown_idle_id);
    self->markdown_idle_id = 0;
  }
  g_clear_pointer(&self->remote_image_cache, g_hash_table_destroy);
  g_free(self->source_content);
  g_free(self);
}

void markyd_editor_set_content(MarkydEditor *self, const gchar *content) {
  if (!self) {
    return;
  }

  if (self->scroll_restore_id) {
    g_source_remove(self->scroll_restore_id);
    self->scroll_restore_id = 0;
  }
  self->preserve_scroll = FALSE;
  g_free(self->source_content);
  /* Guard against non-UTF-8 markdown (e.g. latin-1) crashing Pango later. */
  if (content) {
    self->source_content = g_utf8_make_valid(content, -1);
  } else {
    self->source_content = g_strdup("");
  }
  schedule_markdown_apply(self);
}

void markyd_editor_reload_content(MarkydEditor *self, const gchar *content) {
  if (!self)
    return;
  gdouble hscroll = 0.0, vscroll = 0.0;
  if (self->text_view) {
    hscroll = gtk_adjustment_get_value(
        gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(self->text_view)));
    vscroll = gtk_adjustment_get_value(
        gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(self->text_view)));
  }
  markyd_editor_set_content(self, content);
  self->reload_hscroll = hscroll;
  self->reload_vscroll = vscroll;
  self->preserve_scroll = TRUE;
}

gchar *markyd_editor_get_content(MarkydEditor *self) {
  if (!self) {
    return g_strdup("");
  }
  return g_strdup(self->source_content ? self->source_content : "");
}

GtkWidget *markyd_editor_get_widget(MarkydEditor *self) {
  return self->text_view;
}

void markyd_editor_focus(MarkydEditor *self) {
  GtkTextMark *insert_mark;

  if (!self || !self->text_view || !self->buffer) {
    return;
  }

  gtk_widget_grab_focus(self->text_view);
  insert_mark = gtk_text_buffer_get_insert(self->buffer);
  if (insert_mark) {
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(self->text_view), insert_mark,
                                 0.0, FALSE, 0.0, 0.0);
  }
}

static gboolean markyd_editor_open_link(MarkydEditor *self, const gchar *uri) {
  gchar *url;
  GError *error = NULL;

  if (!self || !self->text_view || !uri || uri[0] == '\0') {
    return FALSE;
  }

  if (markyd_editor_follow_footnote(self, uri)) {
    return TRUE;
  }

  if (uri[0] == '#') {
    gchar *fragment = g_strdup(uri + 1);
    gchar *space = strpbrk(fragment, " \t");
    if (space) {
      *space = '\0';
    }
    if (!scroll_to_markdown_anchor(self, fragment)) {
      g_printerr("Anchor not found: '%s'\n", uri);
    }
    g_free(fragment);
    return TRUE;
  }

  if (g_uri_parse_scheme(uri) == NULL) {
    url = g_strdup_printf("https://%s", uri);
  } else {
    url = g_strdup(uri);
  }

  GtkWidget *toplevel = gtk_widget_get_toplevel(self->text_view);
  if (!gtk_show_uri_on_window(GTK_IS_WINDOW(toplevel) ? GTK_WINDOW(toplevel)
                                                      : NULL,
                              url, GDK_CURRENT_TIME, &error)) {
    if (error) {
      g_printerr("Failed to open link '%s': %s\n", url, error->message);
      g_clear_error(&error);
    }
  }

  g_free(url);
  return TRUE;
}

static gboolean on_button_release(GtkWidget *widget, GdkEventButton *event,
                                  gpointer user_data) {
  MarkydEditor *self = (MarkydEditor *)user_data;
  GtkTextIter iter;
  gint bx, by;
  gchar *url = NULL;
  gboolean handled;

  if (event->button != 1) {
    return FALSE;
  }

  gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(widget),
                                        GTK_TEXT_WINDOW_TEXT, (gint)event->x,
                                        (gint)event->y, &bx, &by);
  gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(widget), &iter, bx, by);

  if (!get_link_url_at_iter(self->buffer, &iter, &url)) {
    return FALSE;
  }

  handled = markyd_editor_open_link(self, url);
  g_free(url);
  return handled;
}

static gboolean on_motion_notify(GtkWidget *widget, GdkEventMotion *event,
                                 gpointer user_data) {
  MarkydEditor *self = (MarkydEditor *)user_data;
  GtkTextIter iter;
  gint bx, by;
  gchar *url = NULL;

  gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(widget),
                                        GTK_TEXT_WINDOW_TEXT, (gint)event->x,
                                        (gint)event->y, &bx, &by);
  gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(widget), &iter, bx, by);

  set_link_cursor(self, get_link_url_at_iter(self->buffer, &iter, &url));
  g_free(url);
  return FALSE;
}

static gboolean on_leave_notify(GtkWidget *widget, GdkEventCrossing *event,
                                gpointer user_data) {
  MarkydEditor *self = (MarkydEditor *)user_data;
  (void)widget;
  (void)event;
  set_link_cursor(self, FALSE);
  return FALSE;
}
