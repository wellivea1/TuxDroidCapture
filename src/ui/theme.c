#include "ui_internal.h"
#include "tdc_embedded_style.h"

#include <string.h>

#define PORTAL_NAME "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define PORTAL_SETTINGS "org.freedesktop.portal.Settings"
#define PORTAL_APPEARANCE "org.freedesktop.appearance"

struct TdcUiTheme {
    grefcount refs;
    TdcUiApp *app;
    GtkCssProvider *provider;
    GdkDisplay *display;
    GtkSettings *settings;
    GDBusProxy *proxy;
    GCancellable *cancel;
    TdcColorScheme scheme;
    guint32 portal_scheme;
    guint32 portal_contrast;
    guint64 revision;
    bool have_scheme;
    bool have_contrast;
    bool dark;
    bool high_contrast;
    bool applied;
};

typedef struct ThemeRead {
    TdcUiTheme *theme;
    guint64 revision;
} ThemeRead;

#define TDC_APP_ICON_NAME "io.github.wellivea1.TuxDroidCapture"

static void add_icon_dir_if_present(GtkIconTheme *icon_theme, const char *dir)
{
    if (icon_theme == NULL || dir == NULL || dir[0] == '\0') {
        return;
    }

    if (!g_file_test(dir, G_FILE_TEST_IS_DIR)) {
        return;
    }

    char **existing = gtk_icon_theme_get_search_path(icon_theme);
    bool already = false;

    if (existing != NULL) {
        for (size_t i = 0u; existing[i] != NULL; ++i) {
            if (g_strcmp0(existing[i], dir) == 0) {
                already = true;
                break;
            }
        }
        g_strfreev(existing);
    }

    if (!already) {
        gtk_icon_theme_add_search_path(icon_theme, dir);
    }
}

static void register_app_icon_theme(GdkDisplay *display)
{
    GtkIconTheme *icon_theme;
    char *exe_path;

    if (display == NULL) {
        return;
    }

    icon_theme = gtk_icon_theme_get_for_display(display);
    if (icon_theme == NULL) {
        return;
    }

    exe_path = g_file_read_link("/proc/self/exe", NULL);
    if (exe_path != NULL) {
        char *exe_dir = g_path_get_dirname(exe_path);
        static const char *const rel_dirs[] = {
            "../../data/icons",
            "../data/icons",
            "../share/icons",
        };

        for (size_t i = 0u; i < G_N_ELEMENTS(rel_dirs); ++i) {
            char *candidate = g_build_filename(exe_dir, rel_dirs[i], NULL);
            add_icon_dir_if_present(icon_theme, candidate);
            g_free(candidate);
        }

        g_free(exe_dir);
        g_free(exe_path);
    }

    add_icon_dir_if_present(icon_theme, "data/icons");
    gtk_window_set_default_icon_name(TDC_APP_ICON_NAME);
}

static void on_css_parsing_error(GtkCssProvider *provider,
                                 GtkCssSection *section,
                                 const GError *error,
                                 gpointer user_data)
{
    char *loc;

    (void)provider;
    (void)user_data;

    loc = section != NULL ? gtk_css_section_to_string(section) : NULL;
    g_warning("TuxDroid CSS parse error%s%s: %s",
              loc != NULL ? " at " : "",
              loc != NULL ? loc : "",
              error != NULL ? error->message : "unknown");
    g_free(loc);
}

static TdcUiTheme *theme_ref(TdcUiTheme *theme)
{
    g_ref_count_inc(&theme->refs);
    return theme;
}

static void theme_unref(TdcUiTheme *theme)
{
    if (!g_ref_count_dec(&theme->refs)) {
        return;
    }

    g_clear_object(&theme->proxy);
    g_clear_object(&theme->cancel);
    g_clear_object(&theme->provider);
    g_clear_object(&theme->settings);
    g_clear_object(&theme->display);
    g_free(theme);
}

static void set_class(GtkWidget *widget, const char *name, bool enabled)
{
    if (enabled) {
        gtk_widget_add_css_class(widget, name);
    } else {
        gtk_widget_remove_css_class(widget, name);
    }
}

static void style_root(TdcUiTheme *theme, GtkWidget *root)
{
    if (root == NULL) {
        return;
    }

    gtk_widget_add_css_class(root, "tuxdroid");
    set_class(root, "td-theme-dark", theme->dark);
    set_class(root, "td-theme-light", !theme->dark);
    set_class(root, "td-high-contrast", theme->high_contrast);
}

static void style_window_pair(TdcUiTheme *theme, GtkWindow *window)
{
    GtkWidget *child;

    if (window == NULL) {
        return;
    }

    style_root(theme, GTK_WIDGET(window));
    child = gtk_window_get_child(window);
    if (child != NULL) {
        gtk_widget_add_css_class(child, "td-root");
        style_root(theme, child);
    }
}

/* Read optional GtkSettings properties through GObject introspection.
 * This also works when a desktop supplies an enum instead of a string.
 */
static char *setting_name(GtkSettings *settings, const char *property)
{
    GParamSpec *spec;
    GValue value = G_VALUE_INIT;
    char *result = NULL;

    spec = g_object_class_find_property(G_OBJECT_GET_CLASS(settings), property);
    if (spec == NULL || (spec->flags & G_PARAM_READABLE) == 0) {
        return NULL;
    }

    g_value_init(&value, G_PARAM_SPEC_VALUE_TYPE(spec));
    g_object_get_property(G_OBJECT(settings), property, &value);

    if (G_VALUE_HOLDS_STRING(&value)) {
        const char *s = g_value_get_string(&value);
        if (s != NULL) {
            result = g_ascii_strdown(s, -1);
        }
    } else if (G_VALUE_HOLDS_ENUM(&value)) {
        GEnumClass *klass = g_type_class_ref(G_VALUE_TYPE(&value));
        const GEnumValue *entry =
            g_enum_get_value(klass, g_value_get_enum(&value));

        if (entry != NULL) {
            result = g_ascii_strdown(entry->value_nick, -1);
        }
        g_type_class_unref(klass);
    } else if (G_VALUE_HOLDS_BOOLEAN(&value)) {
        result = g_strdup(g_value_get_boolean(&value) ? "true" : "false");
    }

    g_value_unset(&value);
    return result;
}

static bool has_word(const char *text, const char *word)
{
    return text != NULL && strstr(text, word) != NULL;
}

static void resolve_theme(TdcUiTheme *theme)
{
    char *name;
    char *prefer_dark;
    char *scheme;
    char *contrast;
    bool desktop_dark;
    bool high_contrast;
    bool dark;

    if (theme->app == NULL) {
        return;
    }

    name = setting_name(theme->settings, "gtk-theme-name");
    prefer_dark = setting_name(theme->settings,
                               "gtk-application-prefer-dark-theme");
    scheme = setting_name(theme->settings, "gtk-interface-color-scheme");
    contrast = setting_name(theme->settings, "gtk-interface-contrast");

    desktop_dark = has_word(name, "dark")
        || has_word(name, "inverse")
        || g_strcmp0(prefer_dark, "true") == 0;

    if (has_word(scheme, "dark")) {
        desktop_dark = true;
    } else if (has_word(scheme, "light")) {
        desktop_dark = false;
    }

    if (theme->have_scheme && theme->portal_scheme == 1u) {
        desktop_dark = true;
    } else if (theme->have_scheme && theme->portal_scheme == 2u) {
        desktop_dark = false;
    }

    high_contrast =
        (theme->have_contrast && theme->portal_contrast == 1u)
        || has_word(name, "highcontrast")
        || has_word(name, "high-contrast")
        || has_word(contrast, "high")
        || has_word(contrast, "more")
        || g_strcmp0(contrast, "true") == 0;

    dark = desktop_dark;
    if (!high_contrast) {
        if (theme->scheme == TDC_COLOR_DARK) {
            dark = true;
        } else if (theme->scheme == TDC_COLOR_LIGHT) {
            dark = false;
        }
    }

    g_free(name);
    g_free(prefer_dark);
    g_free(scheme);
    g_free(contrast);

    if (theme->applied && theme->dark == dark
        && theme->high_contrast == high_contrast) {
        return;
    }

    theme->dark = dark;
    theme->high_contrast = high_contrast;
    theme->applied = true;

    if (theme->app->window != NULL) {
        style_window_pair(theme, GTK_WINDOW(theme->app->window));
    } else {
        style_root(theme, theme->app->root);
    }

    if (theme->app->receiver_dialog != NULL) {
        style_window_pair(theme, theme->app->receiver_dialog);
    }
}

static void on_settings_changed(GObject *object,
                                GParamSpec *spec,
                                gpointer user_data)
{
    TdcUiTheme *theme = user_data;
    const char *name = g_param_spec_get_name(spec);

    (void)object;

    if (g_str_equal(name, "gtk-theme-name")
        || g_str_equal(name, "gtk-application-prefer-dark-theme")
        || g_str_equal(name, "gtk-interface-color-scheme")
        || g_str_equal(name, "gtk-interface-contrast")) {
        resolve_theme(theme);
    }
}

static bool read_uint32(GVariant *value, guint32 *out)
{
    GVariant *current;

    if (value == NULL) {
        return false;
    }

    current = g_variant_ref(value);
    while (g_variant_is_of_type(current, G_VARIANT_TYPE_VARIANT)) {
        GVariant *nested = g_variant_get_variant(current);
        g_variant_unref(current);
        current = nested;
    }

    if (!g_variant_is_of_type(current, G_VARIANT_TYPE_UINT32)) {
        g_variant_unref(current);
        return false;
    }

    *out = g_variant_get_uint32(current);
    g_variant_unref(current);
    return true;
}

static bool apply_portal_value(TdcUiTheme *theme,
                               const char *key,
                               GVariant *value)
{
    guint32 number;

    if (!read_uint32(value, &number)) {
        return false;
    }

    if (g_str_equal(key, "color-scheme") && number <= 2u) {
        theme->portal_scheme = number;
        theme->have_scheme = true;
        return true;
    }

    if (g_str_equal(key, "contrast") && number <= 1u) {
        theme->portal_contrast = number;
        theme->have_contrast = true;
        return true;
    }

    return false;
}

static void on_portal_read(GObject *source,
                           GAsyncResult *result,
                           gpointer user_data)
{
    ThemeRead *read = user_data;
    TdcUiTheme *theme = read->theme;
    GError *error = NULL;
    GVariant *reply;

    reply = g_dbus_proxy_call_finish(G_DBUS_PROXY(source), result, &error);

    if (theme->app != NULL && read->revision == theme->revision
        && reply != NULL
        && g_variant_is_of_type(reply, G_VARIANT_TYPE("(a{sa{sv}})"))) {
        GVariant *namespaces = g_variant_get_child_value(reply, 0);
        GVariant *appearance = g_variant_lookup_value(
            namespaces, PORTAL_APPEARANCE, G_VARIANT_TYPE("a{sv}"));

        if (appearance != NULL) {
            GVariant *value;

            value = g_variant_lookup_value(appearance, "color-scheme", NULL);
            if (value != NULL) {
                (void)apply_portal_value(theme, "color-scheme", value);
                g_variant_unref(value);
            }

            value = g_variant_lookup_value(appearance, "contrast", NULL);
            if (value != NULL) {
                (void)apply_portal_value(theme, "contrast", value);
                g_variant_unref(value);
            }

            g_variant_unref(appearance);
        }

        g_variant_unref(namespaces);
        resolve_theme(theme);
    }

    g_clear_pointer(&reply, g_variant_unref);
    g_clear_error(&error);
    theme_unref(theme);
    g_free(read);
}

static void request_portal_settings(TdcUiTheme *theme)
{
    const char *namespaces[] = { PORTAL_APPEARANCE, NULL };
    ThemeRead *read;

    if (theme->app == NULL || theme->proxy == NULL) {
        return;
    }

    read = g_new0(ThemeRead, 1);
    read->theme = theme_ref(theme);
    read->revision = ++theme->revision;

    g_dbus_proxy_call(theme->proxy,
                      "ReadAll",
                      g_variant_new("(^as)", namespaces),
                      G_DBUS_CALL_FLAGS_NONE,
                      3000,
                      theme->cancel,
                      on_portal_read,
                      read);
}

static void on_portal_signal(GDBusProxy *proxy,
                             const char *sender_name,
                             const char *signal_name,
                             GVariant *parameters,
                             gpointer user_data)
{
    TdcUiTheme *theme = user_data;
    const char *namespace_name;
    const char *key;
    GVariant *value;

    (void)proxy;
    (void)sender_name;

    if (theme->app == NULL
        || !g_str_equal(signal_name, "SettingChanged")
        || !g_variant_is_of_type(parameters, G_VARIANT_TYPE("(ssv)"))) {
        return;
    }

    g_variant_get(parameters, "(&s&sv)", &namespace_name, &key, &value);

    if (g_str_equal(namespace_name, PORTAL_APPEARANCE)
        && apply_portal_value(theme, key, value)) {
        ++theme->revision;
        resolve_theme(theme);

        /* Refresh the companion setting if the first ReadAll raced us. */
        if (!theme->have_scheme || !theme->have_contrast) {
            request_portal_settings(theme);
        }
    }

    g_variant_unref(value);
}

static void on_portal_owner(GObject *object,
                            GParamSpec *spec,
                            gpointer user_data)
{
    TdcUiTheme *theme = user_data;
    char *owner;

    (void)object;
    (void)spec;

    if (theme->app == NULL) {
        return;
    }

    ++theme->revision;
    theme->have_scheme = false;
    theme->have_contrast = false;

    owner = g_dbus_proxy_get_name_owner(theme->proxy);
    if (owner != NULL) {
        request_portal_settings(theme);
    } else {
        resolve_theme(theme);
    }
    g_free(owner);
}

static void on_proxy_ready(GObject *source,
                           GAsyncResult *result,
                           gpointer user_data)
{
    TdcUiTheme *theme = user_data;
    GError *error = NULL;
    GDBusProxy *proxy;

    (void)source;

    proxy = g_dbus_proxy_new_for_bus_finish(result, &error);

    if (proxy != NULL && theme->app != NULL) {
        theme->proxy = proxy;

        g_signal_connect(proxy, "g-signal",
                         G_CALLBACK(on_portal_signal), theme);
        g_signal_connect(proxy, "notify::g-name-owner",
                         G_CALLBACK(on_portal_owner), theme);

        request_portal_settings(theme);
    } else {
        g_clear_object(&proxy);
    }

    g_clear_error(&error);
    theme_unref(theme);
}

void tdc_ui_theme_init(TdcUiApp *app, const char *css_path)
{
    TdcUiTheme *theme;
    char *contents = NULL;
    gsize length = 0;

    g_return_if_fail(app != NULL);
    g_return_if_fail(app->root != NULL);
    g_return_if_fail(app->theme == NULL);

    theme = g_new0(TdcUiTheme, 1);
    g_ref_count_init(&theme->refs);
    theme->app = app;
    theme->scheme = TDC_COLOR_SYSTEM;
    theme->cancel = g_cancellable_new();
    theme->display = g_object_ref(gtk_widget_get_display(app->root));
    theme->settings =
        g_object_ref(gtk_settings_get_for_display(theme->display));
    theme->provider = gtk_css_provider_new();

    app->theme = theme;

    register_app_icon_theme(theme->display);

    g_signal_connect(theme->provider, "parsing-error",
                     G_CALLBACK(on_css_parsing_error), NULL);

    if (css_path != NULL && css_path[0] != '\0'
        && g_file_get_contents(css_path, &contents, &length, NULL)
        && length > 0 && g_utf8_validate(contents, (gssize)length, NULL)) {
        gtk_css_provider_load_from_string(theme->provider, contents);
    } else {
        gtk_css_provider_load_from_string(theme->provider,
                                          tdc_embedded_style_css());
    }

    g_free(contents);

    gtk_style_context_add_provider_for_display(
        theme->display,
        GTK_STYLE_PROVIDER(theme->provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    g_signal_connect(theme->settings, "notify",
                     G_CALLBACK(on_settings_changed), theme);

    resolve_theme(theme);

    g_dbus_proxy_new_for_bus(
        G_BUS_TYPE_SESSION,
        G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES,
        NULL,
        PORTAL_NAME,
        PORTAL_PATH,
        PORTAL_SETTINGS,
        theme->cancel,
        on_proxy_ready,
        theme_ref(theme));
}

void tdc_ui_theme_set_scheme(TdcUiApp *app, TdcColorScheme scheme)
{
    TdcUiTheme *theme;

    if (app == NULL || app->theme == NULL) {
        return;
    }

    theme = app->theme;

    if (scheme != TDC_COLOR_LIGHT && scheme != TDC_COLOR_DARK) {
        scheme = TDC_COLOR_SYSTEM;
    }

    if (theme->scheme != scheme || !theme->applied) {
        theme->scheme = scheme;
        resolve_theme(theme);
    }
}

void tdc_ui_theme_style_window(TdcUiApp *app, GtkWindow *window)
{
    g_return_if_fail(app != NULL);
    g_return_if_fail(GTK_IS_WINDOW(window));

    if (app->theme != NULL) {
        style_window_pair(app->theme, window);
    }
}

void tdc_ui_theme_destroy(TdcUiApp *app)
{
    TdcUiTheme *theme;

    if (app == NULL || app->theme == NULL) {
        return;
    }

    theme = app->theme;
    app->theme = NULL;
    theme->app = NULL;

    g_cancellable_cancel(theme->cancel);
    g_signal_handlers_disconnect_by_data(theme->settings, theme);

    if (theme->proxy != NULL) {
        g_signal_handlers_disconnect_by_data(theme->proxy, theme);
    }

    gtk_style_context_remove_provider_for_display(
        theme->display, GTK_STYLE_PROVIDER(theme->provider));

    theme_unref(theme);
}
