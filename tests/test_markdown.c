#include "config.h"
#include "code_highlight.h"
#include "markdown.h"
#include "footnotes.h"
#include "md4c/md4c.h"
#include <math.h>
#include <string.h>

static GtkTextBuffer *new_buffer(void) {
  GtkTextBuffer *buffer = gtk_text_buffer_new(NULL);
  markdown_init_tags(buffer);
  return buffer;
}

static gchar *buffer_text(GtkTextBuffer *buffer) {
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(buffer, &start, &end);
  return gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
}

static void assert_text(GtkTextBuffer *buffer, const gchar *expected) {
  gchar *text = buffer_text(buffer);
  g_assert_cmpstr(text, ==, expected);
  g_free(text);
}

static void test_reload_link_tags(void) {
  GtkTextBuffer *buffer = new_buffer();
  GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer);
  gint baseline = gtk_text_tag_table_get_size(table);

  for (guint i = 0; i < 50; i++) {
    markdown_apply_tags(buffer, "[One](https://one.example) [Two](#two)");
    g_assert_cmpint(gtk_text_tag_table_get_size(table), ==, baseline + 2);
    GtkTextIter at;
    gtk_text_buffer_get_start_iter(buffer, &at);
    GSList *tags = gtk_text_iter_get_tags(&at);
    gboolean found_url = FALSE;
    for (GSList *item = tags; item; item = item->next) {
      const gchar *url = g_object_get_data(G_OBJECT(item->data),
                                           VIEWMD_LINK_URL_DATA);
      if (g_strcmp0(url, "https://one.example") == 0) {
        found_url = TRUE;
      }
    }
    g_assert_true(found_url);
    g_slist_free(tags);
  }

  markdown_apply_tags(buffer, "No links");
  g_assert_cmpint(gtk_text_tag_table_get_size(table), ==, baseline);
  g_object_unref(buffer);
}

static void test_reload_heading_anchors(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "# Removed\n\n# Kept\n\n# Kept\n");
  g_assert_nonnull(gtk_text_buffer_get_mark(buffer, "viewmd-anchor-kept-1"));

  for (guint i = 0; i < 3; i++) {
    markdown_apply_tags(buffer, "Intro\n\n# Kept\n");
    g_assert_null(gtk_text_buffer_get_mark(buffer, "viewmd-anchor-removed"));
    g_assert_null(gtk_text_buffer_get_mark(buffer, "viewmd-anchor-kept-1"));
    GtkTextMark *mark = gtk_text_buffer_get_mark(buffer, "viewmd-anchor-kept");
    g_assert_nonnull(mark);
    GtkTextIter at;
    gtk_text_buffer_get_iter_at_mark(buffer, &at, mark);
    g_assert_cmpint(gtk_text_iter_get_offset(&at), ==, 7);
  }

  markdown_apply_tags(buffer, NULL);
  g_assert_null(gtk_text_buffer_get_mark(buffer, "viewmd-anchor-kept"));
  g_object_unref(buffer);
}

static void test_reload_preserves_other_state(void) {
  GtkTextBuffer *buffer = new_buffer();
  GtkTextTag *custom = gtk_text_buffer_create_tag(buffer, "custom", NULL);
  GtkTextTag *anonymous = gtk_text_buffer_create_tag(buffer, NULL, NULL);
  g_object_ref(anonymous);
  GtkTextIter at;
  gtk_text_buffer_get_start_iter(buffer, &at);
  GtkTextMark *bookmark = gtk_text_buffer_create_mark(buffer, "bookmark", &at, TRUE);

  markdown_apply_tags(buffer, "# Heading\n\n[link](https://example.com)");
  markdown_apply_tags(buffer, "# Heading\n\n[link](https://other.example)");
  GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer);
  g_assert_true(gtk_text_tag_table_lookup(table, "custom") == custom);
  g_assert_true(gtk_text_buffer_get_mark(buffer, "bookmark") == bookmark);
  GtkTextIter end;
  gtk_text_buffer_get_bounds(buffer, &at, &end);
  gtk_text_buffer_apply_tag(buffer, anonymous, &at, &end);
  g_assert_true(gtk_text_iter_has_tag(&at, anonymous));
  g_object_unref(anonymous);
  g_object_unref(buffer);
}

static void test_reload_buffers_independent(void) {
  GtkTextBuffer *first = new_buffer();
  GtkTextBuffer *second = new_buffer();
  markdown_apply_tags(first, "# First\n\n[link](#first)");
  markdown_apply_tags(second, "# Second\n\n[link](#second)");
  gint second_tags = gtk_text_tag_table_get_size(gtk_text_buffer_get_tag_table(second));
  markdown_apply_tags(first, "");
  g_object_unref(first);
  g_assert_nonnull(gtk_text_buffer_get_mark(second, "viewmd-anchor-second"));
  g_assert_cmpint(gtk_text_tag_table_get_size(gtk_text_buffer_get_tag_table(second)),
                  ==, second_tags);
  g_object_unref(second);
}

static void test_task_statuses(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "- [x] Done\n- [ ] Open\n- [X] Also done\n- Plain\n");
  assert_text(buffer, "☑ Done\n☐ Open\n☑ Also done\n• Plain\n");
  g_object_unref(buffer);
}

static void test_nested_tasks(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "- [ ] Parent\n  - [x] Child\n  - Plain child\n- [x] Last\n");
  assert_text(buffer, "☐ Parent\n☑ Child\n• Plain child\n☑ Last\n");
  g_object_unref(buffer);
}

static void test_ordered_tasks(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "9. [ ] Open\n10. Plain\n11. [X] Done\n12. Last\n");
  assert_text(buffer, "☐ Open\n10. Plain\n☑ Done\n12. Last\n");
  g_object_unref(buffer);
}

static void test_task_hanging_indent(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "- [ ] Task\n  continuation\n");
  assert_text(buffer, "☐ Task continuation\n");
  GtkTextIter at;
  gtk_text_buffer_get_start_iter(buffer, &at);
  GSList *tags = gtk_text_iter_get_tags(&at);
  gboolean found_indent = FALSE;
  for (GSList *item = tags; item; item = item->next) {
    gint indent = 0;
    g_object_get(item->data, "indent", &indent, NULL);
    if (indent < 0) {
      found_indent = TRUE;
      gtk_text_buffer_get_iter_at_offset(buffer, &at, 7);
      g_assert_true(gtk_text_iter_has_tag(&at, item->data));
    }
  }
  g_assert_true(found_indent);
  g_slist_free(tags);
  g_object_unref(buffer);
}

static void test_soft_and_hard_line_breaks(void) {
  GtkTextBuffer *buffer = new_buffer();

  /* Issue #11: soft line breaks join wrapped paragraph lines with a space. */
  markdown_apply_tags(buffer,
      "This is one paragraph\n"
      "written across\n"
      "three source lines.");
  assert_text(buffer, "This is one paragraph written across three source lines.");

  /* Single trailing / leading spaces around soft breaks do not double up. */
  markdown_apply_tags(buffer, "Line one \n   Line two");
  assert_text(buffer, "Line one Line two");

  /* Explicit hard breaks (two trailing spaces or backslash) insert newlines. */
  markdown_apply_tags(buffer, "Line one  \nLine two\\\nLine three");
  assert_text(buffer, "Line one\nLine two\nLine three");

  /* Blank lines still separate paragraphs. */
  markdown_apply_tags(buffer, "Para one\nwrapped.\n\nPara two\nwrapped.");
  assert_text(buffer, "Para one wrapped.\n\nPara two wrapped.");

  /* Blockquotes reflow within a paragraph while keeping paragraph breaks. */
  markdown_apply_tags(buffer, "> Quoted line\n> continues here.\n>\n> Second quote.");
  assert_text(buffer, "Quoted line continues here.\n\nSecond quote.");

  /* Fenced and indented code blocks preserve literal newlines untouched. */
  markdown_apply_tags(buffer, "```\nline 1\nline 2\n```\n");
  assert_text(buffer, "line 1\nline 2\n");
  markdown_apply_tags(buffer, "    indented 1\n    indented 2\n");
  assert_text(buffer, "indented 1\nindented 2\n");

  /* Multi-line Setext headings join with a space and generate the right slug. */
  markdown_apply_tags(buffer, "Wrapped\nHeading\n=======\n");
  assert_text(buffer, "Wrapped Heading\n");
  g_assert_nonnull(gtk_text_buffer_get_mark(buffer, "viewmd-anchor-wrapped-heading"));

  /* Multi-line image alt text joins with a space. */
  markdown_apply_tags(buffer, "![Alt line 1\nline 2](img.png)");
  GtkTextIter at;
  gtk_text_buffer_get_start_iter(buffer, &at);
  GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&at);
  g_assert_nonnull(anchor);
  g_assert_cmpstr(g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_ALT_DATA),
                  ==, "Alt line 1 line 2");

  g_object_unref(buffer);
}

static void test_entity_names(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer,
      "&copy; &mdash; caf&eacute; A&nbsp;B &amp; &lt; &gt; &quot; &apos; "
      "&NotEqualTilde; &Afr; &CounterClockwiseContourIntegral;");
  assert_text(buffer, "© — café A\302\240B & < > \" ' ≂̸ 𝔄 ∳");
  g_object_unref(buffer);
}

static void test_entity_numbers(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "&#169; &#x2014; &#X1F600; &#0; &#xD800; "
                               "&#xDFFF; &#1114112; &#xFFFFFF;");
  assert_text(buffer, "© — 😀 � � � � �");
  g_object_unref(buffer);
}

static void test_entity_literals(void) {
  GtkTextBuffer *buffer = new_buffer();
  const gchar *text = "&MadeUpEntity; &COPYwrong; &copy &#; &#x; &#xGG; "
                       "&#12345678; &#x1234567;";
  markdown_apply_tags(buffer, text);
  assert_text(buffer, text);
  markdown_apply_tags(buffer, "&amp;copy; &#38;copy; \\&copy; &#42;literal&#42;");
  assert_text(buffer, "&copy; &copy; &copy; *literal*");
  GtkTextIter at;
  gtk_text_buffer_get_iter_at_offset(buffer, &at, 23);
  g_assert_false(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(
      gtk_text_buffer_get_tag_table(buffer), "italic")));
  g_object_unref(buffer);
}

static void test_entities_in_code(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "`&copy; &#169;`\n\n```\n&amp; &#x2014;\n```\n");
  assert_text(buffer, "&copy; &#169;\n\n&amp; &#x2014;\n");
  markdown_apply_tags(buffer, "    &copy; &#169;\n");
  assert_text(buffer, "&copy; &#169;\n");
  g_object_unref(buffer);
}

static void test_entity_attributes(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "[A &amp; B](https://example.com/?a=1&amp;b=2&#35;part)");
  assert_text(buffer, "A & B");
  GtkTextIter at;
  gtk_text_buffer_get_start_iter(buffer, &at);
  GSList *tags = gtk_text_iter_get_tags(&at);
  gboolean found_url = FALSE;
  for (GSList *item = tags; item; item = item->next) {
    const gchar *url = g_object_get_data(G_OBJECT(item->data), VIEWMD_LINK_URL_DATA);
    if (url) {
      g_assert_cmpstr(url, ==, "https://example.com/?a=1&b=2#part");
      found_url = TRUE;
    }
  }
  g_assert_true(found_url);
  g_slist_free(tags);

  markdown_apply_tags(buffer, "![A &amp; B](images/a&amp;b.png)");
  gtk_text_buffer_get_start_iter(buffer, &at);
  GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&at);
  g_assert_nonnull(anchor);
  g_assert_cmpstr(g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_SRC_DATA),
                  ==, "images/a&b.png");
  g_assert_cmpstr(g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_ALT_DATA),
                  ==, "A & B");

  markdown_apply_tags(buffer, "![A](images/a\\&amp;b.png)");
  gtk_text_buffer_get_start_iter(buffer, &at);
  anchor = gtk_text_iter_get_child_anchor(&at);
  g_assert_nonnull(anchor);
  g_assert_cmpstr(g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_SRC_DATA),
                  ==, "images/a&amp;b.png");
  g_object_unref(buffer);
}

static void test_entities_in_headings_and_tables(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "# Tom &amp; Jerry\n\n| Header |\n| --- |\n"
                               "| &copy; &amp; &lt;b&gt; &NotEqualTilde; |\n");
  g_assert_nonnull(gtk_text_buffer_get_mark(buffer, "viewmd-anchor-tom-jerry"));
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(buffer, &start, &end);
  gchar *text = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
  g_assert_nonnull(strstr(text, "© & <b> ≂̸"));
  g_free(text);
  g_object_unref(buffer);
}

static void test_front_matter_closed(void) {
  const gchar *prefixes[] = {
    "---\ntitle: Hidden\ntags: [a, b]\n---\n",
    "---\ntitle: Hidden\n...\n",
    "---\r\ntitle: Hidden\r\n---\r\n",
    "\xEF\xBB\xBF---\ntitle: Hidden\n---\n",
    "--- \t\ntitle: Hidden\n... \t\n",
    "---\n---\n",
    "---\ntitle: |\n  ---\n  Indented delimiter\n---\n"
  };
  const gchar *body = "# Visible\n\nA **bold** paragraph.\n\n---\n\nEnd.";
  GtkTextBuffer *expected = new_buffer();
  markdown_apply_tags(expected, body);
  gchar *text = buffer_text(expected);
  GtkTextBuffer *buffer = new_buffer();
  for (guint i = 0; i < G_N_ELEMENTS(prefixes); i++) {
    gchar *source = g_strconcat(prefixes[i], body, NULL);
    markdown_apply_tags(buffer, source);
    assert_text(buffer, text);
    g_assert_nonnull(gtk_text_buffer_get_mark(buffer, "viewmd-anchor-visible"));
    g_free(source);
  }
  g_free(text);
  g_object_unref(expected);
  g_object_unref(buffer);
}

static void test_front_matter_only(void) {
  const gchar *sources[] = {
    "---\ntitle: Hidden\n---",
    "---\ntitle: Hidden\n...",
    "---\n---\n",
    "---\ntitle: Hidden\n---\n\n"
  };
  GtkTextBuffer *buffer = new_buffer();
  for (guint i = 0; i < G_N_ELEMENTS(sources); i++) {
    markdown_apply_tags(buffer, sources[i]);
    assert_text(buffer, "");
  }
  g_object_unref(buffer);
}

static void test_front_matter_boundaries(void) {
  const gchar *sources[] = {
    "---\ntitle: Keep", /* No closing delimiter. */
    "---\ntitle: Keep\n----\n",
    "---\ntitle: Keep\n... trailing text\n",
    "---\ntitle: Keep\n  ---\n", /* Indented YAML content is not a delimiter. */
    "\n---\ntitle: Keep\n---\n", /* Opening must be on the first line. */
    "Intro\n\n---\ntitle: Keep\n---\n",
    " ---\ntitle: Keep\n---\n",
    "----\ntitle: Keep\n---\n",
    "--- trailing text\ntitle: Keep\n---\n"
  };
  GtkTextBuffer *buffer = new_buffer();
  for (guint i = 0; i < G_N_ELEMENTS(sources); i++) {
    markdown_apply_tags(buffer, sources[i]);
    gchar *text = buffer_text(buffer);
    g_assert_nonnull(strstr(text, "title: Keep"));
    g_free(text);
  }
  markdown_apply_tags(buffer, "---\n\nBody");
  assert_text(buffer, "──────\n\nBody");
  markdown_apply_tags(buffer, "---");
  assert_text(buffer, "──────\n\n");
  g_object_unref(buffer);
}

static void test_front_matter_in_code(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "```yaml\n---\ntitle: Keep\n---\n```\n");
  assert_text(buffer, "---\ntitle: Keep\n---\n");
  g_object_unref(buffer);
}

static void test_front_matter_reload(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "# Hidden\n\n[Old](#hidden)");
  markdown_apply_tags(buffer, "---\n# Hidden\n[Old](#hidden)\n---\n# Visible\n");
  assert_text(buffer, "Visible\n");
  g_assert_null(gtk_text_buffer_get_mark(buffer, "viewmd-anchor-hidden"));
  g_assert_nonnull(gtk_text_buffer_get_mark(buffer, "viewmd-anchor-visible"));
  markdown_apply_tags(buffer, "# Restored\n");
  assert_text(buffer, "Restored\n");
  g_object_unref(buffer);
}

static void test_front_matter_setting(void) {
  GtkTextBuffer *buffer = new_buffer();
  const gchar *source = "---\ntitle: Metadata\n---\n# Body\n";
  g_assert_true(config->hide_front_matter);
  markdown_apply_tags(buffer, source);
  assert_text(buffer, "Body\n");
  config->hide_front_matter = FALSE;
  markdown_apply_tags(buffer, source);
  assert_text(buffer, "──────\n\ntitle: Metadata\n\n──────\n\nBody\n");
  markdown_apply_tags(buffer, "---\n---\n# Body\n");
  assert_text(buffer, "──────\n\n──────\n\nBody\n");
  config->hide_front_matter = TRUE;
  markdown_apply_tags(buffer, source);
  assert_text(buffer, "Body\n");
  g_object_unref(buffer);
}

static const gchar *link_at(GtkTextBuffer *buffer, gint offset) {
  GtkTextIter at;
  gtk_text_buffer_get_iter_at_offset(buffer, &at, offset);
  GSList *tags = gtk_text_iter_get_tags(&at);
  const gchar *href = NULL;
  for (GSList *item = tags; item; item = item->next) {
    const gchar *candidate = g_object_get_data(G_OBJECT(item->data), VIEWMD_LINK_URL_DATA);
    if (candidate)
      href = candidate;
  }
  g_slist_free(tags);
  return href;
}

static void test_footnotes_basic(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "First[^named], again[^named], second[^1].\n\n"
      "[^1]: Numbered source.\n[^named]: Named **source**.\n");
  gchar *text = buffer_text(buffer);
  g_assert_true(g_str_has_prefix(text, "First[1], again[1], second[2]."));
  g_assert_null(strstr(text, "Footnotes"));
  g_assert_nonnull(strstr(text, "──────\n\n1. Named source."));
  g_assert_nonnull(strstr(text, "Named source."));
  g_assert_nonnull(strstr(text, "Numbered source."));
  g_assert_true(strstr(text, "Named source.") < strstr(text, "Numbered source."));
  g_assert_null(strstr(text, "[^"));
  g_assert_cmpstr(link_at(buffer, 5), ==, "viewmd-footnote:note-1");
  for (guint i = 1; i <= 2; i++) {
    gchar *name = g_strdup_printf("viewmd-footnote:ref-1-%u", i);
    g_assert_nonnull(gtk_text_buffer_get_mark(buffer, name));
    g_free(name);
  }
  g_assert_nonnull(gtk_text_buffer_get_mark(buffer, "viewmd-footnote:note-2"));
  GtkTextIter at;
  gtk_text_buffer_get_iter_at_offset(buffer, &at, 5);
  g_assert_true(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(
      gtk_text_buffer_get_tag_table(buffer), "footnote_reference")));
  g_assert_false(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(
      gtk_text_buffer_get_tag_table(buffer), "link")));
  g_assert_nonnull(strstr(text, "1. Named source. ↩ ↩"));
  g_assert_nonnull(strstr(text, "2. Numbered source. ↩"));
  const gchar *note = strstr(text, "1. Named");
  gtk_text_buffer_get_iter_at_offset(buffer, &at, g_utf8_pointer_to_offset(text, note));
  GSList *tags = gtk_text_iter_get_tags(&at);
  for (GSList *item = tags; item; item = item->next) {
    gint margin = 0;
    g_object_get(item->data, "left-margin", &margin, NULL);
    g_assert_cmpint(margin, ==, 0);
  }
  g_slist_free(tags);
  g_assert_false(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(
      gtk_text_buffer_get_tag_table(buffer), "list_bullet")));
  gint underline = -1;
  gdouble scale = 1;
  g_object_get(gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buffer),
      "footnote_link"), "underline", &underline, NULL);
  g_object_get(gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(buffer),
      "footnote_reference"), "scale", &scale, NULL);
  g_assert_cmpint(underline, ==, PANGO_UNDERLINE_NONE);
  g_assert_cmpfloat(scale, <, 0.75);
  g_free(text);
  g_object_unref(buffer);
}

static void assert_no_footnotes(const gchar *source) {
  FootnoteDocument *document = footnotes_prepare(source, MD_DIALECT_GITHUB);
  g_assert_cmpstr(footnotes_source(document), ==, source);
  footnotes_free(document);
}

static void test_footnotes_code_definitions(void) {
  const gchar *examples[] = {
    "```md\n[^fake]: fenced\n```\n\nUse[^fake].\n",
    "```\n[^fake]: unclosed fence\n\nUse[^fake].\n",
    "~~~\n[^fake]: unclosed fence",
    "~~~~\n[^fake]: fenced\n~~~\n[^other]: still fenced\n~~~~\nUse[^fake].\n",
    "````\n```\n[^fake]: longer fence\n```\n````\nUse[^fake].\n",
    "    [^fake]: indented\n\nUse[^fake].\n",
    "\t[^fake]: indented\n\nUse[^fake].\n",
    "`start\n[^fake]: inline code\nend`\n\nUse[^fake].\n",
    "``start `\n[^fake]: inline code\nend``\n\nUse[^fake].\n",
    "- item\n\n  ```\n  [^fake]: list code\n  ```\n\nUse[^fake].\n",
    "> ```\n> [^fake]: quoted code\n> ```\n\nUse[^fake].\n",
    "<!--\n[^fake]: comment\n-->\n\nUse[^fake].\n",
    "<pre>\n[^fake]: HTML code\n</pre>\n\nUse[^fake].\n",
    "\\[^fake]: escaped definition\n\nUse[^fake].\n",
    "[^]: empty label\n\nUse[^].\n",
    "[^two words]: invalid label\n\nUse[^two words].\n"
  };
  for (guint i = 0; i < G_N_ELEMENTS(examples); i++) {
    g_test_message("Definition example %u", i);
    assert_no_footnotes(examples[i]);
  }
}

static void test_footnotes_code_references(void) {
  const gchar *examples[] = {
    "`[^n]`", "``code ` [^n]``", "`start\n[^n]\nend`",
    "```md\n[^n]\n```\n", "~~~\n[^n]\n~~~\n",
    "````\n```\n[^n]\n```\n````\n", "    [^n]\n", "\t[^n]\n",
    "- item\n\n  ```\n  [^n]\n  ```\n",
    "> ```\n> [^n]\n> ```\n", "\\[^n]", "&#91;^n]",
    "[label[^n]](https://example.com)", "[^n](https://example.com)",
    "![alt[^n]](image.png)", "[label](https://example.com/[^n])",
    "<!-- [^n] -->", "<pre>\n[^n]\n</pre>\n"
  };
  for (guint i = 0; i < G_N_ELEMENTS(examples); i++) {
    gchar *source = g_strconcat(examples[i], "\n\nReal[^n].\n\n[^n]: Note.\n", NULL);
    FootnoteDocument *document = footnotes_prepare(source, MD_DIALECT_GITHUB);
    g_test_message("Reference example %u", i);
    g_assert_true(g_str_has_prefix(footnotes_source(document), examples[i]));
    g_assert_null(strstr(footnotes_source(document), "ref-1-2"));
    /* Only the real reference creates a superscript link. */
    guint references = 0;
    const gchar *at = footnotes_source(document);
    while ((at = strstr(at, "(viewmd-footnote:"))) {
      const gchar *end = strchr(++at, ')');
      g_assert_nonnull(end);
      gchar *token = g_strndup(at, end - at);
      const FootnoteLink *link = footnotes_lookup_link(document, token);
      if (link && link->superscript)
        references++;
      g_free(token);
      at = end + 1;
    }
    g_assert_cmpuint(references, ==, 1);
    footnotes_free(document);
    g_free(source);
  }
}

static void test_footnotes_multiline(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "Read[^long].\n\n"
      "[^long]: First paragraph.\n    Continued.\n\n"
      "    Second **paragraph**.\n\n    ```\n    [^literal]: code\n    ```\n\n"
      "    - A list\n    - Another item\n\nAfter.\n");
  gchar *text = buffer_text(buffer);
  g_assert_nonnull(strstr(text, "Read[1]."));
  g_assert_nonnull(strstr(text, "First paragraph. Continued."));
  g_assert_nonnull(strstr(text, "Second paragraph."));
  g_assert_nonnull(strstr(text, "[^literal]: code"));
  g_assert_nonnull(strstr(text, "• A list"));
  g_assert_nonnull(strstr(text, "──────"));
  g_assert_true(strstr(text, "After.") < strstr(text, "──────"));
  g_free(text);
  g_object_unref(buffer);
}

static void test_footnotes_missing_and_duplicates(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "Unknown[^missing], known[^a].\n\n"
      "[^a]: First definition.\n[^a]: Duplicate definition.\n[^unused]: Unused.\n");
  gchar *text = buffer_text(buffer);
  g_assert_nonnull(strstr(text, "Unknown[^missing], known[1]."));
  g_assert_nonnull(strstr(text, "First definition."));
  g_assert_null(strstr(text, "Duplicate definition."));
  g_assert_null(strstr(text, "Unused."));
  g_free(text);
  g_object_unref(buffer);
}

static void test_footnotes_reload(void) {
  GtkTextBuffer *buffer = new_buffer();
  /* Prime the existing list-layout tag cache before measuring transient tags. */
  markdown_apply_tags(buffer, "1. List\n");
  markdown_apply_tags(buffer, "Plain text");
  gint baseline = gtk_text_tag_table_get_size(gtk_text_buffer_get_tag_table(buffer));
  for (guint i = 0; i < 20; i++) {
    markdown_apply_tags(buffer, "A[^a].\n\n[^a]: Note.\n");
    g_assert_cmpint(gtk_text_tag_table_get_size(gtk_text_buffer_get_tag_table(buffer)),
                    ==, baseline + 2);
  }
  markdown_apply_tags(buffer, "Plain text");
  g_assert_null(gtk_text_buffer_get_mark(buffer, "viewmd-footnote:note-1"));
  g_assert_null(gtk_text_buffer_get_mark(buffer, "viewmd-footnote:ref-1-1"));
  g_assert_null(gtk_text_buffer_get_mark(buffer, "viewmd-anchor-footnotes"));
  g_assert_cmpint(gtk_text_tag_table_get_size(gtk_text_buffer_get_tag_table(buffer)),
                  ==, baseline);
  g_object_unref(buffer);
}

static void test_footnotes_boundaries(void) {
  GtkTextBuffer *buffer = new_buffer();
  markdown_apply_tags(buffer, "A[^a] and B[^a-b_c].\r\n\r\n"
      "[^a]: First.\r\n[^a-b_c]: Second.\r\n\tTab continuation.\r\n");
  gchar *text = buffer_text(buffer);
  g_assert_true(g_str_has_prefix(text, "A[1] and B[2]."));
  g_assert_nonnull(strstr(text, "Second. Tab continuation."));
  g_free(text);
  markdown_apply_tags(buffer, "A[^é].\n\n[^é]: Unicode label.");
  text = buffer_text(buffer);
  g_assert_true(g_str_has_prefix(text, "A[1]."));
  g_assert_nonnull(strstr(text, "Unicode label."));
  g_free(text);
  markdown_apply_tags(buffer, "\\\\[^a] and `unclosed [^a].\n\n[^a]: Note.");
  text = buffer_text(buffer);
  g_assert_true(g_str_has_prefix(text, "\\[1] and `unclosed [1]."));
  g_free(text);
  markdown_apply_tags(buffer, "A[^a].\n\n[^a]: ```\n    [^literal]\n    ```\n");
  text = buffer_text(buffer);
  g_assert_nonnull(strstr(text, "[^literal]\n"));
  g_assert_null(strstr(text, "```"));
  g_free(text);
  markdown_apply_tags(buffer, "[Original](viewmd-footnote:generated-1) A[^a].\n\n"
                               "[^a]: Note.");
  g_assert_cmpstr(link_at(buffer, 0), ==, "viewmd-footnote:generated-1");
  g_object_unref(buffer);
}

static void test_linked_image_anchor(void) {
  GtkTextBuffer *buffer = new_buffer();
  GtkTextIter at;
  GtkTextChildAnchor *anchor;

  markdown_apply_tags(buffer,
      "[![Watch Demo](video/showcase.jpg)](https://youtu.be/H1ZKDxxBVUc)");
  gtk_text_buffer_get_start_iter(buffer, &at);
  anchor = gtk_text_iter_get_child_anchor(&at);
  g_assert_nonnull(anchor);
  g_assert_cmpstr(g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_SRC_DATA),
                  ==, "video/showcase.jpg");
  g_assert_cmpstr(g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_ALT_DATA),
                  ==, "Watch Demo");
  g_assert_cmpstr(g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_HREF_DATA),
                  ==, "https://youtu.be/H1ZKDxxBVUc");

  markdown_apply_tags(buffer, "![**Bold** and *italic*](img.png)");
  gtk_text_buffer_get_start_iter(buffer, &at);
  anchor = gtk_text_iter_get_child_anchor(&at);
  g_assert_nonnull(anchor);
  g_assert_cmpstr(g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_SRC_DATA),
                  ==, "img.png");
  g_assert_cmpstr(g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_ALT_DATA),
                  ==, "Bold and italic");
  g_assert_null(g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_HREF_DATA));
  g_object_unref(buffer);
}

static void assert_slice(GtkTextBuffer *buffer, const gchar *expected) {
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(buffer, &start, &end);
  gchar *slice = gtk_text_buffer_get_slice(buffer, &start, &end, FALSE);
  g_assert_cmpstr(slice, ==, expected);
  g_free(slice);
}

static void test_inline_images_flow(void) {
  GtkTextBuffer *buffer = new_buffer();
  GtkTextIter iter, end;

  /* Issue #7: consecutive badges separated by soft breaks flow on one line. */
  markdown_apply_tags(buffer,
      "[![Build](https://img.shields.io/badge/build-passing-green)](#)\n"
      "[![License](https://img.shields.io/badge/license-MIT-blue)](#)\n"
      "[![Version](https://img.shields.io/badge/version-1.0-orange)](#)\n");
  assert_slice(buffer, "\xEF\xBF\xBC \xEF\xBF\xBC \xEF\xBF\xBC");
  /* Separating spaces must not inherit the link tag. */
  g_assert_null(link_at(buffer, 1));

  /* Images mixed inline with text stay on the same line. */
  markdown_apply_tags(buffer, "text ![icon](x.png) more text");
  assert_slice(buffer, "text \xEF\xBF\xBC more text");

  /* Consecutive images separated by spaces stay on one line. */
  markdown_apply_tags(buffer, "![A](a.png) ![B](b.png)");
  assert_slice(buffer, "\xEF\xBF\xBC \xEF\xBF\xBC");

  /* Explicit hard line break (two trailing spaces) keeps images on separate lines. */
  markdown_apply_tags(buffer, "![A](a.png)  \n![B](b.png)");
  assert_slice(buffer, "\xEF\xBF\xBC\n\xEF\xBF\xBC");

  /* Separate paragraphs keep images separated by blank lines. */
  markdown_apply_tags(buffer, "![A](a.png)\n\n![B](b.png)");
  assert_slice(buffer, "\xEF\xBF\xBC\n\n\xEF\xBF\xBC");

  /* Image followed by soft break + text flows inline; hard break moves caption to next line. */
  markdown_apply_tags(buffer, "![Photo](photo.png)\nCaption inline");
  assert_slice(buffer, "\xEF\xBF\xBC Caption inline");
  markdown_apply_tags(buffer, "![Photo](photo.png)  \nCaption below");
  assert_slice(buffer, "\xEF\xBF\xBC\nCaption below");
  markdown_apply_tags(buffer, "![Photo](photo.png)\\\nCaption below");
  assert_slice(buffer, "\xEF\xBF\xBC\nCaption below");

  /* Standalone image followed by a heading still gets paragraph separation. */
  markdown_apply_tags(buffer, "![Shot](shot.png)\n\n## Next\n");
  assert_slice(buffer, "\xEF\xBF\xBC\n\nNext\n");

  /* Verify all 3 badge anchors were created with expected metadata. */
  markdown_apply_tags(buffer,
      "[![Build](b1.png)](#b1)\n[![License](b2.png)](#b2)\n[![Version](b3.png)](#b3)\n");
  gtk_text_buffer_get_bounds(buffer, &iter, &end);
  guint anchor_count = 0;
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor && g_object_get_data(G_OBJECT(anchor), VIEWMD_IMAGE_ANCHOR_DATA)) {
      anchor_count++;
    }
    gtk_text_iter_forward_char(&iter);
  }
  g_assert_cmpuint(anchor_count, ==, 3);
  g_object_unref(buffer);
}

static void test_table_images_search_index(void) {
  GtkTextBuffer *buffer = new_buffer();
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
      "| ![The Whale Fall](screenshots/Whale_fall.png) | ![Biome Studio](screenshots/Settings.png) |\n";

  markdown_apply_tags(buffer, doc);

  GtkTextIter iter, end;
  gtk_text_buffer_get_bounds(buffer, &iter, &end);
  GPtrArray *tables = g_ptr_array_new();
  while (!gtk_text_iter_equal(&iter, &end)) {
    GtkTextChildAnchor *anchor = gtk_text_iter_get_child_anchor(&iter);
    if (anchor && g_object_get_data(G_OBJECT(anchor), VIEWMD_TABLE_ANCHOR_DATA)) {
      g_ptr_array_add(tables, anchor);
    }
    gtk_text_iter_forward_char(&iter);
  }
  g_assert_cmpuint(tables->len, ==, 2);

  /* Table 1: header-only table with linked images. */
  ViewmdTableSearchIndex *index1 = g_object_get_data(
      G_OBJECT(g_ptr_array_index(tables, 0)), VIEWMD_TABLE_SEARCH_INDEX_DATA);
  g_assert_nonnull(index1);
  g_assert_cmpuint(index1->cells->len, ==, 2);
  ViewmdTableSearchCellRange *c0 =
      &g_array_index(index1->cells, ViewmdTableSearchCellRange, 0);
  ViewmdTableSearchCellRange *c1 =
      &g_array_index(index1->cells, ViewmdTableSearchCellRange, 1);
  g_assert_cmpint(c0->row, ==, 0);
  g_assert_cmpint(c0->col, ==, 0);
  g_assert_cmpint(c1->row, ==, 0);
  g_assert_cmpint(c1->col, ==, 1);

  /* Table 2: 4 rows x 2 cols gallery. */
  ViewmdTableSearchIndex *index2 = g_object_get_data(
      G_OBJECT(g_ptr_array_index(tables, 1)), VIEWMD_TABLE_SEARCH_INDEX_DATA);
  g_assert_nonnull(index2);
  g_assert_cmpuint(index2->cells->len, ==, 8);

  /* Hidden buffer text includes alt text, never paths, URLs, or markup tags. */
  gtk_text_buffer_get_bounds(buffer, &iter, &end);
  gchar *hidden = gtk_text_buffer_get_text(buffer, &iter, &end, TRUE);
  g_assert_nonnull(strstr(hidden, "Watch Digital Fish Tank on YouTube"));
  g_assert_nonnull(strstr(hidden, "Watch The Silver Tide on YouTube"));
  g_assert_nonnull(strstr(hidden, "The Whale Fall"));
  g_assert_nonnull(strstr(hidden, "Biome Studio"));
  g_assert_null(strstr(hidden, "video/showcase.jpg"));
  g_assert_null(strstr(hidden, "screenshots/Kelp_forest.png"));
  g_assert_null(strstr(hidden, "https://youtu.be"));
  g_assert_null(strstr(hidden, "<a href"));
  g_free(hidden);
  g_ptr_array_free(tables, TRUE);
  g_object_unref(buffer);
}

static void test_table_images_mixed_and_edge_cases(void) {
  GtkTextBuffer *buffer = new_buffer();
  const gchar *doc =
      "| Col A | Col B |\n"
      "| --- | --- |\n"
      "| **Before ![icon](icon.png) after** | [Go ![arrow](a.png) now](https://example.com/?a=1&b=2) |\n"
      "| ![**Kelp** *Forest*](kelp.png) | ![](noalt.png) |\n"
      "| [![Fallback]()](https://example.com) | [Plain &amp; Link](https://example.com/?x=1&amp;y=2) |\n";

  markdown_apply_tags(buffer, doc);
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(buffer, &start, &end);
  gchar *hidden = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
  g_assert_nonnull(strstr(hidden, "Before icon after"));
  g_assert_nonnull(strstr(hidden, "Go arrow now"));
  g_assert_nonnull(strstr(hidden, "Kelp Forest"));
  g_assert_nonnull(strstr(hidden, "Fallback"));
  g_assert_nonnull(strstr(hidden, "Plain & Link"));
  g_assert_null(strstr(hidden, "noalt.png"));
  g_assert_null(strstr(hidden, "icon.png"));
  g_assert_null(strstr(hidden, "https://example.com"));
  g_assert_null(strstr(hidden, "<a href"));
  g_free(hidden);
  g_object_unref(buffer);
}

static double srgb_channel_linear(double c) {
  return (c <= 0.03928) ? (c / 12.92) : pow((c + 0.055) / 1.055, 2.4);
}

static double wcag_contrast_ratio(const gchar *fg_hex, const gchar *bg_hex) {
  GdkRGBA fg, bg;
  g_assert_true(gdk_rgba_parse(&fg, fg_hex));
  g_assert_true(gdk_rgba_parse(&bg, bg_hex));
  double l1 = 0.2126 * srgb_channel_linear(fg.red) +
              0.7152 * srgb_channel_linear(fg.green) +
              0.0722 * srgb_channel_linear(fg.blue);
  double l2 = 0.2126 * srgb_channel_linear(bg.red) +
              0.7152 * srgb_channel_linear(bg.green) +
              0.0722 * srgb_channel_linear(bg.blue);
  if (l1 < l2) {
    double tmp = l1;
    l1 = l2;
    l2 = tmp;
  }
  return (l1 + 0.05) / (l2 + 0.05);
}

static void assert_tag_rgba(GtkTextTagTable *table, const gchar *tag_name,
                            const gchar *prop, const gchar *expected_hex) {
  GtkTextTag *tag = gtk_text_tag_table_lookup(table, tag_name);
  GdkRGBA *actual = NULL;
  GdkRGBA expected;
  g_assert_nonnull(tag);
  g_assert_true(gdk_rgba_parse(&expected, expected_hex));
  g_object_get(tag, prop, &actual, NULL);
  g_assert_nonnull(actual);
  g_assert_true(gdk_rgba_equal(actual, &expected));
  gdk_rgba_free(actual);
}

static void test_themes_catalog_and_tags(void) {
  gsize count = 0;
  const MarkydTheme *themes = config_get_themes(&count);
  g_assert_cmpuint(count, >=, 6);

  const MarkydTheme *indigo = config_lookup_theme("indigo-blaze");
  g_assert_cmpstr(indigo->id, ==, "indigo-blaze");
  g_assert_cmpstr(indigo->bg, ==, "#003740");
  g_assert_cmpstr(indigo->h1_color, ==, "#FE6700");
  g_assert_cmpstr(indigo->list_bullet_color, ==, "#FE6700");

  const MarkydTheme *forest = config_lookup_theme("forest");
  g_assert_cmpstr(forest->id, ==, "forest");

  /* Unknown theme IDs fall back safely to dark. */
  g_assert_cmpstr(config_lookup_theme("nonexistent-theme")->id, ==, "dark");

  /* System theme resolves dynamically to dark or light palette. */
  g_assert_true(config_is_system_theme("system"));
  g_assert_false(config_is_system_theme("dark"));
  g_assert_cmpstr(config_resolve_theme("system", TRUE)->id, ==, "dark");
  g_assert_cmpstr(config_resolve_theme("system", FALSE)->id, ==, "light");

  /* Every theme's markdown and syntax colors must parse cleanly and meet WCAG AA. */
  for (gsize i = 0; i < count; i++) {
    const MarkydTheme *t = &themes[i];
    GdkRGBA rgba;
    g_assert_true(gdk_rgba_parse(&rgba, t->code_bg));
    g_assert_true(gdk_rgba_parse(&rgba, t->code_fg));
    g_assert_true(gdk_rgba_parse(&rgba, t->code_block_bg));
    g_assert_true(gdk_rgba_parse(&rgba, t->code_block_fg));
    g_assert_true(gdk_rgba_parse(&rgba, t->code_kw_a));
    g_assert_true(gdk_rgba_parse(&rgba, t->code_kw_b));
    g_assert_true(gdk_rgba_parse(&rgba, t->code_kw_c));
    g_assert_true(gdk_rgba_parse(&rgba, t->code_literal));
    g_assert_true(gdk_rgba_parse(&rgba, t->quote_bg));
    g_assert_true(gdk_rgba_parse(&rgba, t->quote_fg));
    g_assert_true(gdk_rgba_parse(&rgba, t->link_fg));
    g_assert_true(gdk_rgba_parse(&rgba, t->hrule_fg));
    g_assert_true(gdk_rgba_parse(&rgba, t->h1_color));
    g_assert_true(gdk_rgba_parse(&rgba, t->h2_color));
    g_assert_true(gdk_rgba_parse(&rgba, t->h3_color));
    g_assert_true(gdk_rgba_parse(&rgba, t->list_bullet_color));

    g_assert_cmpfloat(wcag_contrast_ratio(t->code_block_fg, t->code_block_bg), >=, 4.5);
    g_assert_cmpfloat(wcag_contrast_ratio(t->code_kw_a, t->code_block_bg), >=, 4.5);
    g_assert_cmpfloat(wcag_contrast_ratio(t->code_kw_b, t->code_block_bg), >=, 4.5);
    g_assert_cmpfloat(wcag_contrast_ratio(t->code_kw_c, t->code_block_bg), >=, 4.5);
    g_assert_cmpfloat(wcag_contrast_ratio(t->code_literal, t->code_block_bg), >=, 4.5);
    g_assert_cmpfloat(wcag_contrast_ratio(t->quote_fg, t->quote_bg), >=, 4.5);
  }

  /* Switching themes updates markdown buffer tags dynamically. */
  GtkTextBuffer *buffer = new_buffer();
  GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer);

  /* Unused legacy text-table tags should not exist (tables use GTK grid widgets). */
  g_assert_null(gtk_text_tag_table_lookup(table, "table"));
  g_assert_null(gtk_text_tag_table_lookup(table, "table_header"));
  g_assert_null(gtk_text_tag_table_lookup(table, "table_separator"));

  g_free(config->theme);
  config->theme = g_strdup("indigo-blaze");
  config_apply_theme_accents(config, "indigo-blaze");
  markdown_update_accent_tags(buffer);

  assert_tag_rgba(table, "h1", "foreground-rgba", "#FE6700");
  assert_tag_rgba(table, "code", "background-rgba", indigo->code_bg);
  assert_tag_rgba(table, MARKYD_TAG_CODE_KW_A, "foreground-rgba", indigo->code_kw_a);
  assert_tag_rgba(table, MARKYD_TAG_CODE_LITERAL, "foreground-rgba", indigo->code_literal);

  /* Restore default dark theme for subsequent tests. */
  g_free(config->theme);
  config->theme = g_strdup("dark");
  config_apply_theme_accents(config, "dark");
  g_object_unref(buffer);
}

static void test_theme_light_dark_light_and_syntax_highlight(void) {
  const MarkydTheme *light = config_lookup_theme("light");
  const MarkydTheme *dark = config_lookup_theme("dark");
  GtkTextBuffer *buffer = new_buffer();
  GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer);

  markdown_apply_tags(buffer,
                      "# Heading\n\n"
                      "Inline `code` and [link](https://example.com).\n\n"
                      "> Quoted text\n\n"
                      "```c\n"
                      "static int count = 42;\n"
                      "if (count > 0) return \"ok\";\n"
                      "```\n");

  /* Verify fenced code block actually received all 4 syntax-highlight tags. */
  gchar *text = buffer_text(buffer);
  const gchar *kw_if = strstr(text, "if");
  const gchar *kw_static = strstr(text, "static");
  const gchar *kw_int = strstr(text, "int");
  const gchar *lit_str = strstr(text, "\"ok\"");
  g_assert_nonnull(kw_if);
  g_assert_nonnull(kw_static);
  g_assert_nonnull(kw_int);
  g_assert_nonnull(lit_str);
  GtkTextIter at;
  gtk_text_buffer_get_iter_at_offset(buffer, &at, g_utf8_pointer_to_offset(text, kw_if));
  g_assert_true(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, "code_block")));
  g_assert_true(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, MARKYD_TAG_CODE_KW_A)));
  gtk_text_buffer_get_iter_at_offset(buffer, &at, g_utf8_pointer_to_offset(text, kw_static));
  g_assert_true(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, MARKYD_TAG_CODE_KW_B)));
  gtk_text_buffer_get_iter_at_offset(buffer, &at, g_utf8_pointer_to_offset(text, kw_int));
  g_assert_true(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, MARKYD_TAG_CODE_KW_C)));
  gtk_text_buffer_get_iter_at_offset(buffer, &at, g_utf8_pointer_to_offset(text, lit_str));
  g_assert_true(gtk_text_iter_has_tag(&at, gtk_text_tag_table_lookup(table, MARKYD_TAG_CODE_LITERAL)));
  g_free(text);

  /* Light mode even with legacy dark heading accents still gets light syntax palette. */
  g_free(config->theme);
  config->theme = g_strdup("light");
  config_apply_theme_accents(config, "dark");
  markdown_update_theme_tags(buffer, FALSE);

  assert_tag_rgba(table, "code", "background-rgba", light->code_bg);
  assert_tag_rgba(table, "code", "foreground-rgba", light->code_fg);
  assert_tag_rgba(table, "code_block", "paragraph-background-rgba", light->code_block_bg);
  assert_tag_rgba(table, "code_block", "foreground-rgba", light->code_block_fg);
  assert_tag_rgba(table, MARKYD_TAG_CODE_KW_A, "foreground-rgba", light->code_kw_a);
  assert_tag_rgba(table, MARKYD_TAG_CODE_KW_B, "foreground-rgba", light->code_kw_b);
  assert_tag_rgba(table, MARKYD_TAG_CODE_KW_C, "foreground-rgba", light->code_kw_c);
  assert_tag_rgba(table, MARKYD_TAG_CODE_LITERAL, "foreground-rgba", light->code_literal);
  assert_tag_rgba(table, "quote", "paragraph-background-rgba", light->quote_bg);
  assert_tag_rgba(table, "quote", "foreground-rgba", light->quote_fg);
  assert_tag_rgba(table, "link", "foreground-rgba", light->link_fg);
  assert_tag_rgba(table, "footnote_link", "foreground-rgba", light->link_fg);
  assert_tag_rgba(table, "hrule", "foreground-rgba", light->hrule_fg);

  /* Transition light -> dark. */
  g_free(config->theme);
  config->theme = g_strdup("dark");
  markdown_update_theme_tags(buffer, TRUE);
  assert_tag_rgba(table, "code", "background-rgba", dark->code_bg);
  assert_tag_rgba(table, "code_block", "paragraph-background-rgba", dark->code_block_bg);
  assert_tag_rgba(table, MARKYD_TAG_CODE_KW_A, "foreground-rgba", dark->code_kw_a);
  assert_tag_rgba(table, MARKYD_TAG_CODE_LITERAL, "foreground-rgba", dark->code_literal);
  assert_tag_rgba(table, "quote", "foreground-rgba", dark->quote_fg);
  assert_tag_rgba(table, "link", "foreground-rgba", dark->link_fg);

  /* Transition dark -> light. */
  g_free(config->theme);
  config->theme = g_strdup("light");
  markdown_update_theme_tags(buffer, FALSE);
  assert_tag_rgba(table, "code", "background-rgba", light->code_bg);
  assert_tag_rgba(table, "code_block", "paragraph-background-rgba", light->code_block_bg);
  assert_tag_rgba(table, MARKYD_TAG_CODE_KW_A, "foreground-rgba", light->code_kw_a);
  assert_tag_rgba(table, MARKYD_TAG_CODE_LITERAL, "foreground-rgba", light->code_literal);

  /* System theme follows polarity for tags and uncustomized accents while preserving custom ones. */
  g_free(config->theme);
  config->theme = g_strdup("system");
  config_apply_theme_accents(config, "dark");
  g_free(config->h2_color);
  config->h2_color = g_strdup("#AA1155");

  markdown_update_theme_tags(buffer, FALSE);
  assert_tag_rgba(table, "code_block", "paragraph-background-rgba", light->code_block_bg);
  assert_tag_rgba(table, MARKYD_TAG_CODE_KW_A, "foreground-rgba", light->code_kw_a);
  assert_tag_rgba(table, "h1", "foreground-rgba", light->h1_color);
  assert_tag_rgba(table, "h2", "foreground-rgba", "#AA1155");
  assert_tag_rgba(table, "h3", "foreground-rgba", light->h3_color);
  assert_tag_rgba(table, "list_bullet", "foreground-rgba", light->list_bullet_color);

  markdown_update_theme_tags(buffer, TRUE);
  assert_tag_rgba(table, "code_block", "paragraph-background-rgba", dark->code_block_bg);
  assert_tag_rgba(table, MARKYD_TAG_CODE_KW_A, "foreground-rgba", dark->code_kw_a);
  assert_tag_rgba(table, "h1", "foreground-rgba", dark->h1_color);
  assert_tag_rgba(table, "h2", "foreground-rgba", "#AA1155");
  assert_tag_rgba(table, "h3", "foreground-rgba", dark->h3_color);
  assert_tag_rgba(table, "list_bullet", "foreground-rgba", dark->list_bullet_color);

  /* Restore default dark theme for subsequent tests. */
  g_free(config->theme);
  config->theme = g_strdup("dark");
  config_apply_theme_accents(config, "dark");
  g_object_unref(buffer);
}

static void test_footnotes_fence_lengths(void) {
  for (guint length = 3; length <= 10; length++) {
    gchar *fence = g_strnfill(length, '`');
    gchar *short_fence = g_strnfill(length - 1, '`');
    gchar *source = g_strdup_printf("%s\n[^n]: inside fence\n%s\n"
        "[^other]: still code\n%s\n\nUse[^n] and [^other].\n",
        fence, short_fence, fence);
    assert_no_footnotes(source);
    g_free(source);
    g_free(short_fence);
    g_free(fence);
  }
}

int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  gtk_init_check(&argc, &argv);
  /* GtkTextBuffer works without a display. Register the boxed color types
   * normally registered by a successful GTK display initialization. */
  G_GNUC_BEGIN_IGNORE_DEPRECATIONS
  g_type_ensure(GDK_TYPE_COLOR);
  G_GNUC_END_IGNORE_DEPRECATIONS
  g_type_ensure(GDK_TYPE_RGBA);
  config = config_new();

  g_test_add_func("/markdown/reload/link-tags", test_reload_link_tags);
  g_test_add_func("/markdown/reload/heading-anchors", test_reload_heading_anchors);
  g_test_add_func("/markdown/reload/preserve-other-state", test_reload_preserves_other_state);
  g_test_add_func("/markdown/reload/independent-buffers", test_reload_buffers_independent);
  g_test_add_func("/markdown/tasks/statuses", test_task_statuses);
  g_test_add_func("/markdown/tasks/nested", test_nested_tasks);
  g_test_add_func("/markdown/tasks/ordered", test_ordered_tasks);
  g_test_add_func("/markdown/tasks/hanging-indent", test_task_hanging_indent);
  g_test_add_func("/markdown/breaks/soft-and-hard", test_soft_and_hard_line_breaks);
  g_test_add_func("/markdown/entities/names", test_entity_names);
  g_test_add_func("/markdown/entities/numbers", test_entity_numbers);
  g_test_add_func("/markdown/entities/literals", test_entity_literals);
  g_test_add_func("/markdown/entities/code", test_entities_in_code);
  g_test_add_func("/markdown/entities/attributes", test_entity_attributes);
  g_test_add_func("/markdown/entities/headings-and-tables", test_entities_in_headings_and_tables);
  g_test_add_func("/markdown/images/linked-anchor", test_linked_image_anchor);
  g_test_add_func("/markdown/images/inline-flow", test_inline_images_flow);
  g_test_add_func("/markdown/tables/images-search-index", test_table_images_search_index);
  g_test_add_func("/markdown/tables/images-mixed-edge-cases", test_table_images_mixed_and_edge_cases);
  g_test_add_func("/markdown/themes/catalog-and-tags", test_themes_catalog_and_tags);
  g_test_add_func("/markdown/themes/light-dark-light-and-syntax",
                  test_theme_light_dark_light_and_syntax_highlight);
  g_test_add_func("/markdown/front-matter/closed", test_front_matter_closed);
  g_test_add_func("/markdown/front-matter/only", test_front_matter_only);
  g_test_add_func("/markdown/front-matter/boundaries", test_front_matter_boundaries);
  g_test_add_func("/markdown/front-matter/code", test_front_matter_in_code);
  g_test_add_func("/markdown/front-matter/reload", test_front_matter_reload);
  g_test_add_func("/markdown/front-matter/setting", test_front_matter_setting);
  g_test_add_func("/markdown/footnotes/basic", test_footnotes_basic);
  g_test_add_func("/markdown/footnotes/code-definitions", test_footnotes_code_definitions);
  g_test_add_func("/markdown/footnotes/code-references", test_footnotes_code_references);
  g_test_add_func("/markdown/footnotes/multiline", test_footnotes_multiline);
  g_test_add_func("/markdown/footnotes/missing-and-duplicates", test_footnotes_missing_and_duplicates);
  g_test_add_func("/markdown/footnotes/reload", test_footnotes_reload);
  g_test_add_func("/markdown/footnotes/boundaries", test_footnotes_boundaries);
  g_test_add_func("/markdown/footnotes/fence-lengths", test_footnotes_fence_lengths);
  gint result = g_test_run();
  config_free(config);
  return result;
}
