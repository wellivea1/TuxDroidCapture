#include "tdc/device.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct AdbSpan {
    const char *data;
    size_t length;
} AdbSpan;

static bool adb_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool adb_digit(unsigned char c)
{
    return c >= '0' && c <= '9';
}

static unsigned char adb_lower(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (unsigned char)(c + ('a' - 'A'));
    }
    return c;
}

static bool adb_utf8(const char *data, size_t length)
{
    size_t i = 0;

    while (i < length) {
        unsigned char c = (unsigned char)data[i++];
        uint32_t value;
        uint32_t minimum;
        size_t remaining;

        if (c < 0x80u) {
            continue;
        }
        if (c >= 0xc2u && c <= 0xdfu) {
            value = c & 0x1fu;
            minimum = 0x80u;
            remaining = 1;
        } else if (c >= 0xe0u && c <= 0xefu) {
            value = c & 0x0fu;
            minimum = 0x800u;
            remaining = 2;
        } else if (c >= 0xf0u && c <= 0xf4u) {
            value = c & 0x07u;
            minimum = 0x10000u;
            remaining = 3;
        } else {
            return false;
        }

        if (remaining > length - i) {
            return false;
        }
        while (remaining != 0) {
            c = (unsigned char)data[i++];
            if ((c & 0xc0u) != 0x80u) {
                return false;
            }
            value = (value << 6) | (c & 0x3fu);
            --remaining;
        }
        if (value < minimum || value > 0x10ffffu
            || (value >= 0xd800u && value <= 0xdfffu)) {
            return false;
        }
    }
    return true;
}

static TdcError adb_input(const char *text, size_t length)
{
    if (text == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    if (length > TDC_ADB_TEXT_MAX) {
        return TDC_ERR_CAPACITY;
    }
    if (memchr(text, '\0', length) != NULL) {
        return TDC_ERR_MALFORMED;
    }
    if (!adb_utf8(text, length)) {
        return TDC_ERR_INVALID_UTF8;
    }
    return TDC_OK;
}

static AdbSpan adb_trim(AdbSpan s)
{
    while (s.length != 0 && adb_space((unsigned char)s.data[0])) {
        ++s.data;
        --s.length;
    }
    while (s.length != 0
           && adb_space((unsigned char)s.data[s.length - 1])) {
        --s.length;
    }
    return s;
}

static bool adb_next_line(AdbSpan *input, AdbSpan *line)
{
    size_t n = 0;

    if (input->length == 0) {
        return false;
    }
    while (n < input->length && input->data[n] != '\n'
           && input->data[n] != '\r') {
        ++n;
    }
    line->data = input->data;
    line->length = n;
    while (n < input->length
           && (input->data[n] == '\n' || input->data[n] == '\r')) {
        ++n;
    }
    input->data += n;
    input->length -= n;
    *line = adb_trim(*line);
    return true;
}

static AdbSpan adb_word(AdbSpan *line)
{
    AdbSpan result;
    size_t n = 0;

    *line = adb_trim(*line);
    while (n < line->length
           && !adb_space((unsigned char)line->data[n])) {
        ++n;
    }
    result.data = line->data;
    result.length = n;
    line->data += n;
    line->length -= n;
    return result;
}

static bool adb_equal(AdbSpan s, const char *literal)
{
    size_t n = strlen(literal);

    return s.length == n && memcmp(s.data, literal, n) == 0;
}

static bool adb_prefix(AdbSpan s, const char *literal)
{
    size_t n = strlen(literal);

    return n <= s.length && memcmp(s.data, literal, n) == 0;
}

static bool adb_suffix(AdbSpan s, const char *literal)
{
    size_t n = strlen(literal);

    return n <= s.length
        && memcmp(s.data + s.length - n, literal, n) == 0;
}

static bool adb_take_prefix(AdbSpan *s, const char *literal)
{
    size_t n = strlen(literal);

    if (!adb_prefix(*s, literal)) {
        return false;
    }
    s->data += n;
    s->length -= n;
    return true;
}

static bool adb_contains_folded(AdbSpan s, const char *literal)
{
    size_t n = strlen(literal);
    size_t i;

    if (n > s.length) {
        return false;
    }
    for (i = 0; i <= s.length - n; ++i) {
        size_t j = 0;

        while (j < n
               && adb_lower((unsigned char)s.data[i + j])
                    == adb_lower((unsigned char)literal[j])) {
            ++j;
        }
        if (j == n) {
            return true;
        }
    }
    return false;
}

static TdcError adb_identifier(AdbSpan s, char *dest, size_t capacity)
{
    size_t i;

    if (s.length == 0) {
        return TDC_ERR_MALFORMED;
    }
    if (s.length >= capacity) {
        return TDC_ERR_CAPACITY;
    }
    for (i = 0; i < s.length; ++i) {
        unsigned char c = (unsigned char)s.data[i];

        if (c <= 0x20u || c == 0x7fu) {
            return TDC_ERR_MALFORMED;
        }
    }
    memcpy(dest, s.data, s.length);
    dest[s.length] = '\0';
    return TDC_OK;
}

static TdcError adb_decimal(AdbSpan s, uint64_t maximum, uint64_t *out)
{
    uint64_t value = 0;
    size_t i;

    if (s.length == 0) {
        return TDC_ERR_MALFORMED;
    }
    for (i = 0; i < s.length; ++i) {
        unsigned char c = (unsigned char)s.data[i];
        uint64_t digit;

        if (!adb_digit(c)) {
            return TDC_ERR_MALFORMED;
        }
        digit = (uint64_t)(c - '0');
        if (digit > maximum || value > (maximum - digit) / 10u) {
            return TDC_ERR_OUT_OF_RANGE;
        }
        value = value * 10u + digit;
    }
    *out = value;
    return TDC_OK;
}

static TdcError adb_version_number(AdbSpan token,
                                   bool protocol,
                                   uint32_t *out)
{
    uint32_t components[3] = { 0, 0, 0 };
    size_t count = 0;
    size_t i = 0;

    while (i < token.length && count < 3) {
        size_t start = i;
        uint64_t value = 0;
        TdcError error;
        AdbSpan part;

        while (i < token.length
               && adb_digit((unsigned char)token.data[i])) {
            ++i;
        }
        part.data = token.data + start;
        part.length = i - start;
        error = adb_decimal(part, UINT32_MAX, &value);
        if (error != TDC_OK) {
            return error;
        }
        components[count++] = (uint32_t)value;
        if (i == token.length || token.data[i] != '.') {
            break;
        }
        ++i;
        if (i == token.length || count == 3) {
            return TDC_ERR_MALFORMED;
        }
    }

    if (count == 0 || (i < token.length && token.data[i] != '-'
                       && token.data[i] != '+')) {
        return TDC_ERR_MALFORMED;
    }
    if (i < token.length && i + 1 == token.length) {
        return TDC_ERR_MALFORMED;
    }
    if (protocol && count != 3) {
        return TDC_ERR_MALFORMED;
    }
    *out = protocol ? components[2] : components[0];
    return *out == 0 ? TDC_ERR_OUT_OF_RANGE : TDC_OK;
}

TdcError tdc_adb_parse_version(const char text[],
                               size_t length,
                               uint32_t *out_version)
{
    AdbSpan input = { text, length };
    AdbSpan line;
    uint32_t fallback = 0;
    TdcError error;

    if (out_version == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    *out_version = 0;
    error = adb_input(text, length);
    if (error != TDC_OK) {
        return error;
    }

    while (adb_next_line(&input, &line)) {
        bool protocol = adb_take_prefix(
            &line, "Android Debug Bridge version ");
        uint32_t value = 0;
        AdbSpan token;

        if (!protocol && !adb_take_prefix(&line, "Version ")) {
            continue;
        }
        token = adb_word(&line);
        error = adb_version_number(token, protocol, &value);
        if (error != TDC_OK) {
            if (protocol) {
                return error;
            }
            continue;
        }
        if (protocol) {
            /* The bridge protocol is the final component of 1.0.N.
             * The platform-tools release has a separate version space.
             */
            *out_version = value;
            return TDC_OK;
        }
        fallback = value;
    }
    if (fallback != 0) {
        *out_version = fallback;
        return TDC_OK;
    }
    return TDC_ERR_MALFORMED;
}

static bool adb_ipv4(AdbSpan address, unsigned char octets[4])
{
    size_t position = 0;
    size_t i;

    for (i = 0; i < 4; ++i) {
        size_t start = position;
        unsigned int value = 0;

        while (position < address.length
               && adb_digit((unsigned char)address.data[position])) {
            if (position - start >= 3) {
                return false;
            }
            value = value * 10u
                + (unsigned int)(address.data[position] - '0');
            ++position;
        }
        if (position == start || value > 255u
            || (position - start > 1 && address.data[start] == '0')) {
            return false;
        }
        octets[i] = (unsigned char)value;
        if (i != 3) {
            if (position == address.length
                || address.data[position] != '.') {
                return false;
            }
            ++position;
        }
    }
    return position == address.length;
}

static int adb_hex(unsigned char c)
{
    if (adb_digit(c)) {
        return (int)(c - '0');
    }
    c = adb_lower(c);
    if (c >= 'a' && c <= 'f') {
        return (int)(c - 'a') + 10;
    }
    return -1;
}

static bool adb_ipv6_words(AdbSpan address, uint16_t words[8])
{
    size_t position = 0;
    size_t count = 0;
    size_t gap = SIZE_MAX;

    if (address.length == 0) {
        return false;
    }
    if (address.data[0] == ':') {
        if (address.length < 2 || address.data[1] != ':') {
            return false;
        }
        gap = 0;
        position = 2;
    }

    while (position < address.length) {
        size_t start = position;
        size_t i;
        unsigned int value = 0;
        AdbSpan part;

        if (count >= 8) {
            return false;
        }
        while (position < address.length && address.data[position] != ':') {
            ++position;
        }
        part.data = address.data + start;
        part.length = position - start;
        if (part.length == 0) {
            return false;
        }
        if (memchr(part.data, '.', part.length) != NULL) {
            unsigned char octets[4];

            if (position != address.length || count > 6
                || !adb_ipv4(part, octets)) {
                return false;
            }
            words[count++] = (uint16_t)(((unsigned int)octets[0] << 8)
                                        | octets[1]);
            words[count++] = (uint16_t)(((unsigned int)octets[2] << 8)
                                        | octets[3]);
            break;
        }
        if (part.length > 4) {
            return false;
        }
        for (i = 0; i < part.length; ++i) {
            int digit = adb_hex((unsigned char)part.data[i]);

            if (digit < 0) {
                return false;
            }
            value = value * 16u + (unsigned int)digit;
        }
        words[count++] = (uint16_t)value;
        if (position == address.length) {
            break;
        }
        ++position;
        if (position == address.length) {
            return false;
        }
        if (address.data[position] == ':') {
            if (gap != SIZE_MAX) {
                return false;
            }
            gap = count;
            ++position;
        }
    }

    if (gap == SIZE_MAX) {
        return count == 8;
    }
    if (count >= 8) {
        return false;
    }
    memmove(words + gap + (8 - count), words + gap,
            (count - gap) * sizeof(words[0]));
    memset(words + gap, 0, (8 - count) * sizeof(words[0]));
    return true;
}

static void adb_format_ipv6(const uint16_t words[8],
                            char host[TDC_HOST_MAX])
{
    static const char digits[] = "0123456789abcdef";
    size_t longest = 0;
    size_t best = SIZE_MAX;
    size_t length = 0;
    size_t i = 0;

    while (i < 8) {
        size_t start;

        if (words[i] != 0) {
            ++i;
            continue;
        }
        start = i;
        while (i < 8 && words[i] == 0) {
            ++i;
        }
        if (i - start > longest && i - start >= 2) {
            longest = i - start;
            best = start;
        }
    }

    i = 0;
    while (i < 8) {
        unsigned int shift = 12;

        if (i == best) {
            host[length++] = ':';
            host[length++] = ':';
            i += longest;
            continue;
        }
        if (length != 0 && host[length - 1] != ':') {
            host[length++] = ':';
        }
        while (shift != 0 && ((unsigned int)words[i] >> shift) == 0) {
            shift -= 4;
        }
        for (;;) {
            unsigned int digit = ((unsigned int)words[i] >> shift) & 15u;

            host[length++] = digits[digit];
            if (shift == 0) {
                break;
            }
            shift -= 4;
        }
        ++i;
    }
    host[length] = '\0';
}

static bool adb_hostname(AdbSpan host)
{
    size_t i;
    size_t label_length = 0;

    if (host.length == 0 || host.length > 253) {
        return false;
    }
    for (i = 0; i < host.length; ++i) {
        unsigned char c = adb_lower((unsigned char)host.data[i]);

        if (c == '.') {
            if (label_length == 0 || host.data[i - 1] == '-') {
                return false;
            }
            label_length = 0;
            continue;
        }
        if (!adb_digit(c) && !(c >= 'a' && c <= 'z') && c != '-') {
            return false;
        }
        if (label_length == 0 && c == '-') {
            return false;
        }
        ++label_length;
        if (label_length > 63) {
            return false;
        }
    }
    return label_length != 0 && host.data[host.length - 1] != '-';
}

static TdcError adb_endpoint_span(AdbSpan input, TdcEndpoint *out)
{
    TdcEndpoint endpoint;
    AdbSpan host;
    AdbSpan port;
    uint64_t value = 0;
    size_t i;
    TdcError error;

    memset(&endpoint, 0, sizeof(endpoint));
    if (input.length == 0) {
        return TDC_ERR_MALFORMED;
    }
    for (i = 0; i < input.length; ++i) {
        unsigned char c = (unsigned char)input.data[i];

        if (c <= 0x20u || c == 0x7fu) {
            return TDC_ERR_MALFORMED;
        }
    }

    if (input.data[0] == '[') {
        const char *close = memchr(input.data, ']', input.length);
        const char *zone;
        size_t close_index;
        uint16_t words[8] = { 0 };

        if (close == NULL) {
            return TDC_ERR_MALFORMED;
        }
        close_index = (size_t)(close - input.data);
        if (close_index <= 1 || close_index + 1 >= input.length
            || input.data[close_index + 1] != ':') {
            return TDC_ERR_MALFORMED;
        }
        host.data = input.data + 1;
        host.length = close_index - 1;
        port.data = input.data + close_index + 2;
        port.length = input.length - close_index - 2;

        zone = memchr(host.data, '%', host.length);
        if (zone != NULL) {
            size_t zone_index = (size_t)(zone - host.data);
            AdbSpan scope = { zone + 1, host.length - zone_index - 1 };

            /* Interface names require a platform lookup. The pure parser
             * accepts numeric interface indices and never drops a zone.
             */
            error = adb_decimal(scope, UINT32_MAX, &value);
            if (error != TDC_OK) {
                return error;
            }
            if (value == 0) {
                return TDC_ERR_OUT_OF_RANGE;
            }
            endpoint.scope_id = (uint32_t)value;
            endpoint.ifindex = (uint32_t)value;
            host.length = zone_index;
        }
        if (!adb_ipv6_words(host, words)) {
            return TDC_ERR_MALFORMED;
        }
        endpoint.family = TDC_ADDRESS_IPV6;
        adb_format_ipv6(words, endpoint.host);
    } else {
        const char *colon = memchr(input.data, ':', input.length);
        bool numeric = true;
        bool dotted = false;
        unsigned char octets[4];

        if (colon == NULL || colon == input.data) {
            return TDC_ERR_MALFORMED;
        }
        host.data = input.data;
        host.length = (size_t)(colon - input.data);
        port.data = colon + 1;
        port.length = input.length - host.length - 1;
        if (host.length >= sizeof(endpoint.host)) {
            return TDC_ERR_CAPACITY;
        }
        for (i = 0; i < host.length; ++i) {
            unsigned char c = (unsigned char)host.data[i];

            if (c == '.') {
                dotted = true;
            } else if (!adb_digit(c)) {
                numeric = false;
            }
        }
        if (numeric && dotted) {
            if (!adb_ipv4(host, octets)) {
                return TDC_ERR_MALFORMED;
            }
            endpoint.family = TDC_ADDRESS_IPV4;
        } else {
            if (host.length != 0 && host.data[host.length - 1] == '.') {
                --host.length;
            }
            if (!adb_hostname(host)) {
                return TDC_ERR_MALFORMED;
            }
            endpoint.family = TDC_ADDRESS_HOSTNAME;
        }
        for (i = 0; i < host.length; ++i) {
            endpoint.host[i] = (char)adb_lower((unsigned char)host.data[i]);
        }
        endpoint.host[host.length] = '\0';
    }

    error = adb_decimal(port, UINT16_MAX, &value);
    if (error != TDC_OK) {
        return error;
    }
    if (value == 0) {
        return TDC_ERR_OUT_OF_RANGE;
    }
    endpoint.port = (uint16_t)value;
    *out = endpoint;
    return TDC_OK;
}

TdcError tdc_adb_parse_endpoint(const char text[],
                                size_t length,
                                TdcEndpoint *out_endpoint)
{
    AdbSpan input = { text, length };
    TdcError error;

    if (out_endpoint == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    memset(out_endpoint, 0, sizeof(*out_endpoint));
    error = adb_input(text, length);
    if (error != TDC_OK) {
        return error;
    }
    return adb_endpoint_span(input, out_endpoint);
}

static bool adb_service_serial(AdbSpan serial, AdbSpan *instance)
{
    static const char *const suffixes[] = {
        "._adb-tls-connect._tcp",
        "._adb._tcp"
    };
    size_t i;

    if (adb_suffix(serial, ".")) {
        --serial.length;
    }
    if (adb_suffix(serial, ".local")) {
        serial.length -= sizeof(".local") - 1;
    }
    for (i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i) {
        if (adb_suffix(serial, suffixes[i])) {
            serial.length -= strlen(suffixes[i]);
            *instance = serial;
            return true;
        }
    }
    return false;
}

static bool adb_placeholder_serial(AdbSpan serial)
{
    size_t i;

    for (i = 0; i < serial.length; ++i) {
        if (serial.data[i] != '?') {
            return false;
        }
    }
    return true;
}

static TdcError adb_transport(AdbSpan serial, TdcDevice *device)
{
    AdbSpan instance = { NULL, 0 };
    TdcError error = adb_identifier(serial, device->transport.serial,
                                    sizeof(device->transport.serial));

    if (error != TDC_OK) {
        return error;
    }

    /* The inventory reducer owns keys and incarnations. Neither an ADB
     * transport number nor a network address is an application key.
     */
    device->transport.transport_key = TDC_TRANSPORT_KEY_NONE;
    device->transport.transport_incarnation = TDC_GENERATION_NONE;

    if (adb_service_serial(serial, &instance)) {
        device->transport.kind = TDC_TRANSPORT_WIFI;
        if (instance.length == 0
            || instance.length >= TDC_MDNS_INSTANCE_MAX) {
            return instance.length == 0 ? TDC_ERR_MALFORMED
                                        : TDC_ERR_CAPACITY;
        }
        error = adb_identifier(instance, device->adb_guid,
                               sizeof(device->adb_guid));
        if (error != TDC_OK) {
            return error;
        }
        /* An advertised GUID is a correlation hint until verified. */
        return adb_identifier(instance, device->identity.value,
                              sizeof(device->identity.value));
    }

    if (memchr(serial.data, ':', serial.length) != NULL
        || serial.data[0] == '[') {
        error = adb_endpoint_span(serial, &device->endpoint);
        if (error != TDC_OK) {
            return error;
        }
        device->transport.kind = TDC_TRANSPORT_WIFI;
        device->has_endpoint = true;
        return TDC_OK;
    }

    if (adb_prefix(serial, "emulator-")) {
        AdbSpan number = serial;
        uint64_t port = 0;

        (void)adb_take_prefix(&number, "emulator-");
        error = adb_decimal(number, UINT16_MAX, &port);
        if (error != TDC_OK || port == 0) {
            return error != TDC_OK ? error : TDC_ERR_OUT_OF_RANGE;
        }
        device->transport.kind = TDC_TRANSPORT_EMULATOR;
    } else {
        device->transport.kind = TDC_TRANSPORT_USB;
    }

    if (!adb_placeholder_serial(serial)) {
        error = adb_identifier(serial, device->identity.value,
                               sizeof(device->identity.value));
        if (error != TDC_OK) {
            return error;
        }
        device->identity_verified =
            device->transport.kind == TDC_TRANSPORT_USB
            && device->state == TDC_DEV_AUTHORIZED;
    }
    return TDC_OK;
}

static TdcDeviceState adb_device_state(AdbSpan state)
{
    if (adb_equal(state, "device")) {
        return TDC_DEV_AUTHORIZED;
    }
    if (adb_equal(state, "unauthorized")
        || adb_equal(state, "authorizing")) {
        return TDC_DEV_UNAUTHORIZED;
    }
    if (adb_equal(state, "offline")) {
        return TDC_DEV_OFFLINE;
    }
    if (adb_equal(state, "bootloader") || adb_equal(state, "fastboot")) {
        return TDC_DEV_BOOTLOADER;
    }
    if (adb_equal(state, "recovery")) {
        return TDC_DEV_RECOVERY;
    }
    if (adb_equal(state, "sideload")) {
        return TDC_DEV_SIDELOAD;
    }
    if (adb_equal(state, "no-permissions")) {
        return TDC_DEV_NO_PERMISSIONS;
    }
    return TDC_DEV_UNKNOWN;
}

static TdcError adb_device_property(AdbSpan property,
                                    TdcDevice *device,
                                    unsigned int *seen)
{
    char *dest = NULL;
    size_t capacity = 0;
    unsigned int bit = 0;

    if (adb_take_prefix(&property, "usb:")) {
        dest = device->usb_path;
        capacity = sizeof(device->usb_path);
        bit = 1u;
    } else if (adb_take_prefix(&property, "product:")) {
        dest = device->product;
        capacity = sizeof(device->product);
        bit = 2u;
    } else if (adb_take_prefix(&property, "model:")) {
        dest = device->model;
        capacity = sizeof(device->model);
        bit = 4u;
    } else if (adb_take_prefix(&property, "device:")) {
        dest = device->device_name;
        capacity = sizeof(device->device_name);
        bit = 8u;
    } else if (adb_take_prefix(&property, "transport_id:")) {
        uint64_t value = 0;
        TdcError error;

        bit = 16u;
        if ((*seen & bit) != 0) {
            return TDC_ERR_MALFORMED;
        }
        error = adb_decimal(property, UINT64_MAX, &value);
        if (error != TDC_OK) {
            return error;
        }
        device->transport.adb_transport_id = value;
        device->transport.has_adb_transport_id = true;
        *seen |= bit;
        return TDC_OK;
    } else if (adb_take_prefix(&property, "guid:")) {
        dest = device->adb_guid;
        capacity = sizeof(device->adb_guid);
        bit = 32u;
    } else {
        return TDC_OK;
    }

    if ((*seen & bit) != 0) {
        return TDC_ERR_MALFORMED;
    }
    if (bit == 32u && dest[0] != '\0'
        && !adb_equal(property, dest)) {
        return TDC_ERR_IDENTITY_MISMATCH;
    }
    *seen |= bit;
    return adb_identifier(property, dest, capacity);
}

static bool adb_daemon_line(AdbSpan line)
{
    return adb_prefix(line, "* daemon ")
        || adb_prefix(line, "* server ")
        || adb_prefix(line, "adb server version ")
        || adb_prefix(line, "daemon not running")
        || adb_prefix(line, "daemon started successfully");
}

TdcError tdc_adb_parse_devices(const char text[],
                               size_t length,
                               TdcDeviceList *out_devices)
{
    TdcDeviceList result;
    AdbSpan input = { text, length };
    AdbSpan line;
    TdcError error;

    if (out_devices == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    memset(out_devices, 0, sizeof(*out_devices));
    memset(&result, 0, sizeof(result));
    error = adb_input(text, length);
    if (error != TDC_OK) {
        return error;
    }

    while (adb_next_line(&input, &line)) {
        TdcDevice *device;
        AdbSpan serial;
        AdbSpan state;
        unsigned int seen = 0;

        if (line.length == 0 || adb_daemon_line(line)
            || adb_equal(line, "List of devices attached")) {
            continue;
        }
        if (adb_prefix(line, "adb:") || adb_prefix(line, "error:")) {
            return TDC_ERR_ADB_UNAVAILABLE;
        }
        if (result.count >= TDC_MAX_DEVICES) {
            return TDC_ERR_CAPACITY;
        }

        serial = adb_word(&line);
        state = adb_word(&line);
        if (serial.length == 0 || state.length == 0) {
            return TDC_ERR_MALFORMED;
        }

        device = &result.devices[result.count];
        if (adb_equal(state, "no")) {
            AdbSpan permissions = adb_word(&line);

            if (!adb_equal(permissions, "permissions")
                && !adb_equal(permissions, "permissions;")) {
                return TDC_ERR_MALFORMED;
            }
            device->state = TDC_DEV_NO_PERMISSIONS;
        } else {
            device->state = adb_device_state(state);
            if (device->state == TDC_DEV_UNKNOWN
                && !adb_equal(state, "unknown")
                && !adb_equal(state, "connecting")
                && !adb_equal(state, "rescue")
                && !adb_equal(state, "detached")
                && !adb_equal(state, "host")) {
                return TDC_ERR_MALFORMED;
            }
        }

        error = adb_transport(serial, device);
        if (error != TDC_OK) {
            return error;
        }
        while (line.length != 0) {
            AdbSpan property = adb_word(&line);

            if (property.length == 0) {
                break;
            }
            error = adb_device_property(property, device, &seen);
            if (error != TDC_OK) {
                return error;
            }
        }
        ++result.count;
    }

    *out_devices = result;
    return TDC_OK;
}

TdcError tdc_adb_parse_hardware_serial(const char text[],
                                       size_t length,
                                       TdcDeviceId *out_identity)
{
    static const char *const placeholders[] = {
        "unknown", "null", "0123456789ABCDEF", "0123456789abcdef"
    };
    AdbSpan input = { text, length };
    AdbSpan line;
    TdcDeviceId identity = {0};
    TdcError error;
    size_t i;

    if (out_identity == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    *out_identity = identity;
    error = adb_input(text, length);
    if (error != TDC_OK) {
        return error;
    }
    if (!adb_next_line(&input, &line) || input.length != 0) {
        return TDC_ERR_MALFORMED;
    }
    for (i = 0; i < sizeof(placeholders) / sizeof(placeholders[0]); ++i) {
        if (adb_equal(line, placeholders[i])) {
            return TDC_ERR_MALFORMED;
        }
    }
    for (i = 0; i < line.length && line.data[i] == '0'; ++i) {
    }
    if (i == line.length || adb_placeholder_serial(line)) {
        return TDC_ERR_MALFORMED;
    }
    error = adb_identifier(line, identity.value, sizeof(identity.value));
    if (error == TDC_OK) {
        *out_identity = identity;
    }
    return error;
}

static TdcMdnsServiceType adb_service_type(AdbSpan type)
{
    if (adb_suffix(type, ".")) {
        --type.length;
    }
    if (adb_suffix(type, ".local")) {
        type.length -= sizeof(".local") - 1;
    }
    if (adb_equal(type, "_adb-tls-connect._tcp")
        || adb_equal(type, "_adb._tcp")) {
        return TDC_MDNS_SERVICE_CONNECT;
    }
    if (adb_equal(type, "_adb-tls-pairing._tcp")) {
        return TDC_MDNS_SERVICE_PAIRING;
    }
    return TDC_MDNS_SERVICE_UNKNOWN;
}

TdcError tdc_adb_parse_mdns(const char text[],
                            size_t length,
                            uint64_t now_us,
                            uint64_t ttl_us,
                            TdcMdnsBatch *out_batch)
{
    TdcMdnsBatch result;
    AdbSpan input = { text, length };
    AdbSpan line;
    TdcError error;

    if (out_batch == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    memset(out_batch, 0, sizeof(*out_batch));
    memset(&result, 0, sizeof(result));
    error = adb_input(text, length);
    if (error != TDC_OK) {
        return error;
    }
    if (ttl_us > UINT64_MAX - now_us) {
        return TDC_ERR_OUT_OF_RANGE;
    }

    result.provider = TDC_MDNS_PROVIDER_ADB;
    result.replace_provider = true;

    while (adb_next_line(&input, &line)) {
        AdbSpan instance;
        AdbSpan type;
        AdbSpan address;
        TdcMdnsServiceType service_type;
        TdcMdnsService *service;

        if (line.length == 0 || adb_daemon_line(line)
            || adb_prefix(line, "List of discovered mdns services")
            || adb_prefix(line, "List of discovered mDNS services")
            || adb_prefix(line, "List of mdns services")) {
            continue;
        }
        if (adb_prefix(line, "adb:") || adb_prefix(line, "error:")) {
            return TDC_ERR_ADB_UNAVAILABLE;
        }

        instance = adb_word(&line);
        type = adb_word(&line);
        address = adb_word(&line);
        if (instance.length == 0 || type.length == 0
            || address.length == 0) {
            return TDC_ERR_MALFORMED;
        }
        service_type = adb_service_type(type);
        if (service_type == TDC_MDNS_SERVICE_UNKNOWN) {
            if (type.data[0] != '_') {
                return TDC_ERR_MALFORMED;
            }
            continue;
        }
        if (adb_trim(line).length != 0) {
            return TDC_ERR_MALFORMED;
        }
        if (result.count >= TDC_MAX_MDNS) {
            return TDC_ERR_CAPACITY;
        }
        service = &result.services[result.count];
        service->provider = result.provider;
        service->type = service_type;
        service->change = TDC_MDNS_UPSERT;
        service->seen_at_us = now_us;
        service->expires_at_us = now_us + ttl_us;

        error = adb_identifier(instance, service->instance,
                               sizeof(service->instance));
        if (error != TDC_OK) {
            return error;
        }
        error = adb_endpoint_span(address, &service->endpoint);
        if (error != TDC_OK) {
            return error;
        }
        if (service->endpoint.family == TDC_ADDRESS_HOSTNAME) {
            memcpy(service->srv_target, service->endpoint.host,
                   strlen(service->endpoint.host) + 1);
        }
        ++result.count;
    }

    *out_batch = result;
    return TDC_OK;
}

static bool adb_timeout_message(AdbSpan line)
{
    return adb_contains_folded(line, "timed out")
        || adb_contains_folded(line, "timeout")
        || adb_contains_folded(line, "time out");
}

TdcError tdc_adb_parse_pair(const char text[],
                            size_t length,
                            TdcAdbPairResult *out_result)
{
    TdcAdbPairResult result;
    AdbSpan input = { text, length };
    AdbSpan line;
    TdcError error;
    bool failed = false;
    bool timed_out = false;

    if (out_result == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    memset(out_result, 0, sizeof(*out_result));
    memset(&result, 0, sizeof(result));
    error = adb_input(text, length);
    if (error != TDC_OK) {
        return error;
    }

    while (adb_next_line(&input, &line)) {
        if (line.length == 0 || adb_daemon_line(line)) {
            continue;
        }
        if (adb_take_prefix(&line, "Enter pairing code:")) {
            line = adb_trim(line);
            if (line.length == 0) {
                continue;
            }
        }
        if (adb_take_prefix(&line, "Successfully paired to ")) {
            AdbSpan address = adb_word(&line);
            TdcEndpoint endpoint;

            if (result.paired) {
                return TDC_ERR_MALFORMED;
            }
            error = adb_endpoint_span(address, &endpoint);
            if (error != TDC_OK) {
                return error;
            }
            line = adb_trim(line);
            if (line.length != 0) {
                if (!adb_take_prefix(&line, "[guid=")
                    || line.length < 2
                    || line.data[line.length - 1] != ']') {
                    return TDC_ERR_MALFORMED;
                }
                --line.length;
                if (memchr(line.data, '[', line.length) != NULL
                    || memchr(line.data, ']', line.length) != NULL) {
                    return TDC_ERR_MALFORMED;
                }
                error = adb_identifier(line, result.guid,
                                       sizeof(result.guid));
                if (error != TDC_OK) {
                    return error;
                }
                result.has_guid = true;
            }
            result.paired = true;
        } else if (adb_timeout_message(line)) {
            timed_out = true;
        } else if (adb_contains_folded(line, "failed")
                   || adb_contains_folded(line, "failure")
                   || adb_contains_folded(line, "wrong")
                   || adb_contains_folded(line, "incorrect")
                   || adb_contains_folded(line, "invalid")
                   || adb_contains_folded(line, "rejected")
                   || adb_contains_folded(line, "refused")
                   || adb_contains_folded(line, "unable")
                   || adb_contains_folded(line, "cannot")
                   || adb_contains_folded(line, "error")) {
            failed = true;
        }
    }

    if (timed_out) {
        return TDC_ERR_TIMEOUT;
    }
    if (failed) {
        return TDC_ERR_PAIR_FAILED;
    }
    if (!result.paired) {
        return TDC_ERR_MALFORMED;
    }
    *out_result = result;
    return TDC_OK;
}

TdcError tdc_adb_parse_connect(const char text[],
                               size_t length,
                               TdcAdbConnectResult *out_result)
{
    TdcAdbConnectResult result;
    AdbSpan input = { text, length };
    AdbSpan line;
    TdcError error;
    bool failed = false;
    bool timed_out = false;

    if (out_result == NULL) {
        return TDC_ERR_INVALID_ARGUMENT;
    }
    memset(out_result, 0, sizeof(*out_result));
    memset(&result, 0, sizeof(result));
    error = adb_input(text, length);
    if (error != TDC_OK) {
        return error;
    }

    while (adb_next_line(&input, &line)) {
        bool already;

        if (line.length == 0 || adb_daemon_line(line)) {
            continue;
        }
        if (adb_take_prefix(&line, "adb:")) {
            line = adb_trim(line);
        }
        already = adb_take_prefix(&line, "already connected to ");
        if (already || adb_take_prefix(&line, "connected to ")) {
            AdbSpan address = adb_word(&line);
            AdbSpan instance = { NULL, 0 };

            if (result.connected || address.length == 0
                || adb_trim(line).length != 0) {
                return TDC_ERR_MALFORMED;
            }
            if (adb_service_serial(address, &instance)) {
                char name[TDC_MDNS_INSTANCE_MAX];

                error = adb_identifier(instance, name, sizeof(name));
                if (error != TDC_OK) {
                    return error;
                }
            } else {
                error = adb_endpoint_span(address, &result.endpoint);
                if (error != TDC_OK) {
                    return error;
                }
                result.has_endpoint = true;
            }
            result.connected = true;
            result.already_connected = already;
        } else if (adb_timeout_message(line)) {
            timed_out = true;
        } else if (adb_prefix(line, "cannot connect to ")
                   || adb_prefix(line, "failed to connect to ")
                   || adb_prefix(line, "unable to connect to ")
                   || adb_contains_folded(line, "connection refused")
                   || adb_contains_folded(line, "failed")
                   || adb_contains_folded(line, "error:")) {
            failed = true;
        }
    }

    if (timed_out) {
        return TDC_ERR_TIMEOUT;
    }
    if (failed) {
        return TDC_ERR_CONNECT_FAILED;
    }
    if (!result.connected) {
        return TDC_ERR_MALFORMED;
    }
    *out_result = result;
    return TDC_OK;
}
