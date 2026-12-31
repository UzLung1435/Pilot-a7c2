#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE

#include "sigma_live_ui.h"
#include "sigma_i18n.h"
#include "sigma_font.h"

#include <ctype.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FSYS_OPEN_CREATE 0xE
#define BENCH_CHUNK_BYTES (2u * 1024u * 1024u)
#define BENCH_MAX_SAMPLES 64u

#define COL_CARD_BG     0xFF111111u
#define COL_CARD_BORDER 0xFF222222u
#define COL_TILE_SEL    0xFF112233u
#define COL_ACCENT_RGB  0x2288CCu
#define COL_GOOD_RGB    0x22AA66u
#define COL_WARN_RGB    0xDDAA22u
#define COL_BAD_RGB     0xCC3333u
#define COL_TEXT_HI     0xEEF4F8u
#define COL_TEXT_MID    0xBBCCD4u
#define COL_TEXT_SUB    0x8899AAu
#define COL_TEXT_DIM    0x556677u

typedef int (*FsysOpenFn)(const char *path, void **handle_out, int flags);
typedef int (*FsysWriteFn)(void *handle, const void *buf, size_t len);
typedef int (*FsysFlushFn)(void *handle);
typedef int (*FsysCloseFn)(void *handle);
typedef int (*FsysRemoveFn)(const char *path);

enum {
    BENCH_STATE_IDLE    = 0,
    BENCH_STATE_RUNNING = 1,
    BENCH_STATE_DONE    = 2,
    BENCH_STATE_ABORTED = 3,
    BENCH_STATE_ERROR   = 4
};

static const uint32_t k_size_mb_opts[3] = { 64u, 128u, 256u };

typedef struct {
    const PilotApi *api;
    pthread_mutex_t lock;
    int             size_idx; /* 0=64MB, 1=128MB, 2=256MB */
    int             state;
    int             stop_req;
    int             dirty;
    uint32_t        total_mb;
    uint32_t        written_mb;
    float           cur_mbps;
    float           avg_mbps;
    float           min_mbps;
    float           max_mbps;
    float           samples[BENCH_MAX_SAMPLES];
    size_t          sample_count;
    char            drive_label[8];
    char            bench_path[192];
    char            err_msg[64];
} SdBenchState;

static SdBenchState g_bench = {
    .lock        = PTHREAD_MUTEX_INITIALIZER,
    .size_idx    = 0,
    .state       = BENCH_STATE_IDLE,
    .total_mb    = 64u,
    .drive_label = "E:",
};

static uint64_t monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0u;
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void resolve_bench_path(void)
{
    char dir[128] = "";
    if (g_bench.api && g_bench.api->get_module_dir &&
        g_bench.api->get_module_dir("pilot_sigma_ui", dir, sizeof(dir)) == PILOT_STATUS_OK &&
        isalpha((unsigned char)dir[0]) && dir[1] == ':') {
        g_bench.drive_label[0] = (char)toupper((unsigned char)dir[0]);
        g_bench.drive_label[1] = ':';
        g_bench.drive_label[2] = '\0';
        snprintf(g_bench.bench_path, sizeof(g_bench.bench_path),
                 "%s.sigma_sd_bench.tmp", dir);
    } else {
        strcpy(g_bench.drive_label, "E:");
        strcpy(g_bench.bench_path, "E:/pilot/.sigma_sd_bench.tmp");
    }
}

static void push_sample_locked(float mbps)
{
    if (g_bench.sample_count < BENCH_MAX_SAMPLES) {
        g_bench.samples[g_bench.sample_count++] = mbps;
    } else {
        memmove(&g_bench.samples[0], &g_bench.samples[1],
                (BENCH_MAX_SAMPLES - 1u) * sizeof(float));
        g_bench.samples[BENCH_MAX_SAMPLES - 1u] = mbps;
    }
}

static void *sd_bench_worker(void *arg)
{
    (void)arg;
    FsysOpenFn   f_open   = (FsysOpenFn)dlsym(RTLD_DEFAULT, "Fsys_Open");
    FsysWriteFn  f_write  = (FsysWriteFn)dlsym(RTLD_DEFAULT, "Fsys_Write");
    FsysFlushFn  f_flush  = (FsysFlushFn)dlsym(RTLD_DEFAULT, "Fsys_Flush");
    FsysCloseFn  f_close  = (FsysCloseFn)dlsym(RTLD_DEFAULT, "Fsys_Close");
    FsysRemoveFn f_remove = (FsysRemoveFn)dlsym(RTLD_DEFAULT, "Fsys_Remove");

    if (!f_open || !f_write || !f_flush || !f_close) {
        pthread_mutex_lock(&g_bench.lock);
        g_bench.state = BENCH_STATE_ERROR;
        snprintf(g_bench.err_msg, sizeof(g_bench.err_msg), "%s",
                 sigma_tr("Fsys API not found", "未找到 Fsys 接口", "Fsys-API fehlt"));
        g_bench.dirty = 1;
        pthread_mutex_unlock(&g_bench.lock);
        return NULL;
    }

    uint8_t *buf = (uint8_t *)malloc(BENCH_CHUNK_BYTES);
    if (!buf) {
        pthread_mutex_lock(&g_bench.lock);
        g_bench.state = BENCH_STATE_ERROR;
        snprintf(g_bench.err_msg, sizeof(g_bench.err_msg), "%s",
                 sigma_tr("Buffer alloc failed", "测试缓存内存分配失败", "Puffer nicht verfügbar"));
        g_bench.dirty = 1;
        pthread_mutex_unlock(&g_bench.lock);
        return NULL;
    }

    /* Deterministic non-zero pattern to prevent controller zero-page elision */
    uint32_t *words = (uint32_t *)buf;
    size_t word_cnt = BENCH_CHUNK_BYTES / sizeof(uint32_t);
    uint32_t lfsr = 0xA6702026u;
    for (size_t i = 0; i < word_cnt; ++i) {
        lfsr ^= lfsr << 13;
        lfsr ^= lfsr >> 17;
        lfsr ^= lfsr << 5;
        words[i] = lfsr;
    }

    char path[192];
    uint32_t total_mb = 64u;
    pthread_mutex_lock(&g_bench.lock);
    snprintf(path, sizeof(path), "%s", g_bench.bench_path);
    total_mb = g_bench.total_mb;
    pthread_mutex_unlock(&g_bench.lock);

    if (f_remove)
        (void)f_remove(path);

    void *fh = NULL;
    int open_rc = f_open(path, &fh, FSYS_OPEN_CREATE);
    if (open_rc != 0 || !fh) {
        free(buf);
        pthread_mutex_lock(&g_bench.lock);
        g_bench.state = BENCH_STATE_ERROR;
        snprintf(g_bench.err_msg, sizeof(g_bench.err_msg),
                 sigma_tr("Open test file failed (%d)", "打开测试文件失败 (%d)", "Testdatei nicht geöffnet (%d)"), open_rc);
        g_bench.dirty = 1;
        pthread_mutex_unlock(&g_bench.lock);
        return NULL;
    }

    uint32_t total_chunks = (total_mb * 1024u * 1024u) / BENCH_CHUNK_BYTES;
    if (total_chunks == 0u)
        total_chunks = 1u;
    /* Downsample into <= 64 graph points (e.g. 256MB=128 chunks -> 2 chunks/sample) */
    uint32_t chunks_per_sample = (total_chunks > BENCH_MAX_SAMPLES)
                                     ? ((total_chunks + BENCH_MAX_SAMPLES - 1u) / BENCH_MAX_SAMPLES)
                                     : 1u;

    uint64_t t_all_start = monotonic_ns();
    uint64_t bytes_total = 0u;
    uint64_t grp_start   = t_all_start;
    uint64_t grp_bytes   = 0u;
    int err_flag = 0;
    int aborted = 0;
    char err_msg[64] = "";

    for (uint32_t c = 0u; c < total_chunks; ++c) {
        pthread_mutex_lock(&g_bench.lock);
        int want_stop = g_bench.stop_req;
        pthread_mutex_unlock(&g_bench.lock);
        if (want_stop) {
            aborted = 1;
            break;
        }

        uint64_t t0 = monotonic_ns();
        int wr = f_write(fh, buf, BENCH_CHUNK_BYTES);
        uint64_t t1 = monotonic_ns();

        if (wr != (int)BENCH_CHUNK_BYTES) {
            err_flag = 1;
            snprintf(err_msg, sizeof(err_msg),
                 sigma_tr("Write error or card full (rc=%d)", "写入中断或卡已满 (rc=%d)", "Schreibfehler/Karte voll (rc=%d)"), wr);
            break;
        }

        bytes_total += BENCH_CHUNK_BYTES;
        grp_bytes   += BENCH_CHUNK_BYTES;

        uint64_t dt_ns = (t1 > t0) ? (t1 - t0) : 1000ull;
        double chunk_mbps = ((double)BENCH_CHUNK_BYTES / 1048576.0) / ((double)dt_ns / 1e9);

        uint64_t all_ns = (t1 > t_all_start) ? (t1 - t_all_start) : 1000ull;
        double avg_mbps = ((double)bytes_total / 1048576.0) / ((double)all_ns / 1e9);

        int push_grp = (((c + 1u) % chunks_per_sample) == 0u) || (c + 1u == total_chunks);
        double grp_mbps = chunk_mbps;
        if (push_grp) {
            uint64_t g_ns = (t1 > grp_start) ? (t1 - grp_start) : 1000ull;
            grp_mbps = ((double)grp_bytes / 1048576.0) / ((double)g_ns / 1e9);
            grp_start = t1;
            grp_bytes = 0u;
        }

        pthread_mutex_lock(&g_bench.lock);
        g_bench.written_mb = (uint32_t)(bytes_total / (1024u * 1024u));
        g_bench.cur_mbps   = (float)chunk_mbps;
        g_bench.avg_mbps   = (float)avg_mbps;
        if (g_bench.min_mbps <= 0.0f || (float)chunk_mbps < g_bench.min_mbps)
            g_bench.min_mbps = (float)chunk_mbps;
        if ((float)chunk_mbps > g_bench.max_mbps)
            g_bench.max_mbps = (float)chunk_mbps;
        if (push_grp)
            push_sample_locked((float)grp_mbps);
        g_bench.dirty = 1;
        pthread_mutex_unlock(&g_bench.lock);
    }

    (void)f_flush(fh);
    (void)f_close(fh);
    uint64_t t_all_end = monotonic_ns();
    if (f_remove)
        (void)f_remove(path);
    free(buf);

    pthread_mutex_lock(&g_bench.lock);
    if (bytes_total > 0u && t_all_end > t_all_start) {
        double real_avg = ((double)bytes_total / 1048576.0) /
                          ((double)(t_all_end - t_all_start) / 1e9);
        g_bench.avg_mbps = (float)real_avg;
        g_bench.cur_mbps = g_bench.avg_mbps;
    }
    if (err_flag) {
        g_bench.state = BENCH_STATE_ERROR;
        snprintf(g_bench.err_msg, sizeof(g_bench.err_msg), "%s", err_msg);
    } else if (aborted) {
        g_bench.state = BENCH_STATE_ABORTED;
    } else {
        g_bench.state = BENCH_STATE_DONE;
    }
    g_bench.stop_req = 0;
    g_bench.dirty = 1;
    pthread_mutex_unlock(&g_bench.lock);
    return NULL;
}

static void sd_bench_start(void)
{
    pthread_mutex_lock(&g_bench.lock);
    if (g_bench.state == BENCH_STATE_RUNNING) {
        g_bench.stop_req = 1;
        g_bench.dirty = 1;
        pthread_mutex_unlock(&g_bench.lock);
        return;
    }
    resolve_bench_path();
    g_bench.state        = BENCH_STATE_RUNNING;
    g_bench.stop_req     = 0;
    g_bench.total_mb     = k_size_mb_opts[g_bench.size_idx];
    g_bench.written_mb   = 0u;
    g_bench.cur_mbps     = 0.0f;
    g_bench.avg_mbps     = 0.0f;
    g_bench.min_mbps     = 0.0f;
    g_bench.max_mbps     = 0.0f;
    g_bench.sample_count = 0u;
    g_bench.err_msg[0]   = '\0';
    g_bench.dirty        = 1;
    pthread_mutex_unlock(&g_bench.lock);

    pthread_attr_t attr;
    if (pthread_attr_init(&attr) == 0) {
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_t th;
        if (pthread_create(&th, &attr, sd_bench_worker, NULL) != 0) {
            pthread_mutex_lock(&g_bench.lock);
            g_bench.state = BENCH_STATE_ERROR;
            snprintf(g_bench.err_msg, sizeof(g_bench.err_msg), "%s",
                 sigma_tr("Failed to start bench thread", "无法创建测速线程", "Teststart fehlgeschlagen"));
            g_bench.dirty = 1;
            pthread_mutex_unlock(&g_bench.lock);
        }
        pthread_attr_destroy(&attr);
    }
}

static uint32_t speed_color_rgb(float mbps)
{
    if (mbps >= 60.0f) return COL_GOOD_RGB;
    if (mbps >= 30.0f) return COL_WARN_RGB;
    return COL_BAD_RGB;
}

static void draw_stat_tile(uint32_t *fb, int fw, int fh,
                           int x, int y, int w, int h,
                           const char *title, float val, uint32_t val_rgb)
{
    sigma_argb_fill_rect(fb, fw, fh, x, y, w, h, COL_CARD_BG);
    sigma_argb_stroke_rect(fb, fw, fh, x, y, w, h, 1, COL_CARD_BORDER);
    sigma_argb_draw_text_aa(fb, fw, fh, x + 8, y + 21, title,
                            &g_sigma_font_18, 0, COL_TEXT_SUB);
    char num[20];
    if (val > 0.0f)
        snprintf(num, sizeof(num), "%.1f", (double)val);
    else
        snprintf(num, sizeof(num), "--.-");
    sigma_argb_draw_text_aa(fb, fw, fh, x + 8, y + 53, num,
                            &g_sigma_font_24, 0, val > 0.0f ? val_rgb : COL_TEXT_DIM);
    sigma_argb_draw_text_aa(fb, fw, fh, x + w - 34, y + 66, "MB/s",
                            &g_sigma_font_12b, 0, COL_TEXT_DIM);
}

static void sd_bench_on_enter(void *user)
{
    (void)user;
    pthread_mutex_lock(&g_bench.lock);
    resolve_bench_path();
    g_bench.dirty = 1;
    pthread_mutex_unlock(&g_bench.lock);
}

static void sd_bench_on_leave(void *user)
{
    (void)user;
    pthread_mutex_lock(&g_bench.lock);
    if (g_bench.state == BENCH_STATE_RUNNING)
        g_bench.stop_req = 1;
    pthread_mutex_unlock(&g_bench.lock);
}

static int sd_bench_needs_redraw(void *user)
{
    (void)user;
    pthread_mutex_lock(&g_bench.lock);
    int r = g_bench.dirty;
    pthread_mutex_unlock(&g_bench.lock);
    return r;
}

enum { SD_ACTION = 3 };
static SigmaUiRect sd_rect(int item)
{
    int x = SIGMA_CONTENT_X + 16, y = SIGMA_CONTENT_Y;
    return item == SD_ACTION ? (SigmaUiRect){x, y + 368, 184, 42}
                             : (SigmaUiRect){x + item * 78, y + 6, 70, 40};
}

static void sd_bench_on_render(const SigmaUiDrawCtx *ctx, const SigmaUiDrawOps *draw, void *user)
{
    (void)draw;
    (void)user;
    if (!ctx || !ctx->fb)
        return;

    SdBenchState snap;
    pthread_mutex_lock(&g_bench.lock);
    g_bench.dirty = 0;
    snap = g_bench;
    pthread_mutex_unlock(&g_bench.lock);

    uint32_t *fb = ctx->fb;
    int fw = ctx->fb_w;
    int fh = ctx->fb_h;
    int ix = ctx->x + 16;
    int iw = ctx->w - 32;

    /* Row 1: Size selector pills + target drive */
    int pill_y = sd_rect(0).y;
    for (int i = 0; i < 3; ++i) {
        SigmaUiRect r = sd_rect(i);
        int px = r.x, pw = r.w, ph = r.h;
        int active = (snap.size_idx == i);
        uint32_t bg = active ? 0x284660u : 0x222222u;
        uint32_t fg = active ? 0xFFFFFFu : COL_TEXT_MID;
        sigma_argb_draw_pill_aa(fb, fw, fh, px, pill_y, pw, ph, bg);
        char lbl[16];
        snprintf(lbl, sizeof(lbl), "%uMB", k_size_mb_opts[i]);
        int tw = sigma_text_width_aa(lbl, &g_sigma_font_18, 0);
        sigma_argb_draw_text_aa(fb, fw, fh, px + (pw - tw) / 2, pill_y + 27,
                                lbl, &g_sigma_font_18, 0, fg);
    }

    char drv[32];
    snprintf(drv, sizeof(drv), sigma_tr("Target %s", "目标 %s", "Ziel %s"), snap.drive_label);
    int dw = sigma_text_width_aa(drv, &g_sigma_font_18, 0);
    sigma_argb_draw_text_aa(fb, fw, fh, ix + iw - dw, pill_y + 27,
                            drv, &g_sigma_font_18, 0, COL_TEXT_SUB);

    /* Row 2: Hero current/avg speed card + AVG / MIN / MAX tiles */
    int row2_y = ctx->y + 52;
    int hero_w = 180;
    int row2_h = 74;
    sigma_argb_fill_rect(fb, fw, fh, ix, row2_y, hero_w, row2_h, COL_TILE_SEL);
    sigma_argb_stroke_rect(fb, fw, fh, ix, row2_y, hero_w, row2_h, 1, COL_CARD_BORDER);
    const char *hero_cap = (snap.state == BENCH_STATE_RUNNING)
                               ? sigma_tr("Writing", "实时写入", "Schreiben")
                               : sigma_tr("Seq Write", "顺序写入", "Seq. Schreiben");
    sigma_argb_draw_text_aa(fb, fw, fh, ix + 10, row2_y + 21,
                            hero_cap, &g_sigma_font_18, 0, COL_TEXT_SUB);
    char hero_val[24];
    float hero_f = (snap.state == BENCH_STATE_RUNNING) ? snap.cur_mbps : snap.avg_mbps;
    if (hero_f > 0.0f)
        snprintf(hero_val, sizeof(hero_val), "%.1f", (double)hero_f);
    else
        snprintf(hero_val, sizeof(hero_val), "--.-");
    sigma_argb_draw_text_aa(fb, fw, fh, ix + 10, row2_y + 59, hero_val,
                            &g_sigma_font_28, 0,
                            hero_f > 0.0f ? speed_color_rgb(hero_f) : COL_TEXT_HI);
    sigma_argb_draw_text_aa(fb, fw, fh, ix + 118, row2_y + 59, "MB/s",
                            &g_sigma_font_18, 0, COL_TEXT_MID);

    int tile_x0 = ix + hero_w + 8;
    int tile_gap = 6;
    int tile_w = (iw - hero_w - 8 - tile_gap * 2) / 3;
    draw_stat_tile(fb, fw, fh, tile_x0, row2_y, tile_w, row2_h,
                   sigma_tr("Avg", "平均", "Mittel"), snap.avg_mbps, COL_TEXT_HI);
    draw_stat_tile(fb, fw, fh, tile_x0 + tile_w + tile_gap, row2_y, tile_w, row2_h,
                   sigma_tr("Min", "最低", "Min."), snap.min_mbps, speed_color_rgb(snap.min_mbps));
    draw_stat_tile(fb, fw, fh, tile_x0 + (tile_w + tile_gap) * 2, row2_y, tile_w, row2_h,
                   sigma_tr("Peak", "峰值", "Max."), snap.max_mbps, COL_ACCENT_RGB);

    /* Row 3: Real-time Speed Chart */
    int chart_y = ctx->y + 136;
    int chart_h = 172;
    sigma_argb_fill_rect(fb, fw, fh, ix, chart_y, iw, chart_h, COL_CARD_BG);
    sigma_argb_stroke_rect(fb, fw, fh, ix, chart_y, iw, chart_h, 1, COL_CARD_BORDER);

    float y_max = 100.0f;
    if (snap.max_mbps * 1.15f > y_max) {
        int step = ((int)(snap.max_mbps * 1.15f) + 19) / 20 * 20;
        y_max = (float)step;
    }

    int plot_x = ix + 40;
    int plot_y = chart_y + 14;
    int plot_w = iw - 52;
    int plot_h = chart_h - 28;

    static const int k_refs[3] = { 30, 60, 90 };
    for (int r = 0; r < 3; ++r) {
        float rf = (float)k_refs[r];
        if (rf > y_max)
            continue;
        int gy = plot_y + plot_h - (int)((rf / y_max) * (float)plot_h);
        uint32_t lc = (k_refs[r] == 60) ? 0xFF113344u : 0xFF222222u;
        sigma_argb_fill_rect(fb, fw, fh, plot_x, gy, plot_w, 1, lc);
        char glbl[8];
        snprintf(glbl, sizeof(glbl), "V%d", k_refs[r]);
        sigma_argb_draw_text_aa(fb, fw, fh, ix + 8, gy + 4, glbl,
                                &g_sigma_font_12b, 0, COL_TEXT_DIM);
    }
    sigma_argb_fill_rect(fb, fw, fh, plot_x, plot_y + plot_h, plot_w, 1, COL_CARD_BORDER);

    if (snap.sample_count > 0u) {
        size_t max_bars = (snap.sample_count > 32u) ? snap.sample_count : 32u;
        int slot_w = plot_w / (int)max_bars;
        if (slot_w < 3) slot_w = 3;
        int bar_w = (slot_w > 3) ? (slot_w - 2) : (slot_w - 1);
        if (bar_w < 2) bar_w = 2;

        for (size_t i = 0; i < snap.sample_count && i < BENCH_MAX_SAMPLES; ++i) {
            float v = snap.samples[i];
            if (v > y_max) v = y_max;
            int bh = (int)((v / y_max) * (float)plot_h);
            if (bh < 2) bh = 2;
            int bx = plot_x + (int)i * slot_w;
            if (bx + bar_w > plot_x + plot_w)
                break;
            int by = plot_y + plot_h - bh;
            uint32_t c = speed_color_rgb(snap.samples[i]);
            sigma_argb_fill_rect(fb, fw, fh, bx, by, bar_w, bh, 0xFF000000u | c);
            sigma_argb_fill_rect(fb, fw, fh, bx, by, bar_w, 2, 0xFFEEF4F8u);
        }
    } else {
        const char *hint = sigma_tr("Select size, then start", "选择容量后，点击开始测速", "Größe wählen, dann starten");
        int hw = sigma_text_width_aa(hint, &g_sigma_font_18, 0);
        sigma_argb_draw_text_aa(fb, fw, fh,
                                plot_x + (plot_w - hw) / 2,
                                plot_y + plot_h / 2 + 6,
                                hint, &g_sigma_font_18, 0, COL_TEXT_DIM);
    }

    /* Row 4: Progress bar + status verdict */
    int prog_y = ctx->y + 318;
    sigma_argb_fill_rect(fb, fw, fh, ix, prog_y, iw, 6, 0xFF222222u);
    if (snap.total_mb > 0u && snap.written_mb > 0u) {
        int fill_w = (int)((uint64_t)iw * snap.written_mb / snap.total_mb);
        if (fill_w > iw) fill_w = iw;
        uint32_t pc = (snap.state == BENCH_STATE_DONE) ? COL_GOOD_RGB : COL_ACCENT_RGB;
        sigma_argb_fill_rect(fb, fw, fh, ix, prog_y, fill_w, 6, 0xFF000000u | pc);
    }

    char status[96];
    uint32_t scol = COL_TEXT_MID;
    if (snap.state == BENCH_STATE_RUNNING) {
        snprintf(status, sizeof(status),
                 sigma_tr("Writing %u / %u MB · Do not remove card", "正在写入 %u / %u MB · 切勿拔卡", "Schreibe %u / %u MB · Karte nicht entnehmen"),
                 snap.written_mb, snap.total_mb);
        scol = COL_TEXT_HI;
    } else if (snap.state == BENCH_STATE_DONE) {
        const char *grade = sigma_tr("Below V30 (may drop frames)", "低于 V30 (高码率可能掉帧)", "Unter V30: Aussetzer möglich");
        scol = COL_BAD_RGB;
        if (snap.min_mbps >= 90.0f) {
            grade = sigma_tr("V90 OK (all bitrates)", "稳过 V90 (全规格高码率)", "V90 OK (alle Bitraten)");
            scol = COL_GOOD_RGB;
        } else if (snap.min_mbps >= 60.0f) {
            grade = sigma_tr("V60 OK (4K/400Mbps)", "稳过 V60 (4K/400Mbps)", "V60 OK (4K/400 Mbit/s)");
            scol = COL_GOOD_RGB;
        } else if (snap.min_mbps >= 30.0f) {
            grade = sigma_tr("V30 OK (4K/200Mbps)", "稳过 V30 (常规 4K/200Mbps)", "V30 OK (4K/200 Mbit/s)");
            scol = COL_WARN_RGB;
        }
        snprintf(status, sizeof(status),
                 sigma_tr("Done · Min %.1f MB/s · %s", "完成 · 最低 %.1f MB/s · %s", "Fertig · Min. %.1f MB/s · %s"),
                 (double)snap.min_mbps, grade);
    } else if (snap.state == BENCH_STATE_ABORTED) {
        snprintf(status, sizeof(status), "%s",
                 sigma_tr("Stopped · Temp file removed", "已手动停止 · 临时文件已清理", "Gestoppt · Testdatei gelöscht"));
        scol = COL_WARN_RGB;
    } else if (snap.state == BENCH_STATE_ERROR) {
        snprintf(status, sizeof(status),
                 sigma_tr("Failed: %s", "测速失败: %s", "Fehler: %s"),
                 snap.err_msg[0] ? snap.err_msg : sigma_tr("Unknown error", "未知错误", "Unbekannter Fehler"));
        scol = COL_BAD_RGB;
    } else {
        snprintf(status, sizeof(status), "%s",
                 sigma_tr("Dial: select   OK: start   Left: back", "拨轮选择   OK 确认   左键返回", "Rad: wählen  OK: Start  Links: zurück"));
        scol = COL_TEXT_SUB;
    }
    sigma_argb_draw_text_aa(fb, fw, fh, ix, prog_y + 30, status,
                            &g_sigma_font_18, 0, scol);

    /* Row 5: Action button */
    SigmaUiRect button = sd_rect(SD_ACTION);
    int btn_y = button.y, btn_w = button.w, btn_h = button.h;
    int running = (snap.state == BENCH_STATE_RUNNING);
    sigma_argb_draw_pill_aa(fb, fw, fh, ix, btn_y, btn_w, btn_h,
                            running ? COL_BAD_RGB : 0x303840u);
    const char *blbl = running
                           ? sigma_tr("Stop", "停止测试", "Stopp")
                           : sigma_tr("Start Bench", "开始测速", "Test starten");
    int bw = sigma_text_width_aa(blbl, &g_sigma_font_24, 0);
    sigma_argb_draw_text_aa(fb, fw, fh, ix + (btn_w - bw) / 2, btn_y + 29,
                            blbl, &g_sigma_font_24, 0, 0xFFFFFFu);

    sigma_argb_draw_text_aa(fb, fw, fh, ix + btn_w + 18, btn_y + 27,
                            sigma_tr("Temp file auto-removed when done", "完成后自动删除临时文件", "Testdatei wird gelöscht"),
                            &g_sigma_font_18, 0, COL_TEXT_DIM);
}

static int sd_count(void *user)
{
    (void)user;
    return SD_ACTION + 1;
}

static int sd_bounds(int item, SigmaUiRect *rect, void *user)
{
    (void)user;
    *rect = sd_rect(item);
    pthread_mutex_lock(&g_bench.lock);
    int enabled = item == SD_ACTION || g_bench.state != BENCH_STATE_RUNNING;
    pthread_mutex_unlock(&g_bench.lock);
    return enabled;
}

static int sd_initial(void *user)
{
    (void)user;
    pthread_mutex_lock(&g_bench.lock);
    int item = g_bench.state == BENCH_STATE_RUNNING ? SD_ACTION : g_bench.size_idx;
    pthread_mutex_unlock(&g_bench.lock);
    return item;
}

static void sd_activate(int item, void *user)
{
    (void)user;
    if (item == SD_ACTION) {
        sd_bench_start();
        return;
    }
    pthread_mutex_lock(&g_bench.lock);
    if (g_bench.state != BENCH_STATE_RUNNING) {
        g_bench.size_idx = item;
        g_bench.total_mb = k_size_mb_opts[item];
    }
    pthread_mutex_unlock(&g_bench.lock);
}

static const SigmaUiControls sd_controls = {
    .count = sd_count, .bounds = sd_bounds, .initial = sd_initial, .activate = sd_activate,
};

static const SigmaUiPageV2 k_sd_bench_page = {
    .struct_size  = sizeof(SigmaUiPageV2),
    .controls     = &sd_controls,
    .id           = "sd_bench",
    .title        = "SD Benchmark",
    .subtitle     = "Seq Write",
    .on_enter     = sd_bench_on_enter,
    .on_leave     = sd_bench_on_leave,
    .on_render    = sd_bench_on_render,
    .needs_redraw = sd_bench_needs_redraw,
    .user         = NULL,
};

void sigma_live_sd_bench_init(const PilotApi *api)
{
    pthread_mutex_lock(&g_bench.lock);
    g_bench.api = api;
    resolve_bench_path();
    pthread_mutex_unlock(&g_bench.lock);
    (void)sigma_ui_register_page_v2(&k_sd_bench_page);
}
