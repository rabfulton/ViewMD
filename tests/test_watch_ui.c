#include "app.h"
#include "code_highlight.h"
#include "config.h"
#include "editor.h"
#include "markdown.h"
#include "window.h"
#include <glib/gstdio.h>
#include <string.h>

typedef struct {
  MarkydApp *application;
  gchar *directory;
  gchar *path;
} Fixture;

static GtkApplication *test_application;

static void pump(guint milliseconds) {
  gint64 until = g_get_monotonic_time() + milliseconds * 1000;
  do {
    while (g_main_context_iteration(NULL, FALSE)) {}
    g_usleep(1000);
  } while (g_get_monotonic_time() < until);
}

static void setup(Fixture *fixture, gconstpointer unused) {
  (void)unused;
  g_remove(config_get_path());
  fixture->application = markyd_app_new();
  /* GTK expects one registered application per process. Share it across
   * fixtures, while each fixture owns fresh ViewMD state and a fresh window. */
  g_object_unref(fixture->application->gtk_app);
  fixture->application->gtk_app = g_object_ref(test_application);
  fixture->application->window = markyd_window_new(fixture->application);
  fixture->application->editor = fixture->application->window->editor;
  fixture->directory = g_dir_make_tmp("viewmd-watch-ui-XXXXXX", NULL);
  fixture->path = g_build_filename(fixture->directory, "document.md", NULL);
  GString *content = g_string_new(NULL);
  for (guint i = 0; i < 200; i++) {
    g_string_append_printf(content, "Paragraph %u: some text to read.\n\n", i);
  }
  g_assert_true(g_file_set_contents(fixture->path, content->str, -1, NULL));
  g_string_free(content, TRUE);
  g_assert_true(markyd_app_open_file(fixture->application, fixture->path));
  pump(250);
}

static void remove_directory_recursive(const gchar *path) {
  if (!path || !g_file_test(path, G_FILE_TEST_EXISTS)) {
    return;
  }
  if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
    GDir *dir = g_dir_open(path, 0, NULL);
    if (dir) {
      const gchar *name;
      while ((name = g_dir_read_name(dir)) != NULL) {
        gchar *child = g_build_filename(path, name, NULL);
        remove_directory_recursive(child);
        g_free(child);
      }
      g_dir_close(dir);
    }
    g_rmdir(path);
  } else {
    g_remove(path);
  }
}

static void teardown(Fixture *fixture, gconstpointer unused) {
  (void)unused;
  if (fixture->application) {
    gtk_widget_destroy(fixture->application->window->window);
    markyd_app_free(fixture->application);
  }
  remove_directory_recursive(fixture->directory);
  g_free(fixture->path);
  g_free(fixture->directory);
}

static void test_scroll_position(Fixture *fixture, gconstpointer unused) {
  (void)unused;
  MarkydEditor *editor = fixture->application->editor;
  GtkAdjustment *vadj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(editor->text_view));
  g_assert_cmpfloat(gtk_adjustment_get_upper(vadj), >,
                   gtk_adjustment_get_page_size(vadj) + 400);
  gtk_adjustment_set_value(vadj, 400);
  pump(50);
  gdouble position = gtk_adjustment_get_value(vadj);
  gchar *changed = g_strconcat(editor->source_content, "A new paragraph.\n", NULL);
  g_assert_true(g_file_set_contents(fixture->path, changed, -1, NULL));
  pump(450);
  g_assert_cmpstr(editor->source_content, ==, changed);
  g_assert_cmpfloat_with_epsilon(gtk_adjustment_get_value(vadj), position, 2.0);
  g_assert_cmpuint(editor->scroll_restore_id, ==, 0);
  g_free(changed);
}

static GtkWidget *find_toggle(GtkWidget *widget, const gchar *label) {
  if (GTK_IS_CHECK_BUTTON(widget) &&
      g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), label) == 0) {
    return widget;
  }
  if (!GTK_IS_CONTAINER(widget))
    return NULL;
  GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
  GtkWidget *result = NULL;
  for (GList *item = children; item && !result; item = item->next)
    result = find_toggle(item->data, label);
  g_list_free(children);
  return result;
}

typedef struct {
  const gchar *label;
  gboolean enabled;
  gint response;
} DialogResponse;

static gboolean respond_to_settings(gpointer data) {
  DialogResponse *response = data;
  GList *windows = gtk_window_list_toplevels();
  gboolean found = FALSE;
  for (GList *item = windows; item; item = item->next) {
    if (GTK_IS_DIALOG(item->data) &&
        g_strcmp0(gtk_window_get_title(item->data), "ViewMD Settings") == 0) {
      GtkWidget *toggle = find_toggle(item->data, response->label);
      g_assert_nonnull(toggle);
      gboolean previous = config->auto_reload;
      gboolean previous_front_matter = config->hide_front_matter;
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(toggle), response->enabled);
      g_assert_cmpint(config->auto_reload, ==, previous);
      g_assert_cmpint(config->hide_front_matter, ==, previous_front_matter);
      gtk_dialog_response(GTK_DIALOG(item->data), response->response);
      found = TRUE;
      break;
    }
  }
  g_list_free(windows);
  g_assert_true(found);
  return G_SOURCE_REMOVE;
}

static void change_setting(Fixture *fixture, const gchar *label,
                           gboolean enabled, gint response) {
  DialogResponse action = {label, enabled, response};
  g_timeout_add(50, respond_to_settings, &action);
  g_signal_emit_by_name(fixture->application->window->btn_settings, "clicked");
}

static void test_settings(Fixture *fixture, gconstpointer unused) {
  (void)unused;
  change_setting(fixture, "Automatically reload changed files", FALSE,
                  GTK_RESPONSE_CANCEL);
  g_assert_true(config->auto_reload);
  g_assert_nonnull(fixture->application->file_monitor);
  change_setting(fixture, "Automatically reload changed files", FALSE,
                  GTK_RESPONSE_APPLY);
  g_assert_false(config->auto_reload);
  g_assert_null(fixture->application->file_monitor);
  MarkydConfig *saved = config_new();
  g_assert_true(config_load(saved));
  g_assert_false(saved->auto_reload);
  config_free(saved);
  change_setting(fixture, "Automatically reload changed files", TRUE,
                  GTK_RESPONSE_APPLY);
  g_assert_true(config->auto_reload);
  g_assert_nonnull(fixture->application->file_monitor);
}

static void assert_front_matter_hidden(MarkydEditor *editor, gboolean hidden) {
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(editor->buffer, &start, &end);
  gchar *text = gtk_text_buffer_get_text(editor->buffer, &start, &end, FALSE);
  g_assert_nonnull(strstr(text, "Body"));
  g_assert_cmpint(strstr(text, "title: Metadata") == NULL, ==, hidden);
  g_free(text);
}

static void test_front_matter_settings(Fixture *fixture, gconstpointer unused) {
  (void)unused;
  MarkydEditor *editor = fixture->application->editor;
  const gchar *source = "---\ntitle: Metadata\n---\n# Body\n";
  markyd_editor_set_content(editor, source);
  pump(50);
  g_assert_true(config->hide_front_matter);
  assert_front_matter_hidden(editor, TRUE);
  change_setting(fixture, "Hide YAML front matter", FALSE, GTK_RESPONSE_CANCEL);
  pump(50);
  g_assert_true(config->hide_front_matter);
  assert_front_matter_hidden(editor, TRUE);
  change_setting(fixture, "Hide YAML front matter", FALSE, GTK_RESPONSE_APPLY);
  pump(50);
  g_assert_false(config->hide_front_matter);
  assert_front_matter_hidden(editor, FALSE);
  MarkydConfig *saved = config_new();
  g_assert_true(config_load(saved));
  g_assert_false(saved->hide_front_matter);
  config_free(saved);
  change_setting(fixture, "Hide YAML front matter", TRUE, GTK_RESPONSE_APPLY);
  pump(50);
  g_assert_true(config->hide_front_matter);
  assert_front_matter_hidden(editor, TRUE);
  g_assert_cmpstr(editor->source_content, ==, source);
  g_assert_true(config->auto_reload);
  g_assert_nonnull(fixture->application->file_monitor);
}

static GtkWidget *find_footnote_label(GtkWidget *widget) {
  if (GTK_IS_LABEL(widget) && strstr(gtk_label_get_label(GTK_LABEL(widget)),
                                    "viewmd-footnote:note-1") &&
      g_strcmp0(gtk_label_get_text(GTK_LABEL(widget)), "Cell[1] and [^a]") == 0)
    return widget;
  if (!GTK_IS_CONTAINER(widget))
    return NULL;
  GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
  GtkWidget *found = NULL;
  for (GList *item = children; item && !found; item = item->next)
    found = find_footnote_label(item->data);
  g_list_free(children);
  return found;
}

static void test_footnote_navigation(Fixture *fixture, gconstpointer unused) {
  (void)unused;
  MarkydEditor *editor = fixture->application->editor;
  GString *source = g_string_new("Intro[^a].\n\n| Table |\n|---|\n"
                                 "| Cell[^a] and `[^a]` |\n");
  for (guint i = 1; i < 40; i++)
    g_string_append_printf(source, "| Row %u%s |\n", i, i == 35 ? "[^a]" : "");
  g_string_append_c(source, '\n');
  for (guint i = 0; i < 100; i++)
    g_string_append_printf(source, "Paragraph %u.\n\n", i);
  g_string_append(source, "[^a]: A **formatted** note.\n");
  markyd_editor_set_content(editor, source->str);
  pump(150);
  GtkWidget *label = find_footnote_label(editor->text_view);
  g_assert_nonnull(label);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(label)), ==, "Cell[1] and [^a]");
  PangoAttrList *attributes = pango_layout_get_attributes(gtk_label_get_layout(GTK_LABEL(label)));
  PangoAttrIterator *iterator = pango_attr_list_get_iterator(attributes);
  do {
    gint start, end;
    pango_attr_iterator_range(iterator, &start, &end);
    if (start <= 4 && end > 4) {
      PangoAttribute *underline = pango_attr_iterator_get(iterator, PANGO_ATTR_UNDERLINE);
      g_assert_nonnull(underline);
      g_assert_cmpint(((PangoAttrInt *)underline)->value, ==, PANGO_UNDERLINE_NONE);
      break;
    }
  } while (pango_attr_iterator_next(iterator));
  pango_attr_iterator_destroy(iterator);
  gboolean handled = FALSE;
  g_signal_emit_by_name(label, "activate-link", "viewmd-footnote:note-1", &handled);
  g_assert_true(handled);
  pump(150);
  GtkTextIter at, expected;
  gtk_text_buffer_get_iter_at_mark(editor->buffer, &at,
                                  gtk_text_buffer_get_insert(editor->buffer));
  gtk_text_buffer_get_iter_at_mark(editor->buffer, &expected,
      gtk_text_buffer_get_mark(editor->buffer, "viewmd-footnote:note-1"));
  g_assert_cmpint(gtk_text_iter_get_offset(&at), ==, gtk_text_iter_get_offset(&expected));
  GtkAdjustment *vadj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(editor->text_view));
  g_assert_cmpfloat(gtk_adjustment_get_value(vadj), >, 500);
  g_assert_true(markyd_editor_follow_footnote(editor, "viewmd-footnote:ref-1-2"));
  pump(300);
  gtk_text_buffer_get_iter_at_mark(editor->buffer, &at,
                                  gtk_text_buffer_get_insert(editor->buffer));
  gtk_text_buffer_get_iter_at_mark(editor->buffer, &expected,
      gtk_text_buffer_get_mark(editor->buffer, "viewmd-footnote:ref-1-2"));
  g_assert_cmpint(gtk_text_iter_get_offset(&at), ==, gtk_text_iter_get_offset(&expected));
  g_assert_cmpfloat(gtk_adjustment_get_value(vadj), <, 200);
  g_assert_true(markyd_editor_follow_footnote(editor, "viewmd-footnote:ref-1-3"));
  pump(300);
  g_assert_cmpfloat(gtk_adjustment_get_value(vadj), >, 500);
  g_assert_cmpfloat(gtk_adjustment_get_value(vadj), <, 2000);
  /* Hidden table search text must contain display text, not markup or URIs. */
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(editor->buffer, &start, &end);
  gchar *text = gtk_text_buffer_get_text(editor->buffer, &start, &end, TRUE);
  g_assert_nonnull(strstr(text, "Cell[1] and [^a]"));
  g_assert_null(strstr(text, "<a href"));
  g_assert_null(strstr(text, "viewmd-footnote:"));
  g_assert_cmpstr(editor->source_content, ==, source->str);
  g_free(text);
  g_string_free(source, TRUE);
}

static void test_footnote_superscript_zoom(Fixture *fixture, gconstpointer unused) {
  (void)unused;
  MarkydEditor *editor = fixture->application->editor;
  markyd_editor_set_content(editor, "Text[^source].\n\n[^source]: Note.\n");
  pump(50);
  GtkTextTag *tag = gtk_text_tag_table_lookup(
      gtk_text_buffer_get_tag_table(editor->buffer), VIEWMD_FOOTNOTE_REFERENCE_TAG);
  gint small_rise, large_rise;
  config->font_size = 12;
  markyd_window_apply_css(fixture->application->window);
  pump(50);
  g_object_get(tag, "rise", &small_rise, NULL);
  config->font_size = 24;
  markyd_window_apply_css(fixture->application->window);
  pump(50);
  g_object_get(tag, "rise", &large_rise, NULL);
  g_assert_cmpint(small_rise, >, 0);
  g_assert_cmpint(large_rise, >, small_rise * 1.5);
  GtkTextIter at;
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &at, 4);
  g_assert_true(gtk_text_iter_has_tag(&at, tag));
}

static void create_test_image(const gchar *path, const gchar *format,
                              gint width, gint height, guint32 rgba) {
  gchar *dir = g_path_get_dirname(path);
  g_assert_cmpint(g_mkdir_with_parents(dir, 0755), ==, 0);
  g_free(dir);
  GdkPixbuf *pixbuf = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, width, height);
  g_assert_nonnull(pixbuf);
  gdk_pixbuf_fill(pixbuf, rgba);
  GError *error = NULL;
  g_assert_true(gdk_pixbuf_save(pixbuf, path, format, &error, NULL));
  g_assert_no_error(error);
  g_object_unref(pixbuf);
}

static void collect_table_image_slots(GtkWidget *widget, GPtrArray *out) {
  if (g_object_get_data(G_OBJECT(widget), VIEWMD_TABLE_IMAGE_SLOT_DATA) != NULL) {
    g_ptr_array_add(out, widget);
    return;
  }
  if (!GTK_IS_CONTAINER(widget)) {
    return;
  }
  GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
  for (GList *item = children; item; item = item->next) {
    collect_table_image_slots(item->data, out);
  }
  g_list_free(children);
}

static GtkWidget *find_label_with_text(GtkWidget *widget, const gchar *text) {
  if (GTK_IS_LABEL(widget) &&
      g_strcmp0(gtk_label_get_text(GTK_LABEL(widget)), text) == 0) {
    return widget;
  }
  if (!GTK_IS_CONTAINER(widget)) {
    return NULL;
  }
  GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
  GtkWidget *found = NULL;
  for (GList *item = children; item && !found; item = item->next) {
    found = find_label_with_text(item->data, text);
  }
  g_list_free(children);
  return found;
}

static void get_image_logical_size(GtkImage *image, gint *out_w, gint *out_h) {
  GtkImageType storage = gtk_image_get_storage_type(image);
  if (storage == GTK_IMAGE_PIXBUF) {
    GdkPixbuf *pb = gtk_image_get_pixbuf(image);
    g_assert_nonnull(pb);
    if (out_w) {
      *out_w = gdk_pixbuf_get_width(pb);
    }
    if (out_h) {
      *out_h = gdk_pixbuf_get_height(pb);
    }
  } else if (storage == GTK_IMAGE_SURFACE) {
    cairo_surface_t *surface = NULL;
    double sx = 1.0, sy = 1.0;
    g_object_get(image, "surface", &surface, NULL);
    g_assert_nonnull(surface);
    cairo_surface_get_device_scale(surface, &sx, &sy);
    if (out_w) {
      *out_w = (gint)(cairo_image_surface_get_width(surface) / sx + 0.5);
    }
    if (out_h) {
      *out_h = (gint)(cairo_image_surface_get_height(surface) / sy + 0.5);
    }
    cairo_surface_destroy(surface);
  } else {
    g_assert_not_reached();
  }
}

static GtkWidget *find_table_cell(GtkWidget *table_widget, gint row, gint col) {
  GList *children = gtk_container_get_children(GTK_CONTAINER(table_widget));
  GtkWidget *grid = children ? children->data : NULL;
  g_list_free(children);
  if (!GTK_IS_GRID(grid)) {
    return NULL;
  }
  return gtk_grid_get_child_at(GTK_GRID(grid), col, row);
}

static void test_table_images_render_and_scale(Fixture *fixture,
                                               gconstpointer unused) {
  (void)unused;
  MarkydEditor *editor = fixture->application->editor;
  GtkWidget *win = fixture->application->window->window;

  gchar *showcase1 = g_build_filename(fixture->directory, "video", "showcase.jpg", NULL);
  gchar *showcase2 = g_build_filename(fixture->directory, "video", "showcase2.png", NULL);
  gchar *kelp = g_build_filename(fixture->directory, "screenshots", "Kelp_forest.png", NULL);
  gchar *vault = g_build_filename(fixture->directory, "screenshots", "Subglacial_Vault.png", NULL);
  gchar *whale = g_build_filename(fixture->directory, "screenshots", "Whale_fall.png", NULL);
  gchar *settings = g_build_filename(fixture->directory, "screenshots", "Settings.png", NULL);
  gchar *icon = g_build_filename(fixture->directory, "icon.png", NULL);
  gchar *spaced = g_build_filename(fixture->directory, "my photo.png", NULL);

  create_test_image(showcase1, "jpeg", 1280, 720, 0x114488ff);
  create_test_image(showcase2, "png", 1280, 720, 0x2266aaff);
  create_test_image(kelp, "png", 1200, 800, 0x116633ff);
  create_test_image(vault, "png", 1200, 800, 0x336699ff);
  create_test_image(whale, "png", 1200, 800, 0x444466ff);
  create_test_image(settings, "png", 1200, 800, 0x664444ff);
  create_test_image(icon, "png", 24, 24, 0xff8800ff);
  create_test_image(spaced, "png", 400, 200, 0x88aa22ff);

  const gchar *doc =
      "# Digital Fish Tank\n\n"
      "| [![Watch Digital Fish Tank on YouTube](video/showcase.jpg)](https://youtu.be/H1ZKDxxBVUc) | "
      "[![Watch The Silver Tide on YouTube](video/showcase2.png)](https://www.youtube.com/watch?v=FC4wMhVEv6Y) |\n"
      "| :---: | :---: |\n\n"
      "## Gallery\n\n"
      "| The Kelp Forest | The Subglacial Vault |\n"
      "| :---: | :---: |\n"
      "| ![The Kelp Forest](screenshots/Kelp_forest.png) | ![The Subglacial Vault](screenshots/Subglacial_Vault.png) |\n"
      "| **The Whale Fall** | **Biome Studio** |\n"
      "| ![The Whale Fall](screenshots/Whale_fall.png) | ![Biome Studio](screenshots/Settings.png) |\n\n"
      "## Mixed\n\n"
      "| Icon | Photo | Missing |\n"
      "| :--- | :---: | ---: |\n"
      "| ![Badge](icon.png) Label | ![Spaced](my%20photo.png) | [![Broken Link](missing.png)](https://example.com) |\n";

  gtk_window_resize(GTK_WINDOW(win), 900, 700);
  g_assert_true(g_file_set_contents(fixture->path, doc, -1, NULL));
  g_assert_true(markyd_app_open_file(fixture->application, fixture->path));
  pump(300);

  /* Collect all 3 table widgets from the buffer. */
  GtkTextIter iter, end;
  gtk_text_buffer_get_bounds(editor->buffer, &iter, &end);
  GPtrArray *tables = g_ptr_array_new();
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor && g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_ANCHOR_DATA)) {
      GtkWidget *table = g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_WIDGET_DATA);
      g_assert_nonnull(table);
      g_ptr_array_add(tables, table);
    }
    gtk_text_iter_forward_char(&iter);
  }
  g_assert_cmpuint(tables->len, ==, 3);

  /* Table 1: 2 linked images in a header-only table at (0,0) and (0,1). */
  GtkWidget *table1 = g_ptr_array_index(tables, 0);
  GtkWidget *slot0 = gtk_bin_get_child(GTK_BIN(find_table_cell(table1, 0, 0)));
  GtkWidget *slot1 = gtk_bin_get_child(GTK_BIN(find_table_cell(table1, 0, 1)));
  g_assert_nonnull(slot0);
  g_assert_nonnull(slot1);
  g_assert_nonnull(g_object_get_data(G_OBJECT(slot0), VIEWMD_TABLE_IMAGE_SLOT_DATA));
  g_assert_nonnull(g_object_get_data(G_OBJECT(slot1), VIEWMD_TABLE_IMAGE_SLOT_DATA));
  g_assert_cmpstr(g_object_get_data(G_OBJECT(slot0), VIEWMD_IMAGE_HREF_DATA),
                  ==, "https://youtu.be/H1ZKDxxBVUc");
  g_assert_cmpstr(g_object_get_data(G_OBJECT(slot1), VIEWMD_IMAGE_HREF_DATA),
                  ==, "https://www.youtube.com/watch?v=FC4wMhVEv6Y");
  GtkWidget *img0 = gtk_bin_get_child(GTK_BIN(slot0));
  GtkWidget *img1 = gtk_bin_get_child(GTK_BIN(slot1));
  g_assert_true(GTK_IS_IMAGE(img0));
  g_assert_true(GTK_IS_IMAGE(img1));
  gint w_at_900 = 0, h_at_900 = 0;
  get_image_logical_size(GTK_IMAGE(img0), &w_at_900, &h_at_900);
  g_assert_cmpint(w_at_900, >, 200);
  g_assert_cmpint(w_at_900, <, 450);
  /* Verify 16:9 aspect ratio preserved. */
  g_assert_cmpint(ABS(h_at_900 * 16 - w_at_900 * 9), <=, 16);
  if (gtk_widget_get_scale_factor(img0) > 1) {
    cairo_surface_t *surface = NULL;
    double sx = 1.0, sy = 1.0;
    g_assert_cmpint(gtk_image_get_storage_type(GTK_IMAGE(img0)), ==,
                    GTK_IMAGE_SURFACE);
    g_object_get(img0, "surface", &surface, NULL);
    g_assert_nonnull(surface);
    cairo_surface_get_device_scale(surface, &sx, &sy);
    g_assert_cmpfloat(sx, ==, (double)gtk_widget_get_scale_factor(img0));
    g_assert_cmpint(cairo_image_surface_get_width(surface), ==,
                    w_at_900 * gtk_widget_get_scale_factor(img0));
    cairo_surface_destroy(surface);
  }

  /* Table 2: 4 gallery screenshots + header/caption labels. */
  GtkWidget *table2 = g_ptr_array_index(tables, 1);
  GPtrArray *slots2 = g_ptr_array_new();
  collect_table_image_slots(table2, slots2);
  g_assert_cmpuint(slots2->len, ==, 4);
  for (guint i = 0; i < slots2->len; i++) {
    GtkWidget *slot = g_ptr_array_index(slots2, i);
    g_assert_true(GTK_IS_IMAGE(gtk_bin_get_child(GTK_BIN(slot))));
  }
  g_assert_nonnull(find_label_with_text(table2, "The Kelp Forest"));
  g_assert_nonnull(find_label_with_text(table2, "Biome Studio"));

  /* Table 3: small icon (not upscaled), %20-encoded path, and linked fallback. */
  GtkWidget *table3 = g_ptr_array_index(tables, 2);
  GPtrArray *cell_icon_slots = g_ptr_array_new();
  collect_table_image_slots(find_table_cell(table3, 1, 0), cell_icon_slots);
  g_assert_cmpuint(cell_icon_slots->len, ==, 1);
  GtkWidget *icon_img = gtk_bin_get_child(GTK_BIN(g_ptr_array_index(cell_icon_slots, 0)));
  g_assert_true(GTK_IS_IMAGE(icon_img));
  gint icon_w = 0;
  get_image_logical_size(GTK_IMAGE(icon_img), &icon_w, NULL);
  g_assert_cmpint(icon_w, ==, 24);
  g_assert_nonnull(find_label_with_text(find_table_cell(table3, 1, 0), "Label"));

  GtkWidget *spaced_slot = gtk_bin_get_child(GTK_BIN(find_table_cell(table3, 1, 1)));
  GtkWidget *spaced_img = gtk_bin_get_child(GTK_BIN(spaced_slot));
  g_assert_true(GTK_IS_IMAGE(spaced_img));

  GtkWidget *missing_slot = gtk_bin_get_child(GTK_BIN(find_table_cell(table3, 1, 2)));
  GtkWidget *missing_child = gtk_bin_get_child(GTK_BIN(missing_slot));
  g_assert_true(GTK_IS_LABEL(missing_child));
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(missing_child)), ==, "Broken Link");
  g_assert_cmpstr(g_object_get_data(G_OBJECT(missing_slot), VIEWMD_IMAGE_HREF_DATA),
                  ==, "https://example.com");

  /* Resizing the window smaller and larger rescales table images dynamically. */
  gtk_window_resize(GTK_WINDOW(win), 500, 700);
  pump(250);
  gint w_at_500 = 0;
  get_image_logical_size(GTK_IMAGE(img0), &w_at_500, NULL);
  g_assert_cmpint(w_at_500, <, w_at_900);
  g_assert_cmpint(w_at_500, >, 100);

  gtk_window_resize(GTK_WINDOW(win), 1150, 700);
  pump(250);
  gint w_at_1150 = 0;
  get_image_logical_size(GTK_IMAGE(img0), &w_at_1150, NULL);
  g_assert_cmpint(w_at_1150, >, w_at_900);
  g_assert_cmpint(w_at_1150, <=, 600);

  g_ptr_array_free(cell_icon_slots, TRUE);
  g_ptr_array_free(slots2, TRUE);
  g_ptr_array_free(tables, TRUE);
  g_free(showcase1);
  g_free(showcase2);
  g_free(kelp);
  g_free(vault);
  g_free(whale);
  g_free(settings);
  g_free(icon);
  g_free(spaced);
}

static void test_table_image_links_and_search(Fixture *fixture,
                                              gconstpointer unused) {
  (void)unused;
  MarkydWindow *window = fixture->application->window;
  MarkydEditor *editor = fixture->application->editor;
  gchar *thumb = g_build_filename(fixture->directory, "thumb.png", NULL);
  create_test_image(thumb, "png", 320, 180, 0x3377bbff);

  GString *source = g_string_new(
      "| [![Jump to Target](thumb.png)](#target-section) | [Text Link](#target-section) |\n"
      "| :---: | :---: |\n\n");
  for (guint i = 0; i < 80; i++) {
    g_string_append_printf(source, "Filler paragraph %u.\n\n", i);
  }
  g_string_append(source, "## Target Section\n\nArrived!\n");

  g_assert_true(g_file_set_contents(fixture->path, source->str, -1, NULL));
  g_assert_true(markyd_app_open_file(fixture->application, fixture->path));
  pump(250);

  GtkTextIter iter, end;
  gtk_text_buffer_get_bounds(editor->buffer, &iter, &end);
  GtkWidget *table = NULL;
  while (!gtk_text_iter_equal(&iter, &end) && !table) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor && g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_ANCHOR_DATA)) {
      table = g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_WIDGET_DATA);
    }
    gtk_text_iter_forward_char(&iter);
  }
  g_assert_nonnull(table);

  GPtrArray *slots = g_ptr_array_new();
  collect_table_image_slots(table, slots);
  g_assert_cmpuint(slots->len, ==, 1);
  GtkWidget *slot = g_ptr_array_index(slots, 0);

  /* Clicking the linked image navigates to #target-section. */
  GdkEvent *ev = gdk_event_new(GDK_BUTTON_RELEASE);
  ev->button.button = 1;
  ev->button.x = 5;
  ev->button.y = 5;
  gboolean handled = FALSE;
  g_signal_emit_by_name(slot, "button-release-event", &ev->button, &handled);
  gdk_event_free(ev);
  g_assert_true(handled);
  pump(150);

  GtkTextIter cursor, expected;
  gtk_text_buffer_get_iter_at_mark(editor->buffer, &cursor,
                                  gtk_text_buffer_get_insert(editor->buffer));
  GtkTextMark *target = gtk_text_buffer_get_mark(editor->buffer,
                                                 "viewmd-anchor-target-section");
  g_assert_nonnull(target);
  gtk_text_buffer_get_iter_at_mark(editor->buffer, &expected, target);
  g_assert_cmpint(gtk_text_iter_get_offset(&cursor), ==,
                  gtk_text_iter_get_offset(&expected));

  /* Clicking the text link in the table also navigates to #target-section. */
  GtkTextIter start;
  gtk_text_buffer_get_start_iter(editor->buffer, &start);
  gtk_text_buffer_place_cursor(editor->buffer, &start);
  GtkWidget *text_link = find_label_with_text(table, "Text Link");
  g_assert_nonnull(text_link);
  handled = FALSE;
  g_signal_emit_by_name(text_link, "activate-link", "#target-section", &handled);
  g_assert_true(handled);
  gtk_text_buffer_get_iter_at_mark(editor->buffer, &cursor,
                                  gtk_text_buffer_get_insert(editor->buffer));
  g_assert_cmpint(gtk_text_iter_get_offset(&cursor), ==,
                  gtk_text_iter_get_offset(&expected));

  /* Ctrl+F search finds and highlights the image cell by alt text. */
  gtk_entry_set_text(GTK_ENTRY(window->search_entry), "Jump to Target");
  pump(100);
  GtkWidget *cell0 = find_table_cell(table, 0, 0);
  g_assert_nonnull(cell0);
  GtkStyleContext *style = gtk_widget_get_style_context(cell0);
  g_assert_true(gtk_style_context_has_class(style, VIEWMD_TABLE_CELL_MATCH_CLASS));
  g_assert_true(gtk_style_context_has_class(style, VIEWMD_TABLE_CELL_CURRENT_CLASS));

  g_ptr_array_free(slots, TRUE);
  g_string_free(source, TRUE);
  g_free(thumb);
}

static GtkWidget *find_theme_combo(GtkWidget *widget) {
  if (GTK_IS_COMBO_BOX_TEXT(widget) &&
      gtk_combo_box_get_active_id(GTK_COMBO_BOX(widget)) != NULL) {
    return widget;
  }
  if (!GTK_IS_CONTAINER(widget)) {
    return NULL;
  }
  GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
  GtkWidget *found = NULL;
  for (GList *item = children; item && !found; item = item->next) {
    found = find_theme_combo(item->data);
  }
  g_list_free(children);
  return found;
}

typedef struct {
  MarkydEditor *editor;
  const gchar *theme_id;
  gint response;
  gboolean applied_live_before_response;
} ThemeDialogAction;

static gboolean respond_to_theme_settings(gpointer data) {
  ThemeDialogAction *action = data;
  GList *windows = gtk_window_list_toplevels();
  gboolean found = FALSE;
  for (GList *item = windows; item; item = item->next) {
    if (GTK_IS_DIALOG(item->data) &&
        g_strcmp0(gtk_window_get_title(item->data), "ViewMD Settings") == 0) {
      GtkWidget *combo = find_theme_combo(item->data);
      g_assert_nonnull(combo);
      g_assert_true(gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), action->theme_id));
      const MarkydTheme *theme = config_lookup_theme(action->theme_id);
      GdkRGBA *h1_fg = NULL;
      GdkRGBA expected;
      g_assert_true(gdk_rgba_parse(&expected, theme->h1_color));
      GtkTextTag *h1 = gtk_text_tag_table_lookup(
          gtk_text_buffer_get_tag_table(action->editor->buffer), "h1");
      g_object_get(h1, "foreground-rgba", &h1_fg, NULL);
      action->applied_live_before_response =
          (g_strcmp0(config->theme, action->theme_id) == 0 &&
           h1_fg != NULL && gdk_rgba_equal(h1_fg, &expected));
      if (h1_fg) {
        gdk_rgba_free(h1_fg);
      }
      gtk_dialog_response(GTK_DIALOG(item->data), action->response);
      found = TRUE;
      break;
    }
  }
  g_list_free(windows);
  g_assert_true(found);
  return G_SOURCE_REMOVE;
}

static void test_theme_live_preview_apply_and_cancel(Fixture *fixture,
                                                     gconstpointer unused) {
  (void)unused;
  MarkydEditor *editor = fixture->application->editor;
  g_assert_cmpstr(config->theme, ==, "dark");

  /* Selecting Indigo Blaze applies live immediately, and Cancel reverts it. */
  ThemeDialogAction cancel_action = {editor, "indigo-blaze", GTK_RESPONSE_CANCEL, FALSE};
  g_timeout_add(50, respond_to_theme_settings, &cancel_action);
  g_signal_emit_by_name(fixture->application->window->btn_settings, "clicked");
  g_assert_true(cancel_action.applied_live_before_response);
  g_assert_cmpstr(config->theme, ==, "dark");
  g_assert_cmpstr(config->h1_color, ==, config_lookup_theme("dark")->h1_color);

  /* Selecting Deep Forest applies live immediately, and Apply saves it. */
  ThemeDialogAction apply_action = {editor, "forest", GTK_RESPONSE_APPLY, FALSE};
  g_timeout_add(50, respond_to_theme_settings, &apply_action);
  g_signal_emit_by_name(fixture->application->window->btn_settings, "clicked");
  g_assert_true(apply_action.applied_live_before_response);
  g_assert_cmpstr(config->theme, ==, "forest");
  g_assert_cmpstr(config->h1_color, ==, config_lookup_theme("forest")->h1_color);

  MarkydConfig *saved = config_new();
  g_assert_true(config_load(saved));
  g_assert_cmpstr(saved->theme, ==, "forest");
  g_assert_cmpstr(saved->h1_color, ==, config_lookup_theme("forest")->h1_color);
  config_free(saved);
}

static void test_inline_images_layout(Fixture *fixture, gconstpointer unused) {
  (void)unused;
  MarkydEditor *editor = fixture->application->editor;
  GtkWidget *win = fixture->application->window->window;
  GtkTextView *tv = GTK_TEXT_VIEW(editor->text_view);

  gchar *b1 = g_build_filename(fixture->directory, "b1.png", NULL);
  gchar *b2 = g_build_filename(fixture->directory, "b2.png", NULL);
  gchar *b3 = g_build_filename(fixture->directory, "b3.png", NULL);
  gchar *icon = g_build_filename(fixture->directory, "icon.png", NULL);
  create_test_image(b1, "png", 140, 20, 0x22aa44ff);
  create_test_image(b2, "png", 140, 20, 0x2266ccff);
  create_test_image(b3, "png", 140, 20, 0xee7722ff);
  create_test_image(icon, "png", 16, 16, 0xaa44ccff);

  const gchar *doc =
      "[![Build](b1.png)](#)\n"
      "[![License](b2.png)](#)\n"
      "[![Version](b3.png)](#)\n\n"
      "Before ![icon](icon.png) after\n\n"
      "[![Remote A](https://img.shields.io/badge/a-1-blue)](#)\n"
      "[![Remote B](https://img.shields.io/badge/b-2-green)](#)\n\n"
      "![Para 1](b1.png)\n\n"
      "![Para 2](b2.png)\n";

  gtk_window_resize(GTK_WINDOW(win), 800, 600);
  g_assert_true(g_file_set_contents(fixture->path, doc, -1, NULL));
  g_assert_true(markyd_app_open_file(fixture->application, fixture->path));
  pump(300);

  /* Collect offsets of all 8 image anchors in document order. */
  GtkTextIter iter, end;
  gtk_text_buffer_get_bounds(editor->buffer, &iter, &end);
  GArray *offsets = g_array_new(FALSE, FALSE, sizeof(gint));
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor && g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_ANCHOR_DATA)) {
      gint off = gtk_text_iter_get_offset(&iter);
      g_array_append_val(offsets, off);
    }
    gtk_text_iter_forward_char(&iter);
  }
  g_assert_cmpuint(offsets->len, ==, 8);

  /* 1) First 3 local badges sit side-by-side on the same visual line. */
  GdkRectangle r0, r1, r2;
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter,
                                     g_array_index(offsets, gint, 0));
  gtk_text_view_get_iter_location(tv, &iter, &r0);
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter,
                                     g_array_index(offsets, gint, 1));
  gtk_text_view_get_iter_location(tv, &iter, &r1);
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter,
                                     g_array_index(offsets, gint, 2));
  gtk_text_view_get_iter_location(tv, &iter, &r2);
  g_assert_cmpint(r0.y, ==, r1.y);
  g_assert_cmpint(r1.y, ==, r2.y);
  g_assert_cmpint(r0.x, <, r1.x);
  g_assert_cmpint(r1.x, <, r2.x);

  /* 2) Inline icon shares its visual line with surrounding "Before" and "after". */
  gint icon_off = g_array_index(offsets, gint, 3);
  GdkRectangle r_before, r_icon, r_after;
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter, icon_off - 7);
  gtk_text_view_get_iter_location(tv, &iter, &r_before);
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter, icon_off);
  gtk_text_view_get_iter_location(tv, &iter, &r_icon);
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter, icon_off + 2);
  gtk_text_view_get_iter_location(tv, &iter, &r_after);
  g_assert_cmpint(r_before.y, ==, r_after.y);
  g_assert_cmpint(r_icon.y, >=, r_before.y);
  g_assert_cmpint(r_icon.y, <, r_before.y + r_before.height);
  g_assert_cmpint(r_before.x, <, r_icon.x);
  g_assert_cmpint(r_icon.x, <, r_after.x);

  /* 3) Remote fallback badges also sit side-by-side on one line. */
  GdkRectangle r_rem0, r_rem1;
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter,
                                     g_array_index(offsets, gint, 4));
  gtk_text_view_get_iter_location(tv, &iter, &r_rem0);
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter,
                                     g_array_index(offsets, gint, 5));
  gtk_text_view_get_iter_location(tv, &iter, &r_rem1);
  g_assert_cmpint(r_rem0.y, ==, r_rem1.y);
  g_assert_cmpint(r_rem0.x, <, r_rem1.x);

  /* 4) Separate paragraphs stay on separate lines. */
  GdkRectangle r_p1, r_p2;
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter,
                                     g_array_index(offsets, gint, 6));
  gtk_text_view_get_iter_location(tv, &iter, &r_p1);
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter,
                                     g_array_index(offsets, gint, 7));
  gtk_text_view_get_iter_location(tv, &iter, &r_p2);
  g_assert_cmpint(r_p2.y, >, r_p1.y);

  /* 5) Narrowing the window wraps the 3rd badge onto the next visual line. */
  gtk_window_resize(GTK_WINDOW(win), 340, 600);
  pump(250);
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter,
                                     g_array_index(offsets, gint, 0));
  gtk_text_view_get_iter_location(tv, &iter, &r0);
  gtk_text_buffer_get_iter_at_offset(editor->buffer, &iter,
                                     g_array_index(offsets, gint, 2));
  gtk_text_view_get_iter_location(tv, &iter, &r2);
  g_assert_cmpint(r2.y, >, r0.y);

  g_array_free(offsets, TRUE);
  g_free(b1);
  g_free(b2);
  g_free(b3);
  g_free(icon);
}

static guint count_log_matches(const gchar *log_path, const gchar *needle) {
  gchar *contents = NULL;
  guint count = 0;
  if (!g_file_get_contents(log_path, &contents, NULL, NULL) || !contents) {
    return 0;
  }
  const gchar *p = contents;
  while ((p = strstr(p, needle)) != NULL) {
    count++;
    p += strlen(needle);
  }
  g_free(contents);
  return count;
}

static void test_remote_images_opt_in(Fixture *fixture, gconstpointer unused) {
  (void)unused;
  MarkydEditor *editor = fixture->application->editor;
  const gchar *orig_path = g_getenv("PATH");
  gchar *saved_path = orig_path ? g_strdup(orig_path) : NULL;

  gchar *mock_bin = g_build_filename(fixture->directory, "mockbin", NULL);
  gchar *mock_curl = g_build_filename(mock_bin, "curl", NULL);
  gchar *badge_png = g_build_filename(fixture->directory, "remote_badge.png", NULL);
  gchar *table_png = g_build_filename(fixture->directory, "remote_table.png", NULL);
  gchar *log_path = g_build_filename(fixture->directory, "curl.log", NULL);

  create_test_image(badge_png, "png", 90, 20, 0x2288ddff);
  create_test_image(table_png, "png", 600, 300, 0xdd6622ff);
  g_assert_cmpint(g_mkdir_with_parents(mock_bin, 0755), ==, 0);

  gchar *script = g_strdup_printf(
      "#!/bin/sh\n"
      "saw_proto=0\n"
      "saw_ddash=0\n"
      "url=\"\"\n"
      "for arg in \"$@\"; do\n"
      "  if [ \"$arg\" = \"=http,https\" ]; then saw_proto=1; fi\n"
      "  if [ \"$arg\" = \"--\" ]; then saw_ddash=1; continue; fi\n"
      "  url=\"$arg\"\n"
      "done\n"
      "if [ \"$saw_proto\" != \"1\" ] || [ \"$saw_ddash\" != \"1\" ]; then exit 99; fi\n"
      "echo \"$url\" >> \"%s\"\n"
      "case \"$url\" in\n"
      "  */badge.png) cat \"%s\" ;;\n"
      "  */table.png) cat \"%s\" ;;\n"
      "  */huge.png) dd if=/dev/zero bs=1048576 count=11 2>/dev/null ;;\n"
      "  *) exit 22 ;;\n"
      "esac\n",
      log_path, badge_png, table_png);
  g_assert_true(g_file_set_contents(mock_curl, script, -1, NULL));
  g_assert_cmpint(g_chmod(mock_curl, 0755), ==, 0);
  g_free(script);

  gchar *new_path = g_strdup_printf("%s:%s", mock_bin, saved_path ? saved_path : "/usr/bin:/bin");
  g_setenv("PATH", new_path, TRUE);
  g_free(new_path);

  const gchar *doc =
      "[![Remote Badge](https://example.test/badge.png)](#) "
      "![Missing Remote](https://example.test/missing.png) "
      "![Huge Remote](https://example.test/huge.png)\n\n"
      "| Preview |\n"
      "| :---: |\n"
      "| ![Table Remote](https://example.test/table.png) |\n";

  g_assert_false(config->load_remote_images);
  g_assert_true(g_file_set_contents(fixture->path, doc, -1, NULL));
  g_assert_true(markyd_app_open_file(fixture->application, fixture->path));
  pump(200);

  /* Default OFF: curl must never be invoked, all remote images are fallback labels. */
  g_assert_false(g_file_test(log_path, G_FILE_TEST_EXISTS));

  /* Toggle ON + Cancel: remains OFF and never invokes curl. */
  change_setting(fixture, "Load remote images", TRUE, GTK_RESPONSE_CANCEL);
  pump(150);
  g_assert_false(config->load_remote_images);
  g_assert_false(g_file_test(log_path, G_FILE_TEST_EXISTS));

  /* Toggle ON + Apply: persists setting and loads valid remote images via curl. */
  change_setting(fixture, "Load remote images", TRUE, GTK_RESPONSE_APPLY);
  pump(400);
  g_assert_true(config->load_remote_images);

  MarkydConfig *saved = config_new();
  g_assert_true(config_load(saved));
  g_assert_true(saved->load_remote_images);
  config_free(saved);

  /* Inspect inline anchors and table image slot. */
  GtkTextIter iter, end;
  gtk_text_buffer_get_bounds(editor->buffer, &iter, &end);
  GPtrArray *inline_widgets = g_ptr_array_new();
  GtkWidget *table_widget = NULL;
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor && g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_ANCHOR_DATA)) {
      g_ptr_array_add(inline_widgets,
                      g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_WIDGET_DATA));
    } else if (anchor &&
               g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_ANCHOR_DATA)) {
      table_widget = g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_WIDGET_DATA);
    }
    gtk_text_iter_forward_char(&iter);
  }
  g_assert_cmpuint(inline_widgets->len, ==, 3);
  g_assert_nonnull(table_widget);

  GtkWidget *badge_child = gtk_bin_get_child(GTK_BIN(g_ptr_array_index(inline_widgets, 0)));
  GtkWidget *missing_child = gtk_bin_get_child(GTK_BIN(g_ptr_array_index(inline_widgets, 1)));
  GtkWidget *huge_child = gtk_bin_get_child(GTK_BIN(g_ptr_array_index(inline_widgets, 2)));
  g_assert_true(GTK_IS_IMAGE(badge_child));
  gint badge_w = 0;
  get_image_logical_size(GTK_IMAGE(badge_child), &badge_w, NULL);
  g_assert_cmpint(badge_w, ==, 90);
  g_assert_true(GTK_IS_LABEL(missing_child));
  g_assert_true(GTK_IS_LABEL(huge_child));

  GtkWidget *table_slot = gtk_bin_get_child(GTK_BIN(find_table_cell(table_widget, 1, 0)));
  g_assert_nonnull(table_slot);
  g_assert_true(GTK_IS_IMAGE(gtk_bin_get_child(GTK_BIN(table_slot))));

  guint badge_calls = count_log_matches(log_path, "https://example.test/badge.png");
  guint table_calls = count_log_matches(log_path, "https://example.test/table.png");
  g_assert_cmpuint(badge_calls, ==, 1);
  g_assert_cmpuint(table_calls, ==, 1);

  /* Reloading the document reuses the session cache without refetching. */
  markyd_editor_reload_content(editor, doc);
  pump(250);
  g_assert_cmpuint(count_log_matches(log_path, "https://example.test/badge.png"), ==, 1);
  g_assert_cmpuint(count_log_matches(log_path, "https://example.test/table.png"), ==, 1);

  /* Toggling OFF + Apply reverts remote images back to fallback labels. */
  change_setting(fixture, "Load remote images", FALSE, GTK_RESPONSE_APPLY);
  pump(200);
  g_assert_false(config->load_remote_images);
  gtk_text_buffer_get_bounds(editor->buffer, &iter, &end);
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor && g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_ANCHOR_DATA)) {
      GtkWidget *w = g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_WIDGET_DATA);
      g_assert_true(GTK_IS_LABEL(gtk_bin_get_child(GTK_BIN(w))));
    }
    gtk_text_iter_forward_char(&iter);
  }

  g_ptr_array_free(inline_widgets, TRUE);
  if (saved_path) {
    g_setenv("PATH", saved_path, TRUE);
    g_free(saved_path);
  }
  g_free(mock_bin);
  g_free(mock_curl);
  g_free(badge_png);
  g_free(table_png);
  g_free(log_path);
}

static void assert_ui_tag_rgba(GtkTextBuffer *buffer, const gchar *tag_name,
                               const gchar *prop, const gchar *expected_hex) {
  GtkTextTag *tag =
      gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buffer), tag_name);
  GdkRGBA *actual = NULL;
  GdkRGBA expected;
  g_assert_nonnull(tag);
  g_assert_true(gdk_rgba_parse(&expected, expected_hex));
  g_object_get(tag, prop, &actual, NULL);
  g_assert_nonnull(actual);
  g_assert_true(gdk_rgba_equal(actual, &expected));
  gdk_rgba_free(actual);
}

static void assert_widget_bg_rgba(GtkWidget *widget, const gchar *expected_hex) {
  GtkStyleContext *ctx = gtk_widget_get_style_context(widget);
  GdkRGBA *actual = NULL;
  GdkRGBA expected;
  g_assert_true(gdk_rgba_parse(&expected, expected_hex));
  gtk_style_context_get(ctx, GTK_STATE_FLAG_NORMAL,
                        GTK_STYLE_PROPERTY_BACKGROUND_COLOR, &actual, NULL);
  g_assert_nonnull(actual);
  g_assert_true(gdk_rgba_equal(actual, &expected));
  gdk_rgba_free(actual);
}

static GtkWidget *find_first_table_widget(GtkTextBuffer *buffer) {
  GtkTextIter iter, end;
  gtk_text_buffer_get_bounds(buffer, &iter, &end);
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor && g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_ANCHOR_DATA)) {
      return g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_WIDGET_DATA);
    }
    gtk_text_iter_forward_char(&iter);
  }
  return NULL;
}

static void test_theme_tables_code_and_system_live_switch(Fixture *fixture,
                                                          gconstpointer unused) {
  (void)unused;
  MarkydWindow *window = fixture->application->window;
  MarkydEditor *editor = fixture->application->editor;
  const MarkydTheme *light = config_lookup_theme("light");
  const MarkydTheme *dark = config_lookup_theme("dark");
  const gchar *doc =
      "# Theme Check\n\n"
      "Inline `code` and [link](https://example.com).\n\n"
      "> Block quote\n\n"
      "```c\n"
      "static int x = 42;\n"
      "if (x > 0) return \"ok\";\n"
      "```\n\n"
      "| Column | Ref |\n"
      "| --- | --- |\n"
      "| Body | [Example](https://example.com) |\n";

  markyd_editor_set_content(editor, doc);
  pump(150);

  GtkWidget *table = find_first_table_widget(editor->buffer);
  g_assert_nonnull(table);
  GtkWidget *header_cell = find_table_cell(table, 0, 0);
  GtkWidget *body_cell = find_table_cell(table, 1, 0);
  g_assert_nonnull(header_cell);
  g_assert_nonnull(body_cell);

  /* 1) Light -> Dark -> Light updates real table CSS and syntax-highlighted code tags. */
  g_free(config->theme);
  config->theme = g_strdup("light");
  markyd_window_apply_css(window);
  pump(50);
  assert_ui_tag_rgba(editor->buffer, "code_block", "paragraph-background-rgba",
                     light->code_block_bg);
  assert_ui_tag_rgba(editor->buffer, MARKYD_TAG_CODE_KW_A, "foreground-rgba",
                     light->code_kw_a);
  assert_ui_tag_rgba(editor->buffer, MARKYD_TAG_CODE_LITERAL, "foreground-rgba",
                     light->code_literal);
  assert_widget_bg_rgba(header_cell, light->table_header_bg);
  assert_widget_bg_rgba(body_cell, light->table_bg);

  g_free(config->theme);
  config->theme = g_strdup("dark");
  markyd_window_apply_css(window);
  pump(50);
  assert_ui_tag_rgba(editor->buffer, "code_block", "paragraph-background-rgba",
                     dark->code_block_bg);
  assert_ui_tag_rgba(editor->buffer, MARKYD_TAG_CODE_KW_A, "foreground-rgba",
                     dark->code_kw_a);
  assert_ui_tag_rgba(editor->buffer, MARKYD_TAG_CODE_LITERAL, "foreground-rgba",
                     dark->code_literal);
  assert_widget_bg_rgba(header_cell, dark->table_header_bg);
  assert_widget_bg_rgba(body_cell, dark->table_bg);

  g_free(config->theme);
  config->theme = g_strdup("light");
  markyd_window_apply_css(window);
  pump(50);
  assert_ui_tag_rgba(editor->buffer, "code_block", "paragraph-background-rgba",
                     light->code_block_bg);
  assert_widget_bg_rgba(header_cell, light->table_header_bg);

  /* 2) System mode: computed text-view colors work even without theme_base_color,
   *    and live style-updated switches recolor code, syntax, search, and tables. */
  GtkCssProvider *sim_theme = gtk_css_provider_new();
  gtk_css_provider_load_from_data(
      sim_theme,
      "textview { background-color: #ffffff; color: #1f2328; }",
      -1, NULL);
  gtk_style_context_add_provider_for_screen(
      gdk_screen_get_default(), GTK_STYLE_PROVIDER(sim_theme),
      GTK_STYLE_PROVIDER_PRIORITY_USER);

  g_free(config->theme);
  config->theme = g_strdup("system");
  config_apply_theme_accents(config, "dark");
  markyd_window_apply_css(window);
  pump(100);

  g_assert_false(markyd_window_is_system_theme_dark(window));
  assert_ui_tag_rgba(editor->buffer, "code_block", "paragraph-background-rgba",
                     light->code_block_bg);
  assert_ui_tag_rgba(editor->buffer, MARKYD_TAG_CODE_KW_A, "foreground-rgba",
                     light->code_kw_a);
  assert_ui_tag_rgba(editor->buffer, MARKYD_TAG_CODE_LITERAL, "foreground-rgba",
                     light->code_literal);
  assert_ui_tag_rgba(editor->buffer, "h1", "foreground-rgba", light->h1_color);
  assert_ui_tag_rgba(editor->buffer, "viewmd_search_match", "background-rgba",
                     light->search_match_bg);
  assert_ui_tag_rgba(editor->buffer, "viewmd_search_current", "background-rgba",
                     light->search_current_bg);
  assert_widget_bg_rgba(header_cell, light->table_header_bg);

  /* Live switch to dark theme WITHOUT redefining theme_base_color:
   * must detect dark via computed text-view background and update via style-updated. */
  gtk_css_provider_load_from_data(
      sim_theme,
      "textview { background-color: #181a1f; color: #e6e6e6; }",
      -1, NULL);
  pump(150);

  g_assert_true(markyd_window_is_system_theme_dark(window));
  assert_ui_tag_rgba(editor->buffer, "code_block", "paragraph-background-rgba",
                     dark->code_block_bg);
  assert_ui_tag_rgba(editor->buffer, MARKYD_TAG_CODE_KW_A, "foreground-rgba",
                     dark->code_kw_a);
  assert_ui_tag_rgba(editor->buffer, MARKYD_TAG_CODE_LITERAL, "foreground-rgba",
                     dark->code_literal);
  assert_ui_tag_rgba(editor->buffer, "h1", "foreground-rgba", dark->h1_color);
  assert_ui_tag_rgba(editor->buffer, "viewmd_search_match", "background-rgba",
                     dark->search_match_bg);
  assert_widget_bg_rgba(header_cell, dark->table_header_bg);

  /* Live switch back to light theme triggers style-updated again. */
  gtk_css_provider_load_from_data(
      sim_theme,
      "textview { background-color: #fafafa; color: #1a1d21; }",
      -1, NULL);
  pump(150);

  g_assert_false(markyd_window_is_system_theme_dark(window));
  assert_ui_tag_rgba(editor->buffer, "code_block", "paragraph-background-rgba",
                     light->code_block_bg);
  assert_ui_tag_rgba(editor->buffer, MARKYD_TAG_CODE_KW_A, "foreground-rgba",
                     light->code_kw_a);
  assert_widget_bg_rgba(header_cell, light->table_header_bg);

  /* Clean up simulated theme provider. */
  gtk_style_context_remove_provider_for_screen(
      gdk_screen_get_default(), GTK_STYLE_PROVIDER(sim_theme));
  g_object_unref(sim_theme);

  /* 3) Also test GtkSettings gtk-application-prefer-dark-theme live toggle. */
  GtkSettings *settings = gtk_settings_get_default();
  gboolean orig_prefer_dark = FALSE;
  g_object_get(settings, "gtk-application-prefer-dark-theme", &orig_prefer_dark,
               NULL);

  g_object_set(settings, "gtk-application-prefer-dark-theme", TRUE, NULL);
  pump(150);
  g_assert_true(markyd_window_is_system_theme_dark(window));
  assert_ui_tag_rgba(editor->buffer, "code_block", "paragraph-background-rgba",
                     dark->code_block_bg);

  g_object_set(settings, "gtk-application-prefer-dark-theme", FALSE, NULL);
  pump(150);
  g_assert_false(markyd_window_is_system_theme_dark(window));
  assert_ui_tag_rgba(editor->buffer, "code_block", "paragraph-background-rgba",
                     light->code_block_bg);

  g_object_set(settings, "gtk-application-prefer-dark-theme", orig_prefer_dark,
               NULL);
  pump(50);
}

static void test_table_line_wrap_and_resize(Fixture *fixture,
                                            gconstpointer unused) {
  (void)unused;
  MarkydEditor *editor = fixture->application->editor;
  GtkWidget *win = fixture->application->window->window;

  const gchar *doc =
      "## Description Table\n\n"
      "| Flag | Description |\n"
      "| :--- | ---: |\n"
      "| `--verbose` | This is a long description that explains how verbose logging works across multiple subsystems and should wrap cleanly to fit the window width without forcing horizontal scrolling. |\n"
      "| `--url` | https://example.com/very/long/unbroken/path/segment/for/testing/word_char_wrapping_behavior |\n\n"
      "## Small Table\n\n"
      "| A | B |\n"
      "| :---: | --- |\n"
      "| 1 | 2 |\n\n"
      "## Dense Table\n\n"
      "| ColOneHeader | ColTwoHeader | ColThreeHdr | ColFourHdr | ColFiveHdr | ColSixHeader | ColSevenHdr | ColEightHdr |\n"
      "| --- | --- | --- | --- | --- | --- | --- | --- |\n"
      "| Long value one here | Long value two here | Long value three here | Long value four here | Long value five here | Long value six here | Long value seven here | Long value eight here |\n";

  gtk_window_resize(GTK_WINDOW(win), 600, 700);
  markyd_editor_set_content(editor, doc);
  pump(300);

  /* Collect all 3 table widgets in document order. */
  GtkTextIter iter, end;
  gtk_text_buffer_get_bounds(editor->buffer, &iter, &end);
  GPtrArray *tables = g_ptr_array_new();
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor && g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_ANCHOR_DATA)) {
      GtkWidget *table = g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_WIDGET_DATA);
      g_assert_nonnull(table);
      g_ptr_array_add(tables, table);
    }
    gtk_text_iter_forward_char(&iter);
  }
  g_assert_cmpuint(tables->len, ==, 3);

  GtkWidget *desc_table = g_ptr_array_index(tables, 0);
  GtkWidget *small_table = g_ptr_array_index(tables, 1);
  GtkWidget *dense_table = g_ptr_array_index(tables, 2);

  /* 1) Wide 2-column table fits inside the 600px window and wraps cleanly. */
  GtkAllocation desc_600;
  gtk_widget_get_allocation(desc_table, &desc_600);
  g_assert_cmpint(desc_600.width, <=, 580);
  g_assert_cmpint(desc_600.width, >, 400);

  GtkWidget *flag_cell = find_table_cell(desc_table, 1, 0);
  GtkWidget *desc_cell = find_table_cell(desc_table, 1, 1);
  g_assert_nonnull(flag_cell);
  g_assert_nonnull(desc_cell);
  GtkAllocation flag_alloc, desc_cell_alloc;
  gtk_widget_get_allocation(flag_cell, &flag_alloc);
  gtk_widget_get_allocation(desc_cell, &desc_cell_alloc);
  /* Narrow column stays compact instead of taking 50% of the table width. */
  g_assert_cmpint(flag_alloc.width, <, 180);
  g_assert_cmpint(desc_cell_alloc.width, >, flag_alloc.width * 2);

  GtkWidget *desc_label = gtk_bin_get_child(GTK_BIN(desc_cell));
  g_assert_true(GTK_IS_LABEL(desc_label));
  g_assert_true(gtk_label_get_line_wrap(GTK_LABEL(desc_label)));
  g_assert_cmpint(gtk_label_get_justify(GTK_LABEL(desc_label)), ==, GTK_JUSTIFY_RIGHT);
  g_assert_cmpint(pango_layout_get_line_count(gtk_label_get_layout(GTK_LABEL(desc_label))), >=, 2);

  /* 2) Narrowing the window to 400px wraps further (smaller width, taller height). */
  gtk_window_resize(GTK_WINDOW(win), 400, 700);
  pump(300);
  GtkAllocation desc_400;
  gtk_widget_get_allocation(desc_table, &desc_400);
  g_assert_cmpint(desc_400.width, <, desc_600.width);
  g_assert_cmpint(desc_400.width, <=, 380);
  g_assert_cmpint(desc_400.height, >, desc_600.height);

  /* 3) Dense 8-column table respects minimum column floor instead of crushing. */
  GtkAllocation dense_400;
  gtk_widget_get_allocation(dense_table, &dense_400);
  g_assert_cmpint(dense_400.width, >, 450);

  /* 4) Widening the window to 1200px un-wraps (wider, shorter) while small table stays compact. */
  gtk_window_resize(GTK_WINDOW(win), 1200, 700);
  pump(300);
  GtkAllocation desc_1200, small_1200;
  gtk_widget_get_allocation(desc_table, &desc_1200);
  gtk_widget_get_allocation(small_table, &small_1200);
  g_assert_cmpint(desc_1200.width, >, desc_600.width);
  g_assert_cmpint(desc_1200.height, <, desc_600.height);
  g_assert_cmpint(small_1200.width, <, 200);

  GtkWidget *center_cell = find_table_cell(small_table, 0, 0);
  GtkWidget *center_label = gtk_bin_get_child(GTK_BIN(center_cell));
  g_assert_cmpint(gtk_label_get_justify(GTK_LABEL(center_label)), ==, GTK_JUSTIFY_CENTER);

  g_ptr_array_free(tables, TRUE);
}

static void test_pending_restore_cleanup(Fixture *fixture, gconstpointer unused) {
  (void)unused;
  MarkydEditor *editor = fixture->application->editor;
  gchar *changed = g_strconcat(editor->source_content, "Changed", NULL);
  markyd_editor_reload_content(editor, changed);
  g_free(changed);
  while (editor->markdown_idle_id)
    g_main_context_iteration(NULL, FALSE);
  g_assert_cmpuint(editor->scroll_restore_id, !=, 0);
  gtk_widget_destroy(fixture->application->window->window);
  markyd_app_free(fixture->application);
  fixture->application = NULL;
  pump(200);
}

int main(int argc, char **argv) {
  gchar *config_directory = g_dir_make_tmp("viewmd-watch-ui-config-XXXXXX", NULL);
  g_setenv("XDG_CONFIG_HOME", config_directory, TRUE);
  gtk_init(&argc, &argv);
  g_test_init(&argc, &argv, NULL);
  test_application = gtk_application_new("org.viewmd.watchtests", G_APPLICATION_NON_UNIQUE);
  GError *error = NULL;
  g_assert_true(g_application_register(G_APPLICATION(test_application), NULL, &error));
  g_assert_no_error(error);
#define ADD_TEST(name, function) \
  g_test_add("/watch-ui/" name, Fixture, NULL, setup, function, teardown)
  ADD_TEST("scroll-position", test_scroll_position);
  ADD_TEST("settings-apply-cancel", test_settings);
  ADD_TEST("front-matter-settings", test_front_matter_settings);
  ADD_TEST("footnote-navigation", test_footnote_navigation);
  ADD_TEST("footnote-superscript-zoom", test_footnote_superscript_zoom);
  ADD_TEST("table-images-render-and-scale", test_table_images_render_and_scale);
  ADD_TEST("table-image-links-and-search", test_table_image_links_and_search);
  ADD_TEST("table-line-wrap-and-resize", test_table_line_wrap_and_resize);
  ADD_TEST("theme-live-preview", test_theme_live_preview_apply_and_cancel);
  ADD_TEST("theme-tables-code-system-live",
           test_theme_tables_code_and_system_live_switch);
  ADD_TEST("inline-images-layout", test_inline_images_layout);
  ADD_TEST("remote-images-opt-in", test_remote_images_opt_in);
  ADD_TEST("pending-restore-cleanup", test_pending_restore_cleanup);
  gint result = g_test_run();
  g_object_unref(test_application);
  g_remove(config_get_path());
  gchar *app_directory = g_path_get_dirname(config_get_path());
  g_rmdir(app_directory);
  g_free(app_directory);
  g_rmdir(config_directory);
  g_free(config_directory);
  return result;
}
