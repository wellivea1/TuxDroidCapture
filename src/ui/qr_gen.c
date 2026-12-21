#include "ui_internal.h"

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * QR Model 2, byte mode, error correction level L.
 * Versions below 7 have no separate version-information field.
 * All version 6-L blocks have equal data and parity lengths.
 */

enum {
    QR_MAX_VERSION = 6,
    QR_MAX_SIDE = 17 + 4 * QR_MAX_VERSION,
    QR_MAX_DATA = 136,
    QR_MAX_CODEWORDS = 172,
    QR_MAX_ECC = 26,
    QR_QUIET_ZONE = 4
};

typedef struct QrVersion {
    int data;
    int blocks;
    int ecc;
} QrVersion;

static const QrVersion qr_versions[QR_MAX_VERSION + 1] = {
    { 0, 0, 0 },
    { 19, 1, 7 },
    { 34, 1, 10 },
    { 55, 1, 15 },
    { 80, 1, 20 },
    { 108, 1, 26 },
    { 136, 2, 18 }
};

typedef struct QrMatrix {
    int side;
    bool module[QR_MAX_SIDE][QR_MAX_SIDE];
} QrMatrix;

typedef struct QrScratch {
    QrMatrix base;
    QrMatrix candidate;
    bool function[QR_MAX_SIDE][QR_MAX_SIDE];
    uint8_t data[QR_MAX_DATA];
    uint8_t words[QR_MAX_CODEWORDS];
    uint8_t generator[QR_MAX_ECC];
    uint8_t parity[2][QR_MAX_ECC];
} QrScratch;

static void qr_wipe(void *memory, size_t length)
{
    volatile unsigned char *p = memory;

    while (length != 0u) {
        *p++ = 0u;
        --length;
    }
}

static uint8_t qr_multiply(uint8_t a, uint8_t b)
{
    unsigned product = 0u;
    unsigned factor = a;
    unsigned multiplier = b;

    for (int i = 0; i < 8; ++i) {
        if ((multiplier & 1u) != 0u) {
            product ^= factor;
        }

        multiplier >>= 1;
        factor <<= 1;

        if ((factor & 0x100u) != 0u) {
            factor ^= 0x11Du;
        }
    }

    return (uint8_t)product;
}

/* The leading coefficient of the monic generator is implicit. */
static void qr_generator(uint8_t *generator, int degree)
{
    uint8_t root = 1u;

    memset(generator, 0, (size_t)degree);
    generator[degree - 1] = 1u;

    for (int i = 0; i < degree; ++i) {
        for (int j = 0; j < degree; ++j) {
            generator[j] = qr_multiply(generator[j], root);

            if (j + 1 < degree) {
                generator[j] ^= generator[j + 1];
            }
        }

        root = qr_multiply(root, 2u);
    }
}

static void qr_remainder(const uint8_t *data,
                         int length,
                         const uint8_t *generator,
                         int degree,
                         uint8_t *remainder)
{
    memset(remainder, 0, (size_t)degree);

    for (int i = 0; i < length; ++i) {
        uint8_t factor = data[i] ^ remainder[0];

        memmove(remainder, remainder + 1, (size_t)(degree - 1));
        remainder[degree - 1] = 0u;

        for (int j = 0; j < degree; ++j) {
            remainder[j] ^= qr_multiply(generator[j], factor);
        }
    }
}

static void qr_append_bits(uint8_t *data,
                           int *position,
                           unsigned value,
                           int count)
{
    for (int i = count - 1; i >= 0; --i) {
        unsigned bit = (value >> (unsigned)i) & 1u;
        int index = *position;

        data[index >> 3] |= (uint8_t)(bit << (7 - (index & 7)));
        ++*position;
    }
}

static int qr_encode_words(QrScratch *work,
                           int version,
                           const uint8_t *payload,
                           size_t length)
{
    const QrVersion *spec = &qr_versions[version];
    int capacity = spec->data * 8;
    int position = 0;
    int block_data = spec->data / spec->blocks;
    int total = 0;
    bool alternate = false;

    qr_append_bits(work->data, &position, 4u, 4);
    qr_append_bits(work->data, &position, (unsigned)length, 8);

    for (size_t i = 0; i < length; ++i) {
        qr_append_bits(work->data, &position, payload[i], 8);
    }

    {
        int remaining = capacity - position;
        int terminator = remaining < 4 ? remaining : 4;

        qr_append_bits(work->data, &position, 0u, terminator);
    }

    while ((position & 7) != 0) {
        qr_append_bits(work->data, &position, 0u, 1);
    }

    while (position < capacity) {
        qr_append_bits(work->data, &position,
                       alternate ? 0x11u : 0xECu, 8);
        alternate = !alternate;
    }

    qr_generator(work->generator, spec->ecc);

    for (int block = 0; block < spec->blocks; ++block) {
        qr_remainder(work->data + block * block_data,
                     block_data,
                     work->generator,
                     spec->ecc,
                     work->parity[block]);
    }

    for (int i = 0; i < block_data; ++i) {
        for (int block = 0; block < spec->blocks; ++block) {
            work->words[total++] = work->data[block * block_data + i];
        }
    }

    for (int i = 0; i < spec->ecc; ++i) {
        for (int block = 0; block < spec->blocks; ++block) {
            work->words[total++] = work->parity[block][i];
        }
    }

    return total;
}

static void qr_function(QrScratch *work, int x, int y, bool dark)
{
    int side = work->base.side;

    if (x >= 0 && y >= 0 && x < side && y < side) {
        work->base.module[y][x] = dark;
        work->function[y][x] = true;
    }
}

static int qr_abs(int value)
{
    return value < 0 ? -value : value;
}

static void qr_finder(QrScratch *work, int center_x, int center_y)
{
    for (int dy = -4; dy <= 4; ++dy) {
        for (int dx = -4; dx <= 4; ++dx) {
            int ax = qr_abs(dx);
            int ay = qr_abs(dy);
            int distance = ax > ay ? ax : ay;

            qr_function(work, center_x + dx, center_y + dy,
                        distance != 2 && distance != 4);
        }
    }
}

static void qr_alignment(QrScratch *work, int center_x, int center_y)
{
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            int ax = qr_abs(dx);
            int ay = qr_abs(dy);
            int distance = ax > ay ? ax : ay;

            qr_function(work, center_x + dx, center_y + dy,
                        distance != 1);
        }
    }
}

static bool qr_bit(unsigned value, int index)
{
    return ((value >> (unsigned)index) & 1u) != 0u;
}

/* Level L has format selector 01. The BCH generator is 0x537. */
static unsigned qr_format_word(int mask)
{
    unsigned data = (1u << 3) | (unsigned)mask;
    unsigned remainder = data << 10;

    for (int i = 14; i >= 10; --i) {
        if (qr_bit(remainder, i)) {
            remainder ^= 0x537u << (unsigned)(i - 10);
        }
    }

    return ((data << 10) | remainder) ^ 0x5412u;
}

static void qr_format(QrMatrix *matrix, int mask)
{
    int side = matrix->side;
    unsigned bits = qr_format_word(mask);

    for (int i = 0; i <= 5; ++i) {
        matrix->module[i][8] = qr_bit(bits, i);
    }

    matrix->module[7][8] = qr_bit(bits, 6);
    matrix->module[8][8] = qr_bit(bits, 7);
    matrix->module[8][7] = qr_bit(bits, 8);

    for (int i = 9; i < 15; ++i) {
        matrix->module[8][14 - i] = qr_bit(bits, i);
    }

    for (int i = 0; i < 8; ++i) {
        matrix->module[8][side - 1 - i] = qr_bit(bits, i);
    }

    for (int i = 8; i < 15; ++i) {
        matrix->module[side - 15 + i][8] = qr_bit(bits, i);
    }

    matrix->module[side - 8][8] = true;
}

static void qr_patterns(QrScratch *work, int version)
{
    int side = 17 + 4 * version;

    work->base.side = side;

    for (int i = 0; i < side; ++i) {
        qr_function(work, 6, i, (i & 1) == 0);
        qr_function(work, i, 6, (i & 1) == 0);
    }

    qr_finder(work, 3, 3);
    qr_finder(work, side - 4, 3);
    qr_finder(work, 3, side - 4);

    if (version >= 2) {
        qr_alignment(work, side - 7, side - 7);
    }

    for (int i = 0; i < 9; ++i) {
        if (i != 6) {
            qr_function(work, 8, i, false);
            qr_function(work, i, 8, false);
        }
    }

    for (int i = 0; i < 8; ++i) {
        qr_function(work, side - 1 - i, 8, false);
    }

    for (int i = 0; i < 7; ++i) {
        qr_function(work, 8, side - 1 - i, false);
    }

    qr_function(work, 8, side - 8, true);
    qr_format(&work->base, 0);
}

static bool qr_place_words(QrScratch *work, int word_count)
{
    int side = work->base.side;
    int position = 0;
    bool upward = true;

    for (int right = side - 1; right >= 1; right -= 2) {
        if (right == 6) {
            --right;
        }

        for (int row = 0; row < side; ++row) {
            int y = upward ? side - 1 - row : row;

            for (int column = 0; column < 2; ++column) {
                int x = right - column;
                bool value = false;

                if (work->function[y][x]) {
                    continue;
                }

                if (position < word_count * 8) {
                    value = qr_bit(work->words[position >> 3],
                                   7 - (position & 7));
                }

                work->base.module[y][x] = value;
                ++position;
            }
        }

        upward = !upward;
    }

    return position >= word_count * 8
        && position - word_count * 8 < 8;
}

static bool qr_mask_bit(int mask, int x, int y)
{
    int product = x * y;

    switch (mask) {
    case 0:
        return ((x + y) % 2) == 0;
    case 1:
        return (y % 2) == 0;
    case 2:
        return (x % 3) == 0;
    case 3:
        return ((x + y) % 3) == 0;
    case 4:
        return ((y / 2 + x / 3) % 2) == 0;
    case 5:
        return product % 2 + product % 3 == 0;
    case 6:
        return ((product % 2 + product % 3) % 2) == 0;
    case 7:
        return (((x + y) % 2 + product % 3) % 2) == 0;
    default:
        return false;
    }
}

static void qr_mask(QrScratch *work, int mask)
{
    int side = work->base.side;

    work->candidate = work->base;

    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            if (!work->function[y][x] && qr_mask_bit(mask, x, y)) {
                work->candidate.module[y][x] =
                    !work->candidate.module[y][x];
            }
        }
    }

    qr_format(&work->candidate, mask);
}

/* Account for the surrounding light quiet zone when evaluating N3. */
static int qr_line_penalty(const QrMatrix *matrix, int index, bool vertical)
{
    int runs[QR_MAX_SIDE + 2] = { 0 };
    int count = 1;
    int score = 0;
    int side = matrix->side;
    bool previous = false;

    for (int i = 0; i < side; ++i) {
        bool dark = vertical
            ? matrix->module[i][index]
            : matrix->module[index][i];

        if (dark != previous) {
            ++count;
            previous = dark;
        }

        ++runs[count - 1];
    }

    for (int i = 0; i < count; ++i) {
        if (runs[i] >= 5) {
            score += 3 + runs[i] - 5;
        }
    }

    if (previous) {
        ++count;
    }

    runs[0] += side;
    runs[count - 1] += side;

    /* Even runs are light. Odd runs are dark. */
    for (int i = 1; i + 5 < count; i += 2) {
        int unit = runs[i];

        if (unit > 0
            && runs[i + 1] == unit
            && runs[i + 2] == 3 * unit
            && runs[i + 3] == unit
            && runs[i + 4] == unit) {
            if (runs[i - 1] >= 4 * unit && runs[i + 5] >= unit) {
                score += 40;
            }
            if (runs[i + 5] >= 4 * unit && runs[i - 1] >= unit) {
                score += 40;
            }
        }
    }

    qr_wipe(runs, sizeof runs);
    return score;
}

static int qr_penalty(const QrMatrix *matrix)
{
    int score = 0;
    int dark = 0;
    int side = matrix->side;
    int total = side * side;

    for (int i = 0; i < side; ++i) {
        score += qr_line_penalty(matrix, i, false);
        score += qr_line_penalty(matrix, i, true);
    }

    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            bool value = matrix->module[y][x];

            if (value) {
                ++dark;
            }

            if (x + 1 < side && y + 1 < side
                && matrix->module[y][x + 1] == value
                && matrix->module[y + 1][x] == value
                && matrix->module[y + 1][x + 1] == value) {
                score += 3;
            }
        }
    }

    score += (qr_abs(20 * dark - 10 * total) / total) * 10;
    return score;
}

static TdcError qr_generate(const uint8_t *payload,
                            size_t length,
                            QrMatrix *out)
{
    QrScratch work = { 0 };
    TdcError error = TDC_OK;
    int version = 1;
    int word_count;
    int best_penalty = INT_MAX;

    qr_wipe(out, sizeof *out);

    if (payload == NULL || length == 0u) {
        error = TDC_ERR_INVALID_ARGUMENT;
        goto done;
    }

    if (length > TDC_UI_QR_MAX_BYTES) {
        error = TDC_ERR_CAPACITY;
        goto done;
    }

    while (version <= QR_MAX_VERSION
           && length * 8u + 12u
               > (size_t)qr_versions[version].data * 8u) {
        ++version;
    }

    if (version > QR_MAX_VERSION) {
        error = TDC_ERR_CAPACITY;
        goto done;
    }

    /*
     * Use two independently protected blocks for extended payloads.
     * Ordinary Android pairing payloads select the smallest fitting QR.
     */
    if (length >= TDC_QR_PAYLOAD_MAX && version == 5) {
        version = 6;
    }

    word_count = qr_encode_words(&work, version, payload, length);
    qr_patterns(&work, version);

    if (!qr_place_words(&work, word_count)) {
        error = TDC_ERR_INTERNAL;
        goto done;
    }

    for (int mask = 0; mask < 8; ++mask) {
        int score;

        qr_mask(&work, mask);
        score = qr_penalty(&work.candidate);

        if (score < best_penalty) {
            best_penalty = score;
            *out = work.candidate;
        }
    }

done:
    qr_wipe(&work, sizeof work);

    if (error != TDC_OK) {
        qr_wipe(out, sizeof *out);
    }

    return error;
}

static void qr_matrix_destroy(gpointer user_data)
{
    QrMatrix *matrix = user_data;

    qr_wipe(matrix, sizeof *matrix);
    g_free(matrix);
}

static void qr_draw(GtkDrawingArea *area,
                    cairo_t *cr,
                    int width,
                    int height,
                    gpointer user_data)
{
    const QrMatrix *matrix = user_data;
    int available = width < height ? width : height;
    int scale;
    int origin_x;
    int origin_y;

    (void)area;

    cairo_save(cr);
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_paint(cr);

    if (matrix->side == 0) {
        cairo_restore(cr);
        return;
    }

    scale = available / (matrix->side + 2 * QR_QUIET_ZONE);
    if (scale < 1) {
        cairo_restore(cr);
        return;
    }

    origin_x = (width - matrix->side * scale) / 2;
    origin_y = (height - matrix->side * scale) / 2;

    cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);

    for (int y = 0; y < matrix->side; ++y) {
        int x = 0;

        while (x < matrix->side) {
            int start;

            if (!matrix->module[y][x]) {
                ++x;
                continue;
            }

            start = x;
            while (x < matrix->side && matrix->module[y][x]) {
                ++x;
            }

            cairo_rectangle(cr,
                            origin_x + start * scale,
                            origin_y + y * scale,
                            (x - start) * scale,
                            scale);
        }
    }

    cairo_fill(cr);
    cairo_restore(cr);
}

GtkWidget *tdc_ui_qr_widget_new(void)
{
    GtkWidget *widget = gtk_drawing_area_new();
    QrMatrix *matrix = g_new0(QrMatrix, 1);

    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(widget), 208);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(widget), 208);
    gtk_widget_set_halign(widget, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(widget, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(widget, "td-qr");

    gtk_accessible_update_property(GTK_ACCESSIBLE(widget),
                                   GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   "Wireless debugging pairing QR code",
                                   -1);

    g_object_set_data_full(G_OBJECT(widget), "td-qr-matrix",
                           matrix, qr_matrix_destroy);

    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(widget),
                                   qr_draw, matrix, NULL);

    return widget;
}

TdcError tdc_ui_qr_widget_set_payload(GtkWidget *widget,
                                       const char *payload,
                                       size_t length)
{
    QrMatrix *matrix;
    TdcError result;

    if (!GTK_IS_DRAWING_AREA(widget)) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    matrix = g_object_get_data(G_OBJECT(widget), "td-qr-matrix");
    if (matrix == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }

    result = qr_generate((const uint8_t *)payload, length, matrix);
    gtk_widget_queue_draw(widget);

    return result;
}

void tdc_ui_qr_widget_clear(GtkWidget *widget)
{
    QrMatrix *matrix;

    if (!GTK_IS_DRAWING_AREA(widget)) {
        return;
    }

    matrix = g_object_get_data(G_OBJECT(widget), "td-qr-matrix");

    if (matrix != NULL) {
        qr_wipe(matrix, sizeof *matrix);
        gtk_widget_queue_draw(widget);
    }
}

TdcError tdc_ui_qr_consume_payload(
    const char payload[TDC_QR_PAYLOAD_MAX],
    size_t length,
    void *user_data)
{
    return tdc_ui_qr_widget_set_payload(GTK_WIDGET(user_data),
                                         payload, length);
}
