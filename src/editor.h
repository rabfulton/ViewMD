#ifndef MARKYD_EDITOR_H
#define MARKYD_EDITOR_H

#include <gtk/gtk.h>

typedef struct _MarkydApp MarkydApp;

typedef struct _MarkydEditor {
  GtkWidget *text_view;
  GtkWidget *scroll_parent;
  GtkTextBuffer *buffer;
  MarkydApp *app;

  /* Original markdown content loaded into the viewer. */
  gchar *source_content;

  /* Prevent recursive tag application. */
  gboolean updating_tags;

  /* Coalesce markdown re-rendering to idle to avoid invalidating GTK iterators. */
  guint markdown_idle_id;
  guint scroll_restore_id;
  gboolean preserve_scroll;
  gdouble reload_hscroll;
  gdouble reload_vscroll;

  /* Opt-in remote image loading (via curl subprocess) and session cache. */
  GCancellable *remote_image_cancellable;
  GHashTable *remote_image_cache; /* gchar* URL -> GdkPixbuf* */
} MarkydEditor;

/* Lifecycle */
MarkydEditor *markyd_editor_new(MarkydApp *app);
void markyd_editor_free(MarkydEditor *editor);

/* Content management */
void markyd_editor_set_content(MarkydEditor *editor, const gchar *content);
/* Update a changed file without moving the reader back to the start. */
void markyd_editor_reload_content(MarkydEditor *editor, const gchar *content);
gchar *markyd_editor_get_content(MarkydEditor *editor);

/* Widget access */
GtkWidget *markyd_editor_get_widget(MarkydEditor *editor);
void markyd_editor_focus(MarkydEditor *editor);
/* Follow an internal footnote link; returns FALSE for other URI schemes. */
gboolean markyd_editor_follow_footnote(MarkydEditor *editor, const gchar *uri);

/* Force a refresh of markdown styling/rendering (e.g., after settings change). */
void markyd_editor_refresh(MarkydEditor *editor);

#endif /* MARKYD_EDITOR_H */
