/* SPDX-License-Identifier: MIT */
#ifndef PILOT_FN_H
#define PILOT_FN_H

#include "pilot_ui_fn.h"
#include <string.h>

/* Temporary native row handles never go on the card. */
enum { PILOT_FN_STOCK = 0, PILOT_FN_LIMIT = 255 };
enum { PILOT_FN_FIRST = 0x443, PILOT_FN_BANK = 12, PILOT_FN_COUNT = 24 };
#define PILOT_FN_FILE "fn-v2.bin"
#define PILOT_FN_LEGACY_FILE "fn-v1.bin"

typedef struct {
    char module[65];
    uint8_t id;
} PilotFnKey;

typedef struct {
    PilotFnKey slots[PILOT_FN_COUNT];
} PilotFnMap;

_Static_assert(sizeof(PilotFnMap) == 66 * PILOT_FN_COUNT, "Fn v2 file layout");

static inline int pilot_fn_valid(uint32_t id)
{
    return id < PILOT_FN_LIMIT;
}

static inline int pilot_fn_key_valid(const PilotFnKey *key)
{
    return pilot_fn_valid(key->id) && memchr(key->module, 0, sizeof(key->module)) &&
           !!key->module[0] == !!key->id;
}

static inline int pilot_fn_same(const PilotFnKey *a, const PilotFnKey *b)
{
    return a->id == b->id && !strcmp(a->module, b->module);
}

static inline PilotStatus pilot_fn_load(PilotFnMap *map, const PilotFileApi *file)
{
    *map = (PilotFnMap){0};
    if (!file || !file->read_bytes)
        return PILOT_STATUS_UNSUPPORTED;
    PilotFnMap next = {0};
    size_t n = 0;
    PilotStatus st = file->read_bytes(file, PILOT_FN_FILE, &next, sizeof(next), &n);
    if (st == PILOT_STATUS_NOT_FOUND) {
        /* Only the original five exports have a known v1 meaning. */
        static const PilotFnKey legacy[] = {
            [5] = {"pilot_utils.so", 1}, [6] = {"pilot_utils.so", 2},
            [7] = {"pilot_menu_ui.so", 1}, [8] = {"pilot_canvas.so", 1},
            [9] = {"pilot_video_modes.so", 1},
        };
        uint8_t ids[PILOT_FN_COUNT + 1];
        st = file->read_bytes(file, PILOT_FN_LEGACY_FILE, ids, sizeof(ids), &n);
        if (st != PILOT_STATUS_OK) return st;
        if (n != PILOT_FN_COUNT) return PILOT_STATUS_RANGE;
        for (size_t i = 0; i < n; ++i) {
            if (!ids[i]) continue;
            if (ids[i] >= sizeof(legacy) / sizeof(legacy[0]) || !legacy[ids[i]].id)
                return PILOT_STATUS_INVALID_ARGUMENT;
            next.slots[i] = legacy[ids[i]];
        }
    } else {
        if (st != PILOT_STATUS_OK) return st;
        if (n != sizeof(next)) return PILOT_STATUS_RANGE;
    }
    for (size_t i = 0; i < PILOT_FN_COUNT; ++i) {
        if (!pilot_fn_key_valid(&next.slots[i])) return PILOT_STATUS_INVALID_ARGUMENT;
        if (!next.slots[i].id) continue;
        for (size_t j = i - i % PILOT_FN_BANK; j < i; ++j)
            if (pilot_fn_same(&next.slots[i], &next.slots[j])) return PILOT_STATUS_CONFLICT;
    }
    *map = next;
    return PILOT_STATUS_OK;
}

/* Assign, clear, or move an existing binding within one shooting mode.
 * The Sony setting beneath a binding is left intact. */
static inline PilotStatus pilot_fn_assign(PilotFnMap *map, const PilotFileApi *file,
                                          uint32_t bkid, PilotFnKey key)
{
    uint32_t index = bkid - PILOT_FN_FIRST;
    if (index >= PILOT_FN_COUNT || !pilot_fn_key_valid(&key))
        return PILOT_STATUS_INVALID_ARGUMENT;
    if (!file || !file->write_bytes)
        return PILOT_STATUS_UNSUPPORTED;
    PilotFnMap next = *map;
    if (key.id) {
        size_t first = index / PILOT_FN_BANK * PILOT_FN_BANK;
        for (size_t i = first; i < first + PILOT_FN_BANK; ++i)
            if (pilot_fn_same(&next.slots[i], &key))
                next.slots[i] = map->slots[index];
    }
    next.slots[index] = key;
    if (!memcmp(next.slots, map->slots, sizeof(next.slots)))
        return PILOT_STATUS_OK;
    PilotStatus st = file->write_bytes(file, PILOT_FN_FILE, next.slots, sizeof(next.slots));
    if (st == PILOT_STATUS_OK)
        *map = next;
    return st;
}

static inline int pilot_fn_supports(const PilotUiOption *opt, unsigned bank)
{
    if (!opt || bank > 1 || (opt->kind != PILOT_UI_OPT_BOOL && opt->kind != PILOT_UI_OPT_ENUM))
        return 0;
    if (!opt->fn_id || (opt->fn_modes && !(opt->fn_modes & (1u << bank)))) return 0;
    if (!opt->on_change || !opt->label) return 0;
    return opt->kind == PILOT_UI_OPT_BOOL ||
        (opt->kind == PILOT_UI_OPT_ENUM && opt->choices && opt->choice_count &&
         opt->choice_count <= 16);
}

enum { PILOT_FN_CAPTION_MAX = 7 };

/* Keep the first letter, digits and consonants, including those beyond the
 * caption limit. Only shorten words when the whole label overflows. */
typedef struct {
    char full[16];
    char compact[PILOT_FN_CAPTION_MAX + 1];
    size_t len;
} PilotFnWord;

static inline size_t pilot_fn_words(char out[PILOT_FN_CAPTION_MAX + 1], const char *name)
{
    static const struct { const char *word, *abbr; } terms[] = {
        {"OPENGATE", "OG"}, {"CLASSIC", "CLS"}, {"CHROME", "CHR"},
        {"NEGATIVE", "NEG"}, {"NOSTALGIC", "NOS"}, {"SIMULATION", "SIM"},
        {"STANDARD", "STD"}, {"EXPOSURE", "EXP"}, {"TEMPERATURE", "TEMP"},
        {"SOFT", "SFT"},
    };
    PilotFnWord words[PILOT_FN_CAPTION_MAX] = {0};
    size_t count = 0, width = 0;
    const unsigned char *s = (const unsigned char *)name;
    while (count < PILOT_FN_CAPTION_MAX && *s && *s != '(') {
        if (*s == ' ' || *s == '\t') { ++s; continue; }
        PilotFnWord *w = &words[count];
        size_t short_len = 0;
        unsigned char prev = 0;
        while (*s && *s != '(' && *s != ' ' && *s != '\t') {
            unsigned char c = *s++;
            int decimal = c == '.' && prev >= '0' && prev <= '9' && *s >= '0' && *s <= '9';
            prev = c;
            if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            if (!(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && !decimal) continue;
            if (short_len < PILOT_FN_CAPTION_MAX && (!w->len || !strchr("AEIOU", c)))
                w->compact[short_len++] = c;
            if (w->len + 1 < sizeof(w->full)) w->full[w->len++] = c;
        }
        if (!w->len) continue;
        width += w->len + (count != 0);
        ++count;
    }
    if (width > PILOT_FN_CAPTION_MAX) {
        static const struct { const char *first, *second, *abbr; } phrases[] = {
            {"WHITE", "BALANCE", "WB"}, {"DYNAMIC", "RANGE", "DR"},
            {"OPEN", "GATE", "OG"},
        };
        for (size_t i = 1; i < count; ++i) {
            for (size_t j = 0; j < sizeof(phrases) / sizeof(phrases[0]); ++j) {
                if (strcmp(words[i-1].full, phrases[j].first) ||
                    strcmp(words[i].full, phrases[j].second)) continue;
                width -= words[i-1].len + 1 + words[i].len;
                strcpy(words[i-1].full, phrases[j].abbr);
                words[i-1].len = strlen(words[i-1].full);
                width += words[i-1].len;
                memmove(&words[i], &words[i+1], (count - i - 1) * sizeof(words[0]));
                --count;
                break;
            }
        }
    }
    if (width > PILOT_FN_CAPTION_MAX && count > 1) {
        for (size_t i = 0; i < count; ++i) {
            PilotFnWord *w = &words[i];
            for (size_t j = 0; j < sizeof(terms) / sizeof(terms[0]); ++j) {
                if (strcmp(w->full, terms[j].word)) continue;
                width -= w->len;
                strcpy(w->full, terms[j].abbr);
                w->len = strlen(w->full);
                width += w->len;
                break;
            }
        }
    }
    /* Prefer shortening the longest word. On ties keep the first one intact. */
    while (width > PILOT_FN_CAPTION_MAX) {
        PilotFnWord *best = NULL;
        for (size_t i = 0; i < count; ++i) {
            PilotFnWord *w = &words[i];
            if (strlen(w->compact) < w->len && (!best || w->len >= best->len))
                best = w;
        }
        if (!best) break;
        width -= best->len;
        strcpy(best->full, best->compact);
        best->len = strlen(best->full);
        width += best->len;
    }
    /* If even consonants overflow, reserve at least one initial per word. */
    size_t gap = count <= (PILOT_FN_CAPTION_MAX + 1) / 2;
    /* Drop spaces before losing a character from a code like 5.76K OG. */
    if (width > PILOT_FN_CAPTION_MAX && width - (count - 1) <= PILOT_FN_CAPTION_MAX)
        gap = 0;
    size_t n = 0;
    for (size_t i = 0; i < count; ++i) {
        if (i && gap) out[n++] = ' ';
        size_t room = PILOT_FN_CAPTION_MAX - n - (count - i - 1) * (1 + gap);
        size_t take = words[i].len < room ? words[i].len : room;
        memcpy(out + n, words[i].full, take);
        n += take;
    }
    return n;
}

static inline int pilot_fn_caption(char out[PILOT_FN_CAPTION_MAX + 1], const PilotUiOption *opt)
{
    if (!opt || !opt->fn_id) return 0;
    uint32_t value = (uint32_t)opt->value;
    const char *name;
    if (opt->kind == PILOT_UI_OPT_BOOL) name = value ? "ON" : "OFF";
    else if (opt->kind == PILOT_UI_OPT_ENUM && opt->choices && value < opt->choice_count)
        name = opt->choices[value];
    else return 0;
    /* The native grid needs short ASCII captions even for localized choices. */
    if (opt->fn_format == PILOT_FN_FORMAT_LANGUAGE)
        name = value == PILOT_UI_LANG_DE ? "DE" : value == PILOT_UI_LANG_ZH ? "ZH" : "EN";
    else if (opt->fn_format == PILOT_FN_FORMAT_MONITOR)
        name = value ? "ON" : "OFF";
    if (!name) return 0;
    size_t n = pilot_fn_words(out, name);
    if (!n) {
        out[n++] = '#';
        if (value >= 10) out[n++] = '0' + value / 10 % 10;
        out[n++] = '0' + value % 10;
    }
    out[n] = 0;
    return 1;
}

static inline int pilot_apply_choice(PilotUiOption *opt, uint32_t choice)
{
    if (!opt)
        return 0;
    if (opt->kind == PILOT_UI_OPT_BOOL && choice < 2)
        opt->value = !choice;
    else if (opt->kind == PILOT_UI_OPT_ENUM && choice < opt->choice_count)
        opt->value = (int32_t)choice;
    else
        return 0;
    if (opt->on_change)
        opt->on_change(opt, opt->user);
    return 1;
}
#endif
