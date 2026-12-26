#include "markdown.h"
#include "code_highlight.h"
#include "config.h"
#include "md4c/md4c.h"
#include "html_entities.h"
#include "footnotes.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* Tag names */
#define TAG_H1 "h1"
#define TAG_H2 "h2"
#define TAG_H3 "h3"
#define TAG_BOLD "bold"
#define TAG_ITALIC "italic"
#define TAG_STRIKE "strike"
#define TAG_CODE "code"
#define TAG_CODE_BLOCK "code_block"
#define TAG_QUOTE "quote"
#define TAG_LIST "list"
#define TAG_LIST_BULLET "list_bullet"
#define TAG_LINK "link"
#define TAG_HRULE "hrule"
#define TAG_INVISIBLE "invisible"
#define TAG_FOOTNOTE_REFERENCE VIEWMD_FOOTNOTE_REFERENCE_TAG
#define TAG_FOOTNOTE_LINK "footnote_link"
#define TABLE_MODEL_DATA_KEY "viewmd-table-model"
#define RENDER_STATE_DATA_KEY "viewmd-render-state"

typedef struct {
  GPtrArray *link_tags;    /* Owned GtkTextTag references. */
  GPtrArray *anchor_marks; /* Owned GtkTextMark references. */
} RenderState;

typedef struct {
  gboolean ordered;
  guint next_index;
} ListState;

typedef struct {
  gint left_margin;
  gint indent;
} ListLayoutSpec;

typedef struct {
  MD_BLOCKTYPE type;
  guint pushed_tags;
} BlockState;

typedef struct {
  MD_SPANTYPE type;
  guint pushed_tags;
  const FootnoteLink *footnote;
  gchar *href;
} SpanState;

typedef enum {
  VIEWMD_TABLE_ITEM_MARKUP,
  VIEWMD_TABLE_ITEM_IMAGE
} ViewmdTableItemType;

typedef struct {
  ViewmdTableItemType type;
  gchar *text; /* Pango markup for MARKUP, alt text for IMAGE */
  gchar *src;  /* Image source path/URI for IMAGE */
  gchar *href; /* Optional enclosing link URL for IMAGE */
} ViewmdTableItem;

typedef struct {
  GPtrArray *items; /* ViewmdTableItem* */
} ViewmdTableCell;

typedef struct {
  gboolean is_header;
  GPtrArray *cells; /* ViewmdTableCell* */
} ViewmdTableRow;

typedef struct {
  guint col_count;
  GArray *aligns;   /* MD_ALIGN */
  GPtrArray *rows;  /* ViewmdTableRow* */
} ViewmdTable;

typedef struct {
  gint start_offset;
  gint end_offset;
  const MarkydLanguageHighlight *language;
} CodeBlockRange;

typedef struct {
  GtkTextBuffer *buffer;
  RenderState *render_state;
  GtkTextIter iter;
  GPtrArray *active_tags; /* GtkTextTag* */
  GArray *block_stack;    /* BlockState */
  GArray *span_stack;     /* SpanState */
  GArray *list_stack;     /* ListState */
  GHashTable *anchor_counts;
  GString *heading_text;
  gint heading_start_offset;
  gboolean in_heading;
  gboolean list_item_prefix_pending;
  guint quote_depth;
  gboolean in_table_head;
  ViewmdTable *table_model;
  ViewmdTableRow *table_current_row;
  ViewmdTableCell *table_current_cell;
  GString *table_cell_text;
  gboolean table_cell_text_has_content;
  guint table_cell_span_base;
  guint table_current_col;
  guint image_depth;
  gchar *image_src;
  GString *image_alt;
  GArray *code_blocks; /* CodeBlockRange */
  gint current_code_start_offset;
  const MarkydLanguageHighlight *current_code_language;
  gboolean has_output;
  guint trailing_newlines;
  FootnoteDocument *footnotes;
  gboolean footnote_body_start;
  gint paragraph_start_offset;
  gint paragraph_content_offset;
  guint paragraph_previous_newlines;
} RenderCtx;

static void span_state_clear(gpointer data) {
  SpanState *state = (SpanState *)data;
  if (!state) {
    return;
  }
  g_free(state->href);
  state->href = NULL;
}

static void viewmd_table_item_free(gpointer data) {
  ViewmdTableItem *item = (ViewmdTableItem *)data;
  if (!item) {
    return;
  }
  g_free(item->text);
  g_free(item->src);
  g_free(item->href);
  g_free(item);
}

static ViewmdTableCell *viewmd_table_cell_new(void) {
  ViewmdTableCell *cell = g_new0(ViewmdTableCell, 1);
  cell->items = g_ptr_array_new_with_free_func(viewmd_table_item_free);
  return cell;
}

static void viewmd_table_cell_free(gpointer data) {
  ViewmdTableCell *cell = (ViewmdTableCell *)data;
  if (!cell) {
    return;
  }
  if (cell->items) {
    g_ptr_array_free(cell->items, TRUE);
  }
  g_free(cell);
}

static void viewmd_table_cell_add_markup(ViewmdTableCell *cell,
                                         const gchar *markup) {
  ViewmdTableItem *item;
  if (!cell || !markup || markup[0] == '\0') {
    return;
  }
  item = g_new0(ViewmdTableItem, 1);
  item->type = VIEWMD_TABLE_ITEM_MARKUP;
  item->text = g_strdup(markup);
  g_ptr_array_add(cell->items, item);
}

static void viewmd_table_cell_add_image(ViewmdTableCell *cell,
                                        const gchar *src, const gchar *alt,
                                        const gchar *href) {
  ViewmdTableItem *item;
  if (!cell || !src || src[0] == '\0') {
    return;
  }
  item = g_new0(ViewmdTableItem, 1);
  item->type = VIEWMD_TABLE_ITEM_IMAGE;
  item->src = g_strdup(src);
  item->text = g_strdup(alt ? alt : "");
  item->href = (href && href[0] != '\0') ? g_strdup(href) : NULL;
  g_ptr_array_add(cell->items, item);
}

static void render_state_free(gpointer data) {
  RenderState *state = data;
  g_ptr_array_free(state->link_tags, TRUE);
  g_ptr_array_free(state->anchor_marks, TRUE);
  g_free(state);
}

static RenderState *reset_render_state(GtkTextBuffer *buffer) {
  RenderState *state = g_object_get_data(G_OBJECT(buffer), RENDER_STATE_DATA_KEY);

  if (!state) {
    state = g_new0(RenderState, 1);
    state->link_tags = g_ptr_array_new_with_free_func(g_object_unref);
    state->anchor_marks = g_ptr_array_new_with_free_func(g_object_unref);
    g_object_set_data_full(G_OBJECT(buffer), RENDER_STATE_DATA_KEY, state,
                          render_state_free);
    return state;
  }

  /* Replacing text removes tag applications, but leaves tags and marks alive. */
  GtkTextTagTable *table = gtk_text_buffer_get_tag_table(buffer);
  for (guint i = 0; i < state->link_tags->len; i++) {
    gtk_text_tag_table_remove(table, g_ptr_array_index(state->link_tags, i));
  }
  g_ptr_array_set_size(state->link_tags, 0);

  for (guint i = 0; i < state->anchor_marks->len; i++) {
    GtkTextMark *mark = g_ptr_array_index(state->anchor_marks, i);
    if (!gtk_text_mark_get_deleted(mark)) {
      gtk_text_buffer_delete_mark(buffer, mark);
    }
  }
  g_ptr_array_set_size(state->anchor_marks, 0);
  return state;
}

static void viewmd_table_row_free(gpointer data) {
  ViewmdTableRow *row = (ViewmdTableRow *)data;
  if (!row) {
    return;
  }
  if (row->cells) {
    g_ptr_array_free(row->cells, TRUE);
  }
  g_free(row);
}

static void viewmd_table_free(gpointer data) {
  ViewmdTable *table = (ViewmdTable *)data;
  if (!table) {
    return;
  }
  if (table->aligns) {
    g_array_free(table->aligns, TRUE);
  }
  if (table->rows) {
    g_ptr_array_free(table->rows, TRUE);
  }
  g_free(table);
}

static ViewmdTable *viewmd_table_new(guint col_count) {
  ViewmdTable *table = g_new0(ViewmdTable, 1);
  table->col_count = col_count;
  table->aligns = g_array_sized_new(FALSE, FALSE, sizeof(MD_ALIGN), col_count);
  table->rows = g_ptr_array_new_with_free_func(viewmd_table_row_free);
  for (guint i = 0; i < col_count; i++) {
    MD_ALIGN align = MD_ALIGN_DEFAULT;
    g_array_append_val(table->aligns, align);
  }
  return table;
}

static GtkTextTag *lookup_tag(GtkTextBuffer *buffer, const gchar *name) {
  GtkTextTagTable *table;
  if (!buffer || !name) {
    return NULL;
  }
  table = gtk_text_buffer_get_tag_table(buffer);
  return table ? gtk_text_tag_table_lookup(table, name) : NULL;
}

static gboolean line_is_blank(const gchar *line, gsize len) {
  for (gsize i = 0; i < len; i++) {
    gchar ch = line[i];
    if (ch == '\r') {
      continue;
    }
    if (ch != ' ' && ch != '\t') {
      return FALSE;
    }
  }
  return TRUE;
}

static gboolean line_is_dash_rule(const gchar *line, gsize len) {
  gsize i = 0;
  guint dashes = 0;

  while (i < len && (line[i] == ' ' || line[i] == '\t')) {
    i++;
  }

  for (; i < len; i++) {
    gchar ch = line[i];
    if (ch == '\r') {
      continue;
    }
    if (ch == '-') {
      dashes++;
      continue;
    }
    if (ch == ' ' || ch == '\t') {
      continue;
    }
    return FALSE;
  }

  return dashes >= 3;
}

static gboolean line_is_fence(const gchar *line, gsize len, gchar *fence_ch,
                              guint *fence_len) {
  gsize i = 0;
  gchar ch;
  guint run = 0;

  while (i < len && (line[i] == ' ' || line[i] == '\t')) {
    i++;
  }
  if (i >= len) {
    return FALSE;
  }

  ch = line[i];
  if (ch != '`' && ch != '~') {
    return FALSE;
  }

  while (i < len && line[i] == ch) {
    run++;
    i++;
  }

  if (run < 3) {
    return FALSE;
  }

  if (fence_ch) {
    *fence_ch = ch;
  }
  if (fence_len) {
    *fence_len = run;
  }
  return TRUE;
}

static gboolean line_is_front_matter_delimiter(const gchar *line, gsize len,
                                               const gchar *delimiter) {
  if (len < 3 || strncmp(line, delimiter, 3) != 0) {
    return FALSE;
  }
  for (gsize i = 3; i < len; i++) {
    if (line[i] != ' ' && line[i] != '\t' && line[i] != '\r') {
      return FALSE;
    }
  }
  return TRUE;
}

static const gchar *skip_front_matter(const gchar *source) {
  const gchar *start = source;
  const gchar *end;

  /* A UTF-8 BOM may precede the opening delimiter. */
  if (g_str_has_prefix(start, "\xEF\xBB\xBF")) {
    start += 3;
  }
  end = strchr(start, '\n');
  if (!end || !line_is_front_matter_delimiter(start, end - start, "---")) {
    return source;
  }

  for (const gchar *line = end + 1; *line; line = end + 1) {
    end = strchr(line, '\n');
    gsize len = end ? (gsize)(end - line) : strlen(line);
    if (line_is_front_matter_delimiter(line, len, "---") ||
        line_is_front_matter_delimiter(line, len, "...")) {
      return line + len + (end ? 1 : 0);
    }
    if (!end) {
      break;
    }
  }

  /* Do not hide anything unless the opening block has a closing delimiter. */
  return source;
}

static gchar *normalize_markdown_source(const gchar *source) {
  const gchar *p;
  GString *out;
  gboolean prev_nonblank = FALSE;
  gboolean in_fence = FALSE;
  gchar active_fence_ch = 0;
  guint active_fence_len = 0;

  if (!source || source[0] == '\0') {
    return g_strdup("");
  }

  out = g_string_new(NULL);
  p = config->hide_front_matter ? skip_front_matter(source) : source;

  while (*p != '\0') {
    const gchar *line_start = p;
    const gchar *line_end = strchr(p, '\n');
    gsize line_len = line_end ? (gsize)(line_end - line_start)
                              : strlen(line_start);
    gboolean has_nl = (line_end != NULL);
    gboolean is_blank = line_is_blank(line_start, line_len);
    gboolean is_rule = FALSE;
    gchar fence_ch = 0;
    guint fence_len = 0;

    if (line_is_fence(line_start, line_len, &fence_ch, &fence_len)) {
      if (!in_fence) {
        in_fence = TRUE;
        active_fence_ch = fence_ch;
        active_fence_len = fence_len;
      } else if (fence_ch == active_fence_ch && fence_len >= active_fence_len) {
        in_fence = FALSE;
      }
    }

    if (!in_fence) {
      is_rule = line_is_dash_rule(line_start, line_len);
    }

    if (is_rule && prev_nonblank) {
      g_string_append_c(out, '\n');
    }

    g_string_append_len(out, line_start, line_len);
    if (has_nl) {
      g_string_append_c(out, '\n');
      p = line_end + 1;
    } else {
      p = line_start + line_len;
    }

    prev_nonblank = !is_blank;
  }

  return g_string_free(out, FALSE);
}

static void update_newline_state(RenderCtx *ctx, const gchar *text, gsize len) {
  if (!ctx || !text || len == 0) {
    return;
  }
  ctx->has_output = TRUE;
  for (gsize i = 0; i < len; i++) {
    if (text[i] == '\n') {
      ctx->trailing_newlines++;
    } else {
      ctx->trailing_newlines = 0;
    }
  }
}

static void note_non_newline_output(RenderCtx *ctx) {
  if (!ctx) {
    return;
  }
  ctx->has_output = TRUE;
  ctx->trailing_newlines = 0;
}

static void apply_tag_by_offsets(GtkTextBuffer *buffer, GtkTextTag *tag,
                                 gint start_offset, gint end_offset) {
  GtkTextIter start;
  GtkTextIter end;

  if (!buffer || !tag || end_offset <= start_offset) {
    return;
  }

  gtk_text_buffer_get_iter_at_offset(buffer, &start, start_offset);
  gtk_text_buffer_get_iter_at_offset(buffer, &end, end_offset);
  gtk_text_buffer_apply_tag(buffer, tag, &start, &end);
}

static void apply_tag_by_name_offsets(GtkTextBuffer *buffer, const gchar *name,
                                      gint start_offset, gint end_offset) {
  GtkTextTag *tag = lookup_tag(buffer, name);
  apply_tag_by_offsets(buffer, tag, start_offset, end_offset);
}

static void apply_active_tags(RenderCtx *ctx, gint start_offset,
                              gint end_offset) {
  if (!ctx || end_offset <= start_offset) {
    return;
  }
  for (guint i = 0; i < ctx->active_tags->len; i++) {
    GtkTextTag *tag = g_ptr_array_index(ctx->active_tags, i);
    apply_tag_by_offsets(ctx->buffer, tag, start_offset, end_offset);
  }
}

static void insert_text(RenderCtx *ctx, const gchar *text, gsize len) {
  gint start_offset;
  gint end_offset;

  if (!ctx || !text || len == 0) {
    return;
  }

  start_offset = gtk_text_iter_get_offset(&ctx->iter);
  gtk_text_buffer_insert(ctx->buffer, &ctx->iter, text, (gint)len);
  end_offset = gtk_text_iter_get_offset(&ctx->iter);

  apply_active_tags(ctx, start_offset, end_offset);
  update_newline_state(ctx, text, len);
}

static void insert_cstr(RenderCtx *ctx, const gchar *text) {
  if (!text) {
    return;
  }
  insert_text(ctx, text, strlen(text));
}

static void ensure_newlines(RenderCtx *ctx, guint min_newlines) {
  if (!ctx || min_newlines == 0 || !ctx->has_output) {
    return;
  }
  while (ctx->trailing_newlines < min_newlines) {
    insert_cstr(ctx, "\n");
  }
}

static guint decimal_digits(guint value) {
  guint digits = 1;
  while (value >= 10) {
    value /= 10;
    digits++;
  }
  return digits;
}

static guint list_marker_columns(RenderCtx *ctx, gboolean is_task) {
  ListState *list;
  if (is_task || !ctx || !ctx->list_stack || ctx->list_stack->len == 0) {
    return 2; /* A bullet or checkbox followed by a space. */
  }
  list = &g_array_index(ctx->list_stack, ListState, ctx->list_stack->len - 1);
  if (list->ordered) {
    return decimal_digits(MAX(1, list->next_index)) + 2; /* "12. " */
  }
  return 2; /* "• " */
}

static ListLayoutSpec compute_list_layout(guint depth, guint quote_depth,
                                          guint marker_cols) {
  ListLayoutSpec spec = {0, 0};
  guint depth_index = (depth > 0) ? (depth - 1) : 0;
  gint marker_px = (gint)CLAMP((gint)marker_cols * 9, 16, 64);
  gint base_indent = 20 + ((gint)depth_index * 22) + ((gint)quote_depth * 24);

  spec.left_margin = base_indent + marker_px;
  spec.indent = -marker_px;
  return spec;
}

static GtkTextTag *ensure_list_layout_tag(RenderCtx *ctx, guint depth,
                                          guint quote_depth,
                                          guint marker_cols) {
  gchar *name;
  GtkTextTag *tag;
  ListLayoutSpec spec;

  if (!ctx || !ctx->buffer) {
    return NULL;
  }

  name = g_strdup_printf("list_layout_%u_%u_%u", depth, quote_depth, marker_cols);
  tag = lookup_tag(ctx->buffer, name);
  if (!tag) {
    spec = compute_list_layout(depth, quote_depth, marker_cols);
    tag = gtk_text_buffer_create_tag(ctx->buffer, name, "left-margin",
                                     spec.left_margin, "indent", spec.indent, NULL);
  }
  g_free(name);
  return tag;
}

static void push_active_tag(RenderCtx *ctx, GtkTextTag *tag, guint *counter) {
  if (!ctx || !tag) {
    return;
  }
  g_ptr_array_add(ctx->active_tags, tag);
  if (counter) {
    (*counter)++;
  }
}

static void push_active_tag_by_name(RenderCtx *ctx, const gchar *name,
                                    guint *counter) {
  push_active_tag(ctx, lookup_tag(ctx->buffer, name), counter);
}

static void pop_active_tags(RenderCtx *ctx, guint count) {
  if (!ctx) {
    return;
  }
  while (count > 0 && ctx->active_tags->len > 0) {
    g_ptr_array_remove_index(ctx->active_tags, ctx->active_tags->len - 1);
    count--;
  }
}

static gint compare_entity_names(const void *key, const void *entry) {
  return strcmp(key, ((const HtmlEntity *)entry)->name);
}

static gchar *decode_entity(const MD_CHAR *text, MD_SIZE size) {
  gchar *entity = g_strndup(text, size);

  /* md4c has already validated the reference syntax, including the semicolon
   * and the number of digits. Decode only these parser-identified references. */
  if (size > 2 && entity[1] == '#') {
    const gchar *digits = entity + 2;
    guint base = 10;
    if (*digits == 'x' || *digits == 'X') {
      digits++;
      base = 16;
    }
    guint64 value = g_ascii_strtoull(digits, NULL, base);
    if (value == 0 || value > 0x10FFFF ||
        (value >= 0xD800 && value <= 0xDFFF)) {
      value = 0xFFFD;
    }
    gchar utf8[7] = {0};
    g_unichar_to_utf8((gunichar)value, utf8);
    g_free(entity);
    return g_strdup(utf8);
  }

  const HtmlEntity *match = bsearch(entity, html_entities,
      G_N_ELEMENTS(html_entities), sizeof(html_entities[0]), compare_entity_names);
  if (match) {
    g_free(entity);
    return g_strdup(match->utf8);
  }
  return entity; /* Unknown names remain literal, as required by CommonMark. */
}

static gchar *md_text_to_utf8(MD_TEXTTYPE type, const MD_CHAR *text,
                              MD_SIZE size) {
  if (type == MD_TEXT_NULLCHAR) {
    GString *s = g_string_new(NULL);
    for (MD_SIZE i = 0; i < size; i++) {
      g_string_append(s, "\xEF\xBF\xBD");
    }
    return g_string_free(s, FALSE);
  }

  if (!text || size == 0) {
    return g_strdup("");
  }
  if (type == MD_TEXT_ENTITY) {
    return decode_entity(text, size);
  }
  return g_strndup(text, size);
}

static gchar *attr_to_string(const MD_ATTRIBUTE *attr) {
  if (!attr || !attr->text || attr->size == 0) {
    return g_strdup("");
  }
  GString *result = g_string_new(NULL);
  for (guint i = 0; attr->substr_offsets[i] < attr->size; i++) {
    MD_OFFSET start = attr->substr_offsets[i];
    MD_SIZE size = attr->substr_offsets[i + 1] - start;
    gchar *part = md_text_to_utf8(attr->substr_types[i], attr->text + start, size);
    g_string_append(result, part);
    g_free(part);
  }
  return g_string_free(result, FALSE);
}

static gchar *extract_code_language_from_detail(MD_BLOCK_CODE_DETAIL *code) {
  gchar *lang;
  gchar *info;
  gchar *trimmed;
  const gchar *end;

  if (!code) {
    return NULL;
  }

  lang = attr_to_string(&code->lang);
  g_strstrip(lang);
  if (lang[0] != '\0') {
    return lang;
  }
  g_free(lang);

  info = attr_to_string(&code->info);
  trimmed = g_strstrip(info);
  if (trimmed[0] == '\0') {
    g_free(info);
    return NULL;
  }

  end = trimmed;
  while (*end && !g_ascii_isspace(*end)) {
    end++;
  }

  lang = g_strndup(trimmed, (gsize)(end - trimmed));
  g_free(info);
  return lang;
}

typedef struct {
  GtkTextBuffer *buffer;
  gint line_offset;
} CodeTagApplyContext;

static void on_code_scan_token(gint start_char_offset, gint end_char_offset,
                               const gchar *tag_name, gpointer user_data) {
  CodeTagApplyContext *ctx = (CodeTagApplyContext *)user_data;

  if (!ctx || !ctx->buffer || !tag_name || end_char_offset <= start_char_offset) {
    return;
  }

  apply_tag_by_name_offsets(ctx->buffer, tag_name, ctx->line_offset + start_char_offset,
                            ctx->line_offset + end_char_offset);
}

static void apply_code_highlighting_for_block(GtkTextBuffer *buffer,
                                              const CodeBlockRange *range) {
  GtkTextIter start;
  GtkTextIter end;
  gchar *text;
  const gchar *line_start;
  MarkydCodeScanState state = {0};
  CodeTagApplyContext ctx = {0};
  gint line_offset;

  if (!buffer || !range || !range->language || range->end_offset <= range->start_offset) {
    return;
  }

  gtk_text_buffer_get_iter_at_offset(buffer, &start, range->start_offset);
  gtk_text_buffer_get_iter_at_offset(buffer, &end, range->end_offset);
  text = gtk_text_buffer_get_text(buffer, &start, &end, FALSE);
  if (!text) {
    return;
  }

  markyd_code_scan_state_reset(&state);
  ctx.buffer = buffer;
  line_offset = range->start_offset;
  line_start = text;

  while (TRUE) {
    const gchar *nl = strchr(line_start, '\n');
    gsize len = nl ? (gsize)(nl - line_start) : strlen(line_start);
    gchar *line = g_strndup(line_start, len);

    ctx.line_offset = line_offset;
    markyd_code_scan_line(range->language, line, &state, on_code_scan_token, &ctx);
    line_offset += (gint)g_utf8_strlen(line, -1);
    g_free(line);

    if (!nl) {
      break;
    }

    line_offset += 1; /* '\n' */
    line_start = nl + 1;
  }

  g_free(text);
}

static void apply_code_highlighting(GtkTextBuffer *buffer, GArray *code_blocks) {
  if (!buffer || !code_blocks || code_blocks->len == 0) {
    return;
  }

  for (guint i = 0; i < code_blocks->len; i++) {
    CodeBlockRange *range = &g_array_index(code_blocks, CodeBlockRange, i);
    apply_code_highlighting_for_block(buffer, range);
  }
}

gchar *markdown_normalize_anchor_slug(const gchar *text) {
  gchar *decoded;
  const gchar *p;
  GString *out;
  gboolean prev_dash = TRUE;

  if (!text) {
    return g_strdup("");
  }

  decoded = g_uri_unescape_string(text, NULL);
  p = decoded ? decoded : text;
  out = g_string_new(NULL);

  while (*p) {
    gunichar c = g_utf8_get_char(p);
    if (g_unichar_isalnum(c)) {
      gchar utf8[8];
      gint len = g_unichar_to_utf8(g_unichar_tolower(c), utf8);
      utf8[len] = '\0';
      g_string_append_len(out, utf8, len);
      prev_dash = FALSE;
    } else if (c == ' ' || c == '-' || c == '_') {
      if (!prev_dash) {
        g_string_append_c(out, '-');
        prev_dash = TRUE;
      }
    }
    p = g_utf8_next_char(p);
  }

  while (out->len > 0 && out->str[out->len - 1] == '-') {
    g_string_truncate(out, out->len - 1);
  }

  g_free(decoded);
  return g_string_free(out, FALSE);
}

gchar *markdown_anchor_mark_name(const gchar *fragment) {
  gchar *slug = markdown_normalize_anchor_slug(fragment);
  gchar *name = g_strdup_printf("%s%s", VIEWMD_ANCHOR_MARK_PREFIX, slug);
  g_free(slug);
  return name;
}

static void capture_heading_text(RenderCtx *ctx, const gchar *text) {
  if (!ctx || !ctx->in_heading || !ctx->heading_text || !text) {
    return;
  }
  for (const gchar *p = text; *p != '\0'; p++) {
    g_string_append_c(ctx->heading_text, (*p == '\n' || *p == '\r') ? ' ' : *p);
  }
}

static void create_heading_anchor(RenderCtx *ctx) {
  gchar *base;
  guint count;
  gchar *slug;
  gchar *mark_name;
  GtkTextIter at;

  if (!ctx || !ctx->heading_text) {
    return;
  }

  base = markdown_normalize_anchor_slug(ctx->heading_text->str);
  if (!base || base[0] == '\0') {
    g_free(base);
    return;
  }

  count = GPOINTER_TO_UINT(g_hash_table_lookup(ctx->anchor_counts, base));
  slug = (count == 0) ? g_strdup(base) : g_strdup_printf("%s-%u", base, count);
  g_hash_table_replace(ctx->anchor_counts, g_strdup(base), GUINT_TO_POINTER(count + 1));

  mark_name = g_strdup_printf("%s%s", VIEWMD_ANCHOR_MARK_PREFIX, slug);
  gtk_text_buffer_get_iter_at_offset(ctx->buffer, &at, ctx->heading_start_offset);
  GtkTextMark *mark = gtk_text_buffer_create_mark(ctx->buffer, mark_name, &at, TRUE);
  if (mark) {
    g_ptr_array_add(ctx->render_state->anchor_marks, g_object_ref(mark));
  }

  g_free(mark_name);
  g_free(slug);
  g_free(base);
}

static void table_capture_append(RenderCtx *ctx, const gchar *text) {
  if (!ctx || !ctx->table_cell_text || !text) {
    return;
  }
  for (const gchar *p = text; *p != '\0'; p = g_utf8_next_char(p)) {
    if (!g_unichar_isspace(g_utf8_get_char(p))) {
      ctx->table_cell_text_has_content = TRUE;
      break;
    }
  }
  gchar *escaped = g_markup_escape_text(text, -1);
  g_string_append(ctx->table_cell_text, escaped);
  g_free(escaped);
}

static void collect_markup_text(GMarkupParseContext *context, const gchar *text,
                                gsize length, gpointer data, GError **error) {
  (void)context;
  (void)error;
  g_string_append_len(data, text, length);
}

static gchar *table_cell_markup_to_plain(const gchar *markup) {
  GError *error = NULL;

  if (!markup || markup[0] == '\0') {
    return g_strdup("");
  }

  /* GtkLabel accepts <a> in addition to Pango markup. Keep its links searchable. */
  GString *plain = g_string_new(NULL);
  GMarkupParser parser = {0};
  parser.text = collect_markup_text;
  GMarkupParseContext *context = g_markup_parse_context_new(&parser, 0, plain, NULL);
  gchar *wrapped = g_strconcat("<root>", markup, "</root>", NULL);
  gboolean valid = g_markup_parse_context_parse(context, wrapped, -1, &error) &&
                   g_markup_parse_context_end_parse(context, &error);
  g_clear_error(&error);
  g_markup_parse_context_free(context);
  g_free(wrapped);
  if (!valid)
    g_string_assign(plain, markup);
  return g_string_free(plain, FALSE);
}

static gchar *table_cell_to_plain(const ViewmdTableCell *cell) {
  GString *plain;

  if (!cell || !cell->items || cell->items->len == 0) {
    return g_strdup("");
  }

  plain = g_string_new(NULL);
  for (guint i = 0; i < cell->items->len; i++) {
    const ViewmdTableItem *item = g_ptr_array_index(cell->items, i);
    gchar *part = NULL;

    if (!item) {
      continue;
    }

    if (item->type == VIEWMD_TABLE_ITEM_MARKUP) {
      part = table_cell_markup_to_plain(item->text);
    } else if (item->type == VIEWMD_TABLE_ITEM_IMAGE && item->text &&
               item->text[0] != '\0') {
      part = g_strdup(item->text);
    }

    if (part) {
      g_strstrip(part);
      if (part[0] != '\0') {
        if (plain->len > 0) {
          g_string_append_c(plain, ' ');
        }
        g_string_append(plain, part);
      }
      g_free(part);
    }
  }

  return g_string_free(plain, FALSE);
}

static void table_search_index_free(gpointer data) {
  ViewmdTableSearchIndex *index = (ViewmdTableSearchIndex *)data;
  if (!index) {
    return;
  }
  if (index->cells) {
    g_array_free(index->cells, TRUE);
  }
  g_free(index);
}

static void table_emit_hidden_search_text(RenderCtx *ctx, ViewmdTable *table,
                                          GtkTextChildAnchor *anchor) {
  ViewmdTableSearchIndex *index;
  gboolean saved_has_output;
  guint saved_trailing_newlines;
  const gchar *cell_sep = " ";

  if (!ctx || !ctx->buffer || !table || !anchor || !table->rows ||
      table->rows->len == 0 || table->col_count == 0) {
    return;
  }

  /* Hidden search text must not affect visible block spacing state. */
  saved_has_output = ctx->has_output;
  saved_trailing_newlines = ctx->trailing_newlines;

  index = g_new0(ViewmdTableSearchIndex, 1);
  index->cells = g_array_new(FALSE, FALSE, sizeof(ViewmdTableSearchCellRange));
  index->start_offset = gtk_text_iter_get_offset(&ctx->iter);

  for (guint r = 0; r < table->rows->len; r++) {
    ViewmdTableRow *row = g_ptr_array_index(table->rows, r);
    if (!row) {
      continue;
    }

    for (guint c = 0; c < table->col_count; c++) {
      const ViewmdTableCell *cell = NULL;
      gchar *plain;
      gint cell_start;
      gint cell_end;

      if (c < row->cells->len) {
        cell = g_ptr_array_index(row->cells, c);
      }

      plain = table_cell_to_plain(cell);
      cell_start = gtk_text_iter_get_offset(&ctx->iter);
      if (plain && plain[0] != '\0') {
        gtk_text_buffer_insert(ctx->buffer, &ctx->iter, plain, -1);
      }
      cell_end = gtk_text_iter_get_offset(&ctx->iter);

      if (cell_end > cell_start) {
        ViewmdTableSearchCellRange cell_range = {(gint)r, (gint)c, cell_start,
                                                 cell_end};
        g_array_append_val(index->cells, cell_range);
      }

      g_free(plain);

      if (!(r + 1 == table->rows->len && c + 1 == table->col_count)) {
        gtk_text_buffer_insert(ctx->buffer, &ctx->iter, cell_sep, -1);
      }
    }
  }

  index->end_offset = gtk_text_iter_get_offset(&ctx->iter);
  if (index->end_offset > index->start_offset) {
    apply_tag_by_name_offsets(ctx->buffer, TAG_INVISIBLE, index->start_offset,
                              index->end_offset);
    g_object_set_data_full(G_OBJECT(anchor), VIEWMD_TABLE_SEARCH_INDEX_DATA, index,
                           table_search_index_free);
  } else {
    table_search_index_free(index);
  }

  ctx->has_output = saved_has_output;
  ctx->trailing_newlines = saved_trailing_newlines;
}

static void table_append_span_open(GString *out, const SpanState *span) {
  if (!out || !span) {
    return;
  }

  if (span->footnote) {
    if (span->footnote->target) {
      gchar *escaped = g_markup_escape_text(span->footnote->target, -1);
      g_string_append_printf(out, "<a href=\"%s\">", escaped);
      g_free(escaped);
    }
    g_string_append(out, span->footnote->superscript
                             ? "<sup><small><span underline=\"none\">"
                             : "<span underline=\"none\">");
    return;
  }

  switch (span->type) {
  case MD_SPAN_EM:
    g_string_append(out, "<i>");
    break;
  case MD_SPAN_STRONG:
    g_string_append(out, "<b>");
    break;
  case MD_SPAN_CODE:
    g_string_append(out, "<span font_family='monospace'>");
    break;
  case MD_SPAN_DEL:
    g_string_append(out, "<s>");
    break;
  case MD_SPAN_A:
    if (span->href && span->href[0] != '\0') {
      gchar *escaped = g_markup_escape_text(span->href, -1);
      g_string_append_printf(out, "<a href=\"%s\">", escaped);
      g_free(escaped);
    } else {
      g_string_append(out, "<u>");
    }
    break;
  default:
    break;
  }
}

static void table_append_span_close(GString *out, const SpanState *span) {
  if (!out || !span) {
    return;
  }

  if (span->footnote) {
    g_string_append(out, span->footnote->superscript ? "</span></small></sup>"
                                                     : "</span>");
    if (span->footnote->target) {
      g_string_append(out, "</a>");
    }
    return;
  }

  switch (span->type) {
  case MD_SPAN_EM:
    g_string_append(out, "</i>");
    break;
  case MD_SPAN_STRONG:
    g_string_append(out, "</b>");
    break;
  case MD_SPAN_CODE:
    g_string_append(out, "</span>");
    break;
  case MD_SPAN_DEL:
    g_string_append(out, "</s>");
    break;
  case MD_SPAN_A:
    if (span->href && span->href[0] != '\0') {
      g_string_append(out, "</a>");
    } else {
      g_string_append(out, "</u>");
    }
    break;
  default:
    break;
  }
}

static const gchar *find_enclosing_link_href(RenderCtx *ctx, guint base_index,
                                             guint limit_len) {
  if (!ctx || !ctx->span_stack) {
    return NULL;
  }
  guint len = MIN(limit_len, ctx->span_stack->len);
  for (guint i = len; i > base_index; i--) {
    const SpanState *span = &g_array_index(ctx->span_stack, SpanState, i - 1);
    if (span->type == MD_SPAN_A) {
      if (span->footnote && span->footnote->target &&
          span->footnote->target[0] != '\0') {
        return span->footnote->target;
      }
      if (span->href && span->href[0] != '\0') {
        return span->href;
      }
    }
  }
  return NULL;
}

static void table_flush_cell_markup(RenderCtx *ctx, guint active_span_limit) {
  if (!ctx || !ctx->table_current_cell || !ctx->table_cell_text) {
    return;
  }

  if (ctx->table_cell_text_has_content) {
    guint limit = MIN(active_span_limit, ctx->span_stack->len);
    for (guint i = limit; i > ctx->table_cell_span_base; i--) {
      const SpanState *span = &g_array_index(ctx->span_stack, SpanState, i - 1);
      table_append_span_close(ctx->table_cell_text, span);
    }

    gchar *markup = g_strdup(ctx->table_cell_text->str);
    g_strstrip(markup);
    if (markup[0] != '\0') {
      viewmd_table_cell_add_markup(ctx->table_current_cell, markup);
    }
    g_free(markup);
  }

  g_string_set_size(ctx->table_cell_text, 0);
  ctx->table_cell_text_has_content = FALSE;
}

static void table_reopen_cell_spans(RenderCtx *ctx, guint active_span_limit) {
  if (!ctx || !ctx->table_cell_text) {
    return;
  }

  g_string_set_size(ctx->table_cell_text, 0);
  ctx->table_cell_text_has_content = FALSE;

  guint limit = MIN(active_span_limit, ctx->span_stack->len);
  for (guint i = ctx->table_cell_span_base; i < limit; i++) {
    const SpanState *span = &g_array_index(ctx->span_stack, SpanState, i);
    table_append_span_open(ctx->table_cell_text, span);
  }
}

static void table_start_row(RenderCtx *ctx) {
  ViewmdTableRow *row;
  if (!ctx || !ctx->table_model) {
    return;
  }
  row = g_new0(ViewmdTableRow, 1);
  row->is_header = ctx->in_table_head;
  row->cells = g_ptr_array_new_with_free_func(viewmd_table_cell_free);
  g_ptr_array_add(ctx->table_model->rows, row);
  ctx->table_current_row = row;
  ctx->table_current_col = 0;
}

static void table_start_cell(RenderCtx *ctx, void *detail) {
  MD_BLOCK_TD_DETAIL *td = (MD_BLOCK_TD_DETAIL *)detail;
  if (!ctx || !ctx->table_current_row) {
    return;
  }

  if (ctx->table_current_cell) {
    viewmd_table_cell_free(ctx->table_current_cell);
  }
  ctx->table_current_cell = viewmd_table_cell_new();

  if (ctx->table_cell_text) {
    g_string_free(ctx->table_cell_text, TRUE);
  }
  ctx->table_cell_text = g_string_new(NULL);
  ctx->table_cell_text_has_content = FALSE;
  ctx->table_cell_span_base = ctx->span_stack ? ctx->span_stack->len : 0;

  if (ctx->table_model && ctx->table_current_col < ctx->table_model->aligns->len) {
    g_array_index(ctx->table_model->aligns, MD_ALIGN, ctx->table_current_col) =
        td ? td->align : MD_ALIGN_DEFAULT;
  }
}

static void table_finish_cell(RenderCtx *ctx) {
  if (!ctx || !ctx->table_current_row || !ctx->table_current_cell) {
    return;
  }
  table_flush_cell_markup(ctx, ctx->span_stack ? ctx->span_stack->len : 0);
  g_ptr_array_add(ctx->table_current_row->cells, ctx->table_current_cell);
  ctx->table_current_cell = NULL;
  if (ctx->table_cell_text) {
    g_string_free(ctx->table_cell_text, TRUE);
    ctx->table_cell_text = NULL;
  }
  ctx->table_cell_text_has_content = FALSE;
  ctx->table_current_col++;
}

static void table_finish_row(RenderCtx *ctx) {
  if (!ctx || !ctx->table_current_row || !ctx->table_model) {
    return;
  }
  while (ctx->table_current_row->cells->len < ctx->table_model->col_count) {
    g_ptr_array_add(ctx->table_current_row->cells, viewmd_table_cell_new());
  }
  ctx->table_current_row = NULL;
}

static void table_emit_anchor(RenderCtx *ctx) {
  GtkTextChildAnchor *anchor;

  if (!ctx || !ctx->table_model) {
    return;
  }
  if (ctx->table_model->rows->len == 0 || ctx->table_model->col_count == 0) {
    viewmd_table_free(ctx->table_model);
    ctx->table_model = NULL;
    return;
  }

  anchor = gtk_text_buffer_create_child_anchor(ctx->buffer, &ctx->iter);
  note_non_newline_output(ctx);
  g_object_set_data(G_OBJECT(anchor), VIEWMD_TABLE_ANCHOR_DATA, GINT_TO_POINTER(1));
  g_object_set_data_full(G_OBJECT(anchor), TABLE_MODEL_DATA_KEY, ctx->table_model,
                         viewmd_table_free);

  /* Keep table text searchable via Ctrl+F without showing duplicate content. */
  table_emit_hidden_search_text(ctx, ctx->table_model, anchor);

  ctx->table_model = NULL;
}

static void image_emit_anchor(RenderCtx *ctx, const gchar *href) {
  GtkTextChildAnchor *anchor;
  gchar *alt = NULL;

  if (!ctx || !ctx->buffer || !ctx->image_src || ctx->image_src[0] == '\0') {
    return;
  }

  anchor = gtk_text_buffer_create_child_anchor(ctx->buffer, &ctx->iter);
  note_non_newline_output(ctx);
  g_object_set_data(G_OBJECT(anchor), VIEWMD_IMAGE_ANCHOR_DATA, GINT_TO_POINTER(1));
  g_object_set_data_full(G_OBJECT(anchor), VIEWMD_IMAGE_SRC_DATA,
                         g_strdup(ctx->image_src), g_free);

  if (ctx->image_alt && ctx->image_alt->len > 0) {
    alt = g_strdup(ctx->image_alt->str);
  } else {
    alt = g_strdup("");
  }
  g_object_set_data_full(G_OBJECT(anchor), VIEWMD_IMAGE_ALT_DATA, alt, g_free);

  if (href && href[0] != '\0') {
    g_object_set_data_full(G_OBJECT(anchor), VIEWMD_IMAGE_HREF_DATA,
                           g_strdup(href), g_free);
  }
}

static void insert_list_marker(RenderCtx *ctx, const MD_BLOCK_LI_DETAIL *detail) {
  ListState *list;
  gchar *ordered = NULL;
  gint marker_start_offset;
  gint marker_end_offset;

  if (!ctx || ctx->list_stack->len == 0) {
    return;
  }

  list = &g_array_index(ctx->list_stack, ListState, ctx->list_stack->len - 1);

  marker_start_offset = gtk_text_iter_get_offset(&ctx->iter);
  if (detail && detail->is_task) {
    insert_cstr(ctx, (detail->task_mark == 'x' || detail->task_mark == 'X')
                         ? "\xE2\x98\x91" /* ☑ */
                         : "\xE2\x98\x90"); /* ☐ */
  } else if (list->ordered) {
    ordered = g_strdup_printf("%u.", list->next_index);
    insert_cstr(ctx, ordered);
  } else {
    insert_cstr(ctx, "\xE2\x80\xA2");
  }
  marker_end_offset = gtk_text_iter_get_offset(&ctx->iter);
  apply_tag_by_name_offsets(ctx->buffer, TAG_LIST_BULLET, marker_start_offset,
                            marker_end_offset);

  insert_cstr(ctx, " ");
  if (list->ordered) {
    list->next_index++;
  }
  g_free(ordered);
}

static int on_enter_block(MD_BLOCKTYPE type, void *detail, void *userdata) {
  RenderCtx *ctx = (RenderCtx *)userdata;
  BlockState state = {type, 0};
  gboolean join_footnote_body = ctx->footnote_body_start && type == MD_BLOCK_P;
  if (type != MD_BLOCK_DOC)
    ctx->footnote_body_start = FALSE;

  g_array_append_val(ctx->block_stack, state);

  switch (type) {
  case MD_BLOCK_DOC:
    break;

  case MD_BLOCK_P:
    ctx->paragraph_start_offset = gtk_text_iter_get_offset(&ctx->iter);
    ctx->paragraph_previous_newlines = ctx->trailing_newlines;
    if (join_footnote_body) {
      /* The plain numeric label already supplies the paragraph prefix. */
    } else if (ctx->list_item_prefix_pending) {
      ctx->list_item_prefix_pending = FALSE;
    } else {
      ensure_newlines(ctx, (ctx->list_stack->len > 0) ? 1 : 2);
    }
    ctx->paragraph_content_offset = gtk_text_iter_get_offset(&ctx->iter);
    break;

  case MD_BLOCK_H: {
    MD_BLOCK_H_DETAIL *h = (MD_BLOCK_H_DETAIL *)detail;
    ensure_newlines(ctx, 2);
    ctx->heading_start_offset = gtk_text_iter_get_offset(&ctx->iter);
    ctx->in_heading = TRUE;
    if (!ctx->heading_text) {
      ctx->heading_text = g_string_new(NULL);
    } else {
      g_string_set_size(ctx->heading_text, 0);
    }

    if (h && h->level == 1) {
      push_active_tag_by_name(ctx, TAG_H1,
                              &g_array_index(ctx->block_stack, BlockState,
                                             ctx->block_stack->len - 1)
                                   .pushed_tags);
    } else if (h && h->level == 2) {
      push_active_tag_by_name(ctx, TAG_H2,
                              &g_array_index(ctx->block_stack, BlockState,
                                             ctx->block_stack->len - 1)
                                   .pushed_tags);
    } else {
      push_active_tag_by_name(ctx, TAG_H3,
                              &g_array_index(ctx->block_stack, BlockState,
                                             ctx->block_stack->len - 1)
                                   .pushed_tags);
    }
    break;
  }

  case MD_BLOCK_QUOTE:
    ensure_newlines(ctx, 2);
    ctx->quote_depth++;
    push_active_tag_by_name(ctx, TAG_QUOTE,
                            &g_array_index(ctx->block_stack, BlockState,
                                           ctx->block_stack->len - 1)
                                 .pushed_tags);
    break;

  case MD_BLOCK_UL: {
    ListState list = {FALSE, 1};
    ensure_newlines(ctx, (ctx->list_stack->len > 0) ? 1 : 2);
    g_array_append_val(ctx->list_stack, list);
    break;
  }

  case MD_BLOCK_OL: {
    MD_BLOCK_OL_DETAIL *ol = (MD_BLOCK_OL_DETAIL *)detail;
    ListState list = {TRUE, (ol && ol->start > 0) ? ol->start : 1};
    ensure_newlines(ctx, (ctx->list_stack->len > 0) ? 1 : 2);
    g_array_append_val(ctx->list_stack, list);
    break;
  }

  case MD_BLOCK_LI:
    {
      MD_BLOCK_LI_DETAIL *li = detail;
      guint marker_cols = list_marker_columns(ctx, li && li->is_task);
      GtkTextTag *layout_tag = ensure_list_layout_tag(
          ctx, ctx->list_stack->len, ctx->quote_depth, marker_cols);

      ensure_newlines(ctx, 1);
      push_active_tag(ctx, layout_tag,
                      &g_array_index(ctx->block_stack, BlockState,
                                     ctx->block_stack->len - 1)
                           .pushed_tags);
      insert_list_marker(ctx, li);
      ctx->list_item_prefix_pending = TRUE;
    }
    break;

  case MD_BLOCK_HR: {
    gint start_offset;
    gint end_offset;
    ensure_newlines(ctx, 2);
    start_offset = gtk_text_iter_get_offset(&ctx->iter);
    insert_cstr(ctx, "\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80");
    end_offset = gtk_text_iter_get_offset(&ctx->iter);
    apply_tag_by_name_offsets(ctx->buffer, TAG_HRULE, start_offset, end_offset);
    ensure_newlines(ctx, 2);
    break;
  }

  case MD_BLOCK_CODE:
    ctx->current_code_start_offset = gtk_text_iter_get_offset(&ctx->iter);
    {
      gchar *language =
          extract_code_language_from_detail((MD_BLOCK_CODE_DETAIL *)detail);
      ctx->current_code_language = markyd_code_lookup_language(language);
      g_free(language);
    }
    ensure_newlines(ctx, 2);
    push_active_tag_by_name(ctx, TAG_CODE_BLOCK,
                            &g_array_index(ctx->block_stack, BlockState,
                                           ctx->block_stack->len - 1)
                                 .pushed_tags);
    break;

  case MD_BLOCK_HTML:
    ensure_newlines(ctx, 2);
    break;

  case MD_BLOCK_TABLE: {
    MD_BLOCK_TABLE_DETAIL *tbl = (MD_BLOCK_TABLE_DETAIL *)detail;
    ensure_newlines(ctx, 2);
    if (ctx->table_model) {
      viewmd_table_free(ctx->table_model);
    }
    ctx->table_model = viewmd_table_new(tbl ? tbl->col_count : 0);
    ctx->table_current_row = NULL;
    ctx->in_table_head = FALSE;
    break;
  }

  case MD_BLOCK_THEAD:
    ctx->in_table_head = TRUE;
    break;

  case MD_BLOCK_TBODY:
    ctx->in_table_head = FALSE;
    break;

  case MD_BLOCK_TR:
    table_start_row(ctx);
    break;

  case MD_BLOCK_TH:
  case MD_BLOCK_TD:
    table_start_cell(ctx, detail);
    break;
  }

  return 0;
}

static int on_leave_block(MD_BLOCKTYPE type, void *detail, void *userdata) {
  RenderCtx *ctx = (RenderCtx *)userdata;
  (void)detail;

  if (type == MD_BLOCK_H) {
    create_heading_anchor(ctx);
    ctx->in_heading = FALSE;
    ensure_newlines(ctx, 1);
  } else if (type == MD_BLOCK_QUOTE) {
    if (ctx->quote_depth > 0) {
      ctx->quote_depth--;
    }
  } else if (type == MD_BLOCK_UL || type == MD_BLOCK_OL) {
    if (ctx->list_stack->len > 0) {
      g_array_set_size(ctx->list_stack, ctx->list_stack->len - 1);
    }
  } else if (type == MD_BLOCK_LI) {
    ctx->list_item_prefix_pending = FALSE;
    ensure_newlines(ctx, 1);
  } else if (type == MD_BLOCK_CODE) {
    if (ctx->code_blocks && ctx->current_code_start_offset >= 0) {
      CodeBlockRange range = {ctx->current_code_start_offset,
                              gtk_text_iter_get_offset(&ctx->iter),
                              ctx->current_code_language};
      if (range.end_offset > range.start_offset) {
        g_array_append_val(ctx->code_blocks, range);
      }
    }
    ctx->current_code_start_offset = -1;
    ctx->current_code_language = NULL;
  } else if (type == MD_BLOCK_TH || type == MD_BLOCK_TD) {
    table_finish_cell(ctx);
  } else if (type == MD_BLOCK_TR) {
    table_finish_row(ctx);
  } else if (type == MD_BLOCK_TABLE) {
    table_finish_row(ctx);
    table_emit_anchor(ctx);
    ensure_newlines(ctx, 2);
  }

  if (ctx->block_stack->len > 0) {
    BlockState state =
        g_array_index(ctx->block_stack, BlockState, ctx->block_stack->len - 1);
    pop_active_tags(ctx, state.pushed_tags);
    g_array_set_size(ctx->block_stack, ctx->block_stack->len - 1);
  }

  return 0;
}

static void create_footnote_mark(RenderCtx *ctx, const gchar *name) {
  if (!name)
    return;
  GtkTextMark *mark = gtk_text_buffer_create_mark(ctx->buffer, name, &ctx->iter, TRUE);
  if (ctx->table_cell_text) {
    g_object_set_data(G_OBJECT(mark), VIEWMD_FOOTNOTE_TABLE_REF_DATA, GINT_TO_POINTER(1));
    g_object_set_data(G_OBJECT(mark), VIEWMD_TABLE_CELL_ROW_DATA,
                      GUINT_TO_POINTER(ctx->table_model->rows->len - 1));
    g_object_set_data(G_OBJECT(mark), VIEWMD_TABLE_CELL_COL_DATA,
                      GUINT_TO_POINTER(ctx->table_current_col));
  }
  g_ptr_array_add(ctx->render_state->anchor_marks, g_object_ref(mark));
}

static void join_footnote_backlink(RenderCtx *ctx) {
  if (gtk_text_iter_get_offset(&ctx->iter) != ctx->paragraph_content_offset)
    return;
  /* Remove only spacing inserted for the backlink's synthetic paragraph. Keep
   * real line breaks belonging to a code block or list at the end of a note. */
  GtkTextIter start;
  gtk_text_buffer_get_iter_at_offset(ctx->buffer, &start, ctx->paragraph_start_offset);
  gtk_text_buffer_delete(ctx->buffer, &start, &ctx->iter);
  ctx->trailing_newlines = ctx->paragraph_previous_newlines;
  if (!ctx->trailing_newlines)
    insert_cstr(ctx, " ");
}

static int on_enter_span(MD_SPANTYPE type, void *detail, void *userdata) {
  RenderCtx *ctx = (RenderCtx *)userdata;
  SpanState state = {type, 0, NULL, NULL};
  gboolean capture_cell = (ctx && ctx->table_current_cell && ctx->table_cell_text);

  g_array_append_val(ctx->span_stack, state);

  /* Ignore nested formatting/spans inside image alt text; only capture text. */
  if (ctx->image_depth > 0) {
    if (type == MD_SPAN_IMG) {
      ctx->image_depth++;
    }
    return 0;
  }

  if (type == MD_SPAN_IMG) {
    MD_SPAN_IMG_DETAIL *img = (MD_SPAN_IMG_DETAIL *)detail;
    if (capture_cell) {
      table_flush_cell_markup(ctx, ctx->span_stack->len - 1);
    }
    g_free(ctx->image_src);
    ctx->image_src = attr_to_string(img ? &img->src : NULL);
    if (!ctx->image_alt) {
      ctx->image_alt = g_string_new(NULL);
    } else {
      g_string_set_size(ctx->image_alt, 0);
    }
    ctx->image_depth = 1;
    return 0;
  }

  if (type == MD_SPAN_A) {
    MD_SPAN_A_DETAIL *a = detail;
    gchar *href = attr_to_string(a ? &a->href : NULL);
    const FootnoteLink *footnote = footnotes_lookup_link(ctx->footnotes, href);
    SpanState *span = &g_array_index(ctx->span_stack, SpanState,
                                     ctx->span_stack->len - 1);
    if (footnote) {
      g_free(href);
      span->footnote = footnote;
      if (!footnote->anchor && footnote->target)
        join_footnote_backlink(ctx);
      create_footnote_mark(ctx, footnote->anchor);
      if (footnote->number) {
        gchar *label = g_strdup_printf("%u. ", footnote->number);
        insert_cstr(ctx, label);
        g_free(label);
        ctx->footnote_body_start = TRUE;
        return 0;
      }
      if (capture_cell) {
        table_append_span_open(ctx->table_cell_text, span);
      } else {
        if (footnote->superscript)
          push_active_tag_by_name(ctx, TAG_FOOTNOTE_REFERENCE, &span->pushed_tags);
        if (footnote->target) {
          GtkTextTag *tag = gtk_text_buffer_create_tag(ctx->buffer, NULL, NULL);
          g_ptr_array_add(ctx->render_state->link_tags, g_object_ref(tag));
          g_object_set_data_full(G_OBJECT(tag), VIEWMD_LINK_URL_DATA,
                                 g_strdup(footnote->target), g_free);
          push_active_tag_by_name(ctx, TAG_FOOTNOTE_LINK, &span->pushed_tags);
          push_active_tag(ctx, tag, &span->pushed_tags);
        }
      }
      return 0;
    }

    if (href && href[0] != '\0') {
      span->href = href;
    } else {
      g_free(href);
    }
  }

  if (capture_cell) {
    SpanState *span = &g_array_index(ctx->span_stack, SpanState,
                                     ctx->span_stack->len - 1);
    table_append_span_open(ctx->table_cell_text, span);
    return 0;
  }

  switch (type) {
  case MD_SPAN_EM:
    push_active_tag_by_name(ctx, TAG_ITALIC,
                            &g_array_index(ctx->span_stack, SpanState,
                                           ctx->span_stack->len - 1)
                                 .pushed_tags);
    break;

  case MD_SPAN_STRONG:
    push_active_tag_by_name(ctx, TAG_BOLD,
                            &g_array_index(ctx->span_stack, SpanState,
                                           ctx->span_stack->len - 1)
                                 .pushed_tags);
    break;

  case MD_SPAN_CODE:
    push_active_tag_by_name(ctx, TAG_CODE,
                            &g_array_index(ctx->span_stack, SpanState,
                                           ctx->span_stack->len - 1)
                                 .pushed_tags);
    break;

  case MD_SPAN_DEL:
    push_active_tag_by_name(ctx, TAG_STRIKE,
                            &g_array_index(ctx->span_stack, SpanState,
                                           ctx->span_stack->len - 1)
                                 .pushed_tags);
    break;

  case MD_SPAN_A: {
    SpanState *span = &g_array_index(ctx->span_stack, SpanState,
                                     ctx->span_stack->len - 1);
    GtkTextTag *url_tag = gtk_text_buffer_create_tag(ctx->buffer, NULL, NULL);
    g_ptr_array_add(ctx->render_state->link_tags, g_object_ref(url_tag));
    g_object_set_data_full(G_OBJECT(url_tag), VIEWMD_LINK_URL_DATA,
                           g_strdup(span->href ? span->href : ""), g_free);
    push_active_tag_by_name(ctx, TAG_LINK, &span->pushed_tags);
    push_active_tag(ctx, url_tag, &span->pushed_tags);
    break;
  }

  default:
    break;
  }

  return 0;
}

static int on_leave_span(MD_SPANTYPE type, void *detail, void *userdata) {
  RenderCtx *ctx = (RenderCtx *)userdata;
  (void)detail;
  (void)type;

  if (ctx->span_stack->len == 0) {
    return 0;
  }

  guint top_index = ctx->span_stack->len - 1;
  SpanState *state = &g_array_index(ctx->span_stack, SpanState, top_index);
  guint pushed_tags = state->pushed_tags;

  if (ctx->image_depth > 0) {
    if (state->type == MD_SPAN_IMG) {
      ctx->image_depth--;
      if (ctx->image_depth == 0) {
        if (ctx->table_current_cell && ctx->table_cell_text) {
          const gchar *href =
              find_enclosing_link_href(ctx, ctx->table_cell_span_base, top_index);
          if (ctx->image_src && ctx->image_src[0] != '\0') {
            viewmd_table_cell_add_image(ctx->table_current_cell, ctx->image_src,
                                        ctx->image_alt ? ctx->image_alt->str : "",
                                        href);
            table_reopen_cell_spans(ctx, top_index);
          } else {
            table_reopen_cell_spans(ctx, top_index);
            if (ctx->image_alt && ctx->image_alt->len > 0) {
              table_capture_append(ctx, ctx->image_alt->str);
            }
          }
        } else {
          const gchar *href = find_enclosing_link_href(ctx, 0, top_index);
          image_emit_anchor(ctx, href);
        }
        g_free(ctx->image_src);
        ctx->image_src = NULL;
        if (ctx->image_alt) {
          g_string_set_size(ctx->image_alt, 0);
        }
      }
    }
    pop_active_tags(ctx, pushed_tags);
    g_array_set_size(ctx->span_stack, top_index);
    return 0;
  }

  if (ctx->table_current_cell && ctx->table_cell_text) {
    table_append_span_close(ctx->table_cell_text, state);
  }
  pop_active_tags(ctx, pushed_tags);
  g_array_set_size(ctx->span_stack, top_index);

  return 0;
}

static int on_text(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size,
                   void *userdata) {
  RenderCtx *ctx = (RenderCtx *)userdata;
  gchar *rendered = NULL;

  if (type == MD_TEXT_BR) {
    rendered = g_strdup("\n");
  } else if (type == MD_TEXT_SOFTBR) {
    rendered = g_strdup(" ");
  } else {
    rendered = md_text_to_utf8(type, text, size);
  }

  if (ctx->list_item_prefix_pending && rendered[0] != '\0') {
    ctx->list_item_prefix_pending = FALSE;
  }
  if (ctx->image_depth > 0) {
    if (!ctx->image_alt) {
      ctx->image_alt = g_string_new(NULL);
    }
    g_string_append(ctx->image_alt, rendered);
  } else if (ctx->table_cell_text) {
    table_capture_append(ctx, rendered);
  } else {
    insert_cstr(ctx, rendered);
    capture_heading_text(ctx, rendered);
  }
  g_free(rendered);
  return 0;
}

void markdown_init_tags(GtkTextBuffer *buffer) {
  const MarkydTheme *theme =
      config_resolve_theme(config ? config->theme : NULL, TRUE);

  gtk_text_buffer_create_tag(buffer, TAG_INVISIBLE, "invisible", TRUE, NULL);

  gtk_text_buffer_create_tag(buffer, TAG_H1, "weight", PANGO_WEIGHT_BOLD, "scale",
                             2.0, "foreground", config->h1_color,
                             "pixels-below-lines", 12, NULL);
  gtk_text_buffer_create_tag(buffer, TAG_H2, "weight", PANGO_WEIGHT_BOLD, "scale",
                             1.6, "foreground", config->h2_color,
                             "pixels-below-lines", 10, NULL);
  gtk_text_buffer_create_tag(buffer, TAG_H3, "weight", PANGO_WEIGHT_BOLD, "scale",
                             1.3, "foreground", config->h3_color,
                             "pixels-below-lines", 8, NULL);

  gtk_text_buffer_create_tag(buffer, TAG_BOLD, "weight", PANGO_WEIGHT_BOLD, NULL);
  gtk_text_buffer_create_tag(buffer, TAG_ITALIC, "style", PANGO_STYLE_ITALIC,
                             NULL);
  gtk_text_buffer_create_tag(buffer, TAG_STRIKE, "strikethrough", TRUE, NULL);

  gtk_text_buffer_create_tag(buffer, TAG_CODE, "family", "Monospace",
                             "background", theme->code_bg, "foreground",
                             theme->code_fg, NULL);
  gtk_text_buffer_create_tag(
      buffer, TAG_CODE_BLOCK, "family", "Monospace", "foreground",
      theme->code_block_fg, "paragraph-background", theme->code_block_bg,
      "left-margin", 24, "right-margin", 16, NULL);

  gtk_text_buffer_create_tag(buffer, MARKYD_TAG_CODE_KW_A, "family", "Monospace",
                             "foreground", theme->code_kw_a, "weight",
                             PANGO_WEIGHT_BOLD, NULL);
  gtk_text_buffer_create_tag(buffer, MARKYD_TAG_CODE_KW_B, "family", "Monospace",
                             "foreground", theme->code_kw_b, "weight",
                             PANGO_WEIGHT_BOLD, NULL);
  gtk_text_buffer_create_tag(buffer, MARKYD_TAG_CODE_KW_C, "family", "Monospace",
                             "foreground", theme->code_kw_c, "weight",
                             PANGO_WEIGHT_BOLD, NULL);
  gtk_text_buffer_create_tag(buffer, MARKYD_TAG_CODE_LITERAL, "family",
                             "Monospace", "foreground", theme->code_literal,
                             NULL);

  gtk_text_buffer_create_tag(buffer, TAG_QUOTE, "left-margin", 24, "style",
                             PANGO_STYLE_ITALIC, "foreground", theme->quote_fg,
                             "paragraph-background", theme->quote_bg, NULL);

  gtk_text_buffer_create_tag(buffer, TAG_LIST, "left-margin", 28, NULL);
  gtk_text_buffer_create_tag(buffer, TAG_LIST_BULLET, "foreground",
                             config->list_bullet_color, NULL);

  gtk_text_buffer_create_tag(buffer, TAG_LINK, "foreground", theme->link_fg,
                             "underline", PANGO_UNDERLINE_SINGLE, NULL);

  gtk_text_buffer_create_tag(buffer, TAG_HRULE, "foreground", theme->hrule_fg,
                             "justification", GTK_JUSTIFY_CENTER,
                             "pixels-above-lines", 6, "pixels-below-lines", 6,
                             NULL);

  /* Defined after heading tags so references stay small inside headings too. */
  gtk_text_buffer_create_tag(buffer, TAG_FOOTNOTE_REFERENCE, "scale", 0.65,
                             "rise", 4 * PANGO_SCALE, NULL);
  gtk_text_buffer_create_tag(buffer, TAG_FOOTNOTE_LINK, "foreground",
                             theme->link_fg, "underline", PANGO_UNDERLINE_NONE,
                             NULL);
}

static void set_tag(GtkTextTagTable *table, const gchar *name,
                    const gchar *first_prop, ...) G_GNUC_NULL_TERMINATED;

static void set_tag(GtkTextTagTable *table, const gchar *name,
                    const gchar *first_prop, ...) {
  GtkTextTag *tag = gtk_text_tag_table_lookup(table, name);
  va_list args;

  if (!tag) {
    return;
  }

  va_start(args, first_prop);
  g_object_set_valist(G_OBJECT(tag), first_prop, args);
  va_end(args);
}

static const gchar *resolve_accent_color(const gchar *configured,
                                         const gchar *active_default,
                                         const gchar *opposite_default,
                                         gboolean is_system) {
  if (!configured || configured[0] == '\0') {
    return active_default;
  }
  if (is_system && opposite_default &&
      g_ascii_strcasecmp(configured, opposite_default) == 0) {
    return active_default;
  }
  return configured;
}

void markdown_update_theme_tags(GtkTextBuffer *buffer, gboolean system_is_dark) {
  GtkTextTagTable *table;
  const MarkydTheme *theme;
  const MarkydTheme *opposite = NULL;
  gboolean is_system;

  if (!buffer || !config) {
    return;
  }

  table = gtk_text_buffer_get_tag_table(buffer);
  if (!table) {
    return;
  }

  is_system = config_is_system_theme(config->theme);
  theme = config_resolve_theme(config->theme, system_is_dark);
  if (is_system) {
    opposite = config_lookup_theme(system_is_dark ? "light" : "dark");
  }

  set_tag(table, TAG_H1, "foreground",
          resolve_accent_color(config->h1_color, theme->h1_color,
                               opposite ? opposite->h1_color : NULL, is_system),
          NULL);
  set_tag(table, TAG_H2, "foreground",
          resolve_accent_color(config->h2_color, theme->h2_color,
                               opposite ? opposite->h2_color : NULL, is_system),
          NULL);
  set_tag(table, TAG_H3, "foreground",
          resolve_accent_color(config->h3_color, theme->h3_color,
                               opposite ? opposite->h3_color : NULL, is_system),
          NULL);
  set_tag(table, TAG_LIST_BULLET, "foreground",
          resolve_accent_color(config->list_bullet_color,
                               theme->list_bullet_color,
                               opposite ? opposite->list_bullet_color : NULL,
                               is_system),
          NULL);

  set_tag(table, TAG_CODE, "background", theme->code_bg, "foreground",
          theme->code_fg, NULL);
  set_tag(table, TAG_CODE_BLOCK, "foreground", theme->code_block_fg,
          "paragraph-background", theme->code_block_bg, NULL);
  set_tag(table, MARKYD_TAG_CODE_KW_A, "foreground", theme->code_kw_a, NULL);
  set_tag(table, MARKYD_TAG_CODE_KW_B, "foreground", theme->code_kw_b, NULL);
  set_tag(table, MARKYD_TAG_CODE_KW_C, "foreground", theme->code_kw_c, NULL);
  set_tag(table, MARKYD_TAG_CODE_LITERAL, "foreground", theme->code_literal,
          NULL);

  set_tag(table, TAG_QUOTE, "foreground", theme->quote_fg,
          "paragraph-background", theme->quote_bg, NULL);
  set_tag(table, TAG_LINK, "foreground", theme->link_fg, NULL);
  set_tag(table, TAG_FOOTNOTE_LINK, "foreground", theme->link_fg, NULL);
  set_tag(table, TAG_HRULE, "foreground", theme->hrule_fg, NULL);
}

void markdown_update_accent_tags(GtkTextBuffer *buffer) {
  markdown_update_theme_tags(buffer, TRUE);
}

static gfloat align_to_xalign(MD_ALIGN align) {
  switch (align) {
  case MD_ALIGN_RIGHT:
    return 1.0f;
  case MD_ALIGN_CENTER:
    return 0.5f;
  case MD_ALIGN_LEFT:
  case MD_ALIGN_DEFAULT:
  default:
    return 0.0f;
  }
}

static GtkAlign align_to_gtk_align(MD_ALIGN align) {
  switch (align) {
  case MD_ALIGN_RIGHT:
    return GTK_ALIGN_END;
  case MD_ALIGN_CENTER:
    return GTK_ALIGN_CENTER;
  case MD_ALIGN_LEFT:
  case MD_ALIGN_DEFAULT:
  default:
    return GTK_ALIGN_START;
  }
}

static GtkJustification align_to_justification(MD_ALIGN align) {
  switch (align) {
  case MD_ALIGN_RIGHT:
    return GTK_JUSTIFY_RIGHT;
  case MD_ALIGN_CENTER:
    return GTK_JUSTIFY_CENTER;
  case MD_ALIGN_LEFT:
  case MD_ALIGN_DEFAULT:
  default:
    return GTK_JUSTIFY_LEFT;
  }
}

#define VIEWMD_TYPE_TABLE_WRAPPER (viewmd_table_wrapper_get_type())
G_DECLARE_FINAL_TYPE(ViewmdTableWrapper, viewmd_table_wrapper, VIEWMD,
                     TABLE_WRAPPER, GtkBin)

struct _ViewmdTableWrapper {
  GtkBin parent_instance;
  gint max_width;
};

G_DEFINE_TYPE(ViewmdTableWrapper, viewmd_table_wrapper, GTK_TYPE_BIN)

static GtkSizeRequestMode
viewmd_table_wrapper_get_request_mode(GtkWidget *widget) {
  (void)widget;
  return GTK_SIZE_REQUEST_HEIGHT_FOR_WIDTH;
}

static void viewmd_table_wrapper_get_preferred_width(GtkWidget *widget,
                                                     gint *minimum_width,
                                                     gint *natural_width) {
  ViewmdTableWrapper *self = VIEWMD_TABLE_WRAPPER(widget);
  GtkWidget *child = gtk_bin_get_child(GTK_BIN(widget));
  gint min_w = 0;
  gint nat_w = 0;
  gint target_w = 0;

  if (child && gtk_widget_get_visible(child)) {
    gtk_widget_get_preferred_width(child, &min_w, &nat_w);
    target_w = nat_w;
    if (self->max_width > 0) {
      target_w = MIN(nat_w, MAX(min_w, self->max_width));
    }
  }

  if (minimum_width) {
    *minimum_width = target_w;
  }
  if (natural_width) {
    *natural_width = target_w;
  }
}

static void viewmd_table_wrapper_get_preferred_height_for_width(
    GtkWidget *widget, gint width, gint *minimum_height, gint *natural_height) {
  GtkWidget *child = gtk_bin_get_child(GTK_BIN(widget));
  gint min_h = 0;
  gint nat_h = 0;

  if (child && gtk_widget_get_visible(child)) {
    gtk_widget_get_preferred_height_for_width(child, width, &min_h, &nat_h);
  }

  if (minimum_height) {
    *minimum_height = min_h;
  }
  if (natural_height) {
    *natural_height = nat_h;
  }
}

static void viewmd_table_wrapper_get_preferred_height(GtkWidget *widget,
                                                      gint *minimum_height,
                                                      gint *natural_height) {
  gint target_w = 0;
  viewmd_table_wrapper_get_preferred_width(widget, &target_w, NULL);
  viewmd_table_wrapper_get_preferred_height_for_width(
      widget, target_w, minimum_height, natural_height);
}

static void viewmd_table_wrapper_size_allocate(GtkWidget *widget,
                                               GtkAllocation *allocation) {
  GtkWidget *child = gtk_bin_get_child(GTK_BIN(widget));
  gtk_widget_set_allocation(widget, allocation);
  if (child && gtk_widget_get_visible(child)) {
    gtk_widget_size_allocate(child, allocation);
  }
}

static void viewmd_table_wrapper_class_init(ViewmdTableWrapperClass *klass) {
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);
  widget_class->get_request_mode = viewmd_table_wrapper_get_request_mode;
  widget_class->get_preferred_width = viewmd_table_wrapper_get_preferred_width;
  widget_class->get_preferred_height = viewmd_table_wrapper_get_preferred_height;
  widget_class->get_preferred_height_for_width =
      viewmd_table_wrapper_get_preferred_height_for_width;
  widget_class->size_allocate = viewmd_table_wrapper_size_allocate;
}

static void viewmd_table_wrapper_init(ViewmdTableWrapper *self) {
  gtk_widget_set_has_window(GTK_WIDGET(self), FALSE);
  self->max_width = 0;
}

void markdown_table_widget_set_max_width(GtkWidget *table_widget,
                                         gint max_width) {
  if (!table_widget || !VIEWMD_IS_TABLE_WRAPPER(table_widget)) {
    return;
  }
  ViewmdTableWrapper *self = VIEWMD_TABLE_WRAPPER(table_widget);
  gint clamped = MAX(max_width, 0);
  if (self->max_width != clamped) {
    self->max_width = clamped;
    gtk_widget_queue_resize(table_widget);
  }
}

static GtkWidget *create_table_label(const gchar *text, gboolean is_header,
                                     MD_ALIGN align) {
  GtkWidget *label = gtk_label_new(NULL);
  const gchar *content = text ? text : "";
  const gchar *plain;
  glong plain_len;

  gtk_style_context_add_class(gtk_widget_get_style_context(label),
                              "viewmd-table-label");
  gtk_label_set_xalign(GTK_LABEL(label), align_to_xalign(align));
  gtk_label_set_yalign(GTK_LABEL(label), 0.5f);
  gtk_label_set_justify(GTK_LABEL(label), align_to_justification(align));
  gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
  gtk_label_set_line_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_selectable(GTK_LABEL(label), FALSE);

  if (is_header && content[0] != '\0') {
    gchar *markup = g_strdup_printf("<b>%s</b>", content);
    gtk_label_set_markup(GTK_LABEL(label), markup);
    g_free(markup);
  } else {
    gtk_label_set_markup(GTK_LABEL(label), content);
  }

  /* Keep a modest minimum width floor so dense many-column tables scroll
   * horizontally instead of collapsing into unreadable 1-character columns. */
  plain = gtk_label_get_text(GTK_LABEL(label));
  plain_len = plain ? g_utf8_strlen(plain, -1) : 0;
  if (plain_len > 0) {
    gtk_label_set_width_chars(GTK_LABEL(label), (gint)MIN(plain_len, 10));
  }

  return label;
}

static GtkWidget *create_table_image_slot(const ViewmdTableItem *item,
                                          guint col_count,
                                          guint images_in_cell,
                                          MD_ALIGN align) {
  GtkWidget *slot = gtk_event_box_new();
  gtk_event_box_set_visible_window(GTK_EVENT_BOX(slot), FALSE);
  gtk_style_context_add_class(gtk_widget_get_style_context(slot),
                              "viewmd-table-image");
  gtk_widget_set_halign(slot, align_to_gtk_align(align));
  gtk_widget_set_valign(slot, GTK_ALIGN_CENTER);

  g_object_set_data(G_OBJECT(slot), VIEWMD_TABLE_IMAGE_SLOT_DATA,
                    GINT_TO_POINTER(1));
  g_object_set_data_full(G_OBJECT(slot), VIEWMD_IMAGE_SRC_DATA,
                         g_strdup(item->src ? item->src : ""), g_free);
  g_object_set_data_full(G_OBJECT(slot), VIEWMD_IMAGE_ALT_DATA,
                         g_strdup(item->text ? item->text : ""), g_free);
  if (item->href && item->href[0] != '\0') {
    g_object_set_data_full(G_OBJECT(slot), VIEWMD_IMAGE_HREF_DATA,
                           g_strdup(item->href), g_free);
  }
  g_object_set_data(G_OBJECT(slot), VIEWMD_TABLE_IMAGE_COL_COUNT_DATA,
                    GUINT_TO_POINTER(MAX(col_count, 1)));
  g_object_set_data(G_OBJECT(slot), VIEWMD_TABLE_IMAGE_CELL_IMAGES_DATA,
                    GUINT_TO_POINTER(MAX(images_in_cell, 1)));
  return slot;
}

static void apply_table_cell_padding(GtkWidget *widget, gboolean is_header) {
  gtk_widget_set_margin_start(widget, 8);
  gtk_widget_set_margin_end(widget, 8);
  gtk_widget_set_margin_top(widget, is_header ? 6 : 5);
  gtk_widget_set_margin_bottom(widget, is_header ? 6 : 5);
}

GtkWidget *markdown_create_table_widget(GtkTextChildAnchor *anchor) {
  ViewmdTable *table;
  GtkWidget *wrapper;
  GtkWidget *grid;

  if (!anchor) {
    return NULL;
  }

  table = (ViewmdTable *)g_object_get_data(G_OBJECT(anchor), TABLE_MODEL_DATA_KEY);
  if (!table || table->col_count == 0 || !table->rows || table->rows->len == 0) {
    return NULL;
  }

  wrapper = g_object_new(VIEWMD_TYPE_TABLE_WRAPPER, NULL);
  gtk_style_context_add_class(gtk_widget_get_style_context(wrapper),
                              "viewmd-table");
  gtk_widget_set_halign(wrapper, GTK_ALIGN_START);

  grid = gtk_grid_new();
  gtk_style_context_add_class(gtk_widget_get_style_context(grid),
                              "viewmd-table-grid");
  /* Keep spacing inside the child: GtkTextView reallocates the anchor widget. */
  gtk_widget_set_margin_top(grid, 6);
  gtk_widget_set_margin_bottom(grid, 6);
  gtk_widget_set_margin_start(grid, 8);
  gtk_widget_set_margin_end(grid, 8);
  gtk_grid_set_row_spacing(GTK_GRID(grid), 0);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 0);
  gtk_container_add(GTK_CONTAINER(wrapper), grid);

  for (guint r = 0; r < table->rows->len; r++) {
    ViewmdTableRow *row = g_ptr_array_index(table->rows, r);
    if (!row) {
      continue;
    }

    for (guint c = 0; c < table->col_count; c++) {
      GtkWidget *cell = gtk_event_box_new();
      const ViewmdTableCell *model_cell =
          (c < row->cells->len) ? g_ptr_array_index(row->cells, c) : NULL;
      MD_ALIGN align = (c < table->aligns->len)
                           ? g_array_index(table->aligns, MD_ALIGN, c)
                           : MD_ALIGN_DEFAULT;
      guint item_count = (model_cell && model_cell->items) ? model_cell->items->len : 0;
      guint image_count = 0;

      for (guint i = 0; i < item_count; i++) {
        const ViewmdTableItem *item = g_ptr_array_index(model_cell->items, i);
        if (item && item->type == VIEWMD_TABLE_ITEM_IMAGE) {
          image_count++;
        }
      }

      gtk_style_context_add_class(gtk_widget_get_style_context(cell),
                                  "viewmd-table-cell");
      if (row->is_header) {
        gtk_style_context_add_class(gtk_widget_get_style_context(cell),
                                    "viewmd-table-header-cell");
      }
      g_object_set_data(G_OBJECT(cell), VIEWMD_TABLE_CELL_ROW_DATA,
                        GINT_TO_POINTER((gint)r));
      g_object_set_data(G_OBJECT(cell), VIEWMD_TABLE_CELL_COL_DATA,
                        GINT_TO_POINTER((gint)c));
      gtk_widget_set_hexpand(cell, FALSE);
      gtk_widget_set_vexpand(cell, FALSE);

      if (image_count == 0 && item_count <= 1) {
        const gchar *text = "";
        if (item_count == 1) {
          const ViewmdTableItem *item = g_ptr_array_index(model_cell->items, 0);
          if (item && item->text) {
            text = item->text;
          }
        }
        GtkWidget *label = create_table_label(text, row->is_header, align);
        apply_table_cell_padding(label, row->is_header);
        gtk_container_add(GTK_CONTAINER(cell), label);
      } else if (item_count == 1) {
        const ViewmdTableItem *item = g_ptr_array_index(model_cell->items, 0);
        GtkWidget *slot =
            create_table_image_slot(item, table->col_count, image_count, align);
        apply_table_cell_padding(slot, row->is_header);
        gtk_container_add(GTK_CONTAINER(cell), slot);
      } else {
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_set_halign(box, align_to_gtk_align(align));
        gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
        apply_table_cell_padding(box, row->is_header);

        for (guint i = 0; i < item_count; i++) {
          const ViewmdTableItem *item = g_ptr_array_index(model_cell->items, i);
          if (!item) {
            continue;
          }
          if (item->type == VIEWMD_TABLE_ITEM_IMAGE) {
            GtkWidget *slot = create_table_image_slot(item, table->col_count,
                                                      image_count, align);
            gtk_box_pack_start(GTK_BOX(box), slot, FALSE, FALSE, 0);
          } else {
            GtkWidget *label =
                create_table_label(item->text, row->is_header, align);
            gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
          }
        }
        gtk_container_add(GTK_CONTAINER(cell), box);
      }

      gtk_grid_attach(GTK_GRID(grid), cell, (gint)c, (gint)r, 1, 1);
    }
  }

  return wrapper;
}

void markdown_apply_tags(GtkTextBuffer *buffer, const gchar *source) {
  RenderCtx ctx;
  MD_PARSER parser = {0};
  gchar *normalized_source;
  const gchar *input;
  gint rc;

  if (!buffer) {
    return;
  }

  memset(&ctx, 0, sizeof(ctx));
  ctx.render_state = reset_render_state(buffer);
  gtk_text_buffer_set_text(buffer, "", -1);
  input = source ? source : "";
  normalized_source = normalize_markdown_source(input);

  ctx.buffer = buffer;
  ctx.active_tags = g_ptr_array_new();
  ctx.block_stack = g_array_new(FALSE, FALSE, sizeof(BlockState));
  ctx.span_stack = g_array_new(FALSE, FALSE, sizeof(SpanState));
  g_array_set_clear_func(ctx.span_stack, span_state_clear);
  ctx.list_stack = g_array_new(FALSE, FALSE, sizeof(ListState));
  ctx.code_blocks = g_array_new(FALSE, FALSE, sizeof(CodeBlockRange));
  ctx.anchor_counts = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  ctx.current_code_start_offset = -1;
  ctx.current_code_language = NULL;
  ctx.heading_start_offset = 0;
  ctx.has_output = FALSE;
  ctx.trailing_newlines = 0;
  gtk_text_buffer_get_start_iter(buffer, &ctx.iter);

  parser.abi_version = 0;
  parser.flags = MD_DIALECT_GITHUB | MD_FLAG_PERMISSIVEATXHEADERS;
  parser.enter_block = on_enter_block;
  parser.leave_block = on_leave_block;
  parser.enter_span = on_enter_span;
  parser.leave_span = on_leave_span;
  parser.text = on_text;
  parser.debug_log = NULL;
  parser.syntax = NULL;

  ctx.footnotes = footnotes_prepare(normalized_source, parser.flags);
  const gchar *render_source = footnotes_source(ctx.footnotes);
  rc = md_parse(render_source, (MD_SIZE)strlen(render_source), &parser,
                &ctx);
  if (rc != 0) {
    reset_render_state(buffer);
    gtk_text_buffer_set_text(buffer, input, -1);
  } else {
    apply_code_highlighting(buffer, ctx.code_blocks);
  }

  if (ctx.table_current_cell) {
    viewmd_table_cell_free(ctx.table_current_cell);
  }
  if (ctx.table_cell_text) {
    g_string_free(ctx.table_cell_text, TRUE);
  }
  g_free(ctx.image_src);
  if (ctx.image_alt) {
    g_string_free(ctx.image_alt, TRUE);
  }
  if (ctx.table_model) {
    viewmd_table_free(ctx.table_model);
  }
  if (ctx.heading_text) {
    g_string_free(ctx.heading_text, TRUE);
  }
  g_hash_table_destroy(ctx.anchor_counts);
  g_array_free(ctx.list_stack, TRUE);
  g_array_free(ctx.code_blocks, TRUE);
  g_array_free(ctx.span_stack, TRUE);
  g_array_free(ctx.block_stack, TRUE);
  g_ptr_array_free(ctx.active_tags, TRUE);
  footnotes_free(ctx.footnotes);
  g_free(normalized_source);
}
