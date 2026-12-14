#ifndef A7C2_DSQ_MENU_H
#define A7C2_DSQ_MENU_H

#include <stddef.h>
#include <stdint.h>

struct PilotApi;

struct aog_dsq_counts {
    uint32_t applied;
    uint32_t skipped;
};

/* Port of a7cii-open-gate-test's dsqmenu_c2_v1 (levels 36/37/38) into the
 * Pilot injection path.  putback=0 applies the menu, putback=1 restores the
 * stock menu, dry=1 only checks (the kit's level 36 verdict).  The whole table
 * is checked first; if any guard/site is neither stock nor the design's bytes,
 * nothing is written and -1 is returned with `err` filled in. */
int aog_dsq_run(const struct PilotApi *api, int putback, int dry,
                char *err, size_t err_len, struct aog_dsq_counts *counts);

#ifdef AOG_HOST_TEST
/* The PC harness supplies a model of appFw.so's mappings (see tests/host_test.c). */
int aog_host_appfw_layout(uint64_t *base, uint64_t *first_size);
int aog_host_appfw_mapped(uint64_t va, uint32_t len, uint32_t want_foff);
#endif

#endif /* A7C2_DSQ_MENU_H */
