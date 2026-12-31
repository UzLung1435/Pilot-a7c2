#define _GNU_SOURCE
#include "video_mode_patches.h"
#include "og_ddx.h"
#include "cp_targets/cp_target_a6700_fw200.h"

#include <fcntl.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define VMOD_PATCH_MAX_BYTES        256u
#define VMOD_CP_PCIDMA_START        0x011D8000u
#define VMOD_CP_FLUSH_MIN_VA        0x00108000u
#define VMOD_CP_FLUSH_MAX_VA        0x08000000u
#define VMOD_CP_DCACHE_LINE         64u
#define VMOD_CP_DCACHE_COALESCE_GAP 256u

/* Thumb-2 CP scratch stub (0x00C12FC0, 48 B): chains orig 0x005D5B90, then
 * calls Sony RTOS dcache_clean_inval_range(0x019DF78C, va, len) @ 0x006106B0
 * twice (DCCIMVAC, 64B cache line, DSB/ISB). */
static const uint8_t kVmodCpDcacheFlushStub[48] = {
    0x1Fu, 0xB5u,                         /* push {r0, r1, r2, r3, r4, lr} */
    0x45u, 0xF6u, 0x90u, 0x33u,           /* movw r3, #0x5b90 */
    0xC0u, 0xF2u, 0x5Du, 0x03u,           /* movt r3, #0x005d */
    0x98u, 0x47u,                         /* blx  r3 */
    0x04u, 0x4Cu,                         /* ldr  r4, [pc, #0x10] -> +32 (0x006106B0) */
    0x05u, 0x48u,                         /* ldr  r0, [pc, #0x14] -> +36 (0x019DF78C) */
    0x05u, 0x49u,                         /* ldr  r1, [pc, #0x14] -> +40 (va) */
    0x06u, 0x4Au,                         /* ldr  r2, [pc, #0x18] -> +44 (len) */
    0xA0u, 0x47u,                         /* blx  r4 */
    0x03u, 0x48u,                         /* ldr  r0, [pc, #0x0c] -> +36 (0x019DF78C) */
    0x03u, 0x49u,                         /* ldr  r1, [pc, #0x0c] -> +40 (va) */
    0x04u, 0x4Au,                         /* ldr  r2, [pc, #0x10] -> +44 (len) */
    0xA0u, 0x47u,                         /* blx  r4 */
    0x1Fu, 0xBDu,                         /* pop  {r0, r1, r2, r3, r4, pc} */
    0xB0u, 0x06u, 0x61u, 0x00u,           /* +32: 0x006106B0 */
    0x8Cu, 0xF7u, 0x9Du, 0x01u,           /* +36: 0x019DF78C */
    0x00u, 0x00u, 0x00u, 0x00u,           /* +40: va */
    0x00u, 0x00u, 0x00u, 0x00u,           /* +44: len */
};

enum PatchRegion { PATCH_AP, PATCH_AVCAM, PATCH_CP };

struct PatchWrite {
    uint64_t address;
    enum PatchRegion region;
    int protection;
    size_t len;
    uint8_t before[VMOD_PATCH_MAX_BYTES];
    uint8_t after[VMOD_PATCH_MAX_BYTES];
};

/* Only the video mode worker can open a journal or write mode tables. */
static const PilotApi *journal_api;
static struct PatchWrite *journal;
static size_t journal_count;
static size_t journal_flushed_count;
static size_t journal_capacity;
static int uncertain_cp_write;

static int compare_cp_span(const void *a, const void *b) {
    const VmodCpSpan *sa = (const VmodCpSpan *)a;
    const VmodCpSpan *sb = (const VmodCpSpan *)b;
    if (sa->start_va != sb->start_va)
        return (sa->start_va > sb->start_va) - (sa->start_va < sb->start_va);
    return (sa->end_va > sb->end_va) - (sa->end_va < sb->end_va);
}

static size_t coalesce_cp_spans(VmodCpSpan *spans, size_t count) {
    if (count == 0u)
        return 0u;
    qsort(spans, count, sizeof(*spans), compare_cp_span);
    size_t out = 0u;
    for (size_t i = 0u; i < count; ++i) {
        uint32_t s = spans[i].start_va & ~(VMOD_CP_DCACHE_LINE - 1u);
        uint32_t e = (spans[i].end_va + (VMOD_CP_DCACHE_LINE - 1u)) & ~(VMOD_CP_DCACHE_LINE - 1u);
        if (s >= e || s < VMOD_CP_FLUSH_MIN_VA || e > VMOD_CP_FLUSH_MAX_VA)
            continue;
        if (out > 0u && s <= spans[out - 1u].end_va + VMOD_CP_DCACHE_COALESCE_GAP) {
            if (e > spans[out - 1u].end_va)
                spans[out - 1u].end_va = e;
        } else {
            spans[out].start_va = s;
            spans[out].end_va = e;
            ++out;
        }
    }
    return out;
}

static int run_cp_dcache_flush_locked(const PilotApi *api, uint32_t start_va, uint32_t end_va) {
    const PilotCpTargetConfig *cfg = &kPilotCpTarget_a6700_fw200;
    const PilotCpMemApi *cp = api ? api->cp_mem : NULL;
    if (!cp || !cp->read || !cp->patch)
        return 0;
    if (start_va >= end_va || start_va < VMOD_CP_FLUSH_MIN_VA || end_va > VMOD_CP_FLUSH_MAX_VA)
        return 0;

    uint8_t stub[sizeof(kVmodCpDcacheFlushStub)];
    uint8_t zeros[sizeof(kVmodCpDcacheFlushStub)];
    memcpy(stub, kVmodCpDcacheFlushStub, sizeof(stub));
    memset(zeros, 0, sizeof(zeros));
    pilot_cpmem_wr_le32(stub + 40u, start_va);
    pilot_cpmem_wr_le32(stub + 44u, end_va - start_va);

    if (cp->patch((uint64_t)cfg->uipc_scratch_va, zeros, stub, sizeof(stub)) != PILOT_STATUS_OK)
        return 0;

    PilotStatus rc = cp->patch((uint64_t)cfg->trigger_site_va,
                               cfg->trigger_orig_bytes,
                               cfg->trigger_patch_bytes, 4u);
    int trigger_restored = 0;
    if (rc == PILOT_STATUS_OK) {
        if (cp->patch((uint64_t)cfg->trigger_site_va,
                      cfg->trigger_patch_bytes,
                      cfg->trigger_orig_bytes, 4u) == PILOT_STATUS_OK) {
            trigger_restored = 1;
        } else {
            uint8_t cur4[4] = {0};
            if (cp->read((uint64_t)cfg->trigger_site_va, cur4, sizeof(cur4)) == PILOT_STATUS_OK &&
                memcmp(cur4, cfg->trigger_orig_bytes, sizeof(cur4)) == 0)
                trigger_restored = 1;
        }
    } else {
        uint8_t cur4[4] = {0};
        if (cp->read((uint64_t)cfg->trigger_site_va, cur4, sizeof(cur4)) == PILOT_STATUS_OK) {
            if (memcmp(cur4, cfg->trigger_orig_bytes, sizeof(cur4)) == 0) {
                trigger_restored = 1;
            } else if (memcmp(cur4, cfg->trigger_patch_bytes, sizeof(cur4)) == 0) {
                if (cp->patch((uint64_t)cfg->trigger_site_va,
                              cfg->trigger_patch_bytes,
                              cfg->trigger_orig_bytes, 4u) == PILOT_STATUS_OK)
                    trigger_restored = 1;
            }
        }
    }

    /* Never zero uipc_scratch_va unless trigger_site_va is confirmed restored to orig. */
    if (trigger_restored)
        (void)cp->patch((uint64_t)cfg->uipc_scratch_va, stub, zeros, sizeof(stub));

    return (rc == PILOT_STATUS_OK && trigger_restored) ? 1 : 0;
}

int vmod_cp_lock_acquire(int *fd_out) {
    (void)mkdir("/tmp_wbshd", 0755);
    (void)mkdir("/tmp_wbshd/pilot", 0755);
    return pilot_cpmem_lock_acquire(fd_out);
}

void vmod_cp_lock_release(int fd) {
    pilot_cpmem_lock_release(fd);
}

static int run_cp_icache_flush_locked(const PilotApi *api) {
    const PilotCpTargetConfig *cfg = &kPilotCpTarget_a6700_fw200;
    const PilotCpMemApi *cp = api ? api->cp_mem : NULL;
    uint8_t zeros[64];
    uint8_t hook[4];

    if (!cp || !cp->read || !cp->patch)
        return 0;
    if (!cfg->icache_flush_stub_bytes || cfg->icache_flush_stub_len == 0u ||
        cfg->icache_flush_stub_len > sizeof(zeros) ||
        cfg->icache_flush_stub_len > cfg->uipc_scratch_size)
        return 0;
    if (pilot_cpmem_encode_thumb2_branch(cfg->trigger_site_va, cfg->uipc_scratch_va, 1, hook) != 0)
        return 0;

    memset(zeros, 0, cfg->icache_flush_stub_len);
    if (cp->patch((uint64_t)cfg->uipc_scratch_va, zeros,
                  cfg->icache_flush_stub_bytes, cfg->icache_flush_stub_len) != PILOT_STATUS_OK)
        return 0;

    PilotStatus rc = cp->patch((uint64_t)cfg->trigger_site_va,
                               cfg->trigger_orig_bytes, hook, sizeof(hook));
    int trigger_restored = 0;
    if (rc == PILOT_STATUS_OK) {
        if (cp->patch((uint64_t)cfg->trigger_site_va,
                      hook, cfg->trigger_orig_bytes, sizeof(hook)) == PILOT_STATUS_OK) {
            trigger_restored = 1;
        } else {
            uint8_t cur4[4] = {0};
            if (cp->read((uint64_t)cfg->trigger_site_va, cur4, sizeof(cur4)) == PILOT_STATUS_OK &&
                memcmp(cur4, cfg->trigger_orig_bytes, sizeof(cur4)) == 0)
                trigger_restored = 1;
        }
    } else {
        uint8_t cur4[4] = {0};
        if (cp->read((uint64_t)cfg->trigger_site_va, cur4, sizeof(cur4)) == PILOT_STATUS_OK) {
            if (memcmp(cur4, cfg->trigger_orig_bytes, sizeof(cur4)) == 0) {
                trigger_restored = 1;
            } else if (memcmp(cur4, hook, sizeof(hook)) == 0) {
                if (cp->patch((uint64_t)cfg->trigger_site_va,
                              hook, cfg->trigger_orig_bytes, sizeof(hook)) == PILOT_STATUS_OK)
                    trigger_restored = 1;
            }
        }
    }

    if (trigger_restored)
        (void)cp->patch((uint64_t)cfg->uipc_scratch_va,
                        cfg->icache_flush_stub_bytes, zeros, cfg->icache_flush_stub_len);

    return (rc == PILOT_STATUS_OK && trigger_restored) ? 1 : 0;
}

int vmod_cp_flush_icache_locked(const PilotApi *api) {
    return run_cp_icache_flush_locked(api);
}

int vmod_cp_dcache_flush_range_locked(const PilotApi *api, uint32_t start_va, uint32_t end_va) {
    VmodCpSpan span = { start_va, end_va };
    size_t n = coalesce_cp_spans(&span, 1u);
    if (n == 0u)
        return 1;
    return run_cp_dcache_flush_locked(api, span.start_va, span.end_va);
}

int vmod_cp_dcache_flush_spans(const PilotApi *api, const VmodCpSpan *spans, size_t count) {
    if (!api || !spans || count == 0u)
        return 1;
    VmodCpSpan stack_buf[32];
    VmodCpSpan *work = (count <= 32u) ? stack_buf : malloc(count * sizeof(*work));
    if (!work)
        return 0;
    memcpy(work, spans, count * sizeof(*work));
    size_t n = coalesce_cp_spans(work, count);
    if (n == 0u) {
        if (work != stack_buf) free(work);
        return 1;
    }

    int lock_fd = -1;
    if (vmod_cp_lock_acquire(&lock_fd) != 0) {
        if (work != stack_buf) free(work);
        return 0;
    }
    int ok = 1;
    for (size_t i = 0u; i < n; ++i) {
        if (!run_cp_dcache_flush_locked(api, work[i].start_va, work[i].end_va)) {
            ok = 0;
            break;
        }
    }
    vmod_cp_lock_release(lock_fd);
    if (work != stack_buf) free(work);
    return ok;
}

int vmod_cp_dcache_flush_range(const PilotApi *api, uint32_t start_va, uint32_t end_va) {
    VmodCpSpan span = { start_va, end_va };
    return vmod_cp_dcache_flush_spans(api, &span, 1u);
}

static int flush_journal_cp_range(size_t from_idx, size_t to_idx, const char *phase) {
    if (!journal_api || from_idx >= to_idx)
        return 1;
    size_t n_cp = 0u;
    for (size_t i = from_idx; i < to_idx; ++i) {
        if (journal[i].region == PATCH_CP &&
            journal[i].address >= VMOD_CP_PCIDMA_START &&
            journal[i].address < VMOD_CP_FLUSH_MAX_VA &&
            journal[i].len > 0u)
            ++n_cp;
    }
    if (n_cp == 0u)
        return 1;

    VmodCpSpan *spans = malloc(n_cp * sizeof(*spans));
    if (!spans) {
        pm_emit_log(journal_api, "VMOD_CP_DCACHE err=ALLOC_FAIL");
        return 0;
    }
    size_t k = 0u;
    for (size_t i = from_idx; i < to_idx; ++i) {
        if (journal[i].region == PATCH_CP &&
            journal[i].address >= VMOD_CP_PCIDMA_START &&
            journal[i].address < VMOD_CP_FLUSH_MAX_VA &&
            journal[i].len > 0u) {
            spans[k].start_va = (uint32_t)journal[i].address;
            spans[k].end_va = (uint32_t)(journal[i].address + journal[i].len);
            ++k;
        }
    }

    size_t n = coalesce_cp_spans(spans, k);
    uint32_t total_bytes = 0u;
    for (size_t i = 0u; i < n; ++i)
        total_bytes += spans[i].end_va - spans[i].start_va;

    int ok = 1;
    if (n > 0u) {
        int lock_fd = -1;
        if (vmod_cp_lock_acquire(&lock_fd) != 0) {
            ok = 0;
        } else {
            for (size_t i = 0u; i < n; ++i) {
                if (!run_cp_dcache_flush_locked(journal_api, spans[i].start_va, spans[i].end_va)) {
                    ok = 0;
                    break;
                }
            }
            vmod_cp_lock_release(lock_fd);
        }
    }
    free(spans);

    char line[112];
    snprintf(line, sizeof(line), "VMOD_CP_DCACHE phase=%s spans=%zu bytes=%u ok=%d",
             phase ? phase : "commit", n, total_bytes, ok);
    pm_emit_log(journal_api, line);
    return ok;
}

void vmod_patch_begin(const PilotApi *api) {
    journal_api = api;
    journal_count = 0;
    journal_flushed_count = 0;
    uncertain_cp_write = 0;
}

size_t vmod_patch_checkpoint(void) {
    return journal_count;
}

int vmod_patch_flush_cp_dcache(const char *phase) {
    if (uncertain_cp_write)
        return 0;
    if (journal_flushed_count >= journal_count)
        return 1;
    int ok = flush_journal_cp_range(journal_flushed_count, journal_count, phase);
    if (ok)
        journal_flushed_count = journal_count;
    return ok;
}

void vmod_patch_end(void) {
    if (!uncertain_cp_write && journal_flushed_count < journal_count)
        (void)vmod_patch_flush_cp_dcache("commit");
    if (!uncertain_cp_write) vmod_ddx_finish(journal_api);
    free(journal);
    journal = NULL;
    journal_count = 0;
    journal_flushed_count = 0;
    journal_capacity = 0;
    journal_api = NULL;
}

static int record_write(enum PatchRegion region, uint64_t address, int protection,
                        const uint8_t *before, const uint8_t *after, size_t len) {
    if (!journal_api || len == 0 || len > VMOD_PATCH_MAX_BYTES)
        return 0;
    if (journal_count == journal_capacity) {
        size_t capacity = journal_capacity ? journal_capacity * 2u : 128u;
        struct PatchWrite *entries = realloc(journal, capacity * sizeof(*journal));
        if (!entries) {
            pm_emit_log(journal_api, "VMOD_PATCH_LOG_ALLOC_FAIL");
            return 0;
        }
        journal = entries;
        journal_capacity = capacity;
    }
    struct PatchWrite *entry = &journal[journal_count++];
    entry->address = address;
    entry->region = region;
    entry->protection = protection;
    entry->len = len;
    memcpy(entry->before, before, len);
    memcpy(entry->after, after, len);
    return 1;
}

static int write_ap(uint64_t address, const uint8_t *bytes, size_t len, int protection) {
    uint8_t *dst = (uint8_t *)(uintptr_t)address;
    uint64_t page = address & ~(PM_PAGE_SIZE - 1ULL);
    size_t span = (size_t)((address - page + len + PM_PAGE_SIZE - 1u) & ~(PM_PAGE_SIZE - 1ULL));
    if (mprotect((void *)(uintptr_t)page, span, protection | PROT_WRITE) != 0)
        return 0;
    memcpy(dst, bytes, len);
    __builtin___clear_cache((char *)dst, (char *)dst + len);
    int restored = mprotect((void *)(uintptr_t)page, span, protection) == 0;
    return restored && memcmp(dst, bytes, len) == 0;
}

static int read_avcam(int fd, uint64_t address, uint8_t *bytes, size_t len) {
    return pread(fd, bytes, len, (off_t)address) == (ssize_t)len;
}

static int write_avcam(int fd, uint64_t address, const uint8_t *bytes, size_t len) {
    uint64_t page = address & ~(PM_PAGE_SIZE - 1ULL);
    size_t offset = (size_t)(address - page);
    size_t span = (offset + len > PM_PAGE_SIZE) ? 2u * PM_PAGE_SIZE : PM_PAGE_SIZE;
    void *map = mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)page);
    if (map == MAP_FAILED)
        return 0;
    uint8_t *dst = (uint8_t *)map + offset;
    memcpy(dst, bytes, len);
    pm_dcache_clean_inval(dst, len);
    munmap(map, span);
    uint8_t readback[VMOD_PATCH_MAX_BYTES];
    return read_avcam(fd, address, readback, len) && memcmp(readback, bytes, len) == 0;
}

int vmod_patch_ap(uint64_t address, const uint8_t *after, size_t len, int protection) {
    const uint8_t *before = (const uint8_t *)(uintptr_t)address;
    return record_write(PATCH_AP, address, protection, before, after, len) &&
           write_ap(address, after, len, protection);
}

int vmod_patch_avcam(int fd, uint64_t address, const uint8_t *after, size_t len) {
    uint8_t before[VMOD_PATCH_MAX_BYTES];
    if (len == 0 || len > sizeof(before) || !read_avcam(fd, address, before, len))
        return 0;
    if (memcmp(before, after, len) == 0)
        return 1;
    return record_write(PATCH_AVCAM, address, 0, before, after, len) &&
           write_avcam(fd, address, after, len);
}

int vmod_patch_avcam_mapped(uint8_t *dst, uint64_t address, const uint8_t *after, size_t len) {
    if (!record_write(PATCH_AVCAM, address, 0, dst, after, len))
        return 0;
    const struct PatchWrite *entry = &journal[journal_count - 1u];
    for (size_t i = 0; i < len; ++i) {
        if (entry->before[i] != after[i])
            dst[i] = after[i];
    }
    pm_dcache_clean_inval(dst, len);
    return memcmp(dst, after, len) == 0;
}

PilotStatus vmod_patch_cp(uint64_t address, const uint8_t *expected, const uint8_t *after,
                          size_t len, int code, uint32_t *applied, uint32_t *skipped) {
    if (!journal_api || !journal_api->cp_mem || !journal_api->cp_mem->read || !journal_api->cp_mem->patch)
        return PILOT_STATUS_UNSUPPORTED;
    uint8_t before[VMOD_PATCH_MAX_BYTES], readback[VMOD_PATCH_MAX_BYTES];
    if (len == 0 || len > sizeof(before))
        return PILOT_STATUS_RANGE;
    const PilotCpMemApi *cp = journal_api->cp_mem;
    int lock_fd = -1;
    if (vmod_cp_lock_acquire(&lock_fd) != 0)
        return PILOT_STATUS_SYSTEM;
    PilotStatus rc = cp->read(address, before, len);
    if (rc != PILOT_STATUS_OK) {
        vmod_cp_lock_release(lock_fd);
        return rc;
    }
    if (memcmp(before, after, len) == 0) {
        vmod_cp_lock_release(lock_fd);
        if (skipped) ++*skipped;
        return PILOT_STATUS_OK;
    }
    if (expected && memcmp(before, expected, len) != 0) {
        vmod_cp_lock_release(lock_fd);
        return PILOT_STATUS_CONFLICT;
    }
    if (!record_write(PATCH_CP, address, 0, before, after, len)) {
        vmod_cp_lock_release(lock_fd);
        return PILOT_STATUS_SYSTEM;
    }
    rc = cp->patch(address, before, after, len);
    /* An unacknowledged code write can still be pending in CP's queue. */
    if (code && rc == PILOT_STATUS_IO)
        uncertain_cp_write = 1;
    if (rc != PILOT_STATUS_OK) {
        vmod_cp_lock_release(lock_fd);
        return rc;
    }
    if (cp->read(address, readback, len) != PILOT_STATUS_OK || memcmp(readback, after, len) != 0) {
        vmod_cp_lock_release(lock_fd);
        return PILOT_STATUS_IO;
    }
    vmod_cp_lock_release(lock_fd);
    if (applied) ++*applied;
    return PILOT_STATUS_OK;
}

static int restore_write(const struct PatchWrite *entry, int fd) {
    uint8_t current[VMOD_PATCH_MAX_BYTES], restored[VMOD_PATCH_MAX_BYTES];
    size_t len = entry->len;
    uint64_t address = entry->address;
    const PilotCpMemApi *cp = journal_api->cp_mem;
    if (entry->region == PATCH_AP)
        memcpy(current, (const void *)(uintptr_t)address, len);
    else if (entry->region == PATCH_AVCAM) {
        if (fd < 0 || !read_avcam(fd, address, current, len))
            return 0;
    } else if (cp->read(address, current, len) != PILOT_STATUS_OK) {
        return 0;
    }

    /* Restore only changed bytes and reject a third-party edit to those bytes. */
    memcpy(restored, current, len);
    for (size_t i = 0; i < len; ++i) {
        if (entry->before[i] == entry->after[i])
            continue;
        if (current[i] != entry->before[i] && current[i] != entry->after[i])
            return 0;
        restored[i] = entry->before[i];
    }

    if (entry->region == PATCH_AP)
        return write_ap(address, restored, len, entry->protection);
    if (memcmp(current, restored, len) == 0)
        return 1;
    if (entry->region == PATCH_AVCAM)
        return write_avcam(fd, address, restored, len);
    int lock_fd = -1;
    if (vmod_cp_lock_acquire(&lock_fd) != 0)
        return 0;
    int ok = cp->patch(address, current, restored, len) == PILOT_STATUS_OK &&
             cp->read(address, current, len) == PILOT_STATUS_OK &&
             memcmp(current, restored, len) == 0;
    vmod_cp_lock_release(lock_fd);
    return ok;
}

int vmod_patch_rollback(size_t checkpoint) {
    int ok = !uncertain_cp_write;
    int fd = -1;
    size_t old_count = journal_count;
    size_t writes = old_count - checkpoint;
    while (journal_count > checkpoint) {
        const struct PatchWrite *entry = &journal[--journal_count];
        if (entry->region == PATCH_AVCAM && fd < 0)
            fd = open("/dev/mem", O_RDWR | O_SYNC);
        if (!restore_write(entry, fd)) {
            char line[112];
            snprintf(line, sizeof(line), "VMOD_ROLLBACK_WRITE_FAIL region=%d addr=0x%llx len=%zu",
                     entry->region, (unsigned long long)entry->address, entry->len);
            pm_emit_log(journal_api, line);
            ok = 0;
        }
    }
    if (fd >= 0)
        close(fd);
    if (!uncertain_cp_write && old_count > checkpoint) {
        if (!flush_journal_cp_range(checkpoint, old_count, "rollback"))
            ok = 0;
    }
    if (journal_flushed_count > checkpoint)
        journal_flushed_count = checkpoint;
    char line[96];
    snprintf(line, sizeof(line), "VMOD_ROLLBACK writes=%zu verified=%d cp_unacked=%d",
             writes, ok, uncertain_cp_write);
    pm_emit_log(journal_api, line);
    return ok;
}
