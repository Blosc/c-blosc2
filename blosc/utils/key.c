/*********************************************************************
  Blosc - Blocked Shuffling and Compression Library

  Copyright (c) 2026  Blosc Development Team <blosc@blosc.org>
  https://blosc.org
  License: BSD 3-Clause (see LICENSE.txt)

  See LICENSE.txt for details about copyright and rights to use.
**********************************************************************/

#include "key.h"

#include <blosc2.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

// Inspired by systemd escaping, but use %HH so names remain flat on Windows
// and can be used as ZIP members. Literal '%' bytes are escaped too.

static const char* HEX = "0123456789abcdef";

/* Uppercase bytes are always escaped, so only lowercase device names
 * can survive verbatim on a case-insensitive filesystem. */
static bool is_device_name(const char* key) {
    size_t stem = strcspn(key, ".");
    if (stem == 3)
        return !memcmp(key, "con", 3) || !memcmp(key, "prn", 3) ||
               !memcmp(key, "aux", 3) || !memcmp(key, "nul", 3);
    return stem == 4 && key[3] >= '1' && key[3] <= '9' &&
           (!memcmp(key, "com", 3) || !memcmp(key, "lpt", 3));
}

int key_escape(const uint8_t* to_encode, uint8_t** encoded) {
    assert(to_encode != NULL);
    assert(encoded != NULL);

    size_t n = strlen((const char*)to_encode);
    if (n > (SIZE_MAX - 1) / 3) return BLOSC2_ERROR_MAX_BUFSIZE_EXCEEDED;
    uint8_t* buffer = malloc(n * 3 + 1); // Worst case possible
    if (buffer == NULL) return BLOSC2_ERROR_MEMORY_ALLOC;

    uint8_t* t = buffer;
    const uint8_t* ptr = (const uint8_t*)to_encode;

    bool escape_first = *ptr == '.' || is_device_name((const char*)ptr);
    while (*ptr != '\0') {
        uint8_t current = *ptr;
        if (current == '/') {
            *t++ = '-';
        } else if ((ptr == to_encode && escape_first) ||
                   !((current >= 'a' && current <= 'z') || (current >= '0' && current <= '9') ||
                     current == '_' || current == '.')) {
            *t++ = '%';
            *t++ = HEX[current >> 4];
            *t++ = HEX[current & 0x0f];
        } else {
            *t++ = current;
        }
        ptr++;
    }
    *t = '\0';
    *encoded = buffer;
    return BLOSC2_ERROR_SUCCESS;
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int key_unescape_inplace(uint8_t* f) {
    assert(f != NULL);
    uint8_t *t = f;
    while (*f) {
        if (*f == '-') {
            *t++ = '/'; f++;
        } else if (*f == '%') {
            if (f[1] == '\0' || f[2] == '\0') goto bad;
            int a = hexval((unsigned char)f[1]);
            int b = hexval((unsigned char)f[2]);
            if (a < 0 || b < 0) goto bad;
            unsigned char c = (unsigned char)((a << 4) | b);
            if (c == '\0') goto bad;         /* NUL no representable */
            *t++ = (char)c; f += 3;
        } else if (*f == '\\') {
            goto bad; /* Legacy escapes are not valid in the %HH format. */
        } else {
            *t++ = *f++;
        }
    }
    *t = '\0';
    return BLOSC2_ERROR_SUCCESS;
    bad:
    return BLOSC2_ERROR_FAILURE;
}

int key_unescape(const uint8_t* f, uint8_t** decoded) {
    assert(f != NULL);
    assert(decoded != NULL);
    uint8_t *out = malloc(strlen((const char*)f) + 1);
    if (!out) return BLOSC2_ERROR_MEMORY_ALLOC;
    uint8_t *t = out;

    while (*f) {
        if (*f == '-') {
            *t++ = '/'; f++;
        } else if (*f == '%') {
            if (f[1] == '\0' || f[2] == '\0') goto bad;
            int a = hexval((unsigned char)f[1]);
            int b = hexval((unsigned char)f[2]);
            if (a < 0 || b < 0) goto bad;
            unsigned char c = (unsigned char)((a << 4) | b);
            if (c == '\0') goto bad;         /* NUL no representable */
            *t++ = (char)c; f += 3;
        } else if (*f == '\\') {
            goto bad;
        } else {
            *t++ = *f++;
        }
    }
    *t = '\0';
    *decoded = out;
    return BLOSC2_ERROR_SUCCESS;
    bad:
        free(out);
    return BLOSC2_ERROR_FAILURE;
}

static const char s_invalid_key_chars[] = ":\0\n\r\t";
static const size_t s_invalid_key_chars_size = sizeof(s_invalid_key_chars) - 1;

bool key_embed_is_valid(const char* key) {
    size_t key_len = strlen(key);
    if (key_len == 0) {
        BLOSC_TRACE_ERROR("Key cannot be empty");
        return false;
    }
    if (key[0] != '/') {
        BLOSC_TRACE_ERROR("The key must always start with '/'");
        return false;
    }
    if (key_len > 1 && key[key_len - 1] == '/') {
        BLOSC_TRACE_ERROR("Unless the key is the root key, it cannot end with a '/'");
        return false;
    }
    // TODO: Maybe use a better method (hash tables?... maybe?)
    for (size_t i = 0; i < key_len; i+=1) {
        for (size_t j = 0; j < s_invalid_key_chars_size; j+=1) {
            if (key[i] == s_invalid_key_chars[j]) {
                BLOSC_TRACE_ERROR("Key cannot contain '%c'", s_invalid_key_chars[j]);
                return false;
            }
        }
    }

    return true;
}

bool key_is_canonical(const uint8_t* key) {
    if (key == NULL || key[0] == '\0') {
        return false;
    }

    size_t index = 0;
    while (true) {
        size_t component_start = index;
        while (key[index] != '\0' && key[index] != '/') {
            index += 1;
        }

        size_t component_length = index - component_start;
        if (component_length == 0) {
            /* Leading '/', an empty component ("//"), or a trailing '/' */
            return false;
        }
        if (component_length == 1 && key[component_start] == '.') {
            return false;
        }
        if (component_length == 2 &&
            key[component_start] == '.' &&
            key[component_start + 1] == '.') {
            return false;
        }

        if (key[index] == '\0') {
            return true;
        }

        index += 1;
        if (key[index] == '\0' || key[index] == '/') {
            /* Trailing '/' or empty component */
            return false;
        }
    }
}

int key_normalize_inplace(uint8_t* key, size_t* out_length) {
    if (key == NULL) {
        return BLOSC2_ERROR_NULL_POINTER;
    }

    size_t read_index = 0;
    size_t write_index = 0;

    while (key[read_index] != '\0') {
        /* Collapse all separators, including leading and repeated ones */
        while (key[read_index] == '/') {
            read_index += 1;
        }
        if (key[read_index] == '\0') {
            break;
        }

        size_t component_start = read_index;
        while (key[read_index] != '\0' && key[read_index] != '/') {
            read_index += 1;
        }
        size_t component_length = read_index - component_start;

        if (component_length == 1 && key[component_start] == '.') {
            /* "." is the current component; it does not add anything */
            continue;
        }
        if (component_length == 2 &&
            key[component_start] == '.' &&
            key[component_start + 1] == '.') {
            /* Do not resolve "..": it can escape the logical root */
            return BLOSC2_ERROR_INVALID_PARAM;
        }

        if (write_index != 0) {
            key[write_index] = '/';
            write_index += 1;
        }

        /*
         * write_index <= component_start, so memmove handles the possible
         * overlap when a leading '/' or a "." component was removed.
         */
        if (write_index != component_start) {
            memmove(key + write_index, key + component_start, component_length);
        }
        write_index += component_length;
    }

    if (write_index == 0) {
        /* "", "/", "///", "." and similar inputs do not identify a key */
        return BLOSC2_ERROR_INVALID_PARAM;
    }

    key[write_index] = '\0';
    if (out_length != NULL) {
        *out_length = write_index;
    }
    return BLOSC2_ERROR_SUCCESS;
}

int key_normalize_copy(const uint8_t* key, uint8_t** out) {
    if (key == NULL || out == NULL) {
        return BLOSC2_ERROR_NULL_POINTER;
    }
    *out = NULL;

    size_t key_length = strlen((const char*)key);
    uint8_t* normalized = malloc(key_length + 1);
    if (normalized == NULL) {
        return BLOSC2_ERROR_MEMORY_ALLOC;
    }
    memcpy(normalized, key, key_length + 1);

    int error_code = key_normalize_inplace(normalized, NULL);
    if (error_code != BLOSC2_ERROR_SUCCESS) {
        free(normalized);
        return error_code;
    }

    *out = normalized;
    return BLOSC2_ERROR_SUCCESS;
}
