// SPDX-License-Identifier: GPL-3.0-only
// Exercise the real worker with a missing display transport.
#include "../src/lcdcal.c"
#include <assert.h>
int vmod_cp_dcache_flush_range(const PilotApi *api, uint32_t start, uint32_t end)
{
    (void)api; (void)start; (void)end;
    assert(0);
    return 0;
}

static int retries;
static void *system_instance(void) { return NULL; }
static void notify(void *unused)
{
    (void)unused;
    if (close_requested) return;
    assert(editor.phase == EDITING && editor.unconfirmed && !editor.compare);
    assert(editor_step(&editor, KEY_COMPARE, 1) && !editor.compare);
    assert(editor_step(&editor, KEY_UP, 1));
    if (!retries++) {
        assert(editor_step(&editor, KEY_OK, 1));
        assert(editor.phase == EDITING && editor.retry);
    } else {
        assert(editor_step(&editor, KEY_MENU, 1) && editor.phase == CANCEL);
    }
}

int main(void)
{
    PilotApi api = {.struct_size = sizeof api};
    pilot = &api;
    ux.notify = notify;
    ux.system = system_instance;
    editor = (Editor){.phase=EDITING, .photo=1};
    selected[TEMP] = editor.values[TEMP] = -2;
    edit_live(NULL);
    assert(retries == 2 && close_requested && editor.phase == CANCEL);
    assert(selected[TEMP] == -2 && !applied[TEMP]);
    return 0;
}
