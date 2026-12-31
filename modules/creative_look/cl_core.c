#include "cl_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void cl_set_err(char *err, size_t cap, const char *msg)
{
    if (!err || cap == 0u)
        return;
    snprintf(err, cap, "%s", msg ? msg : "error");
}


uint32_t cl_fnv1a32(const uint8_t *data, size_t len)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint32_t)data[i];
        h *= 16777619u;
    }
    return h;
}

static int ascii_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return 0;
        ++a; ++b;
    }
    return *a == *b && *b == *a;
}

int cl_valid_a7look_filename(const char *name)
{
    if (!name || !name[0])
        return 0;
    size_t n = strlen(name);
    if (n >= CL_FILE_NAME_CAP || n <= 7u)
        return 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20u || c == '/' || c == '\\')
            return 0;
    }
    return ascii_eq_ci(name + n - 7u, ".a7look");
}

static int is_ws(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* Advance over a JSON string starting at '"'.  Returns index past closing
 * quote or SIZE_MAX on malformed string. */
static size_t json_skip_string(const uint8_t *p, size_t n, size_t i)
{
    if (i >= n || p[i] != '"')
        return SIZE_MAX;
    ++i;
    while (i < n) {
        uint8_t c = p[i++];
        if (c == '"')
            return i;
        if (c == '\\') {
            if (i >= n)
                return SIZE_MAX;
            if (p[i] == 'u') {
                if (i + 5u > n)
                    return SIZE_MAX;
                i += 5u;
            } else {
                ++i;
            }
        } else if (c < 0x20u) {
            return SIZE_MAX;
        }
    }
    return SIZE_MAX;
}

/* Skip any JSON value starting at i (after whitespace). */
static size_t json_skip_value(const uint8_t *p, size_t n, size_t i)
{
    while (i < n && is_ws(p[i])) ++i;
    if (i >= n)
        return SIZE_MAX;
    if (p[i] == '"')
        return json_skip_string(p, n, i);
    if (p[i] == '{' || p[i] == '[') {
        int depth = 0;
        while (i < n) {
            uint8_t c = p[i];
            if (c == '"') {
                i = json_skip_string(p, n, i);
                if (i == SIZE_MAX)
                    return SIZE_MAX;
                continue;
            }
            if (c == '{' || c == '[') ++depth;
            else if (c == '}' || c == ']') {
                --depth;
                if (depth == 0)
                    return i + 1u;
            }
            ++i;
        }
        return SIZE_MAX;
    }
    while (i < n && p[i] != ',' && p[i] != '}' && p[i] != ']')
        ++i;
    return i;
}

static int json_raw_string_eq(const uint8_t *p, size_t len, const char *lit)
{
    size_t l = strlen(lit);
    if (len != l + 2u || p[0] != '"' || p[len - 1u] != '"')
        return 0;
    return memcmp(p + 1u, lit, l) == 0;
}

typedef struct {
    size_t start; /* raw JSON value start (including quote for strings) */
    size_t end;   /* one past raw JSON value */
} JsonSpan;

static int json_find_key(const uint8_t *p, size_t n, const char *key, JsonSpan *out)
{
    size_t i = 0;
    if (n >= 3u && p[0] == 0xEFu && p[1] == 0xBBu && p[2] == 0xBFu)
        i = 3u;
    while (i < n && is_ws(p[i])) ++i;
    if (i >= n || p[i] != '{')
        return 0;
    ++i;
    for (;;) {
        while (i < n && is_ws(p[i])) ++i;
        if (i < n && p[i] == '}')
            return 0;
        if (i >= n || p[i] != '"')
            return 0;
        size_t kstart = i;
        size_t kend = json_skip_string(p, n, i);
        if (kend == SIZE_MAX)
            return 0;
        i = kend;
        while (i < n && is_ws(p[i])) ++i;
        if (i >= n || p[i] != ':')
            return 0;
        ++i;
        while (i < n && is_ws(p[i])) ++i;
        size_t vstart = i;
        size_t vend = json_skip_value(p, n, i);
        if (vend == SIZE_MAX)
            return 0;
        if (json_raw_string_eq(p + kstart, kend - kstart, key)) {
            out->start = vstart;
            out->end = vend;
            return 1;
        }
        i = vend;
        while (i < n && is_ws(p[i])) ++i;
        if (i < n && p[i] == ',') {
            ++i;
            continue;
        }
        return 0;
    }
}

static int hex_val(uint8_t c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static size_t utf8_emit(char *out, uint32_t cp)
{
    if (cp <= 0x7Fu) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FFu) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp <= 0xFFFFu) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

/* Decode a JSON string (raw span including surrounding quotes) into UTF-8.
 * Returns byte length excluding NUL or -1 on failure. */
static int json_unescape_string(const uint8_t *raw, size_t raw_len,
                                char *out, size_t out_cap)
{
    if (raw_len < 2u || raw[0] != '"' || raw[raw_len - 1u] != '"' || out_cap == 0u)
        return -1;
    size_t i = 1u, end = raw_len - 1u, o = 0u;
    while (i < end) {
        uint8_t c = raw[i++];
        char tmp[4];
        size_t tn = 0u;
        if (c != '\\') {
            if (c < 0x20u)
                return -1;
            tmp[0] = (char)c;
            tn = 1u;
        } else {
            if (i >= end)
                return -1;
            uint8_t e = raw[i++];
            switch (e) {
            case '"':  tmp[0] = '"';  tn = 1u; break;
            case '\\': tmp[0] = '\\'; tn = 1u; break;
            case '/':  tmp[0] = '/';  tn = 1u; break;
            case 'b':  tmp[0] = '\b'; tn = 1u; break;
            case 'f':  tmp[0] = '\f'; tn = 1u; break;
            case 'n':  tmp[0] = '\n'; tn = 1u; break;
            case 'r':  tmp[0] = '\r'; tn = 1u; break;
            case 't':  tmp[0] = '\t'; tn = 1u; break;
            case 'u': {
                if (i + 4u > end)
                    return -1;
                uint32_t cp = 0u;
                for (int k = 0; k < 4; ++k) {
                    int h = hex_val(raw[i++]);
                    if (h < 0)
                        return -1;
                    cp = (cp << 4) | (uint32_t)h;
                }
                if (cp >= 0xD800u && cp <= 0xDBFFu && i + 6u <= end &&
                    raw[i] == '\\' && raw[i + 1u] == 'u') {
                    size_t save = i;
                    i += 2u;
                    uint32_t lo = 0u;
                    int ok = 1;
                    for (int k = 0; k < 4; ++k) {
                        int h = hex_val(raw[i++]);
                        if (h < 0) { ok = 0; break; }
                        lo = (lo << 4) | (uint32_t)h;
                    }
                    if (ok && lo >= 0xDC00u && lo <= 0xDFFFu)
                        cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                    else
                        i = save;
                }
                if (cp >= 0xD800u && cp <= 0xDFFFu)
                    cp = 0xFFFDu;
                tn = utf8_emit(tmp, cp);
                break;
            }
            default:
                return -1;
            }
        }
        if (o + tn >= out_cap)
            return -1;
        memcpy(out + o, tmp, tn);
        o += tn;
    }
    out[o] = '\0';
    return (int)o;
}

/* Ensure decoded string fits filter name rules (1..63 UTF-8 bytes, no
 * controls).  Overlong strings are truncated at a UTF-8 boundary. */
static int copy_filter_name(const char *decoded, size_t decoded_len,
                            char *out, size_t out_cap)
{
    if (decoded_len == 0u || out_cap < 2u)
        return 0;
    for (size_t i = 0; i < decoded_len; ++i)
        if ((unsigned char)decoded[i] < 0x20u)
            return 0;
    size_t cap = out_cap - 1u;
    if (cap > 63u)
        cap = 63u;
    size_t n = decoded_len < cap ? decoded_len : cap;
    while (n > 0u) {
        /* If byte n is a continuation byte of a truncated sequence, back off
         * to the lead byte and drop the partial character. */
        unsigned char c = (unsigned char)decoded[n - 1u];
        if ((c & 0xC0u) != 0x80u) {
            size_t lead_len = 1u;
            if ((c & 0xE0u) == 0xC0u) lead_len = 2u;
            else if ((c & 0xF0u) == 0xE0u) lead_len = 3u;
            else if ((c & 0xF8u) == 0xF0u) lead_len = 4u;
            if (n - 1u + lead_len > n)
                n = n - 1u;
            break;
        }
        /* continuation byte: verify it belongs to a complete sequence ending at n */
        size_t pos = n - 1u;
        while (pos > 0u && ((unsigned char)decoded[pos] & 0xC0u) == 0x80u)
            --pos;
        unsigned char lead = (unsigned char)decoded[pos];
        size_t lead_len = (lead & 0xE0u) == 0xC0u ? 2u :
                          (lead & 0xF0u) == 0xE0u ? 3u :
                          (lead & 0xF8u) == 0xF0u ? 4u : 1u;
        if (pos + lead_len == n)
            break; /* sequence complete */
        n = pos;
    }
    if (n == 0u)
        return 0;
    memcpy(out, decoded, n);
    out[n] = '\0';
    return 1;
}

static int b64_val(uint8_t c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int decode_table_base64(const uint8_t *raw, size_t raw_len,
                               uint8_t out[CL_TABLE_BYTES])
{
    char *str = NULL;
    /* Avoid heap allocation for a small string buffer: base64 text is 1620B. */
    char stack_buf[1700];
    if (raw_len < 2u || raw_len - 2u >= sizeof(stack_buf))
        return 0;
    (void)str;
    int sl = json_unescape_string(raw, raw_len, stack_buf, sizeof(stack_buf));
    if (sl < 0)
        return 0;
    size_t o = 0u, i = 0u;
    while (i < (size_t)sl) {
        while (i < (size_t)sl && is_ws((uint8_t)stack_buf[i])) ++i;
        if (i >= (size_t)sl)
            break;
        if (i + 4u > (size_t)sl)
            return 0;
        int v[4], pad = 0;
        for (int k = 0; k < 4; ++k) {
            char ch = stack_buf[i++];
            if (ch == '=') {
                ++pad;
                v[k] = 0;
            } else {
                if (pad != 0)
                    return 0;
                v[k] = b64_val((uint8_t)ch);
                if (v[k] < 0)
                    return 0;
            }
        }
        if (pad > 2 || (pad > 0 && i < (size_t)sl))
            return 0;
        uint32_t triple = ((uint32_t)v[0] << 18) | ((uint32_t)v[1] << 12) |
                          ((uint32_t)v[2] << 6) | (uint32_t)v[3];
        if (o + 3u > CL_TABLE_BYTES + 2u)
            return 0;
        if (o < CL_TABLE_BYTES) out[o] = (uint8_t)(triple >> 16);
        if (pad < 2 && o + 1u < CL_TABLE_BYTES) out[o + 1u] = (uint8_t)(triple >> 8);
        if (pad < 1 && o + 2u < CL_TABLE_BYTES) out[o + 2u] = (uint8_t)triple;
        o += (size_t)(3 - pad);
    }
    if (o != CL_TABLE_BYTES)
        return 0;
    /* native.py decode() rejects signed values outside -64..63 */
    for (size_t k = 0; k < CL_TABLE_BYTES; ++k)
        if (out[k] > 63u && out[k] < 192u)
            return 0;
    return 1;
}

int cl_parse_gamma_y(const uint8_t *buf, size_t len, uint32_t out_y[128])
{
    if (!buf || !out_y || len == 0)
        return 0;
    JsonSpan en, fit, arr;
    if (!json_find_key(buf, len, "edit_native", &en))
        return 0;
    const uint8_t *p_en = buf + en.start;
    size_t n_en = en.end - en.start;
    if (!json_find_key(p_en, n_en, "fitted", &fit))
        return 0;
    const uint8_t *p_fit = p_en + fit.start;
    size_t n_fit = fit.end - fit.start;
    if (!json_find_key(p_fit, n_fit, "gamma_7806_y", &arr))
        return 0;
    const uint8_t *p = p_fit + arr.start;
    size_t n = arr.end - arr.start;
    size_t i = 0;
    while (i < n && is_ws(p[i])) ++i;
    if (i >= n || p[i] != '[')
        return 0;
    ++i;
    int count = 0;
    uint32_t vals[128];
    for (;;) {
        while (i < n && is_ws(p[i])) ++i;
        if (i < n && p[i] == ']') {
            ++i;
            break;
        }
        if (count >= 128 || i >= n || p[i] < '0' || p[i] > '9')
            return 0;
        uint32_t v = 0;
        int digits = 0;
        while (i < n && p[i] >= '0' && p[i] <= '9') {
            v = v * 10u + (uint32_t)(p[i] - '0');
            if (v > 0x3FFFFu)
                return 0;
            ++i;
            ++digits;
            if (digits > 8)
                return 0;
        }
        vals[count++] = v;
        while (i < n && is_ws(p[i])) ++i;
        if (i < n && p[i] == ',') {
            ++i;
            continue;
        }
        if (i < n && p[i] == ']') {
            ++i;
            break;
        }
        return 0;
    }
    if (count != 128)
        return 0;
    if (vals[0] != 0u || vals[127] == 0u)
        return 0;
    for (int k = 1; k < 128; ++k)
        if (vals[k] < vals[k - 1])
            return 0;
    for (int k = 0; k < 128; ++k)
        out_y[k] = vals[k];
    return 1;
}



static int hex_nibble(uint8_t c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

int cl_parse_native_mat_cc(const uint8_t *buf, size_t len, int16_t coeff_out[96], int32_t cc_out[8])
{
    if (!buf || !coeff_out || !cc_out || len == 0)
        return 0;
    JsonSpan en, fit, hx, arr;
    if (!json_find_key(buf, len, "edit_native", &en))
        return 0;
    const uint8_t *p_en = buf + en.start;
    size_t n_en = en.end - en.start;
    if (!json_find_key(p_en, n_en, "fitted", &fit))
        return 0;
    const uint8_t *p_fit = p_en + fit.start;
    size_t n_fit = fit.end - fit.start;

    if (!json_find_key(p_fit, n_fit, "matrix_780f_hex", &hx))
        return 0;
    const uint8_t *ph = p_fit + hx.start;
    size_t nh = hx.end - hx.start;
    /* 276 bytes = 552 hex digits + 2 quotes */
    if (nh != 554u || ph[0] != '"' || ph[nh - 1u] != '"')
        return 0;
    uint8_t raw[276];
    for (int i = 0; i < 276; ++i) {
        int hi = hex_nibble(ph[1 + i * 2]);
        int lo = hex_nibble(ph[1 + i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return 0;
        raw[i] = (uint8_t)((hi << 4) | lo);
    }
    for (int s = 0; s < 16; ++s) {
        for (int k = 0; k < 6; ++k) {
            int off = 24 + 2 * (16 * k + (s ^ 1));
            uint16_t u = (uint16_t)raw[off] | ((uint16_t)raw[off + 1] << 8);
            coeff_out[s * 6 + k] = (int16_t)(((int16_t)u) >> 2);
        }
    }

    if (!json_find_key(p_fit, n_fit, "cc1_direct_raw", &arr))
        return 0;
    const uint8_t *pa = p_fit + arr.start;
    size_t na = arr.end - arr.start;
    size_t i = 0;
    while (i < na && is_ws(pa[i])) ++i;
    if (i >= na || pa[i] != '[')
        return 0;
    ++i;
    for (int k = 0; k < 8; ++k) {
        while (i < na && is_ws(pa[i])) ++i;
        int neg = 0;
        if (i < na && (pa[i] == '-' || pa[i] == '+')) {
            neg = (pa[i] == '-');
            ++i;
        }
        if (i >= na || pa[i] < '0' || pa[i] > '9')
            return 0;
        int32_t v = 0;
        int digits = 0;
        while (i < na && pa[i] >= '0' && pa[i] <= '9') {
            v = v * 10 + (int32_t)(pa[i] - '0');
            if (v > 32768)
                return 0;
            ++i;
            if (++digits > 6)
                return 0;
        }
        cc_out[k] = neg ? -v : v;
        if (cc_out[k] < -32768 || cc_out[k] > 32767)
            return 0;
        while (i < na && is_ws(pa[i])) ++i;
        if (k < 7) {
            if (i >= na || pa[i] != ',')
                return 0;
            ++i;
        } else {
            if (i >= na || pa[i] != ']')
                return 0;
        }
    }
    return 1;
}


static const char cl_en_key[] = "\"edit_native\"";

int cl_a7look_is_v2(const uint8_t *buf, size_t len)
{
    JsonSpan sp;
    if (!buf || len == 0u || !json_find_key(buf, len, "schema", &sp))
        return 0;
    const uint8_t *v = buf + sp.start;
    size_t n = sp.end - sp.start;
    for (size_t i = 0; i + 7u <= n; ++i)
        if (v[i] == '-' && memcmp(v + i, "-look/2", 7u) == 0)
            return 1;
    return 0;
}

int cl_parse_edit_native_tail(const uint8_t *buf, size_t len,
                              uint32_t gamma_y[128], int16_t coeff[96], int32_t cc[8])
{
    if (!buf || len < 16u)
        return 0;
    size_t klen = sizeof(cl_en_key) - 1u;
    size_t vstart = (size_t)-1;
    for (size_t i = 0; i + klen <= len; ++i) {
        if (memcmp(buf + i, cl_en_key, klen) != 0)
            continue;
        size_t j = i + klen;
        while (j < len && (buf[j] == ' ' || buf[j] == '\t' || buf[j] == '\r' || buf[j] == '\n'))
            ++j;
        if (j >= len || buf[j] != ':')
            continue; /* literal hit inside some string value, not a key */
        ++j;
        while (j < len && (buf[j] == ' ' || buf[j] == '\t' || buf[j] == '\r' || buf[j] == '\n'))
            ++j;
        if (j < len && buf[j] == '{') {
            vstart = j;
            break;
        }
    }
    if (vstart == (size_t)-1)
        return 0;
    size_t vend = json_skip_value(buf, len, vstart);
    if (vend == SIZE_MAX || vend <= vstart)
        return 0;
    size_t obj_len = vend - vstart;
    uint8_t *scratch = (uint8_t *)malloc(obj_len + 32u);
    if (!scratch)
        return 0;
    size_t off = 0u;
    scratch[off++] = '{';
    memcpy(scratch + off, "\"edit_native\":", 14u);
    off += 14u;
    memcpy(scratch + off, buf + vstart, obj_len);
    off += obj_len;
    scratch[off++] = '}';
    int r = 0;
    if (cl_parse_gamma_y(scratch, off, gamma_y))
        r |= 1;
    if (cl_parse_native_mat_cc(scratch, off, coeff, cc))
        r |= 2;
    free(scratch);
    return r;
}

int cl_parse_a7look(const uint8_t *buf, size_t len,
                    char *filter_name, size_t name_cap,
                    uint8_t table_out[CL_TABLE_BYTES],
                    char *err, size_t err_cap)
{
    JsonSpan sp;
    if (!buf || !filter_name || !table_out) {
        cl_set_err(err, err_cap, "invalid argument");
        return 0;
    }
    if (!json_find_key(buf, len, "name", &sp)) {
        cl_set_err(err, err_cap, "missing top-level name");
        return 0;
    }
    char decoded[256];
    int dl = json_unescape_string(buf + sp.start, sp.end - sp.start, decoded, sizeof(decoded));
    if (dl < 0) {
        cl_set_err(err, err_cap, "name is not a valid JSON string");
        return 0;
    }
    if (!copy_filter_name(decoded, (size_t)dl, filter_name, name_cap)) {
        cl_set_err(err, err_cap, "name empty or contains control chars");
        return 0;
    }
    if (!json_find_key(buf, len, "table_base64", &sp)) {
        cl_set_err(err, err_cap, "missing table_base64");
        return 0;
    }
    if (!decode_table_base64(buf + sp.start, sp.end - sp.start, table_out)) {
        cl_set_err(err, err_cap, "table_base64 must decode to 1215 int7 values (-64..63)");
        return 0;
    }
    return 1;
}

uint32_t cl_build_grid_image(const uint8_t *const slot_tables[CL_SLOTS],
                             uint8_t out[CL_GRID_IMAGE_BYTES])
{
    memset(out, 0, CL_GRID_IMAGE_BYTES);
    out[0] = (uint8_t)(CL_PREFIX_MAGIC & 0xFFu);
    out[1] = (uint8_t)((CL_PREFIX_MAGIC >> 8) & 0xFFu);
    out[2] = (uint8_t)((CL_PREFIX_MAGIC >> 16) & 0xFFu);
    out[3] = (uint8_t)(CL_PREFIX_MAGIC >> 24);
    out[4] = (uint8_t)(CL_PREFIX_VERSION & 0xFFu);
    out[5] = (uint8_t)((CL_PREFIX_VERSION >> 8) & 0xFFu);
    out[6] = (uint8_t)((CL_PREFIX_VERSION >> 16) & 0xFFu);
    out[7] = (uint8_t)(CL_PREFIX_VERSION >> 24);

    uint8_t zeros[CL_TABLE_BYTES];
    memset(zeros, 0, sizeof(zeros));
    uint32_t zero_fnv = cl_fnv1a32(zeros, sizeof(zeros));

    uint32_t mask = 0u;
    for (size_t i = 0; i < CL_SLOTS; ++i) {
        uint8_t *row = out + 32u + i * CL_TABLE_BYTES;
        uint32_t fnv = zero_fnv;
        if (slot_tables[i]) {
            memcpy(row, slot_tables[i], CL_TABLE_BYTES);
            fnv = cl_fnv1a32(row, CL_TABLE_BYTES);
            mask |= (1u << i);
        }
        out[8u + 4u * i + 0u] = (uint8_t)(fnv & 0xFFu);
        out[8u + 4u * i + 1u] = (uint8_t)((fnv >> 8) & 0xFFu);
        out[8u + 4u * i + 2u] = (uint8_t)((fnv >> 16) & 0xFFu);
        out[8u + 4u * i + 3u] = (uint8_t)(fnv >> 24);
    }
    return mask;
}

int cl_serialize_slots(const char names[CL_SLOTS][CL_FILE_NAME_CAP],
                       char *out, size_t out_cap)
{
    size_t pos = 0u;
    for (int i = 0; i < CL_SLOTS; ++i) {
        const char *s = names[i];
        size_t l = strlen(s);
        if (l >= CL_FILE_NAME_CAP)
            l = 0;
        if (pos + l + 2u > out_cap)
            return 0;
        if (l > 0u)
            memcpy(out + pos, s, l);
        pos += l;
        out[pos++] = '\n';
    }
    out[pos] = '\0';
    return 1;
}

void cl_parse_slots(const char *text,
                    char names[CL_SLOTS][CL_FILE_NAME_CAP])
{
    for (int i = 0; i < CL_SLOTS; ++i)
        names[i][0] = '\0';
    if (!text)
        return;
    const char *p = text;
    for (int i = 0; i < CL_SLOTS && *p; ++i) {
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        if (l > 0u && p[l - 1u] == '\r')
            --l;
        while (l > 0u && (p[0] == ' ' || p[0] == '\t')) { ++p; --l; }
        while (l > 0u && (p[l - 1u] == ' ' || p[l - 1u] == '\t')) --l;
        if (l >= CL_FILE_NAME_CAP)
            l = 0u;
        if (l > 0u && !(l == 1u && p[0] == '-')) {
            memcpy(names[i], p, l);
            names[i][l] = '\0';
        }
        if (!nl)
            break;
        p = nl + 1;
    }
}
