#include "config.h"
#include <errno.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

/* Global config instance */
MarkydConfig *config = NULL;

static gchar *config_path = NULL;

static const MarkydTheme built_in_themes[] = {
    {
        .id = "dark",
        .label = "Dark",
        .bg = "#1e1e1e",
        .fg = "#e8e8e8",
        .sel_bg = "#264f78",
        .table_bg = "#1e1e1e",
        .table_header_bg = "#252932",
        .table_border = "#36465c",
        .table_fg = "#e8e8e8",
        .search_match_bg = "#3e3a12",
        .search_match_fg = "#f4f4e8",
        .search_current_bg = "#66551f",
        .search_current_fg = "#f4f4e8",
        .code_bg = "#3E4451",
        .code_fg = "#E06C75",
        .code_block_bg = "#2C313A",
        .code_block_fg = "#ABB2BF",
        .code_kw_a = "#61AFEF",
        .code_kw_b = "#C97FE0",
        .code_kw_c = "#E5C07B",
        .code_literal = "#98C379",
        .quote_bg = "#2C313A",
        .quote_fg = "#98A1B0",
        .link_fg = "#61AFEF",
        .hrule_fg = "#5C6370",
        .h1_color = "#61AFEF",
        .h2_color = "#C678DD",
        .h3_color = "#E5C07B",
        .list_bullet_color = "#61AFEF",
    },
    {
        .id = "light",
        .label = "Light",
        .bg = "#ffffff",
        .fg = "#1a1d21",
        .sel_bg = "#cfe3ff",
        .table_bg = "#ffffff",
        .table_header_bg = "#f3f6fa",
        .table_border = "#d0d7de",
        .table_fg = "#1a1d21",
        .search_match_bg = "#fff3b0",
        .search_match_fg = "#111111",
        .search_current_bg = "#ffd166",
        .search_current_fg = "#111111",
        .code_bg = "#EFF2F5",
        .code_fg = "#C92A42",
        .code_block_bg = "#F6F8FA",
        .code_block_fg = "#24292F",
        .code_kw_a = "#0969DA",
        .code_kw_b = "#8250DF",
        .code_kw_c = "#9A6700",
        .code_literal = "#116329",
        .quote_bg = "#F6F8FA",
        .quote_fg = "#57606A",
        .link_fg = "#0969DA",
        .hrule_fg = "#C8D1DA",
        .h1_color = "#0969DA",
        .h2_color = "#8250DF",
        .h3_color = "#9A6700",
        .list_bullet_color = "#0969DA",
    },
    {
        .id = "indigo-blaze",
        .label = "Indigo Blaze",
        .bg = "#003740",
        .fg = "#e6f1f2",
        .sel_bg = "#0b5e6d",
        .table_bg = "#003740",
        .table_header_bg = "#004652",
        .table_border = "#156372",
        .table_fg = "#e6f1f2",
        .search_match_bg = "#7a3800",
        .search_match_fg = "#fff5eb",
        .search_current_bg = "#FE6700",
        .search_current_fg = "#002329",
        .code_bg = "#00272E",
        .code_fg = "#FF944D",
        .code_block_bg = "#00242A",
        .code_block_fg = "#D6E8EA",
        .code_kw_a = "#FE6700",
        .code_kw_b = "#4FD1C5",
        .code_kw_c = "#FFB36B",
        .code_literal = "#8FE388",
        .quote_bg = "#002D35",
        .quote_fg = "#9AC0C7",
        .link_fg = "#FF8533",
        .hrule_fg = "#236E7C",
        .h1_color = "#FE6700",
        .h2_color = "#4FD1C5",
        .h3_color = "#FFB36B",
        .list_bullet_color = "#FE6700",
    },
    {
        .id = "forest",
        .label = "Deep Forest",
        .bg = "#121f18",
        .fg = "#e3ede6",
        .sel_bg = "#254736",
        .table_bg = "#121f18",
        .table_header_bg = "#1a2e23",
        .table_border = "#2d4f3d",
        .table_fg = "#e3ede6",
        .search_match_bg = "#3e4a1f",
        .search_match_fg = "#f3f6e8",
        .search_current_bg = "#c89b3c",
        .search_current_fg = "#101a14",
        .code_bg = "#1C3025",
        .code_fg = "#E2B76B",
        .code_block_bg = "#0C1611",
        .code_block_fg = "#CFE0D5",
        .code_kw_a = "#74D69D",
        .code_kw_b = "#D9B36C",
        .code_kw_c = "#7EC4B6",
        .code_literal = "#B7E394",
        .quote_bg = "#17271F",
        .quote_fg = "#92B39E",
        .link_fg = "#6FCF97",
        .hrule_fg = "#355946",
        .h1_color = "#74D69D",
        .h2_color = "#D9B36C",
        .h3_color = "#7EC4B6",
        .list_bullet_color = "#6FCF97",
    },
    {
        .id = "warm-paper",
        .label = "Warm Paper",
        .bg = "#f6f1e7",
        .fg = "#2b2620",
        .sel_bg = "#dfd3be",
        .table_bg = "#f6f1e7",
        .table_header_bg = "#ece4d5",
        .table_border = "#cec2ae",
        .table_fg = "#2b2620",
        .search_match_bg = "#f3dc92",
        .search_match_fg = "#2b2620",
        .search_current_bg = "#e29e38",
        .search_current_fg = "#1f1a14",
        .code_bg = "#EAE1D1",
        .code_fg = "#A63D2F",
        .code_block_bg = "#EEE7D9",
        .code_block_fg = "#362F27",
        .code_kw_a = "#9C4221",
        .code_kw_b = "#2E6659",
        .code_kw_c = "#7D5A1E",
        .code_literal = "#3A6B35",
        .quote_bg = "#EFE9DC",
        .quote_fg = "#6E6254",
        .link_fg = "#245D78",
        .hrule_fg = "#C8BBA5",
        .h1_color = "#9C4221",
        .h2_color = "#2E6659",
        .h3_color = "#7D5A1E",
        .list_bullet_color = "#9C4221",
    },
    {
        .id = "nordic-slate",
        .label = "Nordic Slate",
        .bg = "#242933",
        .fg = "#e5e9f0",
        .sel_bg = "#3b485e",
        .table_bg = "#242933",
        .table_header_bg = "#2c3340",
        .table_border = "#3e495c",
        .table_fg = "#e5e9f0",
        .search_match_bg = "#4c472b",
        .search_match_fg = "#eceff4",
        .search_current_bg = "#d08770",
        .search_current_fg = "#1e222b",
        .code_bg = "#2E3543",
        .code_fg = "#EBCB8B",
        .code_block_bg = "#1E222B",
        .code_block_fg = "#D8DEE9",
        .code_kw_a = "#88C0D0",
        .code_kw_b = "#B48EAD",
        .code_kw_c = "#EBCB8B",
        .code_literal = "#A3BE8C",
        .quote_bg = "#2A303C",
        .quote_fg = "#96A3B8",
        .link_fg = "#88C0D0",
        .hrule_fg = "#434C5E",
        .h1_color = "#88C0D0",
        .h2_color = "#B48EAD",
        .h3_color = "#A3BE8C",
        .list_bullet_color = "#88C0D0",
    },
    {
        .id = "midnight-plum",
        .label = "Midnight Plum",
        .bg = "#1c1622",
        .fg = "#eae3f0",
        .sel_bg = "#3b2c4a",
        .table_bg = "#1c1622",
        .table_header_bg = "#261e2f",
        .table_border = "#453657",
        .table_fg = "#eae3f0",
        .search_match_bg = "#4d353c",
        .search_match_fg = "#f5edf8",
        .search_current_bg = "#d98a6c",
        .search_current_fg = "#1a121f",
        .code_bg = "#2A2034",
        .code_fg = "#F0A6B8",
        .code_block_bg = "#15101A",
        .code_block_fg = "#D7CDE0",
        .code_kw_a = "#E89B82",
        .code_kw_b = "#C59CE8",
        .code_kw_c = "#E5C585",
        .code_literal = "#9AD6B0",
        .quote_bg = "#231B2B",
        .quote_fg = "#A695B5",
        .link_fg = "#E39E8C",
        .hrule_fg = "#4A3B5C",
        .h1_color = "#E89B82",
        .h2_color = "#C59CE8",
        .h3_color = "#E5C585",
        .list_bullet_color = "#E89B82",
    },
    {
        .id = "system",
        .label = "System",
        .bg = "@theme_base_color",
        .fg = "@theme_text_color",
        .sel_bg = "@theme_selected_bg_color",
        .table_bg = "@theme_base_color",
        .table_header_bg = "@theme_base_color",
        .table_border = "@theme_selected_bg_color",
        .table_fg = "@theme_text_color",
        .search_match_bg = "@theme_selected_bg_color",
        .search_match_fg = "@theme_selected_fg_color",
        .search_current_bg = "@theme_selected_bg_color",
        .search_current_fg = "@theme_selected_fg_color",
        .code_bg = "#3E4451",
        .code_fg = "#E06C75",
        .code_block_bg = "#2C313A",
        .code_block_fg = "#ABB2BF",
        .code_kw_a = "#61AFEF",
        .code_kw_b = "#C97FE0",
        .code_kw_c = "#E5C07B",
        .code_literal = "#98C379",
        .quote_bg = "#2C313A",
        .quote_fg = "#98A1B0",
        .link_fg = "#61AFEF",
        .hrule_fg = "#5C6370",
        .h1_color = "#61AFEF",
        .h2_color = "#C678DD",
        .h3_color = "#E5C07B",
        .list_bullet_color = "#61AFEF",
    },
};

const MarkydTheme *config_get_themes(gsize *out_count) {
  if (out_count) {
    *out_count = G_N_ELEMENTS(built_in_themes);
  }
  return built_in_themes;
}

const MarkydTheme *config_lookup_theme(const gchar *id) {
  if (id) {
    for (gsize i = 0; i < G_N_ELEMENTS(built_in_themes); i++) {
      if (g_strcmp0(built_in_themes[i].id, id) == 0) {
        return &built_in_themes[i];
      }
    }
  }
  return &built_in_themes[0];
}

gboolean config_is_system_theme(const gchar *id) {
  return g_strcmp0(id, "system") == 0;
}

const MarkydTheme *config_resolve_theme(const gchar *id,
                                        gboolean system_is_dark) {
  if (config_is_system_theme(id)) {
    return config_lookup_theme(system_is_dark ? "dark" : "light");
  }
  return config_lookup_theme(id);
}

void config_apply_theme_accents(MarkydConfig *cfg, const gchar *theme_id) {
  const MarkydTheme *theme;
  if (!cfg) {
    return;
  }
  theme = config_lookup_theme(theme_id ? theme_id : cfg->theme);
  g_free(cfg->h1_color);
  g_free(cfg->h2_color);
  g_free(cfg->h3_color);
  g_free(cfg->list_bullet_color);
  cfg->h1_color = g_strdup(theme->h1_color);
  cfg->h2_color = g_strdup(theme->h2_color);
  cfg->h3_color = g_strdup(theme->h3_color);
  cfg->list_bullet_color = g_strdup(theme->list_bullet_color);
}

MarkydConfig *config_new(void) {
  MarkydConfig *cfg = g_new0(MarkydConfig, 1);

  /* Default values */
  cfg->window_x = -1;
  cfg->window_y = -1;
  cfg->window_width = 600;
  cfg->window_height = 700;
  cfg->window_maximized = FALSE;

  cfg->font_family = g_strdup("Cantarell");
  cfg->font_size = 16;
  cfg->theme = g_strdup("dark");

  /* Markdown accent defaults (match previous hardcoded colors) */
  cfg->h1_color = g_strdup("#61AFEF");
  cfg->h2_color = g_strdup("#C678DD");
  cfg->h3_color = g_strdup("#E5C07B");
  cfg->list_bullet_color = g_strdup("#61AFEF");

  cfg->line_numbers = FALSE;
  cfg->word_wrap = TRUE;
  cfg->auto_reload = TRUE;
  cfg->hide_front_matter = TRUE;
  cfg->load_remote_images = FALSE;

  return cfg;
}

void config_free(MarkydConfig *cfg) {
  if (!cfg)
    return;
  g_free(cfg->font_family);
  g_free(cfg->theme);
  g_free(cfg->h1_color);
  g_free(cfg->h2_color);
  g_free(cfg->h3_color);
  g_free(cfg->list_bullet_color);
  g_free(cfg);
}

const gchar *config_get_path(void) {
  if (!config_path) {
    const gchar *config_dir = g_get_user_config_dir();
    gchar *new_app_dir = g_build_filename(config_dir, "viewmd", NULL);

    g_mkdir_with_parents(new_app_dir, 0755);
    config_path = g_build_filename(new_app_dir, "config.ini", NULL);

    g_free(new_app_dir);
  }
  return config_path;
}

gboolean config_load(MarkydConfig *cfg) {
  GKeyFile *keyfile;
  GError *error = NULL;
  const gchar *path;

  path = config_get_path();
  keyfile = g_key_file_new();

  if (!g_key_file_load_from_file(keyfile, path, G_KEY_FILE_NONE, &error)) {
    /* File doesn't exist or is invalid - use defaults */
    g_clear_error(&error);
    g_key_file_free(keyfile);
    return FALSE;
  }

  /* Window geometry */
  if (g_key_file_has_key(keyfile, "Window", "x", NULL))
    cfg->window_x = g_key_file_get_integer(keyfile, "Window", "x", NULL);
  if (g_key_file_has_key(keyfile, "Window", "y", NULL))
    cfg->window_y = g_key_file_get_integer(keyfile, "Window", "y", NULL);
  if (g_key_file_has_key(keyfile, "Window", "width", NULL))
    cfg->window_width =
        g_key_file_get_integer(keyfile, "Window", "width", NULL);
  if (g_key_file_has_key(keyfile, "Window", "height", NULL))
    cfg->window_height =
        g_key_file_get_integer(keyfile, "Window", "height", NULL);
  if (g_key_file_has_key(keyfile, "Window", "maximized", NULL))
    cfg->window_maximized =
        g_key_file_get_boolean(keyfile, "Window", "maximized", NULL);

  /* Appearance */
  if (g_key_file_has_key(keyfile, "Appearance", "font_family", NULL)) {
    g_free(cfg->font_family);
    cfg->font_family =
        g_key_file_get_string(keyfile, "Appearance", "font_family", NULL);
  }
  if (g_key_file_has_key(keyfile, "Appearance", "font_size", NULL))
    cfg->font_size =
        g_key_file_get_integer(keyfile, "Appearance", "font_size", NULL);
  if (g_key_file_has_key(keyfile, "Appearance", "theme", NULL)) {
    g_free(cfg->theme);
    cfg->theme = g_key_file_get_string(keyfile, "Appearance", "theme", NULL);
    config_apply_theme_accents(cfg, cfg->theme);
  }

  /* Markdown */
  if (g_key_file_has_key(keyfile, "Markdown", "hide_front_matter", NULL)) {
    gboolean hide_front_matter =
        g_key_file_get_boolean(keyfile, "Markdown", "hide_front_matter", &error);
    if (!error)
      cfg->hide_front_matter = hide_front_matter;
    g_clear_error(&error);
  }
  if (g_key_file_has_key(keyfile, "Markdown", "load_remote_images", NULL)) {
    gboolean load_remote_images =
        g_key_file_get_boolean(keyfile, "Markdown", "load_remote_images", &error);
    if (!error)
      cfg->load_remote_images = load_remote_images;
    g_clear_error(&error);
  }
  if (g_key_file_has_key(keyfile, "Markdown", "h1_color", NULL)) {
    g_free(cfg->h1_color);
    cfg->h1_color =
        g_key_file_get_string(keyfile, "Markdown", "h1_color", NULL);
  }
  if (g_key_file_has_key(keyfile, "Markdown", "h2_color", NULL)) {
    g_free(cfg->h2_color);
    cfg->h2_color =
        g_key_file_get_string(keyfile, "Markdown", "h2_color", NULL);
  }
  if (g_key_file_has_key(keyfile, "Markdown", "h3_color", NULL)) {
    g_free(cfg->h3_color);
    cfg->h3_color =
        g_key_file_get_string(keyfile, "Markdown", "h3_color", NULL);
  }
  if (g_key_file_has_key(keyfile, "Markdown", "list_bullet_color", NULL)) {
    g_free(cfg->list_bullet_color);
    cfg->list_bullet_color = g_key_file_get_string(
        keyfile, "Markdown", "list_bullet_color", NULL);
  }

  /* Editor */
  if (g_key_file_has_key(keyfile, "Editor", "word_wrap", NULL))
    cfg->word_wrap =
        g_key_file_get_boolean(keyfile, "Editor", "word_wrap", NULL);
  if (g_key_file_has_key(keyfile, "Editor", "auto_reload", NULL)) {
    gboolean auto_reload =
        g_key_file_get_boolean(keyfile, "Editor", "auto_reload", &error);
    if (!error)
      cfg->auto_reload = auto_reload;
    g_clear_error(&error);
  }

  g_key_file_free(keyfile);
  return TRUE;
}

gboolean config_save(MarkydConfig *cfg) {
  GKeyFile *keyfile;
  GError *error = NULL;
  const gchar *path;
  gchar *data;
  gsize length;

  keyfile = g_key_file_new();
  path = config_get_path();

  /* Window geometry */
  g_key_file_set_integer(keyfile, "Window", "x", cfg->window_x);
  g_key_file_set_integer(keyfile, "Window", "y", cfg->window_y);
  g_key_file_set_integer(keyfile, "Window", "width", cfg->window_width);
  g_key_file_set_integer(keyfile, "Window", "height", cfg->window_height);
  g_key_file_set_boolean(keyfile, "Window", "maximized", cfg->window_maximized);

  /* Appearance */
  g_key_file_set_string(keyfile, "Appearance", "font_family", cfg->font_family);
  g_key_file_set_integer(keyfile, "Appearance", "font_size", cfg->font_size);
  g_key_file_set_string(keyfile, "Appearance", "theme", cfg->theme);

  /* Markdown */
  g_key_file_set_boolean(keyfile, "Markdown", "hide_front_matter",
                         cfg->hide_front_matter);
  g_key_file_set_boolean(keyfile, "Markdown", "load_remote_images",
                         cfg->load_remote_images);
  g_key_file_set_string(keyfile, "Markdown", "h1_color", cfg->h1_color);
  g_key_file_set_string(keyfile, "Markdown", "h2_color", cfg->h2_color);
  g_key_file_set_string(keyfile, "Markdown", "h3_color", cfg->h3_color);
  g_key_file_set_string(keyfile, "Markdown", "list_bullet_color",
                        cfg->list_bullet_color);

  /* Editor */
  g_key_file_set_boolean(keyfile, "Editor", "word_wrap", cfg->word_wrap);
  g_key_file_set_boolean(keyfile, "Editor", "auto_reload", cfg->auto_reload);

  data = g_key_file_to_data(keyfile, &length, &error);
  if (error) {
    g_printerr("Failed to serialize config: %s\n", error->message);
    g_error_free(error);
    g_key_file_free(keyfile);
    return FALSE;
  }

  if (!g_file_set_contents(path, data, length, &error)) {
    g_printerr("Failed to save config: %s\n", error->message);
    g_error_free(error);
    g_free(data);
    g_key_file_free(keyfile);
    return FALSE;
  }

  g_free(data);
  g_key_file_free(keyfile);
  return TRUE;
}
