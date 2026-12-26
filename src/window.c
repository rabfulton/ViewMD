#include "window.h"
#include "app.h"
#include "config.h"
#include "editor.h"
#include "markdown.h"

typedef struct {
  gint start_offset;
  gint end_offset;
  GtkTextChildAnchor *table_anchor;
  gint table_row;
  gint table_col;
} SearchMatch;

#define TAG_SEARCH_MATCH "viewmd_search_match"
#define TAG_SEARCH_CURRENT "viewmd_search_current"
#define AUTO_RELOAD_TOGGLE_DATA "viewmd-auto-reload-toggle"
#define HIDE_FRONT_MATTER_TOGGLE_DATA "viewmd-hide-front-matter-toggle"
#define LOAD_REMOTE_IMAGES_TOGGLE_DATA "viewmd-load-remote-images-toggle"
#define COLOR_TARGET_DATA "viewmd-color-target"

typedef struct {
  MarkydWindow *window;
  GtkWidget *h1_color_btn;
  GtkWidget *h2_color_btn;
  GtkWidget *h3_color_btn;
  GtkWidget *bullet_color_btn;
  gboolean updating_controls;
  gchar *orig_theme;
  gchar *orig_font_family;
  gint orig_font_size;
  gchar *orig_h1_color;
  gchar *orig_h2_color;
  gchar *orig_h3_color;
  gchar *orig_list_bullet_color;
} SettingsDialogCtx;

static void on_open_clicked(GtkButton *button, gpointer user_data);
static void on_refresh_clicked(GtkButton *button, gpointer user_data);
static void on_settings_clicked(GtkButton *button, gpointer user_data);
static void on_search_changed(GtkEditable *editable, gpointer user_data);
static void on_search_prev_clicked(GtkButton *button, gpointer user_data);
static void on_search_next_clicked(GtkButton *button, gpointer user_data);
static gboolean on_search_entry_key_press(GtkWidget *widget, GdkEventKey *event,
                                          gpointer user_data);
static void on_editor_buffer_changed(GtkTextBuffer *buffer, gpointer user_data);
static void ensure_search_tags(MarkydWindow *self);
static void update_search_tag_styles(MarkydWindow *self, const gchar *match_bg,
                                     const gchar *match_fg,
                                     const gchar *current_bg,
                                     const gchar *current_fg);
static void clear_search_matches(MarkydWindow *self);
static void update_search_matches(MarkydWindow *self);
static void jump_to_search_match(MarkydWindow *self, gint index,
                                 gboolean scroll_to_match);
static void clear_table_search_highlight(MarkydWindow *self, gboolean clear_match,
                                         gboolean clear_current);
static void apply_table_search_match_highlight(MarkydWindow *self);
static gboolean resolve_table_match_location(MarkydWindow *self, gint start_offset,
                                             gint end_offset,
                                             GtkTextChildAnchor **out_anchor,
                                             gint *out_row, gint *out_col);
static GtkWidget *lookup_table_cell_widget(GtkWidget *table_widget, gint row,
                                           gint col);
static void set_table_cell_highlight(GtkWidget *cell, gboolean match,
                                     gboolean current);
static gboolean scroll_to_table_cell(MarkydWindow *self, GtkWidget *cell);
static void show_search_ui(MarkydWindow *self);
static void hide_search_ui(MarkydWindow *self);
static void on_search_clicked(GtkButton *button, gpointer user_data);
static gboolean on_key_press_event(GtkWidget *widget, GdkEventKey *event,
                                   gpointer user_data);
static void on_drag_data_received(GtkWidget *widget, GdkDragContext *context,
                                  gint x, gint y, GtkSelectionData *data,
                                  guint info, guint time, gpointer user_data);
static gboolean on_text_view_scroll(GtkWidget *widget, GdkEventScroll *event,
                                    gpointer user_data);
static void on_window_text_view_style_updated(GtkWidget *widget,
                                              gpointer user_data);
static gboolean on_configure_event(GtkWidget *widget, GdkEventConfigure *event,
                                   gpointer user_data);
static gboolean on_window_state_event(GtkWidget *widget,
                                      GdkEventWindowState *event,
                                      gpointer user_data);
static void on_window_destroyed(GtkWidget *widget, gpointer user_data);

static void on_font_size_changed(GtkSpinButton *spin, gpointer user_data);
static void on_font_family_changed(GtkComboBoxText *combo, gpointer user_data);
static void on_theme_changed(GtkComboBoxText *combo, gpointer user_data);
static gchar *rgba_to_hex(const GdkRGBA *rgba);
static void init_color_button(GtkColorButton *btn, const gchar *color_str);
static void on_color_set(GtkColorButton *btn, gpointer user_data);
static GtkWidget *create_settings_dialog(MarkydApp *app,
                                         SettingsDialogCtx *ctx);

static gboolean geometry_debug_enabled(void) {
  const gchar *v = g_getenv("VIEWMD_DEBUG_GEOMETRY");
  if (!v) {
    v = g_getenv("TRAYMD_DEBUG_GEOMETRY");
  }
  return v && v[0] != '\0' && g_strcmp0(v, "0") != 0;
}

static void ensure_search_tags(MarkydWindow *self) {
  GtkTextTagTable *table;

  if (!self || !self->editor || !self->editor->buffer) {
    return;
  }

  table = gtk_text_buffer_get_tag_table(self->editor->buffer);
  if (!table) {
    return;
  }

  if (!gtk_text_tag_table_lookup(table, TAG_SEARCH_MATCH)) {
    gtk_text_buffer_create_tag(self->editor->buffer, TAG_SEARCH_MATCH, "weight",
                               PANGO_WEIGHT_BOLD, NULL);
  }
  if (!gtk_text_tag_table_lookup(table, TAG_SEARCH_CURRENT)) {
    gtk_text_buffer_create_tag(self->editor->buffer, TAG_SEARCH_CURRENT, "weight",
                               PANGO_WEIGHT_BOLD, NULL);
  }
}

static void update_search_tag_styles(MarkydWindow *self, const gchar *match_bg,
                                     const gchar *match_fg,
                                     const gchar *current_bg,
                                     const gchar *current_fg) {
  GtkTextTagTable *table;
  GtkTextTag *tag;

  if (!self || !self->editor || !self->editor->buffer) {
    return;
  }

  table = gtk_text_buffer_get_tag_table(self->editor->buffer);
  if (!table) {
    return;
  }

  tag = gtk_text_tag_table_lookup(table, TAG_SEARCH_MATCH);
  if (tag) {
    g_object_set(tag, "background", match_bg, "foreground", match_fg, NULL);
  }

  tag = gtk_text_tag_table_lookup(table, TAG_SEARCH_CURRENT);
  if (tag) {
    g_object_set(tag, "background", current_bg, "foreground", current_fg, NULL);
  }
}

static void clear_search_matches(MarkydWindow *self) {
  GtkTextIter start;
  GtkTextIter end;

  if (!self || !self->editor || !self->editor->buffer) {
    return;
  }

  gtk_text_buffer_get_bounds(self->editor->buffer, &start, &end);
  gtk_text_buffer_remove_tag_by_name(self->editor->buffer, TAG_SEARCH_MATCH,
                                     &start, &end);
  gtk_text_buffer_remove_tag_by_name(self->editor->buffer, TAG_SEARCH_CURRENT,
                                     &start, &end);
  clear_table_search_highlight(self, TRUE, TRUE);

  if (self->search_matches) {
    g_array_set_size(self->search_matches, 0);
  }
  self->search_current_index = -1;

  if (self->lbl_search_status) {
    gtk_label_set_text(GTK_LABEL(self->lbl_search_status), "");
  }
  if (self->btn_search_prev) {
    gtk_widget_set_sensitive(self->btn_search_prev, FALSE);
  }
  if (self->btn_search_next) {
    gtk_widget_set_sensitive(self->btn_search_next, FALSE);
  }
}

static void set_table_cell_highlight(GtkWidget *cell, gboolean match,
                                     gboolean current) {
  GtkStyleContext *style;

  if (!cell) {
    return;
  }

  style = gtk_widget_get_style_context(cell);
  if (match) {
    gtk_style_context_add_class(style, VIEWMD_TABLE_CELL_MATCH_CLASS);
  } else {
    gtk_style_context_remove_class(style, VIEWMD_TABLE_CELL_MATCH_CLASS);
  }

  if (current) {
    gtk_style_context_add_class(style, VIEWMD_TABLE_CELL_CURRENT_CLASS);
  } else {
    gtk_style_context_remove_class(style, VIEWMD_TABLE_CELL_CURRENT_CLASS);
  }
}

static gboolean scroll_to_table_cell(MarkydWindow *self, GtkWidget *cell) {
  gint x = 0;
  gint y = 0;
  gdouble doc_x;
  gdouble doc_y;
  GtkAllocation alloc;
  GtkAdjustment *hadj;
  GtkAdjustment *vadj;

  if (!self || !cell || !self->editor || !self->editor->text_view || !self->scroll) {
    return FALSE;
  }

  if (!gtk_widget_translate_coordinates(cell, self->editor->text_view, 0, 0, &x,
                                        &y)) {
    return FALSE;
  }

  gtk_widget_get_allocation(cell, &alloc);
  hadj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(self->scroll));
  vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(self->scroll));
  doc_x = x + (hadj ? gtk_adjustment_get_value(hadj) : 0.0);
  doc_y = y + (vadj ? gtk_adjustment_get_value(vadj) : 0.0);

  if (hadj) {
    gdouble target = MAX(0.0, doc_x - 16.0);
    gdouble max_val =
        gtk_adjustment_get_upper(hadj) - gtk_adjustment_get_page_size(hadj);
    gtk_adjustment_set_value(hadj, CLAMP(target, 0.0, MAX(0.0, max_val)));
  }
  if (vadj) {
    gdouble page = gtk_adjustment_get_page_size(vadj);
    gdouble target = MAX(0.0, doc_y - (page * 0.25));
    gdouble max_val =
        gtk_adjustment_get_upper(vadj) - gtk_adjustment_get_page_size(vadj);
    gtk_adjustment_set_value(vadj, CLAMP(target, 0.0, MAX(0.0, max_val)));
  }

  return TRUE;
}

static GtkWidget *lookup_table_cell_widget(GtkWidget *table_widget, gint row,
                                           gint col) {
  GList *wrapper_children;
  GtkWidget *found = NULL;

  if (!table_widget || !GTK_IS_CONTAINER(table_widget)) {
    return NULL;
  }

  wrapper_children = gtk_container_get_children(GTK_CONTAINER(table_widget));
  for (GList *w = wrapper_children; w != NULL && !found; w = w->next) {
    GtkWidget *child = GTK_WIDGET(w->data);
    if (!GTK_IS_GRID(child)) {
      continue;
    }

    GList *grid_children = gtk_container_get_children(GTK_CONTAINER(child));
    for (GList *g = grid_children; g != NULL; g = g->next) {
      GtkWidget *cell = GTK_WIDGET(g->data);
      gint cell_row = GPOINTER_TO_INT(
          g_object_get_data(G_OBJECT(cell), VIEWMD_TABLE_CELL_ROW_DATA));
      gint cell_col = GPOINTER_TO_INT(
          g_object_get_data(G_OBJECT(cell), VIEWMD_TABLE_CELL_COL_DATA));
      if (cell_row == row && cell_col == col) {
        found = cell;
        break;
      }
    }
    g_list_free(grid_children);
  }
  g_list_free(wrapper_children);

  return found;
}

static void clear_table_search_highlight(MarkydWindow *self, gboolean clear_match,
                                         gboolean clear_current) {
  GtkTextIter iter;
  GtkTextIter end;

  if (!self || !self->editor || !self->editor->buffer) {
    return;
  }

  gtk_text_buffer_get_bounds(self->editor->buffer, &iter, &end);
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor &&
        g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_ANCHOR_DATA) != NULL) {
      GtkWidget *table_widget =
          g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_WIDGET_DATA);
      if (table_widget && GTK_IS_CONTAINER(table_widget)) {
        GList *wrapper_children =
            gtk_container_get_children(GTK_CONTAINER(table_widget));
        for (GList *w = wrapper_children; w != NULL; w = w->next) {
          GtkWidget *child = GTK_WIDGET(w->data);
          if (!GTK_IS_GRID(child)) {
            continue;
          }
          GList *grid_children = gtk_container_get_children(GTK_CONTAINER(child));
          for (GList *g = grid_children; g != NULL; g = g->next) {
            GtkWidget *cell = GTK_WIDGET(g->data);
            if (clear_match) {
              gtk_style_context_remove_class(gtk_widget_get_style_context(cell),
                                             VIEWMD_TABLE_CELL_MATCH_CLASS);
            }
            if (clear_current) {
              gtk_style_context_remove_class(gtk_widget_get_style_context(cell),
                                             VIEWMD_TABLE_CELL_CURRENT_CLASS);
            }
          }
          g_list_free(grid_children);
        }
        g_list_free(wrapper_children);
      }
    }
    gtk_text_iter_forward_char(&iter);
  }
}

static gboolean resolve_table_match_location(MarkydWindow *self, gint start_offset,
                                             gint end_offset,
                                             GtkTextChildAnchor **out_anchor,
                                             gint *out_row, gint *out_col) {
  GtkTextIter iter;
  GtkTextIter end;

  if (out_anchor) {
    *out_anchor = NULL;
  }
  if (out_row) {
    *out_row = -1;
  }
  if (out_col) {
    *out_col = -1;
  }

  if (!self || !self->editor || !self->editor->buffer ||
      end_offset <= start_offset) {
    return FALSE;
  }

  gtk_text_buffer_get_bounds(self->editor->buffer, &iter, &end);
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor) {
      ViewmdTableSearchIndex *index = g_object_get_data(
          G_OBJECT(anchor), VIEWMD_TABLE_SEARCH_INDEX_DATA);
      if (index && start_offset < index->end_offset &&
          end_offset > index->start_offset) {
        if (out_anchor) {
          *out_anchor = anchor;
        }

        if (index->cells) {
          ViewmdTableSearchCellRange *overlap_cell = NULL;
          for (guint i = 0; i < index->cells->len; i++) {
            ViewmdTableSearchCellRange *cell =
                &g_array_index(index->cells, ViewmdTableSearchCellRange, i);
            if (start_offset >= cell->start_offset && start_offset < cell->end_offset) {
              if (out_row) {
                *out_row = cell->row;
              }
              if (out_col) {
                *out_col = cell->col;
              }
              return TRUE;
            }
            if (start_offset < cell->end_offset && end_offset > cell->start_offset) {
              overlap_cell = cell;
            }
          }
          if (overlap_cell) {
            if (out_row) {
              *out_row = overlap_cell->row;
            }
            if (out_col) {
              *out_col = overlap_cell->col;
            }
            return TRUE;
          }
        }

        return TRUE;
      }
    }
    gtk_text_iter_forward_char(&iter);
  }

  return FALSE;
}

static void apply_table_search_match_highlight(MarkydWindow *self) {
  if (!self || !self->search_matches) {
    return;
  }

  clear_table_search_highlight(self, TRUE, FALSE);

  for (guint i = 0; i < self->search_matches->len; i++) {
    SearchMatch *match = &g_array_index(self->search_matches, SearchMatch, i);
    GtkWidget *table_widget;
    GtkWidget *cell;

    if (!match->table_anchor || match->table_row < 0 || match->table_col < 0) {
      continue;
    }

    table_widget =
        g_object_get_data(G_OBJECT(match->table_anchor), VIEWMD_TABLE_WIDGET_DATA);
    cell = lookup_table_cell_widget(table_widget, match->table_row, match->table_col);
    if (cell) {
      set_table_cell_highlight(cell, TRUE, FALSE);
    }
  }
}

static void jump_to_search_match(MarkydWindow *self, gint index,
                                 gboolean scroll_to_match) {
  GtkTextIter start;
  GtkTextIter end;
  SearchMatch *match;
  gchar *status;

  if (!self || !self->editor || !self->editor->buffer || !self->search_matches ||
      self->search_matches->len == 0) {
    return;
  }

  if (index < 0 || index >= (gint)self->search_matches->len) {
    return;
  }

  gtk_text_buffer_get_bounds(self->editor->buffer, &start, &end);
  gtk_text_buffer_remove_tag_by_name(self->editor->buffer, TAG_SEARCH_CURRENT,
                                     &start, &end);
  clear_table_search_highlight(self, FALSE, TRUE);

  match = &g_array_index(self->search_matches, SearchMatch, index);
  if (match->table_anchor && match->table_row >= 0 && match->table_col >= 0) {
    GtkWidget *table_widget =
        g_object_get_data(G_OBJECT(match->table_anchor), VIEWMD_TABLE_WIDGET_DATA);
    GtkWidget *cell =
        lookup_table_cell_widget(table_widget, match->table_row, match->table_col);
    if (cell) {
      set_table_cell_highlight(cell, TRUE, TRUE);
    }
  } else {
    gtk_text_buffer_get_iter_at_offset(self->editor->buffer, &start,
                                       match->start_offset);
    gtk_text_buffer_get_iter_at_offset(self->editor->buffer, &end,
                                       match->end_offset);
    gtk_text_buffer_apply_tag_by_name(self->editor->buffer, TAG_SEARCH_CURRENT,
                                      &start, &end);
    gtk_text_buffer_place_cursor(self->editor->buffer, &start);
  }

  if (scroll_to_match && self->editor->text_view) {
    if (match->table_anchor) {
      gboolean scrolled_to_cell = FALSE;
      if (match->table_row >= 0 && match->table_col >= 0) {
        GtkWidget *table_widget = g_object_get_data(G_OBJECT(match->table_anchor),
                                                    VIEWMD_TABLE_WIDGET_DATA);
        GtkWidget *cell = lookup_table_cell_widget(table_widget, match->table_row,
                                                   match->table_col);
        if (cell) {
          scrolled_to_cell = scroll_to_table_cell(self, cell);
        }
      }
      if (!scrolled_to_cell) {
        GtkTextIter anchor_iter;
        gtk_text_buffer_get_iter_at_child_anchor(self->editor->buffer, &anchor_iter,
                                                 match->table_anchor);
        gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(self->editor->text_view),
                                     &anchor_iter, 0.2, FALSE, 0.0, 0.0);
      }
    } else {
      gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(self->editor->text_view), &start,
                                   0.2, FALSE, 0.0, 0.0);
    }
  }

  self->search_current_index = index;
  status = g_strdup_printf("%d/%u", index + 1, self->search_matches->len);
  gtk_label_set_text(GTK_LABEL(self->lbl_search_status), status);
  g_free(status);
}

static void update_search_matches(MarkydWindow *self) {
  const gchar *query;
  GtkTextIter iter;
  GtkTextIter match_start;
  GtkTextIter match_end;
  GtkTextIter end;

  if (!self || !self->editor || !self->editor->buffer || !self->search_entry) {
    return;
  }

  query = gtk_entry_get_text(GTK_ENTRY(self->search_entry));
  clear_search_matches(self);

  if (!query || query[0] == '\0') {
    return;
  }

  ensure_search_tags(self);
  gtk_text_buffer_get_start_iter(self->editor->buffer, &iter);
  gtk_text_buffer_get_end_iter(self->editor->buffer, &end);

  while (gtk_text_iter_forward_search(&iter, query,
                                      GTK_TEXT_SEARCH_CASE_INSENSITIVE |
                                          GTK_TEXT_SEARCH_TEXT_ONLY,
                                      &match_start, &match_end, &end)) {
    SearchMatch match = {gtk_text_iter_get_offset(&match_start),
                         gtk_text_iter_get_offset(&match_end), NULL, -1, -1};
    gtk_text_buffer_apply_tag_by_name(self->editor->buffer, TAG_SEARCH_MATCH,
                                      &match_start, &match_end);
    resolve_table_match_location(self, match.start_offset, match.end_offset,
                                 &match.table_anchor, &match.table_row,
                                 &match.table_col);
    g_array_append_val(self->search_matches, match);
    iter = match_end;
  }

  if (self->search_matches->len == 0) {
    gtk_label_set_text(GTK_LABEL(self->lbl_search_status), "0 matches");
    return;
  }

  gtk_widget_set_sensitive(self->btn_search_prev, TRUE);
  gtk_widget_set_sensitive(self->btn_search_next, TRUE);
  apply_table_search_match_highlight(self);
  jump_to_search_match(self, 0, TRUE);
}

static void show_search_ui(MarkydWindow *self) {
  if (!self || !self->search_revealer || !self->search_entry) {
    return;
  }

  gtk_revealer_set_reveal_child(GTK_REVEALER(self->search_revealer), TRUE);
  gtk_widget_grab_focus(self->search_entry);
  gtk_editable_select_region(GTK_EDITABLE(self->search_entry), 0, -1);

  if (gtk_entry_get_text_length(GTK_ENTRY(self->search_entry)) > 0) {
    update_search_matches(self);
  }
}

static void hide_search_ui(MarkydWindow *self) {
  if (!self || !self->search_revealer || !self->search_entry) {
    return;
  }

  gtk_revealer_set_reveal_child(GTK_REVEALER(self->search_revealer), FALSE);
  gtk_entry_set_text(GTK_ENTRY(self->search_entry), "");
  clear_search_matches(self);
  markyd_editor_focus(self->editor);
}

static void on_search_clicked(GtkButton *button, gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;

  (void)button;
  if (!self || !self->search_revealer) {
    return;
  }
  if (gtk_revealer_get_reveal_child(GTK_REVEALER(self->search_revealer))) {
    hide_search_ui(self);
  } else {
    show_search_ui(self);
  }
}

static void on_search_changed(GtkEditable *editable, gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  (void)editable;
  update_search_matches(self);
}

static void on_search_prev_clicked(GtkButton *button, gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  gint index;

  (void)button;

  if (!self || !self->search_matches || self->search_matches->len == 0) {
    return;
  }

  index = self->search_current_index - 1;
  if (index < 0) {
    index = (gint)self->search_matches->len - 1;
  }
  jump_to_search_match(self, index, TRUE);
}

static void on_search_next_clicked(GtkButton *button, gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  gint index;

  (void)button;

  if (!self || !self->search_matches || self->search_matches->len == 0) {
    return;
  }

  index = self->search_current_index + 1;
  if (index >= (gint)self->search_matches->len) {
    index = 0;
  }
  jump_to_search_match(self, index, TRUE);
}

static gboolean on_search_entry_key_press(GtkWidget *widget, GdkEventKey *event,
                                          gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  gboolean shift_pressed;

  (void)widget;

  if (!event) {
    return FALSE;
  }

  shift_pressed = (event->state & GDK_SHIFT_MASK) != 0;
  if (event->keyval == GDK_KEY_Return || event->keyval == GDK_KEY_KP_Enter) {
    if (shift_pressed) {
      on_search_prev_clicked(NULL, self);
    } else {
      on_search_next_clicked(NULL, self);
    }
    return TRUE;
  }

  if (event->keyval == GDK_KEY_Escape) {
    hide_search_ui(self);
    return TRUE;
  }

  return FALSE;
}

static void on_editor_buffer_changed(GtkTextBuffer *buffer, gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  (void)buffer;

  if (!self || !self->search_revealer || !self->search_entry) {
    return;
  }

  if (!gtk_revealer_get_reveal_child(GTK_REVEALER(self->search_revealer))) {
    return;
  }

  if (gtk_entry_get_text_length(GTK_ENTRY(self->search_entry)) == 0) {
    clear_search_matches(self);
    return;
  }

  update_search_matches(self);
}

static void setup_file_drop_target(GtkWidget *widget, MarkydWindow *self) {
  GtkTargetEntry targets[] = {{"text/uri-list", 0, 0}};

  gtk_drag_dest_set(widget, GTK_DEST_DEFAULT_ALL, targets, 1, GDK_ACTION_COPY);
  g_signal_connect(widget, "drag-data-received",
                   G_CALLBACK(on_drag_data_received), self);
}

MarkydWindow *markyd_window_new(MarkydApp *app) {
  MarkydWindow *self = g_new0(MarkydWindow, 1);
  GtkWidget *left_buttons;
  GtkWidget *main_box;
  GtkWidget *search_box;

  self->app = app;

  self->window = gtk_application_window_new(app->gtk_app);
  gtk_style_context_add_class(gtk_widget_get_style_context(self->window),
                              "viewmd-main-window");
  g_object_add_weak_pointer(G_OBJECT(self->window), (gpointer *)&self->window);
  g_signal_connect(self->window, "destroy", G_CALLBACK(on_window_destroyed),
                   self);
  gtk_window_set_title(GTK_WINDOW(self->window), "ViewMD");

  gtk_window_set_default_size(GTK_WINDOW(self->window), config->window_width,
                              config->window_height);

  if (config->window_x >= 0 && config->window_y >= 0) {
    gtk_window_move(GTK_WINDOW(self->window), config->window_x,
                    config->window_y);
  }

  if (geometry_debug_enabled()) {
    g_printerr("ViewMD geometry init: x=%d y=%d w=%d h=%d maximized=%d\n",
               config->window_x, config->window_y, config->window_width,
               config->window_height, config->window_maximized);
  }

  if (config->window_maximized) {
    gtk_window_maximize(GTK_WINDOW(self->window));
  }

  g_signal_connect(self->window, "key-press-event",
                   G_CALLBACK(on_key_press_event), self);
  g_signal_connect(self->window, "configure-event",
                   G_CALLBACK(on_configure_event), self);
  g_signal_connect(self->window, "window-state-event",
                   G_CALLBACK(on_window_state_event), self);

  setup_file_drop_target(self->window, self);

  self->header_bar = gtk_header_bar_new();
  gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(self->header_bar), TRUE);
  gtk_window_set_titlebar(GTK_WINDOW(self->window), self->header_bar);

  self->lbl_title = gtk_label_new("ViewMD");
  gtk_widget_set_halign(self->lbl_title, GTK_ALIGN_CENTER);
  gtk_header_bar_set_custom_title(GTK_HEADER_BAR(self->header_bar),
                                  self->lbl_title);

  self->btn_open =
      gtk_button_new_from_icon_name("document-open-symbolic", GTK_ICON_SIZE_BUTTON);
  gtk_widget_set_tooltip_text(self->btn_open, "Open a markdown document (Ctrl+O)");
  g_signal_connect(self->btn_open, "clicked", G_CALLBACK(on_open_clicked), self);

  self->btn_refresh =
      gtk_button_new_from_icon_name("view-refresh-symbolic", GTK_ICON_SIZE_BUTTON);
  gtk_widget_set_tooltip_text(self->btn_refresh, "Reload document (F5)");
  g_signal_connect(self->btn_refresh, "clicked", G_CALLBACK(on_refresh_clicked),
                   self);

  self->btn_search =
      gtk_button_new_from_icon_name("edit-find-symbolic", GTK_ICON_SIZE_BUTTON);
  gtk_widget_set_tooltip_text(self->btn_search, "Find in document (Ctrl+F)");
  g_signal_connect(self->btn_search, "clicked", G_CALLBACK(on_search_clicked),
                   self);

  self->btn_settings =
      gtk_button_new_from_icon_name("emblem-system-symbolic", GTK_ICON_SIZE_BUTTON);
  gtk_widget_set_tooltip_text(self->btn_settings, "Settings");
  g_signal_connect(self->btn_settings, "clicked", G_CALLBACK(on_settings_clicked),
                   self);

  left_buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_box_pack_start(GTK_BOX(left_buttons), self->btn_open, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(left_buttons), self->btn_refresh, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(left_buttons), self->btn_search, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(left_buttons), self->btn_settings, FALSE, FALSE, 0);
  gtk_header_bar_pack_start(GTK_HEADER_BAR(self->header_bar), left_buttons);

  main_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_container_add(GTK_CONTAINER(self->window), main_box);

  self->search_revealer = gtk_revealer_new();
  gtk_revealer_set_transition_type(GTK_REVEALER(self->search_revealer),
                                   GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN);
  gtk_revealer_set_reveal_child(GTK_REVEALER(self->search_revealer), FALSE);
  gtk_box_pack_start(GTK_BOX(main_box), self->search_revealer, FALSE, FALSE, 0);

  search_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_margin_top(search_box, 6);
  gtk_widget_set_margin_bottom(search_box, 6);
  gtk_widget_set_margin_start(search_box, 8);
  gtk_widget_set_margin_end(search_box, 8);
  gtk_container_add(GTK_CONTAINER(self->search_revealer), search_box);

  self->search_entry = gtk_search_entry_new();
  gtk_widget_set_hexpand(self->search_entry, TRUE);
  gtk_widget_set_tooltip_text(self->search_entry, "Find in document");
  g_signal_connect(self->search_entry, "changed", G_CALLBACK(on_search_changed),
                   self);
  g_signal_connect(self->search_entry, "key-press-event",
                   G_CALLBACK(on_search_entry_key_press), self);
  gtk_box_pack_start(GTK_BOX(search_box), self->search_entry, TRUE, TRUE, 0);

  self->btn_search_prev =
      gtk_button_new_from_icon_name("go-up-symbolic", GTK_ICON_SIZE_BUTTON);
  gtk_widget_set_tooltip_text(self->btn_search_prev, "Previous Match");
  g_signal_connect(self->btn_search_prev, "clicked",
                   G_CALLBACK(on_search_prev_clicked), self);
  gtk_widget_set_sensitive(self->btn_search_prev, FALSE);
  gtk_box_pack_start(GTK_BOX(search_box), self->btn_search_prev, FALSE, FALSE, 0);

  self->btn_search_next =
      gtk_button_new_from_icon_name("go-down-symbolic", GTK_ICON_SIZE_BUTTON);
  gtk_widget_set_tooltip_text(self->btn_search_next, "Next Match");
  g_signal_connect(self->btn_search_next, "clicked",
                   G_CALLBACK(on_search_next_clicked), self);
  gtk_widget_set_sensitive(self->btn_search_next, FALSE);
  gtk_box_pack_start(GTK_BOX(search_box), self->btn_search_next, FALSE, FALSE, 0);

  self->lbl_search_status = gtk_label_new("");
  gtk_widget_set_halign(self->lbl_search_status, GTK_ALIGN_END);
  gtk_box_pack_start(GTK_BOX(search_box), self->lbl_search_status, FALSE, FALSE, 0);

  self->scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(self->scroll),
                                 GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  gtk_box_pack_start(GTK_BOX(main_box), self->scroll, TRUE, TRUE, 0);

  self->editor = markyd_editor_new(app);
  gtk_container_add(GTK_CONTAINER(self->scroll),
                    markyd_editor_get_widget(self->editor));
  g_signal_connect(self->editor->text_view, "scroll-event",
                   G_CALLBACK(on_text_view_scroll), self);
  g_signal_connect(self->editor->text_view, "style-updated",
                   G_CALLBACK(on_window_text_view_style_updated), self);

  /* The text view registers its own drop target (text/plain), stealing file
     drops in the document area from the window; let the window handle them.
     gtk_drag_dest_unset warns unless the widget is currently a destination,
     so only unset what was set. */
  if (gtk_drag_dest_get_target_list(self->editor->text_view) != NULL) {
    gtk_drag_dest_unset(self->editor->text_view);
  }
  if (gtk_drag_dest_get_target_list(self->scroll) != NULL) {
    gtk_drag_dest_unset(self->scroll);
  }
  self->search_matches = g_array_new(FALSE, FALSE, sizeof(SearchMatch));
  self->search_current_index = -1;
  g_signal_connect(self->editor->buffer, "changed",
                   G_CALLBACK(on_editor_buffer_changed), self);
  ensure_search_tags(self);

  markyd_window_apply_css(self);

  gtk_widget_show_all(self->window);

  return self;
}

static gdouble rgba_luminance(const GdkRGBA *rgba) {
  return 0.2126 * rgba->red + 0.7152 * rgba->green + 0.0722 * rgba->blue;
}

static gboolean style_context_get_opaque_bg(GtkStyleContext *ctx,
                                            GdkRGBA *out) {
  GdkRGBA *bg = NULL;
  gboolean ok = FALSE;

  if (!ctx || !out) {
    return FALSE;
  }

  gtk_style_context_get(ctx, GTK_STATE_FLAG_NORMAL,
                        GTK_STYLE_PROPERTY_BACKGROUND_COLOR, &bg, NULL);
  if (bg) {
    if (bg->alpha > 0.01) {
      *out = *bg;
      ok = TRUE;
    }
    gdk_rgba_free(bg);
  }
  return ok;
}

static gboolean detect_system_theme_dark(MarkydWindow *self, GdkRGBA *out_bg,
                                         gboolean *has_bg, GdkRGBA *out_fg,
                                         gboolean *has_fg) {
  GtkWidget *text_view =
      (self && self->editor) ? markyd_editor_get_widget(self->editor) : NULL;
  GtkStyleContext *tv_ctx =
      text_view ? gtk_widget_get_style_context(text_view) : NULL;
  GtkStyleContext *win_ctx =
      (self && self->window) ? gtk_widget_get_style_context(self->window) : NULL;
  GdkRGBA bg = {0};
  GdkRGBA fg = {0};
  gboolean found_bg = FALSE;
  gboolean found_fg = FALSE;

  if (tv_ctx) {
    gtk_style_context_get_color(tv_ctx, GTK_STATE_FLAG_NORMAL, &fg);
    if (fg.alpha > 0.01) {
      found_fg = TRUE;
    }
  }

  /* Prefer computed text-view background so themes without optional symbolic
   * colors (like theme_base_color) still resolve reliably. */
  if (style_context_get_opaque_bg(tv_ctx, &bg)) {
    found_bg = TRUE;
  } else if (tv_ctx &&
             gtk_style_context_lookup_color(tv_ctx, "theme_base_color", &bg) &&
             bg.alpha > 0.01) {
    found_bg = TRUE;
  } else if (style_context_get_opaque_bg(win_ctx, &bg)) {
    found_bg = TRUE;
  } else if (tv_ctx &&
             gtk_style_context_lookup_color(tv_ctx, "theme_bg_color", &bg) &&
             bg.alpha > 0.01) {
    found_bg = TRUE;
  }

  if (out_bg && found_bg) {
    *out_bg = bg;
  }
  if (has_bg) {
    *has_bg = found_bg;
  }
  if (out_fg && found_fg) {
    *out_fg = fg;
  }
  if (has_fg) {
    *has_fg = found_fg;
  }

  if (found_bg) {
    return rgba_luminance(&bg) < 0.5;
  }
  /* If no opaque background could be determined, infer from text luminance. */
  if (found_fg) {
    return rgba_luminance(&fg) >= 0.5;
  }
  return FALSE;
}

gboolean markyd_window_is_system_theme_dark(MarkydWindow *self) {
  if (!self) {
    return FALSE;
  }
  if (self->system_theme_known) {
    return self->system_theme_is_dark;
  }
  return detect_system_theme_dark(self, NULL, NULL, NULL, NULL);
}

static void on_window_text_view_style_updated(GtkWidget *widget,
                                              gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  gboolean dark;

  (void)widget;
  if (!self || self->updating_theme || !config ||
      !config_is_system_theme(config->theme)) {
    return;
  }

  dark = detect_system_theme_dark(self, NULL, NULL, NULL, NULL);
  if (!self->system_theme_known || dark != self->system_theme_is_dark) {
    markyd_window_apply_css(self);
  }
}

void markyd_window_apply_css(MarkydWindow *self) {
  const MarkydTheme *resolved;
  gboolean is_system;
  gboolean system_dark = TRUE;
  GdkRGBA sys_bg = {0};
  GdkRGBA sys_fg = {0};
  gboolean has_bg = FALSE;
  gboolean has_fg = FALSE;
  gchar *css_str;

  if (!self || !config) {
    return;
  }

  self->updating_theme = TRUE;

  if (self->css_provider) {
    gtk_style_context_remove_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(self->css_provider));
    g_clear_object(&self->css_provider);
  }

  is_system = config_is_system_theme(config->theme);
  if (is_system) {
    system_dark =
        detect_system_theme_dark(self, &sys_bg, &has_bg, &sys_fg, &has_fg);
    self->system_theme_known = TRUE;
    self->system_theme_is_dark = system_dark;
  } else {
    self->system_theme_known = FALSE;
  }

  resolved = config_resolve_theme(config->theme, system_dark);
  self->css_provider = gtk_css_provider_new();

  if (is_system) {
    gchar *table_bg =
        has_bg ? rgba_to_hex(&sys_bg) : g_strdup(resolved->table_bg);
    gchar *table_fg =
        has_fg ? rgba_to_hex(&sys_fg) : g_strdup(resolved->table_fg);
    css_str = g_strdup_printf(
        "textview {"
        "  font-family: '%s', 'Inter', 'Noto Sans', sans-serif;"
        "  font-size: %dpt;"
        "  padding: 0px;"
        "}"
        "window.viewmd-main-window scrolledwindow {"
        "  border: none;"
        "}"
        ".viewmd-table-cell {"
        "  background-color: %s;"
        "  border-style: solid;"
        "  border-width: 1px;"
        "  border-color: %s;"
        "}"
        ".viewmd-table-header-cell {"
        "  background-color: %s;"
        "}"
        ".viewmd-table-cell label {"
        "  color: %s;"
        "}"
        ".viewmd-table-cell label:link {"
        "  color: %s;"
        "}"
        ".viewmd-table-cell." VIEWMD_TABLE_CELL_MATCH_CLASS " {"
        "  background-color: %s;"
        "}"
        ".viewmd-table-cell." VIEWMD_TABLE_CELL_MATCH_CLASS " label {"
        "  color: %s;"
        "}"
        ".viewmd-table-cell." VIEWMD_TABLE_CELL_CURRENT_CLASS " {"
        "  background-color: %s;"
        "}"
        ".viewmd-table-cell." VIEWMD_TABLE_CELL_CURRENT_CLASS " label {"
        "  color: %s;"
        "}",
        config->font_family, config->font_size, table_bg, resolved->table_border,
        resolved->table_header_bg, table_fg, resolved->link_fg,
        resolved->search_match_bg, resolved->search_match_fg,
        resolved->search_current_bg, resolved->search_current_fg);
    g_free(table_bg);
    g_free(table_fg);
  } else {
    css_str = g_strdup_printf(
        "textview {"
        "  font-family: '%s', 'Inter', 'Noto Sans', sans-serif;"
        "  font-size: %dpt;"
        "  padding: 0px;"
        "  background-color: %s;"
        "  color: %s;"
        "  caret-color: %s;"
        "}"
        "textview text {"
        "  background-color: %s;"
        "  color: %s;"
        "  caret-color: %s;"
        "}"
        "textview text selection {"
        "  background-color: %s;"
        "}"
        "window.viewmd-main-window scrolledwindow {"
        "  background-color: %s;"
        "  border: none;"
        "}"
        "window.viewmd-main-window {"
        "  background-color: %s;"
        "}"
        ".viewmd-table-cell {"
        "  background-color: %s;"
        "  border-style: solid;"
        "  border-width: 1px;"
        "  border-color: %s;"
        "}"
        ".viewmd-table-header-cell {"
        "  background-color: %s;"
        "}"
        ".viewmd-table-cell label {"
        "  color: %s;"
        "}"
        ".viewmd-table-cell label:link {"
        "  color: %s;"
        "}"
        ".viewmd-table-cell." VIEWMD_TABLE_CELL_MATCH_CLASS " {"
        "  background-color: %s;"
        "}"
        ".viewmd-table-cell." VIEWMD_TABLE_CELL_MATCH_CLASS " label {"
        "  color: %s;"
        "}"
        ".viewmd-table-cell." VIEWMD_TABLE_CELL_CURRENT_CLASS " {"
        "  background-color: %s;"
        "}"
        ".viewmd-table-cell." VIEWMD_TABLE_CELL_CURRENT_CLASS " label {"
        "  color: %s;"
        "}",
        config->font_family, config->font_size, resolved->bg, resolved->fg,
        resolved->fg, resolved->bg, resolved->fg, resolved->fg,
        resolved->sel_bg, resolved->bg, resolved->bg, resolved->table_bg,
        resolved->table_border, resolved->table_header_bg, resolved->table_fg,
        resolved->link_fg, resolved->search_match_bg, resolved->search_match_fg,
        resolved->search_current_bg, resolved->search_current_fg);
  }

  gtk_css_provider_load_from_data(self->css_provider, css_str, -1, NULL);
  g_free(css_str);

  gtk_style_context_add_provider_for_screen(
      gdk_screen_get_default(), GTK_STYLE_PROVIDER(self->css_provider),
      GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

  update_search_tag_styles(self, resolved->search_match_bg,
                           resolved->search_match_fg,
                           resolved->search_current_bg,
                           resolved->search_current_fg);

  if (self->editor && self->editor->buffer) {
    markdown_update_theme_tags(self->editor->buffer, system_dark);
  }

  self->updating_theme = FALSE;
}

void markyd_window_free(MarkydWindow *self) {
  if (!self)
    return;

  if (self->css_provider) {
    gtk_style_context_remove_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(self->css_provider));
    g_clear_object(&self->css_provider);
  }

  if (self->editor) {
    if (self->editor->text_view) {
      g_signal_handlers_disconnect_by_data(self->editor->text_view, self);
    }
    if (self->editor->buffer) {
      g_signal_handlers_disconnect_by_data(self->editor->buffer, self);
    }
  }

  if (self->search_matches) {
    g_array_free(self->search_matches, TRUE);
    self->search_matches = NULL;
  }

  if (self->editor) {
    markyd_editor_free(self->editor);
  }

  if (self->window) {
    gtk_widget_destroy(self->window);
    self->window = NULL;
  }

  g_free(self);
}

void markyd_window_show(MarkydWindow *self) {
  gtk_widget_show(self->window);
  if (!config->window_maximized && config->window_x >= 0 && config->window_y >= 0) {
    gtk_window_move(GTK_WINDOW(self->window), config->window_x, config->window_y);
  }
  gtk_window_present(GTK_WINDOW(self->window));
}

void markyd_window_hide(MarkydWindow *self) { gtk_widget_hide(self->window); }

void markyd_window_toggle(MarkydWindow *self) {
  if (markyd_window_is_visible(self)) {
    markyd_window_hide(self);
  } else {
    markyd_window_show(self);
  }
}

gboolean markyd_window_is_visible(MarkydWindow *self) {
  return gtk_widget_get_visible(self->window);
}

static void on_open_clicked(GtkButton *button, gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  GtkWidget *dialog;
  GtkFileFilter *md_filter;
  gint response;

  (void)button;

  dialog = gtk_file_chooser_dialog_new(
      "Open Markdown Document", GTK_WINDOW(self->window),
      GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL, "_Open",
      GTK_RESPONSE_ACCEPT, NULL);

  md_filter = gtk_file_filter_new();
  gtk_file_filter_set_name(md_filter, "Markdown files (*.md, *.markdown)");
  gtk_file_filter_add_pattern(md_filter, "*.md");
  gtk_file_filter_add_pattern(md_filter, "*.markdown");
  gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), md_filter);

  md_filter = gtk_file_filter_new();
  gtk_file_filter_set_name(md_filter, "All files");
  gtk_file_filter_add_pattern(md_filter, "*");
  gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), md_filter);

  response = gtk_dialog_run(GTK_DIALOG(dialog));
  if (response == GTK_RESPONSE_ACCEPT) {
    gchar *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
    if (path) {
      if (!markyd_app_open_file(self->app, path)) {
        GtkWidget *error_dialog = gtk_message_dialog_new(
            GTK_WINDOW(self->window),
            GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_ERROR,
            GTK_BUTTONS_CLOSE, "Failed to open document");
        gtk_message_dialog_format_secondary_text(
            GTK_MESSAGE_DIALOG(error_dialog), "%s", path);
        gtk_dialog_run(GTK_DIALOG(error_dialog));
        gtk_widget_destroy(error_dialog);
      }
      g_free(path);
    }
  }

  gtk_widget_destroy(dialog);
}

static void on_refresh_clicked(GtkButton *button, gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  const gchar *current;
  gchar *path;

  (void)button;

  current = markyd_app_get_current_path(self->app);
  if (!current || current[0] == '\0') {
    return;
  }

  path = g_strdup(current);
  if (!markyd_app_open_file(self->app, path)) {
    GtkWidget *error_dialog = gtk_message_dialog_new(
        GTK_WINDOW(self->window),
        GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_ERROR,
        GTK_BUTTONS_CLOSE, "Failed to reload document");
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(error_dialog),
                                             "%s", path);
    gtk_dialog_run(GTK_DIALOG(error_dialog));
    gtk_widget_destroy(error_dialog);
  }
  g_free(path);
}

static void apply_live_appearance(MarkydWindow *self) {
  if (!self) {
    return;
  }
  markyd_window_apply_css(self);
}

static void on_settings_clicked(GtkButton *button, gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  SettingsDialogCtx ctx = {0};
  GtkWidget *dialog;
  gint response;

  (void)button;

  ctx.window = self;
  ctx.orig_theme = g_strdup(config->theme);
  ctx.orig_font_family = g_strdup(config->font_family);
  ctx.orig_font_size = config->font_size;
  ctx.orig_h1_color = g_strdup(config->h1_color);
  ctx.orig_h2_color = g_strdup(config->h2_color);
  ctx.orig_h3_color = g_strdup(config->h3_color);
  ctx.orig_list_bullet_color = g_strdup(config->list_bullet_color);

  dialog = create_settings_dialog(self->app, &ctx);
  response = gtk_dialog_run(GTK_DIALOG(dialog));

  if (response == GTK_RESPONSE_APPLY || response == GTK_RESPONSE_OK) {
    GtkWidget *toggle = g_object_get_data(G_OBJECT(dialog), AUTO_RELOAD_TOGGLE_DATA);
    config->auto_reload = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(toggle));
    toggle = g_object_get_data(G_OBJECT(dialog), HIDE_FRONT_MATTER_TOGGLE_DATA);
    config->hide_front_matter =
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(toggle));
    toggle = g_object_get_data(G_OBJECT(dialog), LOAD_REMOTE_IMAGES_TOGGLE_DATA);
    config->load_remote_images =
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(toggle));
    markyd_app_update_file_watch(self->app);
    config_save(config);
    apply_live_appearance(self);
    markyd_editor_refresh(self->editor);
  } else {
    g_free(config->theme);
    config->theme = g_strdup(ctx.orig_theme);
    g_free(config->font_family);
    config->font_family = g_strdup(ctx.orig_font_family);
    config->font_size = ctx.orig_font_size;
    g_free(config->h1_color);
    config->h1_color = g_strdup(ctx.orig_h1_color);
    g_free(config->h2_color);
    config->h2_color = g_strdup(ctx.orig_h2_color);
    g_free(config->h3_color);
    config->h3_color = g_strdup(ctx.orig_h3_color);
    g_free(config->list_bullet_color);
    config->list_bullet_color = g_strdup(ctx.orig_list_bullet_color);
    apply_live_appearance(self);
  }

  gtk_widget_destroy(dialog);
  g_free(ctx.orig_theme);
  g_free(ctx.orig_font_family);
  g_free(ctx.orig_h1_color);
  g_free(ctx.orig_h2_color);
  g_free(ctx.orig_h3_color);
  g_free(ctx.orig_list_bullet_color);
}

static gboolean on_text_view_scroll(GtkWidget *widget, GdkEventScroll *event,
                                    gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  gboolean zoom_in;
  gint new_size;

  (void)widget;
  /* Font size is only adjusted on Ctrl+Scroll. */
  if (!self || !event || (event->state & GDK_CONTROL_MASK) == 0) {
    if (self) {
      /* Do not carry a partial smooth-scroll delta into the next gesture. */
      self->zoom_accumulator = 0.0;
    }
    return FALSE;
  }

  if (event->direction == GDK_SCROLL_SMOOTH) {
    /* Touchpads emit many small smooth deltas. Accumulate them, so the font
       steps once per unit of scroll distance instead of once per event. */
    self->zoom_accumulator += event->delta_y;
    if (self->zoom_accumulator <= -1.0) {
      zoom_in = TRUE;
      self->zoom_accumulator = 0.0;
    } else if (self->zoom_accumulator >= 1.0) {
      zoom_in = FALSE;
      self->zoom_accumulator = 0.0;
    } else {
      return TRUE;
    }
  } else if (event->direction == GDK_SCROLL_UP) {
    zoom_in = TRUE;
    self->zoom_accumulator = 0.0;
  } else if (event->direction == GDK_SCROLL_DOWN) {
    zoom_in = FALSE;
    self->zoom_accumulator = 0.0;
  } else {
    return FALSE;
  }

  new_size = config->font_size + (zoom_in ? 1 : -1);
  if (new_size < 8) {
    new_size = 8;
  }
  if (new_size > 48) {
    new_size = 48;
  }

  if (new_size != config->font_size) {
    config->font_size = new_size;
    markyd_window_apply_css(self);
  }
  return TRUE;
}

static void on_drag_data_received(GtkWidget *widget, GdkDragContext *context,
                                  gint x, gint y, GtkSelectionData *data,
                                  guint info, guint time,
                                  gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  gchar **uris;
  gchar **uri;

  (void)widget;
  (void)x;
  (void)y;
  (void)info;

  uris = gtk_selection_data_get_uris(data);
  if (!uris) {
    gtk_drag_finish(context, FALSE, FALSE, time);
    return;
  }
  for (uri = uris; *uri != NULL; uri++) {
    gchar *path = g_filename_from_uri(*uri, NULL, NULL);
    if (!path) {
      continue;
    }
    markyd_app_open_file(self->app, path);
    g_free(path);
  }
  g_strfreev(uris);
  gtk_drag_finish(context, TRUE, FALSE, time);
}

static gboolean on_key_press_event(GtkWidget *widget, GdkEventKey *event,
                                   gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;

  if (!event || !self) {
    return FALSE;
  }

  if ((event->state & GDK_CONTROL_MASK) != 0 &&
      (event->keyval == GDK_KEY_w || event->keyval == GDK_KEY_W)) {
    gtk_window_close(GTK_WINDOW(widget));
    return TRUE;
  }

  if ((event->state & GDK_CONTROL_MASK) != 0 &&
      (event->keyval == GDK_KEY_q || event->keyval == GDK_KEY_Q)) {
    gtk_window_close(GTK_WINDOW(widget));
    return TRUE;
  }

  if ((event->state & GDK_CONTROL_MASK) != 0 &&
      (event->keyval == GDK_KEY_o || event->keyval == GDK_KEY_O)) {
    on_open_clicked(NULL, self);
    return TRUE;
  }

  if ((event->state & GDK_CONTROL_MASK) != 0 &&
      (event->keyval == GDK_KEY_f || event->keyval == GDK_KEY_F)) {
    show_search_ui(self);
    return TRUE;
  }

  if (event->keyval == GDK_KEY_F5) {
    on_refresh_clicked(NULL, self);
    return TRUE;
  }

  if (event->keyval == GDK_KEY_Escape &&
      self->search_revealer &&
      gtk_revealer_get_reveal_child(GTK_REVEALER(self->search_revealer))) {
    hide_search_ui(self);
    return TRUE;
  }

  if (event->keyval == GDK_KEY_Escape) {
    gtk_window_close(GTK_WINDOW(widget));
    return TRUE;
  }

  if (event->keyval == GDK_KEY_Home || event->keyval == GDK_KEY_KP_Home) {
    if (self->editor && self->editor->buffer && self->editor->text_view) {
      GtkTextIter start;
      GtkAdjustment *hadj = NULL;
      GtkAdjustment *vadj = NULL;

      gtk_text_buffer_get_start_iter(self->editor->buffer, &start);
      gtk_text_buffer_place_cursor(self->editor->buffer, &start);
      gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(self->editor->text_view), &start,
                                   0.0, FALSE, 0.0, 0.0);

      if (self->scroll) {
        hadj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(self->scroll));
        vadj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(self->scroll));
      }
      if (hadj) {
        gtk_adjustment_set_value(hadj, gtk_adjustment_get_lower(hadj));
      }
      if (vadj) {
        gtk_adjustment_set_value(vadj, gtk_adjustment_get_lower(vadj));
      }
    }
    return TRUE;
  }

  return FALSE;
}

static gboolean on_configure_event(GtkWidget *widget, GdkEventConfigure *event,
                                   gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  (void)self;

  GdkWindow *gdk_window = gtk_widget_get_window(widget);
  if (gdk_window) {
    GdkWindowState state = gdk_window_get_state(gdk_window);
    if (state & GDK_WINDOW_STATE_MAXIMIZED) {
      return FALSE;
    }
  } else if (config->window_maximized) {
    return FALSE;
  }

  {
    gint x, y;
    gint width, height;
    gint gtk_w = 0, gtk_h = 0;
    GdkRectangle frame_extents;
    gboolean have_extents = FALSE;

    gtk_window_get_position(GTK_WINDOW(widget), &x, &y);
    config->window_x = x;
    config->window_y = y;

    gtk_window_get_size(GTK_WINDOW(widget), &gtk_w, &gtk_h);

    width = gtk_w > 0 ? gtk_w : event->width;
    height = gtk_h > 0 ? gtk_h : event->height;

    if (gdk_window) {
      gdk_window_get_frame_extents(gdk_window, &frame_extents);
      have_extents = TRUE;
    }

    config->window_width = width;
    config->window_height = height;

    if (geometry_debug_enabled()) {
      if (have_extents) {
        g_printerr(
            "ViewMD configure: event=%dx%d gtk=%dx%d saved=%dx%d frame=%dx%d at (%d,%d)\n",
            event->width, event->height, gtk_w, gtk_h, width, height,
            frame_extents.width, frame_extents.height, x, y);
      } else {
        g_printerr("ViewMD configure: event=%dx%d gtk=%dx%d saved=%dx%d at (%d,%d)\n",
                   event->width, event->height, gtk_w, gtk_h, width, height, x,
                   y);
      }
      g_printerr("ViewMD saved: x=%d y=%d w=%d h=%d\n", config->window_x,
                 config->window_y, config->window_width, config->window_height);
    }
  }

  return FALSE;
}

static void on_window_destroyed(GtkWidget *widget, gpointer user_data) {
  MarkydWindow *self = (MarkydWindow *)user_data;
  (void)widget;
  if (self) {
    self->window = NULL;
  }
}

static gboolean on_window_state_event(GtkWidget *widget,
                                      GdkEventWindowState *event,
                                      gpointer user_data) {
  (void)widget;
  (void)user_data;

  config->window_maximized =
      (event->new_window_state & GDK_WINDOW_STATE_MAXIMIZED) != 0;

  return FALSE;
}

static void on_font_size_changed(GtkSpinButton *spin, gpointer user_data) {
  SettingsDialogCtx *ctx = (SettingsDialogCtx *)user_data;
  if (!ctx || ctx->updating_controls) {
    return;
  }
  config->font_size = gtk_spin_button_get_value_as_int(spin);
  apply_live_appearance(ctx->window);
}

static void on_font_family_changed(GtkComboBoxText *combo, gpointer user_data) {
  SettingsDialogCtx *ctx = (SettingsDialogCtx *)user_data;
  if (!ctx || ctx->updating_controls) {
    return;
  }
  g_free(config->font_family);
  config->font_family = gtk_combo_box_text_get_active_text(combo);
  apply_live_appearance(ctx->window);
}

static void on_theme_changed(GtkComboBoxText *combo, gpointer user_data) {
  SettingsDialogCtx *ctx = (SettingsDialogCtx *)user_data;
  const gchar *theme_id;

  if (!ctx || ctx->updating_controls) {
    return;
  }

  theme_id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));
  if (!theme_id || theme_id[0] == '\0') {
    return;
  }

  g_free(config->theme);
  config->theme = g_strdup(theme_id);
  if (config_is_system_theme(theme_id) && ctx->window) {
    markyd_window_apply_css(ctx->window);
    config_apply_theme_accents(
        config, ctx->window->system_theme_is_dark ? "dark" : "light");
  } else {
    config_apply_theme_accents(config, theme_id);
  }

  ctx->updating_controls = TRUE;
  if (ctx->h1_color_btn) {
    init_color_button(GTK_COLOR_BUTTON(ctx->h1_color_btn), config->h1_color);
  }
  if (ctx->h2_color_btn) {
    init_color_button(GTK_COLOR_BUTTON(ctx->h2_color_btn), config->h2_color);
  }
  if (ctx->h3_color_btn) {
    init_color_button(GTK_COLOR_BUTTON(ctx->h3_color_btn), config->h3_color);
  }
  if (ctx->bullet_color_btn) {
    init_color_button(GTK_COLOR_BUTTON(ctx->bullet_color_btn),
                      config->list_bullet_color);
  }
  ctx->updating_controls = FALSE;

  apply_live_appearance(ctx->window);
}

static gchar *rgba_to_hex(const GdkRGBA *rgba) {
  guint r = (guint)(CLAMP(rgba->red, 0.0, 1.0) * 255.0 + 0.5);
  guint g = (guint)(CLAMP(rgba->green, 0.0, 1.0) * 255.0 + 0.5);
  guint b = (guint)(CLAMP(rgba->blue, 0.0, 1.0) * 255.0 + 0.5);
  return g_strdup_printf("#%02X%02X%02X", r, g, b);
}

static void init_color_button(GtkColorButton *btn, const gchar *color_str) {
  GdkRGBA rgba;
  if (color_str && gdk_rgba_parse(&rgba, color_str)) {
    gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(btn), &rgba);
  }
}

static void on_color_set(GtkColorButton *btn, gpointer user_data) {
  SettingsDialogCtx *ctx = (SettingsDialogCtx *)user_data;
  gchar **target;
  GdkRGBA rgba;

  if (!ctx || ctx->updating_controls) {
    return;
  }

  target = (gchar **)g_object_get_data(G_OBJECT(btn), COLOR_TARGET_DATA);
  if (!target) {
    return;
  }

  gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(btn), &rgba);
  g_free(*target);
  *target = rgba_to_hex(&rgba);
  apply_live_appearance(ctx->window);
}

static GtkWidget *create_settings_dialog(MarkydApp *app,
                                         SettingsDialogCtx *ctx) {
  GtkWidget *dialog;
  GtkWidget *content;
  GtkWidget *grid;
  GtkWidget *label;
  GtkWidget *font_family_combo;
  GtkWidget *font_size_spin;
  GtkWidget *theme_combo;
  GtkWidget *auto_reload_toggle;
  GtkWidget *hide_front_matter_toggle;
  GtkWidget *load_remote_images_toggle;
  GtkWidget *h1_color_btn;
  GtkWidget *h2_color_btn;
  GtkWidget *h3_color_btn;
  GtkWidget *bullet_color_btn;
  gint row = 0;

  dialog = gtk_dialog_new_with_buttons(
      "ViewMD Settings", GTK_WINDOW(app->window->window),
      GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT, "_Cancel",
      GTK_RESPONSE_CANCEL, "_Apply", GTK_RESPONSE_APPLY, NULL);

  gtk_window_set_default_size(GTK_WINDOW(dialog), 400, -1);

  content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
  gtk_container_set_border_width(GTK_CONTAINER(content), 16);
  gtk_widget_set_margin_bottom(content, 12);

  grid = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(grid), 12);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
  gtk_container_add(GTK_CONTAINER(content), grid);

  label = gtk_label_new("Theme:");
  gtk_widget_set_halign(label, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);

  theme_combo = gtk_combo_box_text_new();
  {
    gsize theme_count = 0;
    const MarkydTheme *themes = config_get_themes(&theme_count);
    const MarkydTheme *active = config_lookup_theme(config->theme);
    for (gsize i = 0; i < theme_count; i++) {
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(theme_combo), themes[i].id,
                                themes[i].label);
    }
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(theme_combo), active->id);
  }

  g_signal_connect(theme_combo, "changed", G_CALLBACK(on_theme_changed), ctx);
  gtk_widget_set_hexpand(theme_combo, TRUE);
  gtk_grid_attach(GTK_GRID(grid), theme_combo, 1, row++, 1, 1);

  label = gtk_label_new("Font:");
  gtk_widget_set_halign(label, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);

  font_family_combo = gtk_combo_box_text_new();
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(font_family_combo),
                                 "Cantarell");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(font_family_combo),
                                 "Inter");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(font_family_combo),
                                 "Noto Sans");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(font_family_combo),
                                 "Ubuntu");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(font_family_combo),
                                 "Roboto");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(font_family_combo),
                                 "Monospace");

  {
    gint font_idx = 0;
    const gchar *fonts[] = {"Cantarell", "Inter",     "Noto Sans", "Ubuntu",
                            "Roboto",    "Monospace", NULL};
    for (gint i = 0; fonts[i]; i++) {
      if (g_strcmp0(config->font_family, fonts[i]) == 0) {
        font_idx = i;
        break;
      }
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(font_family_combo), font_idx);
  }

  g_signal_connect(font_family_combo, "changed",
                   G_CALLBACK(on_font_family_changed), ctx);
  gtk_widget_set_hexpand(font_family_combo, TRUE);
  gtk_grid_attach(GTK_GRID(grid), font_family_combo, 1, row++, 1, 1);

  label = gtk_label_new("Font Size:");
  gtk_widget_set_halign(label, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);

  font_size_spin = gtk_spin_button_new_with_range(8, 48, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(font_size_spin), config->font_size);
  g_signal_connect(font_size_spin, "value-changed",
                   G_CALLBACK(on_font_size_changed), ctx);
  gtk_grid_attach(GTK_GRID(grid), font_size_spin, 1, row++, 1, 1);

  auto_reload_toggle = gtk_check_button_new_with_label(
      "Automatically reload changed files");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(auto_reload_toggle),
                               config->auto_reload);
  gtk_grid_attach(GTK_GRID(grid), auto_reload_toggle, 0, row++, 2, 1);
  g_object_set_data(G_OBJECT(dialog), AUTO_RELOAD_TOGGLE_DATA, auto_reload_toggle);

  hide_front_matter_toggle =
      gtk_check_button_new_with_label("Hide YAML front matter");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(hide_front_matter_toggle),
                               config->hide_front_matter);
  gtk_grid_attach(GTK_GRID(grid), hide_front_matter_toggle, 0, row++, 2, 1);
  g_object_set_data(G_OBJECT(dialog), HIDE_FRONT_MATTER_TOGGLE_DATA,
                    hide_front_matter_toggle);

  load_remote_images_toggle =
      gtk_check_button_new_with_label("Load remote images");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(load_remote_images_toggle),
                               config->load_remote_images);
  gtk_widget_set_tooltip_text(
      load_remote_images_toggle,
      "Fetch http:// and https:// images using curl (off by default)");
  gtk_grid_attach(GTK_GRID(grid), load_remote_images_toggle, 0, row++, 2, 1);
  g_object_set_data(G_OBJECT(dialog), LOAD_REMOTE_IMAGES_TOGGLE_DATA,
                    load_remote_images_toggle);

  {
    GtkWidget *separator = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_grid_attach(GTK_GRID(grid), separator, 0, row++, 2, 1);
  }

  label = gtk_label_new("Heading 1:");
  gtk_widget_set_halign(label, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);
  h1_color_btn = gtk_color_button_new();
  init_color_button(GTK_COLOR_BUTTON(h1_color_btn), config->h1_color);
  gtk_widget_set_halign(h1_color_btn, GTK_ALIGN_START);
  g_object_set_data(G_OBJECT(h1_color_btn), COLOR_TARGET_DATA,
                    &config->h1_color);
  g_signal_connect(h1_color_btn, "color-set", G_CALLBACK(on_color_set), ctx);
  gtk_grid_attach(GTK_GRID(grid), h1_color_btn, 1, row++, 1, 1);
  ctx->h1_color_btn = h1_color_btn;

  label = gtk_label_new("Heading 2:");
  gtk_widget_set_halign(label, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);
  h2_color_btn = gtk_color_button_new();
  init_color_button(GTK_COLOR_BUTTON(h2_color_btn), config->h2_color);
  gtk_widget_set_halign(h2_color_btn, GTK_ALIGN_START);
  g_object_set_data(G_OBJECT(h2_color_btn), COLOR_TARGET_DATA,
                    &config->h2_color);
  g_signal_connect(h2_color_btn, "color-set", G_CALLBACK(on_color_set), ctx);
  gtk_grid_attach(GTK_GRID(grid), h2_color_btn, 1, row++, 1, 1);
  ctx->h2_color_btn = h2_color_btn;

  label = gtk_label_new("Heading 3:");
  gtk_widget_set_halign(label, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);
  h3_color_btn = gtk_color_button_new();
  init_color_button(GTK_COLOR_BUTTON(h3_color_btn), config->h3_color);
  gtk_widget_set_halign(h3_color_btn, GTK_ALIGN_START);
  g_object_set_data(G_OBJECT(h3_color_btn), COLOR_TARGET_DATA,
                    &config->h3_color);
  g_signal_connect(h3_color_btn, "color-set", G_CALLBACK(on_color_set), ctx);
  gtk_grid_attach(GTK_GRID(grid), h3_color_btn, 1, row++, 1, 1);
  ctx->h3_color_btn = h3_color_btn;

  label = gtk_label_new("List bullet:");
  gtk_widget_set_halign(label, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(grid), label, 0, row, 1, 1);
  bullet_color_btn = gtk_color_button_new();
  init_color_button(GTK_COLOR_BUTTON(bullet_color_btn),
                    config->list_bullet_color);
  gtk_widget_set_halign(bullet_color_btn, GTK_ALIGN_START);
  g_object_set_data(G_OBJECT(bullet_color_btn), COLOR_TARGET_DATA,
                    &config->list_bullet_color);
  g_signal_connect(bullet_color_btn, "color-set", G_CALLBACK(on_color_set),
                   ctx);
  gtk_grid_attach(GTK_GRID(grid), bullet_color_btn, 1, row++, 1, 1);
  ctx->bullet_color_btn = bullet_color_btn;

  gtk_widget_show_all(dialog);

  return dialog;
}
