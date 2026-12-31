#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "sigma_ui.h"
#include "sigma_i18n.h"
#include "pilot_canvas.h"

#include <stdio.h>
#include <string.h>

#define SIGMA_HUD_TAG      "sigma_ui_hud"
#define SIGMA_HUD_HIST_MAX 3u

typedef struct {
    char lines[SIGMA_HUD_HIST_MAX][88];
    uint32_t count;
} SigmaHudHistory;

static int             g_osd_enabled = 1;
static SigmaHudHistory g_hist;

static void hud_push_line(const char *line)
{
    if (g_hist.count < SIGMA_HUD_HIST_MAX) {
        snprintf(g_hist.lines[g_hist.count], sizeof(g_hist.lines[0]), "%s", line);
        ++g_hist.count;
        return;
    }
    for (uint32_t i = 1u; i < SIGMA_HUD_HIST_MAX; ++i)
        memcpy(g_hist.lines[i - 1u], g_hist.lines[i], sizeof(g_hist.lines[0]));
    snprintf(g_hist.lines[SIGMA_HUD_HIST_MAX - 1u],
             sizeof(g_hist.lines[0]), "%s", line);
}

static void hud_render(int mode)
{
    if (!g_osd_enabled || mode != SIGMA_MODE_SNIFF) {
        (void)pilot_canvas_text_clear(SIGMA_HUD_TAG);
        return;
    }

    char buf[320];
    int used = snprintf(buf, sizeof(buf), "%s",
        sigma_tr("SIGMA SNIFF | PRESS BUTTON / DIAL / MODE DIAL",
                 "SIGMA SNIFF | PRESS BUTTON / DIAL / MODE DIAL",
                 "SIGMA TASTENTEST | TASTE / RAD / MODUSWAHL"));
    if (used < 0)
        return;

    size_t pos = (size_t)used;
    for (uint32_t i = 0u; i < g_hist.count && pos + 2u < sizeof(buf); ++i) {
        int n = snprintf(buf + pos, sizeof(buf) - pos, "\n%s", g_hist.lines[i]);
        if (n < 0)
            break;
        if ((size_t)n >= sizeof(buf) - pos) {
            pos = sizeof(buf) - 1u;
            break;
        }
        pos += (size_t)n;
    }
    (void)pilot_canvas_text_set(SIGMA_HUD_TAG, 16, 372, 608, 96, buf, 0u);
}

void sigma_overlay_init(void)
{
    memset(&g_hist, 0, sizeof(g_hist));
}

void sigma_overlay_set_enabled(int enabled)
{
    g_osd_enabled = enabled ? 1 : 0;
    if (!g_osd_enabled)
        (void)pilot_canvas_text_clear(SIGMA_HUD_TAG);
    else
        hud_render(sigma_input_get_mode());
}

void sigma_overlay_on_mode_change(int mode)
{
    if (mode == SIGMA_MODE_OFF) {
        (void)pilot_canvas_text_clear(SIGMA_HUD_TAG);
        return;
    }
    hud_render(mode);
}

void sigma_overlay_on_event(const SigmaInputEvent *ev, int mode)
{
    if (!ev)
        return;
    char line[88];
    const char *name = sigma_key_name(ev->words[0], ev->source);
    if (ev->source == SIGMA_SRC_INFRA_WRAPPER) {
        snprintf(line, sizeof(line), "DIAL Q=80830450 sz=%u w0=%u(%s) w1=%08x w2=%08x",
                 ev->msg_size, ev->words[0], name, ev->words[1], ev->words[2]);
    } else {
        snprintf(line, sizeof(line), "%s K=0x%04X(%s) V=%u w1=%u w3=%u w4=%u",
                 ev->swallowed ? "SWL" : "KEY",
                 ev->words[0], name, ev->words[2],
                 ev->words[1], ev->words[3], ev->words[4]);
    }
    hud_push_line(line);
    hud_render(mode);
}

void sigma_overlay_clear(void)
{
    (void)pilot_canvas_text_clear(SIGMA_HUD_TAG);
}
