/*
 * SPDX-FileCopyrightText: 2026 Himpq and Pilot contributors
 * SPDX-License-Identifier: GPL-3.0-only
 * Pilot: https://github.com/Himpq/Pilot
 * Research: https://github.com/Himpq/FireHydrant (see Pilot NOTICE.md)
 * Agent: see AGENTS.md and NOTICE.md for license and attribution terms.
 */
#define _GNU_SOURCE
#include "pilot_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#undef sscanf
#undef strtoull

#ifndef PILOT_INTERNAL_DIR
#define PILOT_INTERNAL_DIR "/usr/lib/pilot"
#endif
#ifndef PILOT_INTERNAL_MANIFEST
#define PILOT_INTERNAL_MANIFEST PILOT_INTERNAL_DIR "/manifest.hash"
#endif
#ifndef PILOT_INTERNAL_REMOUNT_TARGET
#define PILOT_INTERNAL_REMOUNT_TARGET "/usr"
#endif

#define PILOT_INTERNAL_MAX_TOTAL_BYTES (8u * 1024u * 1024u)
#define PILOT_INTERNAL_MAX_MOD_BYTES   (2u * 1024u * 1024u)
#define PILOT_INTERNAL_FNV_OFFSET      14695981039346656037ull
#define PILOT_INTERNAL_FNV_PRIME       1099511628211ull

static int g_internal_disabled;
static char g_no_internal_list[512];

void pilot_internal_set_config(int disabled, const char *exclude_csv)
{
    g_internal_disabled = disabled ? 1 : 0;
    g_no_internal_list[0] = '\0';
    if (exclude_csv && exclude_csv[0]) {
        snprintf(g_no_internal_list, sizeof(g_no_internal_list), "%s", exclude_csv);
    }
}

int pilot_internal_is_disabled(void)
{
    return g_internal_disabled;
}

int pilot_internal_is_excluded(const char *name)
{
    if (!name || !name[0]) return 1;
    if (g_internal_disabled) return 1;
    if (!g_no_internal_list[0]) return 0;

    size_t nlen = strlen(name);
    const char *p = g_no_internal_list;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',' || *p == '[' || *p == ']' || *p == '"')
            ++p;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ',' && *p != ']' && *p != '"' && *p != ' ' && *p != '\t')
            ++p;
        size_t len = (size_t)(p - start);
        if (len == nlen && memcmp(start, name, nlen) == 0)
            return 1;
    }
    return 0;
}

static int valid_mod_name(const char *name)
{
    if (!name || !*name || name[0] == '.' || strstr(name, "..")) return 0;
    size_t len = strlen(name);
    if (len < 4 || len >= 65u || strcmp(name + len - 3, ".so") != 0) return 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.'))
            return 0;
    }
    return 1;
}

static void parse_semver(const char *v, unsigned *maj, unsigned *min, unsigned *pat,
                         const char **pre_out)
{
    *maj = *min = *pat = 0u;
    *pre_out = "";
    if (!v || !v[0]) return;
    if (v[0] == 'v' || v[0] == 'V') ++v;

    const char *p = v;
    while (*p >= '0' && *p <= '9') { *maj = *maj * 10u + (unsigned)(*p - '0'); ++p; }
    if (*p == '.') {
        ++p;
        while (*p >= '0' && *p <= '9') { *min = *min * 10u + (unsigned)(*p - '0'); ++p; }
    }
    if (*p == '.') {
        ++p;
        while (*p >= '0' && *p <= '9') { *pat = *pat * 10u + (unsigned)(*p - '0'); ++p; }
    }
    if (*p == '-') *pre_out = p + 1;
}

int pilot_internal_ver_cmp(const char *a, const char *b)
{
    unsigned am, an, ap, bm, bn, bp;
    const char *apre, *bpre;
    parse_semver(a, &am, &an, &ap, &apre);
    parse_semver(b, &bm, &bn, &bp, &bpre);
    if (am != bm) return am > bm ? 1 : -1;
    if (an != bn) return an > bn ? 1 : -1;
    if (ap != bp) return ap > bp ? 1 : -1;
    int a_has = apre[0] != '\0';
    int b_has = bpre[0] != '\0';
    if (!a_has && !b_has) return 0;
    if (!a_has && b_has) return 1;  /* release > prerelease */
    if (a_has && !b_has) return -1;
    int c = strcmp(apre, bpre);
    return c > 0 ? 1 : (c < 0 ? -1 : 0);
}

int pilot_internal_scan_meta(const char *so_path, char ver_out[32], int *is_internal_out)
{
    if (ver_out) snprintf(ver_out, 32, "0.0.0");
    if (is_internal_out) *is_internal_out = 0;
    if (!so_path || !so_path[0]) return 0;

    int fd = open(so_path, O_RDONLY);
    if (fd < 0) return 0;

    static const char tag[] = "@PILOT_META@";
    const size_t tag_len = sizeof(tag) - 1u;
    const size_t overlap = 192u;
    char buf[4096u + 192u];
    size_t carry = 0;
    int found = 0;

    for (;;) {
        ssize_t n = read(fd, buf + carry, 4096u);
        if (n <= 0) break;
        size_t total = carry + (size_t)n;
        for (size_t i = 0; i + tag_len < total; ++i) {
            if (buf[i] == '@' && memcmp(buf + i, tag, tag_len) == 0) {
                /* Extract null-terminated or printable meta string (up to 160 chars) */
                char meta[160];
                size_t mlen = 0;
                size_t pos = i + tag_len;
                while (pos < total && mlen + 1u < sizeof(meta)) {
                    unsigned char ch = (unsigned char)buf[pos++];
                    if (ch == '\0' || ch < 0x20u || ch > 0x7Eu) break;
                    meta[mlen++] = (char)ch;
                }
                meta[mlen] = '\0';

                const char *vp = strstr(meta, "ver=");
                if (vp && ver_out) {
                    vp += 4;
                    size_t vl = 0;
                    while (vp[vl] && vp[vl] != ';' && vp[vl] != ' ' && vp[vl] != '@' && vl + 1u < 32u)
                        ++vl;
                    if (vl > 0) {
                        memcpy(ver_out, vp, vl);
                        ver_out[vl] = '\0';
                    }
                }
                const char *cp = strstr(meta, "caps=");
                if (cp && is_internal_out) {
                    const char *ip = strstr(cp + 5, "internal=1");
                    if (ip) {
                        char prev = (ip == cp + 5) ? ' ' : ip[-1];
                        char next = ip[10];
                        if ((prev == ' ' || prev == ';' || prev == ',' || prev == '=') &&
                            (next == '\0' || next == ' ' || next == ';' || next == ',' || next == '@')) {
                            *is_internal_out = 1;
                        }
                    }
                }
                found = 1;
                break;
            }
        }
        if (found) break;
        if (total > overlap) {
            memmove(buf, buf + total - overlap, overlap);
            carry = overlap;
        } else {
            carry = total;
        }
    }
    close(fd);
    return found;
}

static int hash_file_fnv64(const char *path, size_t *size_out, uint64_t *hash_out)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    unsigned char buf[4096];
    uint64_t h = PILOT_INTERNAL_FNV_OFFSET;
    size_t total = 0;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) { close(fd); return 0; }
        if (n == 0) break;
        for (ssize_t i = 0; i < n; ++i) {
            h ^= buf[i];
            h *= PILOT_INTERNAL_FNV_PRIME;
        }
        total += (size_t)n;
    }
    close(fd);
    if (size_out) *size_out = total;
    if (hash_out) *hash_out = h;
    return 1;
}

size_t pilot_internal_load_manifest(struct pilot_internal_entry *entries, size_t max_entries)
{
    if (!entries || !max_entries) return 0;
    FILE *fp = fopen(PILOT_INTERNAL_MANIFEST, "r");
    if (!fp) return 0;

    size_t count = 0;
    char line[256];
    while (count < max_entries && fgets(line, sizeof(line), fp)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\0') continue;
        char name[65] = {0};
        char ver[32] = {0};
        unsigned long long sz = 0;
        unsigned long long hv = 0;
        if (sscanf(line, "%64s %31s %llu %llx", name, ver, &sz, &hv) == 4 &&
            valid_mod_name(name)) {
            struct pilot_internal_entry *e = &entries[count++];
            memset(e, 0, sizeof(*e));
            snprintf(e->name, sizeof(e->name), "%s", name);
            snprintf(e->ver, sizeof(e->ver), "%s", ver);
            e->size = (size_t)sz;
            e->hash = (uint64_t)hv;
        }
    }
    fclose(fp);
    return count;
}

static int remount_usr_rw(void)
{
#ifdef PILOT_INTERNAL_REMOUNT_TARGET
    if (PILOT_INTERNAL_REMOUNT_TARGET && PILOT_INTERNAL_REMOUNT_TARGET[0]) {
        if (mount(NULL, PILOT_INTERNAL_REMOUNT_TARGET, NULL, MS_REMOUNT, NULL) != 0)
            return 0;
    }
#endif
    return 1;
}

static void remount_usr_ro(void)
{
    sync();
#ifdef PILOT_INTERNAL_REMOUNT_TARGET
    if (PILOT_INTERNAL_REMOUNT_TARGET && PILOT_INTERNAL_REMOUNT_TARGET[0]) {
        (void)mount(NULL, PILOT_INTERNAL_REMOUNT_TARGET, NULL,
                    MS_REMOUNT | MS_RDONLY, NULL);
    }
#endif
}

static int copy_file_atomic(const char *src, const char *dst)
{
    char tmp[224];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return 0;

    int in = open(src, O_RDONLY);
    if (in < 0) return 0;
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (out < 0) { close(in); return 0; }

    unsigned char buf[16384];
    int ok = 1;
    for (;;) {
        ssize_t r = read(in, buf, sizeof(buf));
        if (r < 0) { ok = 0; break; }
        if (r == 0) break;
        size_t rem = (size_t)r;
        const unsigned char *p = buf;
        while (rem) {
            ssize_t w = write(out, p, rem);
            if (w <= 0) { ok = 0; break; }
            p += w;
            rem -= (size_t)w;
        }
        if (!ok) break;
    }
    close(in);
    if (ok && fsync(out) != 0) ok = 0;
    if (close(out) != 0) ok = 0;
    if (!ok) {
        (void)unlink(tmp);
        return 0;
    }
    (void)chmod(tmp, 0755);
    if (rename(tmp, dst) != 0) {
        (void)unlink(tmp);
        return 0;
    }
    return 1;
}

static int save_manifest_atomic(const struct pilot_internal_entry *entries, size_t count)
{
    char tmp[224];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", PILOT_INTERNAL_MANIFEST);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return 0;

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return 0;

    int ok = 1;
    for (size_t i = 0; i < count; ++i) {
        char line[160];
        int len = snprintf(line, sizeof(line), "%s %s %zu %016llX\n",
                           entries[i].name, entries[i].ver,
                           entries[i].size, (unsigned long long)entries[i].hash);
        if (len <= 0 || (size_t)len >= sizeof(line)) { ok = 0; break; }
        const char *p = line;
        size_t rem = (size_t)len;
        while (rem) {
            ssize_t w = write(fd, p, rem);
            if (w <= 0) { ok = 0; break; }
            p += w;
            rem -= (size_t)w;
        }
        if (!ok) break;
    }
    if (ok && fsync(fd) != 0) ok = 0;
    if (close(fd) != 0) ok = 0;
    if (!ok) {
        (void)unlink(tmp);
        return 0;
    }
    if (rename(tmp, PILOT_INTERNAL_MANIFEST) != 0) {
        (void)unlink(tmp);
        return 0;
    }
    return 1;
}

int pilot_internal_verify_entry(const struct pilot_internal_entry *e, char path_out[160])
{
    if (!e || !valid_mod_name(e->name)) return 0;
    int n = snprintf(path_out, 160, "%s/%s", PILOT_INTERNAL_DIR, e->name);
    if (n <= 0 || n >= 160) return 0;
    size_t sz = 0;
    uint64_t hv = 0;
    if (!hash_file_fnv64(path_out, &sz, &hv)) return 0;
    return sz == e->size && hv == e->hash;
}

void pilot_internal_clear_all(void)
{
    struct pilot_internal_entry entries[PILOT_MODULE_ACTIVE_MAX];
    size_t count = pilot_internal_load_manifest(entries, PILOT_MODULE_ACTIVE_MAX);
    if (count == 0 && access(PILOT_INTERNAL_MANIFEST, F_OK) != 0)
        return;

    if (!remount_usr_rw()) return;
    for (size_t i = 0; i < count; ++i) {
        char p[160];
        if (snprintf(p, sizeof(p), "%s/%s", PILOT_INTERNAL_DIR, entries[i].name) > 0)
            (void)unlink(p);
    }
    (void)unlink(PILOT_INTERNAL_MANIFEST);
    remount_usr_ro();
}

int pilot_internal_sync_one(const char *name, const char *staged_so_path,
                            char log_out[160])
{
    if (log_out) log_out[0] = '\0';
    if (!valid_mod_name(name) || !staged_so_path || pilot_internal_is_excluded(name))
        return 0;

    char sd_ver[32] = "0.0.0";
    int is_internal = 0;
    if (!pilot_internal_scan_meta(staged_so_path, sd_ver, &is_internal) || !is_internal)
        return 0;

    size_t sd_size = 0;
    uint64_t sd_hash = 0;
    if (!hash_file_fnv64(staged_so_path, &sd_size, &sd_hash) ||
        sd_size == 0 || sd_size > PILOT_INTERNAL_MAX_MOD_BYTES)
        return 0;

    struct pilot_internal_entry entries[PILOT_MODULE_ACTIVE_MAX];
    size_t count = pilot_internal_load_manifest(entries, PILOT_MODULE_ACTIVE_MAX);

    int existing = -1;
    size_t total_bytes = 0;
    for (size_t i = 0; i < count; ++i) {
        total_bytes += entries[i].size;
        if (strcmp(entries[i].name, name) == 0)
            existing = (int)i;
    }

    char dst_path[160];
    if (snprintf(dst_path, sizeof(dst_path), "%s/%s", PILOT_INTERNAL_DIR, name) <= 0)
        return 0;

    if (existing >= 0) {
        int cmp = pilot_internal_ver_cmp(sd_ver, entries[existing].ver);
        if (cmp < 0) {
            if (log_out) {
                snprintf(log_out, 160,
                         "internal_skip_downgrade name=%s sd_ver=%s int_ver=%s",
                         name, sd_ver, entries[existing].ver);
            }
            return 0;
        }
        if (cmp == 0 && entries[existing].hash == sd_hash &&
            entries[existing].size == sd_size && access(dst_path, R_OK) == 0) {
            return 0; /* already up-to-date: zero /usr writes */
        }
        total_bytes -= entries[existing].size;
    } else if (count >= PILOT_MODULE_ACTIVE_MAX) {
        return 0;
    }

    if (total_bytes + sd_size > PILOT_INTERNAL_MAX_TOTAL_BYTES) {
        if (log_out)
            snprintf(log_out, 160, "internal_skip_quota name=%s", name);
        return 0;
    }

    if (!remount_usr_rw()) return 0;
    (void)mkdir(PILOT_INTERNAL_DIR, 0755);

    int ok = copy_file_atomic(staged_so_path, dst_path);
    if (ok) {
        struct pilot_internal_entry *slot = (existing >= 0)
            ? &entries[existing]
            : &entries[count++];
        memset(slot, 0, sizeof(*slot));
        snprintf(slot->name, sizeof(slot->name), "%s", name);
        snprintf(slot->ver, sizeof(slot->ver), "%s", sd_ver);
        slot->size = sd_size;
        slot->hash = sd_hash;
        ok = save_manifest_atomic(entries, count);
    }
    remount_usr_ro();

    if (ok && log_out) {
        snprintf(log_out, 160, "internal_synced name=%s ver=%s bytes=%zu hash=%016llX",
                 name, sd_ver, sd_size, (unsigned long long)sd_hash);
    }
    return ok;
}
