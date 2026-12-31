/* SPDX-License-Identifier: MIT */
/* Test the production language tables and display helper without camera I/O. */
#include "../pilot_video_modes.c"
#include <assert.h>

static int test_lang;
int pilot_ui_get_language_v1(void) { return test_lang; }

int main(void)
{
    assert(sizeof(kModeNamesDe) / sizeof(kModeNamesDe[0]) == VMODE_COUNT);
    assert(sizeof(kVmodeLangs) / sizeof(kVmodeLangs[0]) == 3);
    for (size_t i = 0; i < 3; ++i) {
        assert(kVmodeLangs[i].item_count ==
               sizeof(g_vmode_options) / sizeof(g_vmode_options[0]));
        for (size_t j = 0; j < kVmodeLangs[i].item_count; ++j) {
            assert(kVmodeLangs[i].items[j].label);
            for (size_t k = 0; k < g_vmode_options[j].choice_count; ++k)
                assert(kVmodeLangs[i].items[j].choices[k]);
        }
    }
    for (int id = 0; id < VMODE_COUNT; ++id) {
        test_lang = PILOT_UI_LANG_DE;
        assert(vmode_display_name(id) == kModeNamesDe[id]);
        test_lang = PILOT_UI_LANG_EN;
        assert(vmode_display_name(id) == kModeNames[id]);
        test_lang = PILOT_UI_LANG_ZH;
        assert(vmode_display_name(id) == kModeNames[id]);
    }
    assert(!strcmp(kVmodeMenuDe[0].label, "Videomodus"));
    assert(!strcmp(kVmodeMenuDe[4].choices[1], "Ein"));
    puts("Video Modes: language tables, choice order and display fallback OK");
}
