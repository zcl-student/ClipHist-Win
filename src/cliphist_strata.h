/* ============================================================
   cliphist_strata.h  —  STRATA 连续曲率圆角 + 类型色环境光
   由设计稿 cliphist-strata.html 实时生成
   当前参数：R = 16 px（96DPI 基准）  s = 0.600  DPI = 96
   依赖：gdi32 / msimg32（GradientFill，源码已在用）/ math.h
   用法：#include "cliphist_strata.h"  放在 gc_brush / gc_pen / fill_grad_h 之后
   ============================================================ */
#ifndef CLIPHIST_STRATA_H
#define CLIPHIST_STRATA_H

#define SQ_CORNER_BASE 16        /* 外框圆角基准，替掉 CORNER_BASE */
#define SQ_SMOOTH      0.600   /* 曲率平滑：0 = 标准圆弧，1 = 整角贝塞尔 */
#define SQ_SEG         16        /* 每条贝塞尔采样段数 */
#define SQ_ARC         10        /* 保留圆弧采样段数 */
#define SQ_MAXPTS      192       /* 4 * (1 + 2*16 + 10) + 1 = 173，留余量 */
#define SQ_CACHE_N     24        /* 顶点缓存条数，思路同 buf_get / gc_brush */
#define SQ_PI          3.14159265358979323846

/* 一个角的几何：直线 → 曲率渐变贝塞尔 → 圆弧 → 曲率渐变贝塞尔 → 直线
   κ(切点) = 0 且 κ(弧接点) = 1/R  ⇒ G2 连续（不是只有 G1） */
typedef struct {
    double R, s, p, a, b, arc;
    double B1x, B2x, P1x, P1y, P2x, P2y, phi1, phi2;
    int circ, zero;
} SqGeom;

static SqGeom sq_geom(double R, double s)
{
    SqGeom g; double phi1, K;
    if (s < 0) s = 0;
    if (s > 1) s = 1;
    g.R = R; g.s = s; g.circ = 0; g.zero = 0;
    g.a = g.b = g.B1x = g.B2x = g.P1x = g.P1y = g.P2x = g.P2y = 0;
    g.phi1 = g.phi2 = 0;
    if (R <= 0.0001) { g.R = 0; g.s = 0; g.p = 0; g.arc = 0; g.zero = 1; g.circ = 1; return g; }
    if (s < 1e-4)    { g.s = 0; g.p = R; g.arc = 90; g.circ = 1; return g; }
    phi1   = (-90.0 - 45.0 * s) * SQ_PI / 180.0;
    g.a    = -cos(phi1);
    g.b    = -sin(phi1);
    g.p    = R * (1.0 + s);
    g.arc  = 90.0 * (1.0 - s);
    K      = R * (g.b * (1.0 - g.b) + g.a * (1.0 - g.a));
    g.B2x  = K / g.a;
    /* κ(P2) = 2uδ / (3(u²+v²)^1.5) = 1/R，且 u²+v² = u²/a²
       ⇒ δ = 3u² / (2R·a³) = 1.5R(1-b)² / a³ */
    g.B1x  = g.B2x + 1.5 * R * (1.0 - g.b) * (1.0 - g.b) / (g.a * g.a * g.a);
    g.P1x  = R * (1.0 - g.a); g.P1y = R * (1.0 - g.b);
    g.P2x  = R * (1.0 - g.b); g.P2y = R * (1.0 - g.a);
    g.phi1 = phi1;
    g.phi2 = (-180.0 + 45.0 * s) * SQ_PI / 180.0;
    return g;
}

/* 小尺寸元素自动收敛：p = R(1+s) 不能超过短边的一半 */
static SqGeom sq_fit(int w, int h, int r, double s)
{
    double half = (w < h ? w : h) / 2.0;
    double R = (r < half ? r : half), sm = s, lim;
    if (R < 0) R = 0;
    if (sm < 0) sm = 0;
    if (sm > 1) sm = 1;
    if (R > 0) { lim = half / R - 1.0; if (sm > lim) sm = lim; if (sm < 0) sm = 0; }
    else sm = 0;
    return sq_geom(R, sm);
}

static void sq_bez(const double *p0, const double *p1,
                   const double *p2, const double *p3, double t, double *out)
{
    double u = 1.0 - t;
    out[0] = u*u*u*p0[0] + 3*u*u*t*p1[0] + 3*u*t*t*p2[0] + t*t*t*p3[0];
    out[1] = u*u*u*p0[1] + 3*u*u*t*p1[1] + 3*u*t*t*p2[1] + t*t*t*p3[1];
}

static int sq_put(POINT *pts, int n, double ox, double oy,
                  double ux, double uy, double vx, double vy, double lx, double ly)
{
    pts[n].x = (LONG)(ox + lx * ux + ly * vx + 0.5);
    pts[n].y = (LONG)(oy + lx * uy + ly * vy + 0.5);
    return n + 1;
}

/* 单角：局部 (lx,ly) 经 u/v 基向量映射到全局。
   遍历顺序 T_v → B1 → B2 → P2 → 圆弧 → P1 → B2' → B1' → T_u */
static int sq_corner(const SqGeom *g, double ox, double oy,
                     double ux, double uy, double vx, double vy, POINT *pts, int n)
{
    int k; double ph, q[2];
    n = sq_put(pts, n, ox, oy, ux, uy, vx, vy, 0, g->p);
    if (g->circ) {
        for (k = 1; k <= SQ_ARC; k++) {
            ph = (-180.0 + 90.0 * k / SQ_ARC) * SQ_PI / 180.0;
            n = sq_put(pts, n, ox, oy, ux, uy, vx, vy,
                       g->R + g->R * cos(ph), g->R + g->R * sin(ph));
        }
        return n;
    }
    {
        double a0[2], a1[2], a2[2], a3[2];
        a0[0] = 0;     a0[1] = g->p;
        a1[0] = 0;     a1[1] = g->B1x;
        a2[0] = 0;     a2[1] = g->B2x;
        a3[0] = g->P2x; a3[1] = g->P2y;
        for (k = 1; k <= SQ_SEG; k++) {
            sq_bez(a0, a1, a2, a3, (double)k / SQ_SEG, q);
            n = sq_put(pts, n, ox, oy, ux, uy, vx, vy, q[0], q[1]);
        }
        for (k = 1; k <= SQ_ARC; k++) {
            ph = g->phi2 + (g->phi1 - g->phi2) * k / SQ_ARC;
            n = sq_put(pts, n, ox, oy, ux, uy, vx, vy,
                       g->R + g->R * cos(ph), g->R + g->R * sin(ph));
        }
        /* 第二条贝塞尔从 P1 起，不是从 P2 起 */
        a0[0] = g->P1x; a0[1] = g->P1y;
        a1[0] = g->B2x; a1[1] = 0;
        a2[0] = g->B1x; a2[1] = 0;
        a3[0] = g->p;   a3[1] = 0;
        for (k = 1; k <= SQ_SEG; k++) {
            sq_bez(a0, a1, a2, a3, (double)k / SQ_SEG, q);
            n = sq_put(pts, n, ox, oy, ux, uy, vx, vy, q[0], q[1]);
        }
    }
    return n;
}

/* 整框多边形。按 RoundRect(x, y, x+w, y+h) 的像素约定取 w-1 / h-1，
   这样 1px 画笔落点与现有 round_rect 完全一致。 */
static int sq_poly(int w, int h, int r, double s, POINT *pts)
{
    SqGeom g; int n = 0;
    double W = w - 1, H = h - 1;
    if (w <= 0 || h <= 0) return 0;
    g = sq_fit((int)W, (int)H, r, s);
    if (g.zero) {
        pts[0].x = 0;     pts[0].y = 0;
        pts[1].x = (LONG)W; pts[1].y = 0;
        pts[2].x = (LONG)W; pts[2].y = (LONG)H;
        pts[3].x = 0;     pts[3].y = (LONG)H;
        return 4;
    }
    n = sq_put(pts, 0, 0, 0, 1, 0, 0, 1, g.p, 0);          /* TL + (p,0) */
    n = sq_corner(&g, W, 0,  0, 1, -1, 0, pts, n);         /* TR */
    n = sq_corner(&g, W, H, -1, 0,  0,-1, pts, n);         /* BR */
    n = sq_corner(&g, 0, H,  0,-1,  1, 0, pts, n);         /* BL */
    n = sq_corner(&g, 0, 0,  1, 0,  0, 1, pts, n);         /* TL */
    return n;
}

/* ---- 顶点缓存：只在 (w,h,r,s) 变化时重算，鼠标移动零开销 ---- */
typedef struct { int w, h, r, n; double s; POINT pts[SQ_MAXPTS]; } SqEntry;
static SqEntry g_sq[SQ_CACHE_N];
static int g_sqNext = 0;

static void sq_reset(void) { int i; for (i = 0; i < SQ_CACHE_N; i++) g_sq[i].n = 0; }

static const POINT *sq_pts(int w, int h, int r, double s, int *n)
{
    int i; SqEntry *e;
    for (i = 0; i < SQ_CACHE_N; i++) {
        e = &g_sq[i];
        if (e->n && e->w == w && e->h == h && e->r == r && fabs(e->s - s) < 1e-6) {
            *n = e->n; return e->pts;
        }
    }
    e = &g_sq[g_sqNext]; g_sqNext = (g_sqNext + 1) % SQ_CACHE_N;
    e->w = w; e->h = h; e->r = r; e->s = s;
    e->n = sq_poly(w, h, r, s, e->pts);
    *n = e->n; return e->pts;
}

/* ============================================================
   GDI+ 抗锯齿桥
   ------------------------------------------------------------
   GDI 的 Polygon / Ellipse / 宽笔都不做抗锯齿，放大看就是锯齿边。
   gdiplus.dll 是 Windows 自带组件，这里只借它的路径填充与渐变，
   不改任何分发方式，也不碰文字（文字仍走原来的 DrawTextW）。
   ============================================================ */
static int          g_gpReady = 0;
static int          g_gpAA8 = 0;      /* 窗口边缘掩码用 8x8 采样，边缘更细腻 */
static ULONG_PTR    g_gpToken = 0;
static RECT         g_gpClip = {0, 0, 0, 0};
static int          g_gpClipOn = 0;

/* GpGraphics 按 HDC 缓存：悬停动画每帧要画上百个形，
   每次 GdipCreateFromHDC/Delete 是主要开销，这里只建一次。
   HDC 被销毁前必须 gp_forget()。 */
static GpGraphics  *g_gpFrame = NULL;
static HDC          g_gpFrameDC = NULL;

/* 实心画笔按颜色缓存（主题最多几十种颜色） */
#define GP_BRUSH_N 40
typedef struct { ARGB c; GpBrush *b; } GpBrushSlot;
static GpBrushSlot g_gpBrush[GP_BRUSH_N];
static int         g_gpBrushN = 0, g_gpBrushNext = 0;
#define GP_PEN_N 48
typedef struct { ARGB c; REAL w; GpPen *p; } GpPenSlot;
static GpPenSlot g_gpPen[GP_PEN_N];
static int       g_gpPenN = 0, g_gpPenNext = 0;

static void gp_forget(void)
{
    if (g_gpFrame) { GdipDeleteGraphics(g_gpFrame); g_gpFrame = NULL; g_gpFrameDC = NULL; }
}

static int gp_init(void)
{
    GdiplusStartupInput in;
    memset(&in, 0, sizeof(in));
    in.GdiplusVersion = 1;
    if (GdiplusStartup(&g_gpToken, &in, NULL) != Ok) return 0;
    g_gpReady = 1;
    return 1;
}

static void gp_shutdown(void)
{
    int i;
    gp_forget();
    for (i = 0; i < g_gpBrushN; i++) {
        if (g_gpBrush[i].b) GdipDeleteBrush(g_gpBrush[i].b);
        g_gpBrush[i].b = NULL;
    }
    g_gpBrushN = g_gpBrushNext = 0;
    for (i = 0; i < g_gpPenN; i++) {
        if (g_gpPen[i].p) GdipDeletePen(g_gpPen[i].p);
        g_gpPen[i].p = NULL;
    }
    g_gpPenN = g_gpPenNext = 0;
    if (g_gpReady) { GdiplusShutdown(g_gpToken); g_gpReady = 0; }
}

static GpGraphics *gp_begin(HDC hdc)
{
    GpGraphics *g;
    if (!g_gpReady) return NULL;
    if (g_gpFrame && g_gpFrameDC == hdc) {
        g = g_gpFrame;
        GdipResetClip(g);
    } else {
        if (g_gpFrame) { GdipDeleteGraphics(g_gpFrame); g_gpFrame = NULL; }
        if (GdipCreateFromHDC(hdc, &g) != Ok || !g) { g_gpFrameDC = NULL; return NULL; }
        g_gpFrame = g;
        g_gpFrameDC = hdc;
    }
    GdipSetSmoothingMode(g, g_gpAA8 ? SmoothingModeAntiAlias8x8
                                    : SmoothingModeAntiAlias);
    /* 半像素偏移：1px 描边正好压满一个设备像素，和 CSS 的 1px 边框一致 */
    GdipSetPixelOffsetMode(g, PixelOffsetModeHalf);
    if (g_gpClipOn) {
        GdipSetClipRectI(g, g_gpClip.left, g_gpClip.top,
                         g_gpClip.right - g_gpClip.left,
                         g_gpClip.bottom - g_gpClip.top,
                         CombineModeIntersect);
    }
    return g;
}

/* 帧级复用：真正的删除在 gp_forget / HDC 切换时发生 */
static void gp_end(GpGraphics *g) { (void)g; }

static ARGB gp_argb(COLORREF c)
{
    return 0xFF000000u | ((ARGB)GetRValue(c) << 16)
                       | ((ARGB)GetGValue(c) << 8) | (ARGB)GetBValue(c);
}

static ARGB gp_argb_a(COLORREF c, int a)
{
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    return ((ARGB)a << 24) | ((ARGB)GetRValue(c) << 16)
                           | ((ARGB)GetGValue(c) << 8) | (ARGB)GetBValue(c);
}

static GpBrush *gp_solid_argb(ARGB c)
{
    int i;
    GpSolidFill *b = NULL;
    for (i = 0; i < g_gpBrushN; i++)
        if (g_gpBrush[i].c == c && g_gpBrush[i].b) return g_gpBrush[i].b;
    if (GdipCreateSolidFill(c, &b) != Ok) return NULL;
    if (g_gpBrushN < GP_BRUSH_N) {
        i = g_gpBrushN++;
    } else {
        i = g_gpBrushNext;
        g_gpBrushNext = (g_gpBrushNext + 1) % GP_BRUSH_N;
        if (g_gpBrush[i].b) GdipDeleteBrush(g_gpBrush[i].b);
    }
    g_gpBrush[i].c = c;
    g_gpBrush[i].b = (GpBrush *)b;
    return (GpBrush *)b;
}

static GpBrush *gp_solid(COLORREF c)
{
    return gp_solid_argb(gp_argb(c));
}

static void gp_brush_free(GpBrush *b) { (void)b; }   /* 画笔由缓存统一管理 */

static GpPen *gp_pen_argb(ARGB c, REAL w)
{
    GpPen *p = NULL;
    int i;
    for (i = 0; i < g_gpPenN; i++)
        if (g_gpPen[i].c == c && g_gpPen[i].w == w && g_gpPen[i].p) return g_gpPen[i].p;
    if (GdipCreatePen1(c, w, UnitPixel, &p) != Ok) return NULL;
    GdipSetPenStartCap(p, LineCapRound);
    GdipSetPenEndCap(p, LineCapRound);
    GdipSetPenLineJoin(p, LineJoinRound);
    if (g_gpPenN < GP_PEN_N) {
        i = g_gpPenN++;
    } else {
        i = g_gpPenNext;
        g_gpPenNext = (g_gpPenNext + 1) % GP_PEN_N;
        if (g_gpPen[i].p) GdipDeletePen(g_gpPen[i].p);
    }
    g_gpPen[i].c = c;
    g_gpPen[i].w = w;
    g_gpPen[i].p = p;
    return p;
}

static GpPen *gp_pen_new(COLORREF c, REAL w)
{
    return gp_pen_argb(gp_argb(c), w);
}

static void gp_pen_free(GpPen *p) { (void)p; }

/* 顶点缓存里的整数点 → GDI+ 多边形路径（不缓存 GpPath，重建成本很低） */
static GpPath *gp_poly(const POINT *p, int n, int dx, int dy, GpPoint *buf)
{
    GpPath *path = NULL;
    int i;
    if (GdipCreatePath(FillModeWinding, &path) != Ok) return NULL;
    for (i = 0; i < n; i++) { buf[i].X = p[i].x + dx; buf[i].Y = p[i].y + dy; }
    GdipAddPathPolygonI(path, buf, n);
    return path;
}

/* ---- 绘制原语：与 round_rect / round_rect_line 一一对应 ---- */
static void sq_fill(HDC hdc, int x, int y, int w, int h, int r, double s,
                    COLORREF fill, COLORREF stroke)
{
    POINT buf[SQ_MAXPTS]; GpPoint gbuf[SQ_MAXPTS]; int n, i; const POINT *p;
    GpGraphics *g; GpPath *path; GpBrush *b; GpPen *pen;
    if (w <= 0 || h <= 0) return;
    p = sq_pts(w, h, r, s, &n);
    g = gp_begin(hdc);
    if (!g) {
        /* 老系统没有 GDI+ 时退回 GDI，界面照常可用 */
        HBRUSH ob; HPEN op;
        for (i = 0; i < n; i++) { buf[i].x = p[i].x + x; buf[i].y = p[i].y + y; }
        ob = (HBRUSH)SelectObject(hdc, gc_brush(fill));
        op = (HPEN)SelectObject(hdc, gc_pen(stroke));
        Polygon(hdc, buf, n);
        SelectObject(hdc, ob); SelectObject(hdc, op);
        return;
    }
    path = gp_poly(p, n, x, y, gbuf);
    if (path) {
        b = gp_solid(fill);
        if (b) { GdipFillPath(g, b, path); gp_brush_free(b); }
        /* 同色描边只会把边缘再压一遍（半透明边看起来像多了一圈），省略 */
        if (stroke != fill) {
            pen = gp_pen_new(stroke, 1.0f);
            if (pen) { GdipDrawPath(g, pen, path); gp_pen_free(pen); }
        }
        GdipDeletePath(path);
    }
    gp_end(g);
}

/* 带 alpha 的圆角填充：让液态玻璃底从搜索框 / 选中行 / 卡片里透出来 */
static void sq_fill_a(HDC hdc, int x, int y, int w, int h, int r, double s,
                      COLORREF fill, int fillA, COLORREF stroke, int strokeA)
{
    POINT buf[SQ_MAXPTS]; GpPoint gbuf[SQ_MAXPTS]; int n, i; const POINT *p;
    GpGraphics *g; GpPath *path;
    if (w <= 0 || h <= 0 || fillA <= 0) return;
    p = sq_pts(w, h, r, s, &n);
    g = gp_begin(hdc);
    if (!g) {
        HBRUSH ob; HPEN op;
        for (i = 0; i < n; i++) { buf[i].x = p[i].x + x; buf[i].y = p[i].y + y; }
        ob = (HBRUSH)SelectObject(hdc, gc_brush(fill));
        op = (HPEN)SelectObject(hdc, gc_pen(stroke));
        Polygon(hdc, buf, n);
        SelectObject(hdc, ob); SelectObject(hdc, op);
        return;
    }
    path = gp_poly(p, n, x, y, gbuf);
    if (path) {
        GpBrush *b = gp_solid_argb(gp_argb_a(fill, fillA));
        if (b) GdipFillPath(g, b, path);
        if (strokeA > 0 && (stroke != fill || strokeA != fillA)) {
            GpPen *pen = gp_pen_argb(gp_argb_a(stroke, strokeA), 1.0f);
            if (pen) GdipDrawPath(g, pen, path);
        }
        GdipDeletePath(path);
    }
    gp_end(g);
}

/* 带 alpha 的矩形填充：页脚压一层半透明主题色，避免玻璃里过亮的桌面
   在圆角处形成一块像「凸出来的角」的亮斑。 */
static void sq_rect_a(HDC hdc, int x, int y, int w, int h, COLORREF c, int a)
{
    GpGraphics *g = gp_begin(hdc);
    GpBrush *b = NULL;
    if (w <= 0 || h <= 0 || a <= 0) return;
    if (!g) return;
    b = gp_solid_argb(gp_argb_a(c, a));
    if (b) GdipFillRectangleI(g, b, x, y, w, h);
    gp_end(g);
}

/* 实心圆点：脊点 / 类型胶囊里的小圆 / 设置按钮的三点 */
static void sq_dot(HDC hdc, int cx, int cy, int r, COLORREF c)
{
    GpGraphics *g;
    GpBrush *b;
    if (r <= 0) return;
    g = gp_begin(hdc);
    if (!g) {
        HBRUSH ob = (HBRUSH)SelectObject(hdc, gc_brush(c));
        HPEN op = (HPEN)SelectObject(hdc, gc_pen(c));
        Ellipse(hdc, cx - r, cy - r, cx + r, cy + r);
        SelectObject(hdc, ob); SelectObject(hdc, op);
        return;
    }
    b = gp_solid(c);
    if (b) {
        GdipFillEllipse(g, b, (REAL)(cx - r), (REAL)(cy - r), (REAL)(2 * r), (REAL)(2 * r));
        gp_brush_free(b);
    }
    gp_end(g);
}

static void sq_line(HDC hdc, int x, int y, int w, int h, int r, double s, COLORREF stroke)
{
    POINT buf[SQ_MAXPTS]; GpPoint gbuf[SQ_MAXPTS]; int n, i; const POINT *p;
    GpGraphics *g; GpPath *path; GpPen *pen;
    if (w <= 0 || h <= 0) return;
    p = sq_pts(w, h, r, s, &n);
    g = gp_begin(hdc);
    if (!g) {
        HBRUSH ob; HPEN op;
        for (i = 0; i < n; i++) { buf[i].x = p[i].x + x; buf[i].y = p[i].y + y; }
        ob = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
        op = (HPEN)SelectObject(hdc, gc_pen(stroke));
        Polygon(hdc, buf, n);
        SelectObject(hdc, ob); SelectObject(hdc, op);
        return;
    }
    path = gp_poly(p, n, x, y, gbuf);
    if (path) {
        pen = gp_pen_new(stroke, 1.0f);
        if (pen) { GdipDrawPath(g, pen, path); gp_pen_free(pen); }
        GdipDeletePath(path);
    }
    gp_end(g);
}

/* 任意宽度描边（面板外框用：宽度 2，窗体裁掉外侧 1px，正好留 1px 内描边） */
static void sq_stroke(HDC hdc, int x, int y, int w, int h, int r, double s,
                      COLORREF stroke, REAL width)
{
    GpPoint gbuf[SQ_MAXPTS]; int n; const POINT *p;
    GpGraphics *g; GpPath *path; GpPen *pen;
    if (w <= 0 || h <= 0 || width <= 0) return;
    p = sq_pts(w, h, r, s, &n);
    g = gp_begin(hdc);
    if (!g) return;
    path = gp_poly(p, n, x, y, gbuf);
    if (path) {
        pen = gp_pen_new(stroke, width);
        if (pen) { GdipDrawPath(g, pen, path); gp_pen_free(pen); }
        GdipDeletePath(path);
    }
    gp_end(g);
}

static HRGN sq_rgn(int w, int h, int r, double s)
{
    POINT buf[SQ_MAXPTS]; int n, i; const POINT *p = sq_pts(w, h, r, s, &n);
    for (i = 0; i < n; i++) buf[i] = p[i];
    return CreatePolygonRgn(buf, n, WINDING);
}

/* 水平渐变（设计稿里的 gSel / gBtn） */
static void sq_grad_h(HDC hdc, int x, int y, int w, int h, int r, double s,
                      COLORREF left, COLORREF right)
{
    GpPoint gbuf[SQ_MAXPTS]; int n; const POINT *p;
    GpGraphics *g; GpPath *path; GpLineGradient *lg = NULL;
    GpRect rc;
    if (w <= 0 || h <= 0) return;
    p = sq_pts(w, h, r, s, &n);
    g = gp_begin(hdc);
    if (!g) {
        HRGN rgn; RECT rr;
        POINT buf[SQ_MAXPTS]; int i;
        for (i = 0; i < n; i++) { buf[i].x = p[i].x + x; buf[i].y = p[i].y + y; }
        rgn = CreatePolygonRgn(buf, n, WINDING);
        rr.left = x; rr.top = y; rr.right = x + w; rr.bottom = y + h;
        SelectClipRgn(hdc, rgn);
        fill_grad_h(hdc, &rr, left, right);
        SelectClipRgn(hdc, NULL);
        DeleteObject(rgn);
        return;
    }
    rc.X = x; rc.Y = y; rc.Width = w; rc.Height = h;
    path = gp_poly(p, n, x, y, gbuf);
    if (path) {
        if (GdipCreateLineBrushFromRectI(&rc, gp_argb(left), gp_argb(right),
                                         LinearGradientModeHorizontal,
                                         WrapModeTile, &lg) == Ok) {
            GdipFillPath(g, (GpBrush *)lg, path);
            GdipDeleteBrush((GpBrush *)lg);
        }
        GdipDeletePath(path);
    }
    gp_end(g);
}

/* 任意角度渐变：angle 为 CSS 角度（0=向上，90=向右），用于应用图标的 135° */
static void sq_grad_a(HDC hdc, int x, int y, int w, int h, int r, double s,
                      COLORREF c1, COLORREF c2, REAL angle)
{
    GpPoint gbuf[SQ_MAXPTS]; int n; const POINT *p;
    GpGraphics *g; GpPath *path; GpLineGradient *lg = NULL;
    GpRect rc;
    if (w <= 0 || h <= 0) return;
    p = sq_pts(w, h, r, s, &n);
    g = gp_begin(hdc);
    if (!g) { sq_grad_h(hdc, x, y, w, h, r, s, c1, c2); return; }
    rc.X = x; rc.Y = y; rc.Width = w; rc.Height = h;
    path = gp_poly(p, n, x, y, gbuf);
    if (path) {
        if (GdipCreateLineBrushFromRectWithAngleI(&rc, gp_argb(c1), gp_argb(c2),
                                                  angle, TRUE, WrapModeTile, &lg) == Ok) {
            GdipFillPath(g, (GpBrush *)lg, path);
            GdipDeleteBrush((GpBrush *)lg);
        }
        GdipDeletePath(path);
    }
    gp_end(g);
}

static COLORREF sq_mix(COLORREF a, COLORREF b, double t)
{
    int ar = GetRValue(a), ag = GetGValue(a), ab = GetBValue(a);
    int br = GetRValue(b), bg = GetGValue(b), bb = GetBValue(b);
    return RGB((int)(ar + (br - ar) * t + 0.5),
               (int)(ag + (bg - ag) * t + 0.5),
               (int)(ab + (bb - ab) * t + 0.5));
}

/* 类型色环境光：右栏顶部 190px，从 mix(pv, kind, glow) 竖渐变到 pv */
static void sq_ambient(HDC hdc, int x, int y, int w, int h, COLORREF kind, double glow)
{
    TRIVERTEX v[2]; GRADIENT_RECT g; RECT rc;
    COLORREF top = sq_mix(TH.pv, kind, glow);
    rc.left = x; rc.top = y; rc.right = x + w; rc.bottom = y + h;
    v[0].x = rc.left;  v[0].y = rc.top;
    v[0].Red = (COLOR16)(GetRValue(top) << 8);
    v[0].Green = (COLOR16)(GetGValue(top) << 8);
    v[0].Blue = (COLOR16)(GetBValue(top) << 8);
    v[0].Alpha = 0;
    v[1].x = rc.right; v[1].y = rc.bottom;
    v[1].Red = (COLOR16)(GetRValue(TH.pv) << 8);
    v[1].Green = (COLOR16)(GetGValue(TH.pv) << 8);
    v[1].Blue = (COLOR16)(GetBValue(TH.pv) << 8);
    v[1].Alpha = 0;
    g.UpperLeft = 0; g.LowerRight = 1;
    GradientFill(hdc, v, 2, &g, 1, GRADIENT_FILL_RECT_V);
}

/* ============================================================
   接进 cliphist.c 的四处改动
   ------------------------------------------------------------
   ① round_rect 整体替换为：
        static void round_rect(HDC hdc,int x,int y,int w,int h,int r,
                               COLORREF fill,COLORREF stroke)
        { sq_fill(hdc,x,y,w,h,r,SQ_SMOOTH,fill,stroke); }
      round_rect_line 同理换成 sq_line。调用点一行都不用改。

   ② 窗体区域（最容易漏的一处）：
        SetWindowRgn(hwnd, sq_rgn(S(PANEL_W_BASE), S(PANEL_H_BASE),
                                  S(SQ_CORNER_BASE), SQ_SMOOTH), TRUE);
      注意 SetWindowRgn 会接管 HRGN，不要再 DeleteObject。

   ③ 选中行渐变：把原来的 fill_grad_h 调用换成
        sq_grad_h(hdc, ir.left, ir.top, ir.right-ir.left, ir.bottom-ir.top,
                  S(10), SQ_SMOOTH, TH.selA, TH.selB);

   ④ 主题或 R/s 变化时（apply_theme 末尾、WM_DPICHANGED 里）调 sq_reset()，
      和现有 gc_reset() 并列，否则会复用旧参数的顶点。
   ============================================================ */
#endif /* CLIPHIST_STRATA_H */
