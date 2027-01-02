/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Diego Cardenas "The Samedog"
 * Glass UI rewrite (SDL2 + SDL2_ttf, Chinese text via msyh.ttc in romfs)
 */
// main.c
//
// NX Uploader AI — frosted-glass home screen, 1280x720.
//
// Visual design: a dark blue-violet gradient wallpaper with two soft
// light blooms (pre-rendered once into a texture), frosted rounded
// panels drawn with SDL2_gfx, and Microsoft YaHei text from romfs.
//
// Controls:
//   A  start the server / approve a pending AI write
//   X  stop the server  / deny a pending AI write
//   Y  cycle the AI write mode: read-only -> ask first -> free
//   +  exit

#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <SDL2/SDL2_gfxPrimitives.h>
#include <sys/stat.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include "app_state.h"
#include "config.h"
#include "net_info.h"
#include "server.h"
#include "storage.h"
#include "mcp.h"

#define SCREEN_W 1280
#define SCREEN_H 720
#define FONT_PATH "romfs:/font/msyh.ttc"

AppState g;

static SDL_Window   *win = NULL;
static SDL_Renderer *ren = NULL;
static SDL_Texture  *wallpaper = NULL;
static TTF_Font     *f_h1    = NULL;   // 40  app title
static TTF_Font     *f_sub   = NULL;   // 24  subtitle / section titles
static TTF_Font     *f_body  = NULL;   // 30  URLs, big values
static TTF_Font     *f_lbl   = NULL;   // 21  small labels
static TTF_Font     *f_tiny  = NULL;   // 18  hints

// ------------------------------------------------------------------
// Text helpers
// ------------------------------------------------------------------

// Renders UTF-8 text into a texture. Returns NULL on failure.
static SDL_Texture *text_tex(SDL_Renderer *r, TTF_Font *f, const char *s,
                             SDL_Color c, int *w, int *h){
    SDL_Surface *surf = TTF_RenderUTF8_Blended(f, s, c);
    if (!surf) return NULL;
    SDL_Texture *tex = SDL_CreateTextureFromSurface(r, surf);
    if (w) *w = surf->w;
    if (h) *h = surf->h;
    SDL_FreeSurface(surf);
    return tex;
}

static void draw_text(int x, int y, const char *s, TTF_Font *f, SDL_Color c){
    int w, h;
    SDL_Texture *tex = text_tex(ren, f, s, c, &w, &h);
    if (!tex) return;
    SDL_Rect dst = { x, y, w, h };
    SDL_RenderCopy(ren, tex, NULL, &dst);
    SDL_DestroyTexture(tex);
}

static void draw_text_centered(int cx, int cy, const char *s, TTF_Font *f, SDL_Color c){
    int w, h;
    SDL_Texture *tex = text_tex(ren, f, s, c, &w, &h);
    if (!tex) return;
    SDL_Rect dst = { cx - w/2, cy - h/2, w, h };
    SDL_RenderCopy(ren, tex, NULL, &dst);
    SDL_DestroyTexture(tex);
}

static int text_width(TTF_Font *f, const char *s){
    int w = 0;
    TTF_SizeUTF8(f, s, &w, NULL);
    return w;
}

// ------------------------------------------------------------------
// Glass panel helpers
// ------------------------------------------------------------------

// Frosted panel: soft white rounded box + 1px bright border + a faint
// top-edge highlight, which reads as glass under the wallpaper blooms.
static void draw_glass(int x, int y, int w, int h, int radius,
                       Uint8 fill_a, Uint8 border_a){
    roundedBoxRGBA(ren, x, y, x + w, y + h, radius, 255, 255, 255, fill_a);
    roundedRectangleRGBA(ren, x, y, x + w, y + h, radius, 255, 255, 255, border_a);
    // inner top highlight
    hlineRGBA(ren, x + radius + 6, x + w - radius - 6, y + 1,
              255, 255, 255, (Uint8)(border_a * 5 / 10));
}

// Pill (capsule) used for the status chip and the footer hints.
static void draw_pill(int cx, int cy, int w, int h, Uint8 r, Uint8 g, Uint8 b, Uint8 a){
    roundedBoxRGBA(ren, cx - w/2, cy - h/2, cx + w/2, cy + h/2, h/2, r, g, b, a);
}

static void draw_glow_dot(int cx, int cy, Uint8 r, Uint8 g, Uint8 b){
    filledCircleRGBA(ren, cx, cy, 9,  r, g, b, 40);
    filledCircleRGBA(ren, cx, cy, 7,  r, g, b, 90);
    filledCircleRGBA(ren, cx, cy, 5,  r, g, b, 255);
}

// ------------------------------------------------------------------
// Wallpaper: diagonal gradient + two blurred color blooms, rendered
// once at startup into a texture.
// ------------------------------------------------------------------

static SDL_Texture *make_wallpaper(void){
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(
        0, SCREEN_W, SCREEN_H, 32, SDL_PIXELFORMAT_ABGR8888);
    if (!s) return NULL;

    Uint32 *px = (Uint32*)s->pixels;
    // gradient stops: deep blue -> violet -> warm purple
    const Uint8 stops[3][3] = {
        { 22,  40,  92 },
        { 72,  44, 118 },
        { 118, 60, 138 },
    };
    for (int y = 0; y < SCREEN_H; y++){
        for (int x = 0; x < SCREEN_W; x++){
            float t = (float)(x + y) / (float)(SCREEN_W + SCREEN_H);   // 0..1
            Uint8 r, g, b;
            if (t < 0.5f){
                float k = t / 0.5f;
                r = (Uint8)(stops[0][0] + (stops[1][0] - stops[0][0]) * k);
                g = (Uint8)(stops[0][1] + (stops[1][1] - stops[0][1]) * k);
                b = (Uint8)(stops[0][2] + (stops[1][2] - stops[0][2]) * k);
            } else {
                float k = (t - 0.5f) / 0.5f;
                r = (Uint8)(stops[1][0] + (stops[2][0] - stops[1][0]) * k);
                g = (Uint8)(stops[1][1] + (stops[2][1] - stops[1][1]) * k);
                b = (Uint8)(stops[1][2] + (stops[2][2] - stops[1][2]) * k);
            }
            // pink bloom, top-left
            {
                float dx = x - 150.0f, dy = y - 60.0f;
                float d = dx*dx + dy*dy;
                float fall = 1.0f - d / (210.0f * 210.0f);
                if (fall > 0){
                    float a = fall * fall * 0.38f;
                    r = (Uint8)(r + (255 - r) * a);
                    g = (Uint8)(g + (120 - g) * a);
                    b = (Uint8)(b + (185 - b) * a);
                }
            }
            // blue bloom, bottom-right
            {
                float dx = x - 1130.0f, dy = y - 680.0f;
                float d = dx*dx + dy*dy;
                float fall = 1.0f - d / (190.0f * 190.0f);
                if (fall > 0){
                    float a = fall * fall * 0.34f;
                    r = (Uint8)(r + (90  - r) * a);
                    g = (Uint8)(g + (190 - g) * a);
                    b = (Uint8)(b + (255 - b) * a);
                }
            }
            Uint32 col = 0xFF000000u | ((Uint32)b << 16) | ((Uint32)g << 8) | (Uint32)r;
            px[y * SCREEN_W + x] = col;
        }
    }
    SDL_Texture *tex = SDL_CreateTextureFromSurface(ren, s);
    SDL_FreeSurface(s);
    return tex;
}

// ------------------------------------------------------------------
// Screen rendering
// ------------------------------------------------------------------

static const char *mode_label(void){
    switch (mcpui_get_mode()){
        case MCP_RW_RO:  return "只读模式";
        case MCP_RW_ASK: return "确认后执行";
        default:         return "自由写入";
    }
}

// Formats bytes the way the old console UI did.
static void format_size(long long bytes, char *out, size_t outsz){
    if (bytes < 0){ snprintf(out, outsz, "未知"); return; }
    const char *unit;
    double v;
    if (bytes < 1024LL*1024*1024){ unit = "MB"; v = bytes / (1024.0*1024); }
    else { unit = "GB"; v = bytes / (1024.0*1024*1024); }
    snprintf(out, outsz, "%.1f %s", v, unit);
}

static void draw_ui(void){
    // Live transfer speed: sampled from the byte counter the server thread
    // updates, twice per second, so the upload card never shows a dead 0 B/s.
    {
        static u64 sp_tick = 0;
        static long sp_bytes = 0;
        if (g.uploading && g.bytes_expected > 0){
            u64 now = armGetSystemTick();
            if (sp_tick == 0){
                sp_tick = now;
                sp_bytes = g.bytes_received;
            } else {
                u64 dt = now - sp_tick;
                u64 freq = armGetSystemTickFreq();
                if (dt >= freq / 2){
                    long dx = g.bytes_received - sp_bytes;
                    long long bps = dx > 0 ? (long long)dx * (long long)freq / (long long)dt : 0;
                    g.speed_bps = bps > 0 ? (long)bps : 0;
                    sp_tick = now;
                    sp_bytes = g.bytes_received;
                }
            }
        } else {
            sp_tick = 0;
            sp_bytes = 0;
            g.speed_bps = 0;
        }
    }

    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_RenderCopy(ren, wallpaper, NULL, NULL);

    SDL_Color white      = { 255, 255, 255, 255 };
    SDL_Color dim        = { 255, 255, 255, 165 };
    SDL_Color faint      = { 255, 255, 255, 120 };
    SDL_Color green      = { 52, 199, 89, 255 };
    SDL_Color amber_dim  = { 255, 213, 145, 220 };
    SDL_Color off_amber  = { 255, 159, 10, 255 };

    char buf[256];

    // ---- top bar ----
    roundedBoxRGBA(ren, 44, 34, 90, 80, 14, 255, 255, 255, 46);
    roundedRectangleRGBA(ren, 44, 34, 90, 80, 14, 255, 255, 255, 90);
    draw_text_centered(67, 57, "NX", f_sub, white);
    draw_text(108, 32, "NX Uploader AI", f_h1, white);
    draw_text(110, 80, "局域网文件传输与 AI 操控中心", f_tiny, faint);

    int running = g.running;
    if (running){
        int pw = 224;
        int px = SCREEN_W - 44 - pw;
        draw_pill(px + pw/2, 57, pw, 44, 52, 199, 89, 46);
        roundedRectangleRGBA(ren, px, 35, px + pw, 79, 22, 52, 199, 89, 110);
        draw_glow_dot(px + 26, 57, 52, 199, 89);
        draw_text(px + 44, 44, "服务器运行中", f_lbl, green);
    } else {
        int pw = 224;
        int px = SCREEN_W - 44 - pw;
        draw_pill(px + pw/2, 57, pw, 44, 255, 159, 10, 46);
        roundedRectangleRGBA(ren, px, 35, px + pw, 79, 22, 255, 159, 10, 110);
        draw_glow_dot(px + 26, 57, 255, 159, 10);
        draw_text(px + 44, 44, "服务器未开启", f_lbl, off_amber);
    }

    // ---- info panel (web / mcp / sd) ----
    draw_glass(44, 118, SCREEN_W - 88, 96, 22, 26, 60);
    int col1 = 44 + 30;
    int col2 = 44 + 480;
    int col3 = 44 + 950;
    int sep1 = col2 - 28, sep2 = col3 - 28;
    vlineRGBA(ren, sep1, 132, 200, 255, 255, 255, 44);
    vlineRGBA(ren, sep2, 132, 200, 255, 255, 255, 44);

    draw_text(col1, 130, "浏览器访问", f_tiny, faint);
    snprintf(buf, sizeof(buf), "http://%s:%d", g_ip, g.port);
    draw_text(col1, 158, buf, f_body, white);

    if (cfg_mcp_enable){
        draw_text(col2, 130, "AI 操控端点", f_tiny, faint);
        snprintf(buf, sizeof(buf), "http://%s:%d/mcp", g_ip, g.port);
        draw_text(col2, 158, buf, f_body, white);
    } else {
        draw_text(col2, 130, "AI 操控端点", f_tiny, faint);
        draw_text(col2, 158, "已在配置中禁用", f_body, dim);
    }

    draw_text(col3, 130, "SD 卡剩余空间", f_tiny, faint);
    char free_s[48], total_s[48];
    long long fb = g.free_bytes;
    format_size(fb, free_s, sizeof(free_s));
    format_size(g.total_bytes, total_s, sizeof(total_s));
    snprintf(buf, sizeof(buf), "%s / %s", free_s, total_s);
    draw_text(col3, 158, buf, f_body, white);

    // ---- mode panel ----
    draw_glass(44, 230, 742, 84, 22, 26, 60);
    draw_text(74, 240, "AI 写入权限  (按 Y 切换)", f_tiny, faint);
    draw_text(74, 266, mode_label(), f_sub, white);
    {
        const char *m = mode_label();
        int mw = text_width(f_sub, m);
        int cx = 44 + 742 - 40 - mw/2;
        draw_pill(cx, 272, mw + 44, 44, 255, 255, 255, 40);
        roundedRectangleRGBA(ren, cx - (mw + 44)/2, 250, cx + (mw + 44)/2, 294, 22,
                             255, 255, 255, 84);
        draw_text_centered(cx, 272, m, f_sub, white);
    }

    // ---- uploads panel ----
    draw_glass(802, 230, SCREEN_W - 802 - 44, 84, 22, 26, 60);
    draw_text(832, 240, "上传统计", f_tiny, faint);
    snprintf(buf, sizeof(buf), "%d 个文件", g.uploads);
    draw_text(832, 266, buf, f_sub, white);
    if (g.last_name[0]){
        snprintf(buf, sizeof(buf), "上次: %.22s", g.last_name);
        draw_text(980, 272, buf, f_tiny, dim);
    }

    // ---- middle card: pending confirmation / uploading / server off ----
    int prim = mcpui_pending_primary();
    int pending = (prim != 0);
    if (pending){
        char title[96];
        const char *line2;
        if (prim == 1){
            snprintf(title, sizeof(title), "AI 请求写入，等待你确认（剩余 %d 秒）",
                     mcpui_pending_remaining());
            line2 = mcpui_pending_display();
        } else {
            snprintf(title, sizeof(title), "上传请求待确认（剩余 %d 秒）",
                     mcpui_http_pending_remaining());
            line2 = mcpui_http_pending_display();
        }
        draw_glass(44, 340, SCREEN_W - 88, 96, 22, 44, 130);
        roundedRectangleRGBA(ren, 44, 340, SCREEN_W - 44, 436, 22, 255, 190, 90, 140);
        hlineRGBA(ren, 80, SCREEN_W - 130, 341, 255, 220, 150, 90);
        draw_text(80, 350, title, f_tiny, amber_dim);
        snprintf(buf, sizeof(buf), "%.52s", line2);
        draw_text(80, 380, buf, f_sub, white);
        // A allow pill
        {
            const char *t = "A 允许";
            int w = text_width(f_lbl, t) + 56;
            int cx = SCREEN_W - 44 - 30 - w/2;
            draw_pill(cx, 388, w, 46, 52, 199, 89, 64);
            roundedRectangleRGBA(ren, cx - w/2, 365, cx + w/2, 411, 23, 52, 199, 89, 160);
            draw_text_centered(cx, 388, t, f_lbl, white);
        }
        // X deny pill
        {
            const char *t = "X 拒绝";
            int w = text_width(f_lbl, t) + 56;
            int cx = SCREEN_W - 44 - 30 - 180 - w/2;
            draw_pill(cx, 388, w, 46, 255, 69, 58, 64);
            roundedRectangleRGBA(ren, cx - w/2, 365, cx + w/2, 411, 23, 255, 69, 58, 160);
            draw_text_centered(cx, 388, t, f_lbl, white);
        }
    } else if (g.uploading && g.bytes_expected > 0){
        draw_glass(44, 340, SCREEN_W - 88, 96, 22, 26, 60);
        snprintf(buf, sizeof(buf), "正在接收: %.40s", g.current_name[0] ? g.current_name : "...");
        draw_text(80, 350, buf, f_lbl, white);
        long pct = (g.bytes_received * 100) / g.bytes_expected;
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        // progress bar
        roundedBoxRGBA(ren, 80, 390, SCREEN_W - 80, 412, 11, 255, 255, 255, 40);
        if (pct > 2)
            roundedBoxRGBA(ren, 80, 390, 80 + (int)((SCREEN_W - 160) * pct / 100), 412, 11,
                           52, 199, 89, 200);
        snprintf(buf, sizeof(buf), "%ld%%  @ %ld B/s", pct, g.speed_bps);
        draw_text(SCREEN_W - 44 - 30 - text_width(f_lbl, buf), 388, buf, f_lbl, dim);
    } else if (!running){
        draw_glass(44, 340, SCREEN_W - 88, 96, 22, 26, 60);
        draw_text(80, 352, "服务器未开启", f_sub, white);
        snprintf(buf, sizeof(buf), "%s", g.status[0] ? g.status : "按 A 键开启局域网服务器");
        draw_text(80, 390, buf, f_tiny, dim);
    } else {
        draw_glass(44, 340, SCREEN_W - 88, 96, 22, 26, 26);
        draw_text(80, 352, "等待传输或 AI 操作…", f_sub, dim);
        draw_text(80, 390, "AI 写入权限处于只读模式时，AI 只能浏览与读取文件", f_tiny, faint);
    }

    // ---- read-only banner ----
    if (mcpui_get_mode() == MCP_RW_RO && cfg_read_only == 0){
        snprintf(buf, sizeof(buf), "AI 权限: 只读 — AI 只能浏览和读取，按 Y 解锁其他模式");
        int w = text_width(f_tiny, buf) + 44;
        draw_pill(SCREEN_W/2, 476, w, 40, 255, 255, 255, 26);
        draw_text_centered(SCREEN_W/2, 476, buf, f_tiny, dim);
    }

    // ---- auth line ----
    if (cfg_read_only){
        int w = text_width(f_tiny, "全局只读模式") + 44;
        draw_pill(SCREEN_W/2, 528, w, 40, 255, 190, 90, 40);
        draw_text_centered(SCREEN_W/2, 528, "全局只读模式", f_tiny, amber_dim);
    } else if (cfg_auth_header[0] || cfg_mcp_token[0]){
        int w = text_width(f_tiny, "已启用访问认证 (Basic / Bearer)") + 44;
        draw_pill(SCREEN_W/2, 528, w, 40, 255, 255, 255, 26);
        draw_text_centered(SCREEN_W/2, 528, "已启用访问认证 (Basic / Bearer)", f_tiny, dim);
    }

    // ---- footer hints ----
    struct { const char *key; const char *txt; } hints[] = {
        { "A", "启动 / 允许" },
        { "X", "停止 / 拒绝" },
        { "Y", "切换 AI 权限" },
        { "+", "退出" },
    };
    int total_w = 0;
    int gap = 14;
    int widths[4];
    for (int i = 0; i < 4; i++){
        widths[i] = 40 + text_width(f_tiny, hints[i].txt) + 36;
        total_w += widths[i];
    }
    total_w += gap * 3;
    int hx = (SCREEN_W - total_w) / 2;
    for (int i = 0; i < 4; i++){
        draw_pill(hx + widths[i]/2, 658, widths[i], 46, 255, 255, 255, 34);
        roundedRectangleRGBA(ren, hx, 635, hx + widths[i], 681, 23, 255, 255, 255, 64);
        draw_text(hx + 20, 646, hints[i].key, f_lbl, white);
        draw_text(hx + 56, 648, hints[i].txt, f_tiny, dim);
        hx += widths[i] + gap;
    }

    SDL_RenderPresent(ren);
}

// ------------------------------------------------------------------
// Entry point
// ------------------------------------------------------------------

int main(int argc, char **argv){
    (void)argc; (void)argv;

    romfsInit();
    socketInitializeDefault();
    config_load();
    appletSetAutoSleepDisabled(true);
    detect_local_ip();

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0){
        goto cleanup;
    }
    if (TTF_Init() != 0){
        goto cleanup;
    }

    win = SDL_CreateWindow("NX Uploader AI",
                           SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                           SCREEN_W, SCREEN_H, 0);
    if (!win) goto cleanup;
    ren = SDL_CreateRenderer(win, -1,
                             SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
    if (!ren) goto cleanup;

    f_h1   = TTF_OpenFontIndex(FONT_PATH, 40, 0);
    f_sub  = TTF_OpenFontIndex(FONT_PATH, 26, 0);
    f_body = TTF_OpenFontIndex(FONT_PATH, 30, 0);
    f_lbl  = TTF_OpenFontIndex(FONT_PATH, 21, 0);
    f_tiny = TTF_OpenFontIndex(FONT_PATH, 18, 0);
    if (!f_h1 || !f_sub || !f_body || !f_lbl || !f_tiny) goto cleanup;

    wallpaper = make_wallpaper();

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    memset(&g, 0, sizeof(g));
    g.port = cfg_port;
    g.free_bytes = storage_free_bytes();
    g.total_bytes = storage_total_bytes();
    strcpy(g.status, "按 A 键开启服务器");
    strcpy(g.last_name, "");

    if (mkdir(cfg_upload_dir, 0777) != 0 && errno != EEXIST) {
        strcpy(g.status, "无法创建上传目录");
    }
    if (strcmp(cfg_root, "sdmc:/") != 0) {
        mkdir(cfg_root, 0777);
    }

    Thread t;
    int thread_active = 0;

    while (appletMainLoop() && !g.stop_requested){
        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);
        int pending = (mcpui_pending_state() == 1) || (mcpui_http_pending_state() == 1);

        if (kDown & HidNpadButton_Plus){
            g.stop_requested = 1;
        }

        if (kDown & HidNpadButton_Y){
            int m = mcpui_get_mode();
            mcpui_set_mode((m + 1) % 3);
        }

        // A starts the server; while a write confirmation is pending it
        // approves the pending AI operation instead.
        if ((kDown & HidNpadButton_A) && !g.stop_requested){
            if (pending){
                g.mcp_approve_req = 1;
            } else if (!thread_active){
                memset(&g, 0, sizeof(g));
                g.running = 1;
                g.port = cfg_port;
                g.free_bytes = storage_free_bytes();
                strcpy(g.status, "启动中…");
                strcpy(g.last_name, "");
                if (threadCreate(&t, server_thread, NULL, NULL, 0x20000, 0x2C, -2) == 0){
                    threadStart(&t);
                    thread_active = 1;
                } else {
                    g.running = 0;
                    strcpy(g.status, "线程创建失败");
                }
            }
        }

        // X stops the server; while pending it denies the AI operation.
        if ((kDown & HidNpadButton_X) && !g.stop_requested){
            if (pending){
                g.mcp_deny_req = 1;
            } else if (thread_active){
                g.stop_requested = 1;
                strcpy(g.status, "正在停止服务器…");
                u64 spin_start = armGetSystemTick();
                while (g.running && armGetSystemTick() - spin_start < armGetSystemTickFreq() * 35){
                    // keep drawing while waiting for the server thread
                    svcSleepThread(50'000'000ull);
                    draw_ui();
                }
                threadWaitForExit(&t);
                threadClose(&t);
                g.stop_requested = 0;
                thread_active = 0;
                strcpy(g.status, "服务器已停止 — 按 A 开启");
            }
        }

        static u64 last_ip_check = 0;
        static u64 last_free_check = 0;
        u64 now = armGetSystemTick();
        if (now - last_ip_check > armGetSystemTickFreq()){
            detect_local_ip();
            last_ip_check = now;
        }
        if (now - last_free_check > armGetSystemTickFreq() * 2){
            g.free_bytes = storage_free_bytes();
            g.total_bytes = storage_total_bytes();
            last_free_check = now;
        }

        draw_ui();
        SDL_Delay(16);
    }

    if (thread_active){
        g.stop_requested = 1;
        threadWaitForExit(&t);
        threadClose(&t);
    }

cleanup:
    if (wallpaper) SDL_DestroyTexture(wallpaper);
    if (f_h1)   TTF_CloseFont(f_h1);
    if (f_sub)  TTF_CloseFont(f_sub);
    if (f_body) TTF_CloseFont(f_body);
    if (f_lbl)  TTF_CloseFont(f_lbl);
    if (f_tiny) TTF_CloseFont(f_tiny);
    if (ren) SDL_DestroyRenderer(ren);
    if (win) SDL_DestroyWindow(win);
    TTF_Quit();
    SDL_Quit();
    romfsExit();
    socketExit();
    return 0;
}
