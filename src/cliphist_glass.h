/* ClipHist Liquid Glass backdrop —— 与 Rocky 同一条管线（2026-11-30 重写）
   抓屏时就缩到 1/8 的桌面缩略图 -> 每格一次双线性采样 -> 可分离 3×3 模糊
   -> 手写双线性放大 -> 边缘棱镜带。

   为什么改（上一版的问题）：
     1. 上一版抓的是**整屏原分辨率**快照（2560×1440 = 14MB），每帧要从中挑
        4×4 个采样点算 1/8 格子 —— 108k 次跨 14MB 的随机读取，几乎每次都是
        cache miss，光玻璃底就要 3.7–4.1ms；
     2. 拖动刷新写死 20ms 定时器。SetTimer 的最小粒度受系统时钟中断限制
        （默认 15.6ms），20ms 实际大约 31ms 一跳，也就是每秒三十几帧 ——
        玻璃里的背景永远比鼠标慢半拍，看起来就是「贴纸 + 发飘」；
     3. 拖动交给 WM_NCHITTEST → HTCAPTION，系统走模态移动循环，窗口内容
        由合成器整体挪走，期间我们的重画是「事后补救」。

   现在照 Rocky 的做法：
     - 抓屏那一下就用 StretchBlt(HALFTONE) 缩到 1/8（320×180，230KB），
       缩略本身就是模糊，采样时整张图都在 L2 里；
     - 拖动自己算：按下标题栏空白 → SetCapture → 越过 3px 起拖 →
       每次鼠标移动 SetWindowPos 跟手 + 按**实测帧耗时**节流重画
       （节流 = 帧耗时 × 1.6，夹在 8..33ms，和 Rocky 的 cd_drag_* 一致）；
     - 定时器彻底退出拖动路径：帧便宜就直接贴着 125Hz 的鼠标消息走。

   本文件由 cliphist.c 在分层窗口函数之后 include，依赖 dib_make/lay_update/g_panel。 */
#ifndef CLIPHIST_GLASS_H
#define CLIPHIST_GLASS_H

/* 抓屏缩放档位：3 = 1/8。采样只读这张小图，位置靠双线性还原。 */
#define GLASS_SNAP_SHIFT       3
/* 拖动节流上下限（毫秒）。和 Rocky 的 CD_DRAG_THROTTLE_MIN/MAX_MS 对齐。 */
#define GLASS_THROTTLE_MIN_MS  8
#define GLASS_THROTTLE_MAX_MS  33
/* 按下到起拖的容差：手抖不算拖，点击不会被吞 */
#define GLASS_DRAG_SLOP        3

static HDC     g_snapDC = NULL;
static HBITMAP g_snapBmp = NULL;
static void   *g_snapBits = NULL;
static int     g_snapW = 0, g_snapH = 0, g_snapX = 0, g_snapY = 0, g_snapOk = 0;
static int     g_snapVW = 0, g_snapVH = 0;      /* 缩略图对应的虚拟屏尺寸 */

static HDC     g_glassDC = NULL;
static HBITMAP g_glassBmp = NULL;
static void   *g_glassBits = NULL;
static int     g_glassW = 0, g_glassH = 0;
static int     g_glassDirty = 1;
static int     g_glassWinDrag = 0;              /* 1 = 正在拖动窗口 */
static DWORD   g_glassLastMove = 0;
static unsigned char *g_glassSmall = NULL, *g_glassTmp = NULL;
static int     g_glassSmallCap = 0;
static double  g_glassLastBuildMs = 0;

/* ---- 拖动跟手状态（对齐 Rocky 的 cd_drag_t） ---- */
static int     g_dragCan = 0;                   /* 这一下按在标题栏空白，可以拖 */
static int     g_dragMoving = 0;                /* 已越过阈值，正在拖 */
static POINT   g_dragPressScreen;               /* 按下时的屏幕光标坐标 */
static RECT    g_dragPressWin;                  /* 按下时的窗口矩形 */
static double  g_glassLastRenderMs = 0;         /* 上次重画的时刻（毫秒，QPC） */
static double  g_glassFrameMs = 0;              /* 整帧耗时的滑动平均 */
static double  g_glassQpf = 0;                  /* QueryPerformanceFrequency 缓存 */

static void glass_perf_log(double frameMs, double buildMs, int thrMs)
{
    wchar_t path[MAX_PATH], tmp[MAX_PATH];
    FILE *f;
    if (g_perfWant < 0) {
        wchar_t v[16];
        g_perfWant = GetEnvironmentVariableW(L"CLIPHIST_GLASS_PERF", v, 16) > 0 ? 1 : 0;
    }
    if (!g_perfWant) return;
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(path, MAX_PATH, L"%scliphist_glass_perf.log", tmp);
    f = _wfopen(path, L"a");
    if (f) {
        /* 帧 玻璃底 节流 UI绘制 alpha+上传 */
        fprintf(f, "%.3f %.3f %d %.3f %.3f\n",
                frameMs, buildMs, thrMs, g_frameDrawMs, g_framePresentMs);
        fclose(f);
    }
}

static double glass_ms_since(LARGE_INTEGER *t0)
{
    LARGE_INTEGER t1;
    if (g_glassQpf <= 0.0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_glassQpf = (double)f.QuadPart;
    }
    QueryPerformanceCounter(&t1);
    if (g_glassQpf <= 0.0) return 0.0;
    return (double)(t1.QuadPart - t0->QuadPart) * 1000.0 / g_glassQpf;
}

/* 单调毫秒时钟。拖动节流不能用 GetTickCount：它的步进跟系统时钟中断走
   （默认 15.6ms），比它小的节流值统统被抬成 15.6 —— 看起来就是「不到 64fps」。 */
static double glass_now_ms(void)
{
    LARGE_INTEGER t;
    if (g_glassQpf <= 0.0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_glassQpf = (double)f.QuadPart;
    }
    QueryPerformanceCounter(&t);
    if (g_glassQpf <= 0.0) return 0.0;
    return (double)t.QuadPart * 1000.0 / g_glassQpf;
}

static void glass_free_all(void)
{
    if (g_snapDC) { gp_forget(); DeleteDC(g_snapDC); g_snapDC = NULL; }
    if (g_snapBmp) { DeleteObject(g_snapBmp); g_snapBmp = NULL; }
    g_snapBits = NULL; g_snapW = g_snapH = 0; g_snapOk = 0;
    g_snapVW = g_snapVH = 0;

    if (g_glassDC) { gp_forget(); DeleteDC(g_glassDC); g_glassDC = NULL; }
    if (g_glassBmp) { DeleteObject(g_glassBmp); g_glassBmp = NULL; }
    g_glassBits = NULL; g_glassW = g_glassH = 0; g_glassDirty = 1;

    free(g_glassSmall); g_glassSmall = NULL;
    free(g_glassTmp); g_glassTmp = NULL;
    g_glassSmallCap = 0;
}

static void glass_mark_dirty(void)
{
    g_glassDirty = 1;
}

/* 拖动节流：帧便宜就贴紧鼠标（8ms），帧贵才放宽（最多 33ms）。
   还没量过帧耗时的时候退回 20ms（老值）。 */
static int glass_throttle_ms(void)
{
    int thr;
    if (g_glassFrameMs <= 0.0) return 20;
    thr = (int)(g_glassFrameMs * 1.6 + 0.5);
    if (thr < GLASS_THROTTLE_MIN_MS) thr = GLASS_THROTTLE_MIN_MS;
    if (thr > GLASS_THROTTLE_MAX_MS) thr = GLASS_THROTTLE_MAX_MS;
    return thr;
}

/* 抓整个虚拟桌面 —— 但**当场缩到 1/8**（Glass 的采样源）。
   只在面板隐藏时调用，所以不会把面板自己拍进去。 */
static void glass_capture_screen(void)
{
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    int sw, sh, unit = 1 << GLASS_SNAP_SHIFT;
    HDC sdc;

    if (vw <= 0 || vh <= 0) {
        vx = 0; vy = 0;
        vw = GetSystemMetrics(SM_CXSCREEN);
        vh = GetSystemMetrics(SM_CYSCREEN);
    }
    if (vw <= 0 || vh <= 0) return;

    sw = (vw + unit - 1) / unit;
    sh = (vh + unit - 1) / unit;
    if (sw < 8) sw = 8;
    if (sh < 8) sh = 8;

    if (!g_snapDC || g_snapW != sw || g_snapH != sh) {
        if (g_snapDC) { gp_forget(); DeleteDC(g_snapDC); g_snapDC = NULL; }
        if (g_snapBmp) { DeleteObject(g_snapBmp); g_snapBmp = NULL; }
        if (!dib_make(&g_snapDC, &g_snapBmp, &g_snapBits, sw, sh)) {
            g_snapOk = 0;
            return;
        }
        g_snapW = sw; g_snapH = sh;
    }
    g_snapX = vx; g_snapY = vy;
    g_snapVW = vw; g_snapVH = vh;

    sdc = GetDC(NULL);
    if (!sdc) { g_snapOk = 0; return; }
    /* HALFTONE：让 GDI 按面积平均缩，等价于一次 8×8 盒式模糊 */
    SetStretchBltMode(g_snapDC, HALFTONE);
    SetBrushOrgEx(g_snapDC, 0, 0, NULL);
    g_snapOk = StretchBlt(g_snapDC, 0, 0, sw, sh, sdc, vx, vy, vw, vh,
                          SRCCOPY | CAPTUREBLT) ? 1 : 0;
    ReleaseDC(NULL, sdc);
    g_glassDirty = 1;
}

/* 从 1/8 缩略图取一次双线性采样。fx/fy 是缩略图坐标（可为负）。
   返回 0 = 落在快照外（多显示器之间的空隙 / 面板伸到虚拟屏外）。 */
static int glass_snap_sample(double fx, double fy, int *pr, int *pg, int *pb)
{
    int x0, y0, x1, y1;
    double tx, ty, w00, w10, w01, w11;
    const unsigned char *p00, *p10, *p01, *p11;

    if (!g_snapBits || g_snapW < 1 || g_snapH < 1) return 0;
    if (fx < -0.5 || fy < -0.5) return 0;
    if (fx > (double)g_snapW - 0.5 || fy > (double)g_snapH - 0.5) return 0;

    x0 = (int)floor(fx); y0 = (int)floor(fy);
    tx = fx - x0; ty = fy - y0;
    x1 = x0 + 1; y1 = y0 + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x0 > g_snapW - 1) x0 = g_snapW - 1;
    if (x1 > g_snapW - 1) x1 = g_snapW - 1;
    if (y0 > g_snapH - 1) y0 = g_snapH - 1;
    if (y1 > g_snapH - 1) y1 = g_snapH - 1;

    p00 = (const unsigned char *)g_snapBits + ((size_t)y0 * g_snapW + x0) * 4;
    p10 = (const unsigned char *)g_snapBits + ((size_t)y0 * g_snapW + x1) * 4;
    p01 = (const unsigned char *)g_snapBits + ((size_t)y1 * g_snapW + x0) * 4;
    p11 = (const unsigned char *)g_snapBits + ((size_t)y1 * g_snapW + x1) * 4;

    w00 = (1.0 - tx) * (1.0 - ty);
    w10 = tx * (1.0 - ty);
    w01 = (1.0 - tx) * ty;
    w11 = tx * ty;

    *pb = (int)(p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11 + 0.5);
    *pg = (int)(p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11 + 0.5);
    *pr = (int)(p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11 + 0.5);
    return 1;
}

/* 玻璃底：1/8 小图上采样 + 染色 + 高光 + 可分离模糊，再双线性放大回面板，
   最后只描最外 18px 的棱镜带。整条流程在拖动时每帧都跑，必须便宜。 */
static int glass_build_full(int w, int h)
{
    int gw, gh, need, gx, gy, pass;
    RECT wr;
    int baseX, baseY;
    unsigned char *s, *t;
    BYTE *dst;
    long long sy16, sx16;
    double kx, ky;

    if (!g_snapOk || !g_snapBits || w <= 0 || h <= 0) return 0;
    if (!g_glassDC || g_glassW != w || g_glassH != h) {
        if (g_glassDC) { gp_forget(); DeleteDC(g_glassDC); g_glassDC = NULL; }
        if (g_glassBmp) { DeleteObject(g_glassBmp); g_glassBmp = NULL; }
        if (!dib_make(&g_glassDC, &g_glassBmp, &g_glassBits, w, h)) return 0;
        g_glassW = w; g_glassH = h;
    }

    gw = (w + 7) / 8;
    gh = (h + 7) / 8;
    if (gw < 1 || gh < 1) return 0;
    need = gw * gh * 4;
    if (g_glassSmallCap < need) {
        unsigned char *a = (unsigned char *)realloc(g_glassSmall, (size_t)need);
        unsigned char *b = (unsigned char *)realloc(g_glassTmp, (size_t)need);
        if (!a || !b) { free(a); free(b); g_glassSmall = g_glassTmp = NULL; g_glassSmallCap = 0; return 0; }
        g_glassSmall = a; g_glassTmp = b; g_glassSmallCap = need;
    }
    s = g_glassSmall; t = g_glassTmp;

    GetWindowRect(g_panel, &wr);
    baseX = wr.left - g_snapX;          /* 面板左上角在虚拟屏里的物理像素坐标 */
    baseY = wr.top - g_snapY;

    /* 屏幕物理像素 -> 缩略图像素 */
    kx = g_snapVW > 0 ? (double)g_snapW / (double)g_snapVW : 1.0 / (double)(1 << GLASS_SNAP_SHIFT);
    ky = g_snapVH > 0 ? (double)g_snapH / (double)g_snapVH : 1.0 / (double)(1 << GLASS_SNAP_SHIFT);

    /* ---- 1. 1/8 小图：一次双线性采样 + 材质染色 + 高光 + 环境色 ---- */
    {
        double dux = (double)w / gw;     /* 每格 = 多少物理像素 */
        double duy = (double)h / gh;

        for (gy = 0; gy < gh; gy++) {
            unsigned char *row = s + (size_t)gy * gw * 4;
            double fy = ((double)baseY + (gy + 0.5) * duy) * ky - 0.5;

            for (gx = 0; gx < gw; gx++) {
                double fx = ((double)baseX + (gx + 0.5) * dux) * kx - 0.5;
                int idx = gx * 4;
                int sr, sg, sb;

                if (!glass_snap_sample(fx, fy, &sr, &sg, &sb)) {
                    /* 快照之外：用低饱和灰蓝兜底，不让面板出现黑块 */
                    if (g_dark) { sr = 33; sg = 38; sb = 50; }
                    else        { sr = 232; sg = 237; sb = 246; }
                }

                /* 磨砂染色：深色模式向面板深色收，浅色向白收；
                   混入比例由材质弹层的「材质通透度」滑块控制。 */
                {
                    int mix = g_matTint;
                    int tr = g_dark ? 24 : 255;
                    int tg = g_dark ? 30 : 255;
                    int tb = g_dark ? 42 : 255;
                    int lum;
                    if (mix < 30) mix = 30;
                    if (mix > 80) mix = 80;
                    sr = (sr * (100 - mix) + tr * mix) / 100;
                    sg = (sg * (100 - mix) + tg * mix) / 100;
                    sb = (sb * (100 - mix) + tb * mix) / 100;
                    lum = (sr * 77 + sg * 151 + sb * 28) >> 8;
                    sr = (sr * 4 + lum) / 5;
                    sg = (sg * 4 + lum) / 5;
                    sb = (sb * 4 + lum) / 5;
                }

                /* 缓慢流动的细碎高光：在 1/8 小图上做一条斜向柔光带，
                   随后被小半径模糊抹开，最后被双线性放大成很宽的光扫。 */
                if (g_matSheen) {
                    int band = (gx * 3 + gy * 2 + g_sheenPhase) % 260;
                    int d = band < 130 ? band : 260 - band;
                    if (d < 26) {
                        int add = (26 - d) * 13 / 26;
                        sr += add;
                        sg += add;
                        sb += add + 2;
                    }
                }

                /* 环境色：左上冷蓝、右下暖桃，克制到几乎只是色温 */
                {
                    int u = gw > 1 ? gx * 100 / (gw - 1) : 0;
                    int v = gh > 1 ? gy * 100 / (gh - 1) : 0;
                    int cool = (100 - u) * (100 - v) / 100;
                    int warm = u * v / 100;
                    sr += warm * (g_dark ? 4 : 8) / 100;
                    sb += cool * (g_dark ? 8 : 14) / 100;
                }

                if (sr < 0) sr = 0; else if (sr > 255) sr = 255;
                if (sg < 0) sg = 0; else if (sg > 255) sg = 255;
                if (sb < 0) sb = 0; else if (sb > 255) sb = 255;
                row[idx + 0] = (unsigned char)sb;
                row[idx + 1] = (unsigned char)sg;
                row[idx + 2] = (unsigned char)sr;
                row[idx + 3] = 255;
            }
        }
    }

    /* ---- 2. 可分离 3×3 模糊（[1 2 1]⊗[1 2 1]/16）----
       原来是把 9 个邻居乘权重一次算完；拆成横竖两趟结果一样，
       但每格从 27 次乘加降到 12 次，默认 3 趟能省一半以上。 */
    {
        int passes = 1 + (g_matBlur * 4 + 50) / 100;
        if (passes < 1) passes = 1;
        if (passes > 5) passes = 5;
        for (pass = 0; pass < passes; pass++) {
            for (gy = 0; gy < gh; gy++) {
                unsigned char *src = s + (size_t)gy * gw * 4;
                unsigned char *row = t + (size_t)gy * gw * 4;
                for (gx = 0; gx < gw; gx++) {
                    int xl = gx > 0 ? gx - 1 : 0;
                    int xr = gx < gw - 1 ? gx + 1 : gw - 1;
                    int c;
                    for (c = 0; c < 3; c++)
                        row[gx * 4 + c] = (unsigned char)
                            ((src[xl * 4 + c] + 2 * src[gx * 4 + c] + src[xr * 4 + c] + 2) >> 2);
                    row[gx * 4 + 3] = 255;
                }
            }
            for (gy = 0; gy < gh; gy++) {
                int yu = gy > 0 ? gy - 1 : 0;
                int yd = gy < gh - 1 ? gy + 1 : gh - 1;
                unsigned char *up  = t + (size_t)yu * gw * 4;
                unsigned char *mid = t + (size_t)gy * gw * 4;
                unsigned char *dn  = t + (size_t)yd * gw * 4;
                unsigned char *row = s + (size_t)gy * gw * 4;
                for (gx = 0; gx < gw; gx++) {
                    int c;
                    for (c = 0; c < 3; c++)
                        row[gx * 4 + c] = (unsigned char)
                            ((up[gx * 4 + c] + 2 * mid[gx * 4 + c] + dn[gx * 4 + c] + 2) >> 2);
                    row[gx * 4 + 3] = 255;
                }
            }
        }
    }

    /* ---- 3. 手写双线性放大：X 方向权重每帧只算一次；Y/通道用 8.8 定点，
       避免逐像素浮点乘法和除法，也避免调用 GDI+。 */
    dst = (BYTE *)g_glassBits;
    {
        int x0s[2048], x1s[2048], xw8[2048];
        if (w > 2048) return 0;
        for (gx = 0; gx < w; gx++) {
            int x0, x1;
            sx16 = ((long long)(2 * gx + 1) * gw * 32768) / w - 32768;
            if (sx16 < 0) sx16 = 0;
            if (sx16 > (long long)(gw - 1) * 65536) sx16 = (long long)(gw - 1) * 65536;
            x0 = (int)(sx16 >> 16);
            x1 = x0 + 1; if (x1 >= gw) x1 = gw - 1;
            x0s[gx] = x0;
            x1s[gx] = x1;
            xw8[gx] = ((int)(sx16 & 0xffff) * 256) >> 16;   /* 0..255 */
        }
        for (gy = 0; gy < h; gy++) {
            BYTE *row = dst + (size_t)gy * w * 4;
            BYTE *srow0, *srow1;
            int y0, y1, wy;
            sy16 = ((long long)(2 * gy + 1) * gh * 32768) / h - 32768;
            if (sy16 < 0) sy16 = 0;
            if (sy16 > (long long)(gh - 1) * 65536) sy16 = (long long)(gh - 1) * 65536;
            y0 = (int)(sy16 >> 16);
            y1 = y0 + 1; if (y1 >= gh) y1 = gh - 1;
            wy = ((int)(sy16 & 0xffff) * 256) >> 16;
            srow0 = s + (size_t)y0 * gw * 4;
            srow1 = s + (size_t)y1 * gw * 4;
            for (gx = 0; gx < w; gx++) {
                int x0 = x0s[gx], x1 = x1s[gx], wx = xw8[gx];
                const BYTE *p00 = srow0 + x0 * 4;
                const BYTE *p10 = srow0 + x1 * 4;
                const BYTE *p01 = srow1 + x0 * 4;
                const BYTE *p11 = srow1 + x1 * 4;
                int c;
                for (c = 0; c < 3; c++) {
                    int top = p00[c] * (256 - wx) + p10[c] * wx;
                    int bot = p01[c] * (256 - wx) + p11[c] * wx;
                    int v;
                    top = (top + 128) >> 8;
                    bot = (bot + 128) >> 8;
                    v = (top * (256 - wy) + bot * wy + 128) >> 8;
                    row[gx * 4 + c] = (BYTE)v;
                }
                row[gx * 4 + 3] = 255;
            }
        }
    }

    /* ---- 4. 棱镜边：只扫最外 18px 环带，内部像素一个都不碰 ---- */
    {
        int band = S(18);
        int x, y;
        if (band < 10) band = 10;
        for (y = 0; y < h; y++) {
            int dy = mini(y, h - 1 - y);
            if (dy >= band) continue;
            for (x = 0; x < w; x++) {
                int dx = mini(x, w - 1 - x);
                int d = mini(dx, dy);
                int k, idx;
                BYTE *p;
                if (d >= band) continue;
                k = (band - d) * 256 / band;
                idx = (y * w + x) * 4;
                p = (BYTE *)g_glassBits + idx;
                {
                    int add = (g_dark ? 10 : 18) * k / 256;
                    int cool = g_matDisp && (x < band || y < band) ? 4 * k / 256 : 0;
                    int warm = g_matDisp && (x >= w - band || y >= h - band) ? 4 * k / 256 : 0;
                    int b = p[0] + add + cool;
                    int g = p[1] + add;
                    int r = p[2] + add + warm;
                    if (b > 255) b = 255;
                    if (g > 255) g = 255;
                    if (r > 255) r = 255;
                    p[0] = (BYTE)b; p[1] = (BYTE)g; p[2] = (BYTE)r;
                }
            }
        }
    }

    g_glassDirty = 0;
    return 1;
}

static int glass_blit_to(HDC mem, int w, int h)
{
    if (!g_snapOk) return 0;
    if (g_glassDirty || !g_glassDC || g_glassW != w || g_glassH != h) {
        LARGE_INTEGER t0;
        QueryPerformanceCounter(&t0);
        if (!glass_build_full(w, h)) return 0;
        g_glassLastBuildMs = glass_ms_since(&t0);
    }
    if (!g_glassDC) return 0;
    if (mem == g_layDC && g_layBits) {
        memcpy(g_layBits, g_glassBits, (size_t)w * h * 4);
    } else {
        BitBlt(mem, 0, 0, w, h, g_glassDC, 0, 0, SRCCOPY);
    }
    return 1;
}

/* ==================== 拖动跟手（对齐 Rocky 的 cd_drag_*） ====================
   按下标题栏空白 → 记起点、抓鼠标；移动超过 3px 才算拖；之后每次鼠标移动
   都先把窗口搬到光标位置（SetWindowPos），再按实测帧耗时节流重画玻璃。
   不重量化「鼠标一秒上千个消息」的问题：节流下限 8ms 正好是一个 125Hz
   鼠标采样周期，帧便宜时等于每条消息都跟。 */
static void glass_drag_press(void)
{
    if (!g_panel || !g_panelVisible) return;
    g_dragCan = 1;
    g_dragMoving = 0;
    GetCursorPos(&g_dragPressScreen);
    GetWindowRect(g_panel, &g_dragPressWin);
    g_glassLastRenderMs = 0;
    sheen_stop();                 /* 拖动帧优先，别和高光定时器抢着重画 */
    SetCapture(g_panel);
}

/* 拖动中收到鼠标移动。返回 1 = 这一下按在标题栏、调用方直接 return。 */
static int glass_drag_follow(void)
{
    POINT sp;
    double now;
    int thr;

    if (!g_dragCan) return 0;
    GetCursorPos(&sp);

    if (!g_dragMoving) {
        int dx = sp.x - g_dragPressScreen.x;
        int dy = sp.y - g_dragPressScreen.y;
        if (dx > GLASS_DRAG_SLOP || dx < -GLASS_DRAG_SLOP ||
            dy > GLASS_DRAG_SLOP || dy < -GLASS_DRAG_SLOP) {
            g_dragMoving = 1;
            g_glassWinDrag = 1;
        }
    }
    if (!g_dragMoving) return 1;

    /* 坐标全用屏幕像素：窗口自己在动，客户区坐标每帧都在变，
       拿它算增量会越拖越歪。 */
    SetWindowPos(g_panel, NULL,
                 g_dragPressWin.left + (sp.x - g_dragPressScreen.x),
                 g_dragPressWin.top + (sp.y - g_dragPressScreen.y),
                 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    /* 节流走 QPC：GetTickCount 的粒度是系统时钟中断（默认 15.6ms），
       12ms 的节流会被它抬到 15.6ms，帧率白白锁在 64 —— 这也是上一版
       「20ms 定时器实际 31ms」的同一个坑。 */
    now = glass_now_ms();
    thr = glass_throttle_ms();
    if (now - g_glassLastRenderMs >= (double)thr) {
        LARGE_INTEGER t0;
        double ms;
        g_glassLastRenderMs = now;
        g_glassDirty = 1;
        QueryPerformanceCounter(&t0);
        lay_update();
        ms = glass_ms_since(&t0);
        g_glassFrameMs = (g_glassFrameMs <= 0.0) ? ms : (g_glassFrameMs * 0.7 + ms * 0.3);
        glass_perf_log(ms, g_glassLastBuildMs, thr);
        g_glassLastMove = GetTickCount();
    }
    return 1;
}

/* 松手：补一帧干净画面（拖动中可能只跑到节流边界），恢复高光定时器。 */
static void glass_drag_end(void)
{
    if (g_dragMoving) {
        g_glassDirty = 1;
        lay_update();
    }
    if (GetCapture() == g_panel) ReleaseCapture();
    g_dragCan = 0;
    g_dragMoving = 0;
    g_glassWinDrag = 0;
    g_glassLastMove = GetTickCount();
    sheen_start();
}

/* 面板被隐藏/关闭时中断拖动，不留下悬挂的 capture。 */
static void glass_drag_abort(void)
{
    if (GetCapture() == g_panel) ReleaseCapture();
    g_dragCan = 0;
    g_dragMoving = 0;
    g_glassWinDrag = 0;
}

static int glass_is_busy(void)
{
    return g_dragMoving || g_glassWinDrag;
}

#endif
