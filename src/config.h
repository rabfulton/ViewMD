#ifndef MARKYD_CONFIG_H
#define MARKYD_CONFIG_H

#include <glib.h>

/* Built-in color theme definition */
typedef struct _MarkydTheme {
  const gchar *id;
  const gchar *label;
  /* Window & document surface */
  const gchar *bg;
  const gchar *fg;
  const gchar *sel_bg;
  const gchar *table_bg;
  const gchar *table_header_bg;
  const gchar *table_border;
  const gchar *table_fg;
  /* Search highlights */
  const gchar *search_match_bg;
  const gchar *search_match_fg;
  const gchar *search_current_bg;
  const gchar *search_current_fg;
  /* Markdown tag colors */
  const gchar *code_bg;
  const gchar *code_fg;
  const gchar *code_block_bg;
  const gchar *code_block_fg;
  const gchar *code_kw_a;
  const gchar *code_kw_b;
  const gchar *code_kw_c;
  const gchar *code_literal;
  const gchar *quote_bg;
  const gchar *quote_fg;
  const gchar *link_fg;
  const gchar *hrule_fg;
  /* Default accent colors */
  const gchar *h1_color;
  const gchar *h2_color;
  const gchar *h3_color;
  const gchar *list_bullet_color;
} MarkydTheme;

/* Settings structure */
typedef struct _MarkydConfig {
  /* Window geometry */
  gint window_x;
  gint window_y;
  gint window_width;
  gint window_height;
  gboolean window_maximized;

  /* Appearance */
  gchar *font_family;
  gint font_size; /* in points */
  gchar *theme;   /* Theme ID from config_get_themes() */

  /* Markdown accent colors */
  gchar *h1_color;
  gchar *h2_color;
  gchar *h3_color;
  gchar *list_bullet_color;

  /* Editor */
  gboolean line_numbers;
  gboolean word_wrap;
  gboolean auto_reload;
  gboolean hide_front_matter;
  gboolean load_remote_images;
} MarkydConfig;

/* Global config instance */
extern MarkydConfig *config;

/* Lifecycle */
MarkydConfig *config_new(void);
void config_free(MarkydConfig *cfg);

/* Theme catalog */
const MarkydTheme *config_get_themes(gsize *out_count);
const MarkydTheme *config_lookup_theme(const gchar *id);
gboolean config_is_system_theme(const gchar *id);
const MarkydTheme *config_resolve_theme(const gchar *id,
                                        gboolean system_is_dark);
void config_apply_theme_accents(MarkydConfig *cfg, const gchar *theme_id);

/* Load/Save */
gboolean config_load(MarkydConfig *cfg);
gboolean config_save(MarkydConfig *cfg);

/* Get config file path */
const gchar *config_get_path(void);

#endif /* MARKYD_CONFIG_H */
