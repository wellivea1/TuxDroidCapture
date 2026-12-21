#include "tdc/device.h"
#include "ui_internal.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int g_css_errors = 0;

static void on_css_error(GtkCssProvider *provider,
                         GtkCssSection *section,
                         const GError *error,
                         gpointer user_data)
{
    (void)provider;
    (void)user_data;
    g_css_errors++;
    const GtkCssLocation *loc = gtk_css_section_get_start_location(section);
    fprintf(stderr, "CSS error line %zu col %zu: %s\n",
            loc->lines + 1u, loc->line_bytes + 1u, error->message);
}

int main(void)
{
    /* Validate data/style.css parses cleanly under GTK 4.24 with zero errors. */
    if (!gtk_init_check()) {
        /* Headless fallback: parse CSS syntax via GtkCssProvider even without display. */
        GtkCssProvider *prov = gtk_css_provider_new();
        g_signal_connect(prov, "parsing-error", G_CALLBACK(on_css_error), NULL);
        gtk_css_provider_load_from_path(prov, "data/style.css");
        g_object_unref(prov);
        assert(g_css_errors == 0);
        puts("test_ui_css_qr (headless CSS parse): PASS");
        return 0;
    }

    GtkCssProvider *prov = gtk_css_provider_new();
    g_signal_connect(prov, "parsing-error", G_CALLBACK(on_css_error), NULL);
    gtk_css_provider_load_from_path(prov, "data/style.css");
    g_object_unref(prov);
    assert(g_css_errors == 0);

    /* Validate pure-C QR generator widget + pairing secret consumer round-trip. */
    GtkWidget *qr = tdc_ui_qr_widget_new();
    assert(qr != NULL);
    char instance[TDC_QR_INSTANCE_MAX];
    TdcPairingSecret *sec = NULL;
    assert(tdc_pairing_secret_create_qr(instance, tdc_ui_qr_consume_payload, qr, &sec) == TDC_OK);
    assert(sec != NULL);
    assert(strncmp(instance, "studio-", 7) == 0);
    tdc_pairing_secret_scrub(sec);
    tdc_ui_qr_widget_clear(qr);
    g_object_ref_sink(qr);
    g_object_unref(qr);

    puts("test_ui_css_qr: PASS");
    return 0;
}
