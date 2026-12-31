/* Host unit tests for cl_core.c (pure .a7look parser and grid builder). */
#include "../cl_core.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *read_file(const char *path, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    assert(f && "open test fixture");
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1u);
    assert(buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    buf[sz] = 0;
    *len_out = (size_t)sz;
    return buf;
}

/* Build a minimal valid .a7look JSON with the supplied raw JSON for "name". */
static void make_doc(const char *raw_name_json, const char *table_b64,
                     char *out, size_t cap)
{
    snprintf(out, cap, "{\n  \"schema\": \"a7c2-creative-look/1\",\n"
                       "  \"validation\": {\"name\": \"NESTED_WRONG\"},\n"
                       "  \"name\": %s,\n  \"table_base64\": \"%s\"\n}\n",
             raw_name_json, table_b64);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "tests/data";
    char path[512], err[128], name[CL_FILTER_NAME_CAP];
    uint8_t table[CL_TABLE_BYTES];

    /* 1) Real downloaded samples from the C2 filter library. */
    snprintf(path, sizeof(path), "%s/CAH.a7look", dir);
    size_t n1 = 0;
    uint8_t *b1 = read_file(path, &n1);
    assert(cl_parse_a7look(b1, n1, name, sizeof(name), table, err, sizeof(err)) == 1);
    assert(strcmp(name, "Canon Autumn Hues") == 0);
    assert(name[0] != 0 && strcmp(name, "CAH") != 0);
    uint32_t fnv_cah = cl_fnv1a32(table, CL_TABLE_BYTES);
    free(b1);

    snprintf(path, sizeof(path), "%s/160NS-B-L.a7look", dir);
    size_t n2 = 0;
    uint8_t *b2 = read_file(path, &n2);
    assert(cl_parse_a7look(b2, n2, name, sizeof(name), table, err, sizeof(err)) == 1);
    assert(strcmp(name, "Elite Fuji Pro160NS B (linear)") == 0);
    uint32_t fnv_160 = cl_fnv1a32(table, CL_TABLE_BYTES);
    assert(fnv_160 != fnv_cah);
    free(b2);

    /* 2) A valid all-zero base64 table (1215 zero bytes = 1620 'A's). */
    char b64_zero[1621];
    memset(b64_zero, 'A', 1620);
    b64_zero[1620] = '\0';
    char doc[8192];

    /* Unicode escapes + UTF-8 BOM must decode to filter name, not nested name. */
    const char bom_doc[] =
        "\xEF\xBB\xBF{ \"validation\": { \"name\": \"WRONG\" },"
        " \"name\": \"\\u4f3d\\u7f57\\u7b2c1\\u53f7\","
        " \"table_base64\": \"%s\" }";
    (void)snprintf(doc, sizeof(doc), bom_doc, b64_zero);
    assert(cl_parse_a7look((const uint8_t *)doc, strlen(doc), name, sizeof(name),
                           table, err, sizeof(err)) == 1);
    assert(strcmp(name, "\xE4\xBC\xBD\xE7\xBD\x97\xE7\xAC\xAC""1\xE5\x8F\xB7") == 0);

    /* Escaped quote inside filter name. */
    make_doc("\"Caf\\\" Creme\"", b64_zero, doc, sizeof(doc));
    assert(cl_parse_a7look((const uint8_t *)doc, strlen(doc), name, sizeof(name),
                           table, err, sizeof(err)) == 1);
    assert(strcmp(name, "Caf\" Creme") == 0);

    /* Long UTF-8 name truncated safely at a UTF-8 boundary (<=63 bytes). */
    char long_name[300];
    size_t p = 0u;
    for (int i = 0; i < 40; ++i) {
        /* 3-byte UTF-8 char '一' = E4 B8 80 */
        long_name[p++] = (char)0xE4;
        long_name[p++] = (char)0xB8;
        long_name[p++] = (char)0x80;
    }
    long_name[p] = 0;
    char long_json[320];
    snprintf(long_json, sizeof(long_json), "\"%s\"", long_name);
    make_doc(long_json, b64_zero, doc, sizeof(doc));
    assert(cl_parse_a7look((const uint8_t *)doc, strlen(doc), name, sizeof(name),
                           table, err, sizeof(err)) == 1);
    assert(strlen(name) <= 63u && strlen(name) > 0u);
    assert(strlen(name) % 3u == 0u); /* complete 3-byte characters only */

    /* Control character in name must be rejected. */
    make_doc("\"Bad\\nName\"", b64_zero, doc, sizeof(doc));
    assert(cl_parse_a7look((const uint8_t *)doc, strlen(doc), name, sizeof(name),
                           table, err, sizeof(err)) == 0);

    /* Missing table_base64 must be rejected. */
    (void)snprintf(doc, sizeof(doc), "{\"name\":\"NoTable\"}");
    assert(cl_parse_a7look((const uint8_t *)doc, strlen(doc), name, sizeof(name),
                           table, err, sizeof(err)) == 0);

    /* Out-of-range int7 (+64 = 0x40) must be rejected like native.decode. */
    char b64_bad[1621];
    memcpy(b64_bad, b64_zero, sizeof(b64_zero));
    b64_bad[0] = 'Q'; /* 0x40.. in top byte -> 0x40 (64) */
    make_doc("\"BadRange\"", b64_bad, doc, sizeof(doc));
    assert(cl_parse_a7look((const uint8_t *)doc, strlen(doc), name, sizeof(name),
                           table, err, sizeof(err)) == 0);

    /* Filename rules */
    assert(cl_valid_a7look_filename("CAH.a7look"));
    assert(cl_valid_a7look_filename("Test.A7LOOK"));
    assert(!cl_valid_a7look_filename("bad.exe"));
    assert(!cl_valid_a7look_filename("a/b.a7look"));
    assert(!cl_valid_a7look_filename("../x.a7look"));

    /* 3) Grid image + FNV consistency with checker expectations. */
    uint8_t custom[CL_TABLE_BYTES];
    memset(custom, 0, sizeof(custom));
    custom[0] = 10u; custom[1214] = 0xFFu; /* -1 int7 */
    const uint8_t *slots_ptrs[CL_SLOTS] = { custom, NULL, NULL, NULL, NULL, custom };
    uint8_t img[CL_GRID_IMAGE_BYTES];
    uint32_t mask = cl_build_grid_image(slots_ptrs, img);
    assert(mask == ((1u << 0) | (1u << 5)));
    assert(img[0] == 0x41u && img[1] == 0x37u && img[2] == 0x4Cu && img[3] == 0x36u);
    assert(img[4] == 0x06u && img[5] == 0x00u);
    uint32_t expected_zero_fnv = 0xB3982747u; /* matches runtime-v1.json header */
    assert(cl_fnv1a32(NULL, 0) == 2166136261u);
    uint8_t zeros[CL_TABLE_BYTES] = {0};
    assert(cl_fnv1a32(zeros, sizeof(zeros)) == expected_zero_fnv);
    uint32_t got0 = (uint32_t)img[8] | ((uint32_t)img[9] << 8) | ((uint32_t)img[10] << 16) | ((uint32_t)img[11] << 24);
    uint32_t got1 = (uint32_t)img[12] | ((uint32_t)img[13] << 8) | ((uint32_t)img[14] << 16) | ((uint32_t)img[15] << 24);
    assert(got0 == cl_fnv1a32(custom, CL_TABLE_BYTES));
    assert(got1 == expected_zero_fnv);
    assert(memcmp(img + 32u, custom, CL_TABLE_BYTES) == 0);
    assert(memcmp(img + 32u + 5u * CL_TABLE_BYTES, custom, CL_TABLE_BYTES) == 0);

    /* All default -> mask 0 and canonical header identical to runtime-v1.json fl23 after */
    for (int i = 0; i < CL_SLOTS; ++i) slots_ptrs[i] = NULL;
    assert(cl_build_grid_image(slots_ptrs, img) == 0u);
    assert(img[0] == 0x41u && img[7] == 0x00u);

    /* 4) Slot persistence round-trip + malformed lines. */
    char snames[CL_SLOTS][CL_FILE_NAME_CAP] = {
        "CAH.a7look", "", "160NS-B-L.a7look", "", "", "Last.a7look"
    };
    char stext[1024];
    assert(cl_serialize_slots(snames, stext, sizeof(stext)) == 1);
    char back[CL_SLOTS][CL_FILE_NAME_CAP];
    cl_parse_slots(stext, back);
    for (int i = 0; i < CL_SLOTS; ++i)
        assert(strcmp(back[i], snames[i]) == 0);

    cl_parse_slots("a.a7look\r\n\r\n- \n", back);
    assert(strcmp(back[0], "a.a7look") == 0 && back[1][0] == 0 && back[2][0] == 0);

    /* 5) v2 schema detection + tail-window edit_native parsing. */
    {
        FILE *f = fopen("tests/data/CAH.a7look", "rb");
        assert(f);
        static uint8_t doc[200000];
        size_t dn = fread(doc, 1, sizeof(doc), f);
        fclose(f);
        assert(dn > 1000);
        assert(cl_a7look_is_v2(doc, dn) == 1);
        /* synthetic /1 schema */
        uint8_t *v1 = (uint8_t *)malloc(dn);
        memcpy(v1, doc, dn);
        uint8_t *hit = (uint8_t *)strstr((char *)v1, "-look/2");
        assert(hit);
        memcpy(hit, "-look/1", 7);
        assert(cl_a7look_is_v2(v1, dn) == 0);
        free(v1);
        /* tail parse: window starts inside menu_icon, far from doc start */
        const char *en = strstr((const char *)doc, "\"edit_native\"");
        assert(en);
        size_t en_off = (size_t)(en - (const char *)doc);
        size_t win_off = en_off > 512u ? en_off - 512u : 0u; /* window start != '{' */
        uint32_t ty[128];
        int16_t tc[96];
        int32_t tcc[8];
        int tr = cl_parse_edit_native_tail(doc + win_off, dn - win_off, ty, tc, tcc);
        assert(tr == 3);
        uint32_t ref[128];
        assert(cl_parse_gamma_y(doc, dn, ref) == 1);
        assert(memcmp(ty, ref, sizeof(ref)) == 0);
    }

    printf("test_creative_look_host: all assertions passed\n");
    return 0;
}
