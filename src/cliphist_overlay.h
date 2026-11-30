/* ======================= STRATA 浮层族 =======================
   设计稿里的菜单 / 确认框 / toast 全部自绘（GDI），不用系统 TrackPopupMenu / MessageBox。
   半透明 scrim 与投影用 msimg32.AlphaBlend（与 GradientFill 同库，非 GDI+/D2D/DWM）。 */

static void hide_panel(void);
static void show_panel(void);
static void delete_row(int viewIdx);
static void set_autostart(int on);
static void open_tray_settings(void);
static void tray_balloon(const wchar_t *title, const wchar_t *text);
static void trash_release(void);   /* 定义在下方：toast_tick 也要用它清过期撤销缓冲 */

/* ---- 新增全局状态 ---- */
static RECT  g_rectPin = {0, 0, 0, 0};
static int   g_pinHover = 0;
static int   g_qcopyHover = 0;     /* 悬停行上的快速复制按钮 */
static RECT  g_rectQcopy = {0, 0, 0, 0};
static RECT  g_rectSbTh = {0, 0, 0, 0};
static RECT  g_rectSbTrack = {0, 0, 0, 0};
static int   g_sbHover = 0;
static int   g_sbDrag = 0;
static int   g_sbDragY = 0;
static int   g_sbDragScroll = 0;

/* ---- 悬停过渡：对齐设计稿的 .16s 缓动。
   纯时间驱动，全部到位后自动 KillTimer，空闲时零开销。 ---- */
#define IDT_HOVER 5
typedef struct { float v, target; } HoverFade;
static HoverFade g_hfPin = {0, 0}, g_hfMore = {0, 0}, g_hfClose = {0, 0};
static HoverFade g_hfRow = {0, 0}, g_hfRowOld = {0, 0};
static HoverFade g_hfFilter = {0, 0}, g_hfFilterOld = {0, 0};
static HoverFade g_hfCopy = {0, 0}, g_hfOpen = {0, 0}, g_hfDel = {0, 0}, g_hfClear = {0, 0};
static HoverFade g_hfPaste = {0, 0};
static int g_hfHoverSeen = -1, g_hfRowOldIdx = -1;
static int g_hfFiltSeen = -1, g_hfFiltOldIdx = -1;
static int g_hfTimerOn = 0;

static void hf_to(HoverFade *f, int on) { f->target = on ? 1.0f : 0.0f; }

static int hf_step(HoverFade *f, float k)
{
    float d = f->target - f->v;
    if (d < 0.002f && d > -0.002f) { f->v = f->target; return 0; }
    f->v += d * k;
    return 1;
}

static int hf_busy(const HoverFade *f)
{
    float d = f->target - f->v;
    return d > 0.002f || d < -0.002f;
}

static void hf_kick(void)
{
    if (g_panel && !g_hfTimerOn) {
        g_hfTimerOn = 1;
        SetTimer(g_panel, IDT_HOVER, 33, NULL);   /* 30fps：分层窗口整帧上传，够顺滑又不烧 CPU */
    }
}

/* 鼠标移动 / 离开后调用：把布尔命中态换算成过渡目标 */
static void hf_sync(void)
{
    if (g_hover != g_hfHoverSeen) {
        int prev = g_hfHoverSeen;
        g_hfHoverSeen = g_hover;
        if (prev != -1) { g_hfRowOldIdx = prev; g_hfRowOld.v = g_hfRow.v; }
        g_hfRow.v = 0.0f;
    }
    g_hfRow.target = (g_hover != -1) ? 1.0f : 0.0f;
    g_hfRowOld.target = 0.0f;

    if (g_filterHover != g_hfFiltSeen) {
        int prev = g_hfFiltSeen;
        g_hfFiltSeen = g_filterHover;
        if (prev != -1) { g_hfFiltOldIdx = prev; g_hfFilterOld.v = g_hfFilter.v; }
        g_hfFilter.v = 0.0f;
    }
    g_hfFilter.target = (g_filterHover != -1) ? 1.0f : 0.0f;
    g_hfFilterOld.target = 0.0f;

    hf_to(&g_hfPin, g_pinHover);
    hf_to(&g_hfMore, g_moreHover);
    hf_to(&g_hfClose, g_closeHover);
    hf_to(&g_hfCopy, g_copyHover);
    hf_to(&g_hfOpen, g_openHover);
    hf_to(&g_hfDel, g_delHover);
    hf_to(&g_hfPaste, g_pasteHover);
    hf_to(&g_hfClear, g_btnHover);
    hf_kick();
}

static void hf_tick(void)
{
    float k = 0.36f;      /* 33ms 一帧，约 160ms 收敛，同设计稿 .16s */
    int a = 0;
    a |= hf_step(&g_hfPin, k);
    a |= hf_step(&g_hfMore, k);
    a |= hf_step(&g_hfClose, k);
    a |= hf_step(&g_hfRow, k);
    a |= hf_step(&g_hfRowOld, k);
    a |= hf_step(&g_hfFilter, k);
    a |= hf_step(&g_hfFilterOld, k);
    a |= hf_step(&g_hfCopy, k);
    a |= hf_step(&g_hfOpen, k);
    a |= hf_step(&g_hfDel, k);
    a |= hf_step(&g_hfPaste, k);
    a |= hf_step(&g_hfClear, k);
    if (a) {
        if (g_panel && g_panelVisible) panel_anim_frame();
    } else {
        if (g_panel) KillTimer(g_panel, IDT_HOVER);
        g_hfTimerOn = 0;
    }
}

/* 面板隐藏时清干净，下次打开不会带着上次的高亮 */
static void hf_reset(void)
{
    g_hfPin.v = g_hfPin.target = 0;
    g_hfMore.v = g_hfMore.target = 0;
    g_hfClose.v = g_hfClose.target = 0;
    g_hfRow.v = g_hfRow.target = 0;
    g_hfRowOld.v = g_hfRowOld.target = 0;
    g_hfFilter.v = g_hfFilter.target = 0;
    g_hfFilterOld.v = g_hfFilterOld.target = 0;
    g_hfCopy.v = g_hfCopy.target = 0;
    g_hfOpen.v = g_hfOpen.target = 0;
    g_hfDel.v = g_hfDel.target = 0;
    g_hfPaste.v = g_hfPaste.target = 0;
    g_hfClear.v = g_hfClear.target = 0;
    g_hfHoverSeen = -1; g_hfRowOldIdx = -1;
    g_hfFiltSeen = -1;  g_hfFiltOldIdx = -1;
    if (g_panel && g_hfTimerOn) KillTimer(g_panel, IDT_HOVER);
    g_hfTimerOn = 0;
}

#define OV_NONE 0
#define OV_APP  1
#define OV_CTX  2
#define OVI_MI 0
#define OVI_SEP 1
#define OVI_LABEL 2
#define OVI_THEME 3
typedef struct {
    int kind, icon, act, dis, dgr, checked;
    const wchar_t *label;
    RECT r;
} OvItem;
static OvItem g_ov[24];
static int   g_ovN = 0;
static int   g_ovKind = OV_NONE;
static int   g_ovX = 0, g_ovY = 0, g_ovW = 0, g_ovH = 0;
static int   g_ovHover = -1;
static int   g_ovThHover = -1;

static int   g_dlgOpen = 0;
static int   g_dlgNoHover = 0, g_dlgYesHover = 0;
static RECT  g_rectDlg = {0, 0, 0, 0};
static RECT  g_rectDlgNo = {0, 0, 0, 0};
static RECT  g_rectDlgYes = {0, 0, 0, 0};

#define IDT_TOAST 4
static int   g_toastState = 0;     /* 0 关 / 1 滑入 / 2 停留 / 3 淡出 */
static ULONGLONG g_toastT0 = 0;
static int   g_toastDur = 2200;
static wchar_t g_toastTx[160] = {0};
static wchar_t g_toastMo[96] = {0};
static int   g_toastIcon = 0;
static COLORREF g_toastKc = 0;
static int   g_toastUndo = 0;
static int   g_toastUndoHover = 0;
static RECT  g_rectToastUndo = {0, 0, 0, 0};
static int   g_toastW = 0, g_toastH = 0;
static HDC   g_tlDc = NULL;
static HBITMAP g_tlBmp = NULL;
static void *g_tlBits = NULL;
static int   g_tlW = 0, g_tlH = 0;
static int   g_tlMargin = 0;
static RECT  g_rectToastUndoBase = {0, 0, 0, 0};
static wchar_t g_tlKey[320] = {0};

static Item  g_trash;
static ULONGLONG g_trashTick = 0;
static long long g_ctxId = -1;     /* 右键菜单指向的那条的 id（下标会因插入失效） */

static HFONT g_fontMenu = NULL, g_fontMenuSm = NULL, g_fontDlgT = NULL,
             g_fontDlgB = NULL, g_fontMicro = NULL, g_fontTiny = NULL,
             g_fontMonoMd = NULL;

/* ---- 图标（24 viewBox 描边 1.8，圆头圆角，同设计稿 .i） ---- */
#define IC_CLIP 0
#define IC_MAG 1
#define IC_X 2
#define IC_DOTS 3
#define IC_PIN 4
#define IC_COPY 5
#define IC_PASTE 6
#define IC_TRASH 7
#define IC_CHECK 8
#define IC_UNDO 9
#define IC_ZOOM 10
#define IC_WARN 11
#define IC_POWER 12
#define IC_EYE 13
#define IC_FOLDER 14
#define IC_TEXT 15
#define IC_LINK 16
#define IC_PATH 17
#define IC_NUM 18

/* ---- 图标路径记录器：原来的逐段 LineTo 现在攒成一条 GDI+ 路径，统一抗锯齿 ---- */
typedef struct { GpPath *p; double cx, cy; int has; } IcPath;

static void ic_move(IcPath *ip, double x, double y)
{
    if (!ip->p && GdipCreatePath(FillModeWinding, &ip->p) != Ok) return;
    GdipStartPathFigure(ip->p);
    GdipAddPathLine(ip->p, (REAL)x, (REAL)y, (REAL)x, (REAL)y);
    ip->cx = x; ip->cy = y; ip->has = 1;
}

static void ic_line(IcPath *ip, double x, double y)
{
    if (!ip->p) return;
    if (!ip->has) { ic_move(ip, x, y); return; }
    GdipAddPathLine(ip->p, (REAL)ip->cx, (REAL)ip->cy, (REAL)x, (REAL)y);
    ip->cx = x; ip->cy = y;
}

static void ic_arc(IcPath *ip, double cx, double cy, double r,
                   double a0, double a1, int n, int mv)
{
    (void)n;
    if (!ip->p && GdipCreatePath(FillModeWinding, &ip->p) != Ok) return;
    if (mv || !ip->has) GdipStartPathFigure(ip->p);
    GdipAddPathArc(ip->p, (REAL)(cx - r), (REAL)(cy - r),
                   (REAL)(r * 2), (REAL)(r * 2), (REAL)a0, (REAL)(a1 - a0));
    ip->cx = cx + r * cos(a1 * SQ_PI / 180.0);
    ip->cy = cy + r * sin(a1 * SQ_PI / 180.0);
    ip->has = 1;
}

static void ic_rrect(IcPath *ip, double x0, double y0, double x1, double y1, double r)
{
    ic_move(ip, x0 + r, y0); ic_line(ip, x1 - r, y0);
    ic_arc(ip, x1 - r, y0 + r, r, -90, 0, 5, 0);
    ic_line(ip, x1, y1 - r);
    ic_arc(ip, x1 - r, y1 - r, r, 0, 90, 5, 0);
    ic_line(ip, x0 + r, y1);
    ic_arc(ip, x0 + r, y1 - r, r, 90, 180, 5, 0);
    ic_line(ip, x0, y0 + r);
    ic_arc(ip, x0 + r, y0 + r, r, 180, 270, 5, 0);
}

static void st_icon(HDC hdc, int id, int x, int y, int sz, COLORREF c)
{
    double k = sz / 24.0;
    REAL pw = (REAL)(sz * 1.8 / 24.0);
    GpGraphics *g;
    GpPen *pen;
    IcPath ip;
    if (pw < 0.75f) pw = 0.75f;
    g = gp_begin(hdc);
    if (!g) return;
    pen = gp_pen_new(c, pw);
    ip.p = NULL; ip.cx = ip.cy = 0; ip.has = 0;
#define IX(v) (x + (v) * k)
#define IY(v) (y + (v) * k)
#define MV(a,b) ic_move(&ip, IX(a), IY(b))
#define LN(a,b) ic_line(&ip, IX(a), IY(b))
#define AR(cx,cy,r,a0,a1,n,mv) ic_arc(&ip, IX(cx), IY(cy), (r) * k, a0, a1, n, mv)
    switch (id) {
    case IC_CLIP:
        /* 设计稿 i-clip：顶签闭合小矩形 + 缺顶边的圆角主体 + 两条横线 */
        MV(9, 4); LN(15, 4); LN(15, 7); LN(9, 7); LN(9, 4);
        MV(15, 5); LN(17, 5); AR(17, 7, 2, -90, 0, 5, 0); LN(19, 19);
        AR(17, 19, 2, 0, 90, 5, 0); LN(7, 21); AR(7, 19, 2, 90, 180, 5, 0);
        LN(5, 7); AR(7, 7, 2, 180, 270, 5, 0); LN(9, 5);
        MV(9, 12); LN(15, 12);
        MV(9, 16); LN(13, 16);
        break;
    case IC_MAG:
        AR(11, 11, 6.2, 0, 360, 24, 1);
        MV(15.6, 15.6); LN(20, 20);
        break;
    case IC_X:
        MV(6, 6); LN(18, 18);
        MV(18, 6); LN(6, 18);
        break;
    case IC_DOTS: {
        GpBrush *fb = gp_solid(c);
        double cx[3] = {5.5, 12, 18.5};
        int i;
        if (fb) {
            for (i = 0; i < 3; i++)
                GdipFillEllipse(g, fb, (REAL)IX(cx[i] - 1.4), (REAL)IY(12 - 1.4),
                                (REAL)(2.8 * k), (REAL)(2.8 * k));
            gp_brush_free(fb);
        }
        break;
    }
    case IC_PIN:
        MV(12, 3.5); LN(13.6, 8); LN(18.2, 9.2); LN(14.9, 12.5); LN(15.6, 17.2);
        LN(11.4, 14.9); LN(7.2, 17.2); LN(7.9, 12.5); LN(4.6, 9.2); LN(9.2, 8);
        LN(12, 3.5);
        break;
    case IC_COPY:
        ic_rrect(&ip, IX(9), IY(9), IX(20), IY(20), 2.4 * k);
        MV(15, 6.5); AR(12.5, 6.5, 2.5, 0, -90, 5, 0); LN(6.5, 4);
        AR(6.5, 6.5, 2.5, -90, -180, 5, 0); LN(4, 12.5);
        AR(6.5, 12.5, 2.5, 180, 90, 5, 0);
        break;
    case IC_PASTE:
        MV(9, 4); LN(15, 4); LN(15, 7); LN(9, 7); LN(9, 4);
        MV(15, 5); LN(17, 5); AR(17, 7, 2, -90, 0, 5, 0); LN(19, 19);
        AR(17, 19, 2, 0, 90, 5, 0); LN(7, 21); AR(7, 19, 2, 90, 180, 5, 0);
        LN(5, 7); AR(7, 7, 2, 180, 270, 5, 0); LN(9, 5);
        MV(12, 11); LN(12, 17);
        MV(9.5, 14.5); LN(12, 17); LN(14.5, 14.5);
        break;
    case IC_TRASH:
        MV(4.5, 7); LN(19.5, 7);
        MV(9.5, 7); LN(9.5, 5.2); AR(10.7, 5.2, 1.2, 180, 270, 4, 0);
        LN(13.3, 4); AR(13.3, 5.2, 1.2, 270, 360, 4, 0); LN(14.5, 7);
        MV(6.5, 7); LN(7.4, 19.1); AR(9.3, 19.1, 1.9, 180, 90, 5, 0);
        LN(14.7, 21); AR(14.7, 19.1, 1.9, 90, 0, 5, 0); LN(17.5, 7);
        MV(10.5, 11); LN(10.5, 17);
        MV(13.5, 11); LN(13.5, 17);
        break;
    case IC_CHECK:
        MV(5, 12.5); LN(10, 17.5); LN(19, 7);
        break;
    case IC_UNDO:
        MV(4.5, 9); LN(14.3, 9); AR(14.3, 14.2, 5.2, -90, 90, 12, 0); LN(8, 19.4);
        MV(8, 4.5); LN(4.5, 9); LN(8, 13.5);
        break;
    case IC_ZOOM:
        MV(4.5, 9.5); LN(4.5, 4.5); LN(9.5, 4.5);
        MV(19.5, 14.5); LN(19.5, 19.5); LN(14.5, 19.5);
        MV(19.5, 9.5); LN(19.5, 4.5); LN(14.5, 4.5);
        MV(4.5, 14.5); LN(4.5, 19.5); LN(9.5, 19.5);
        break;
    case IC_WARN:
        MV(12, 4.5); LN(21, 19.5); LN(3, 19.5); LN(12, 4.5);
        MV(12, 10); LN(12, 14.2);
        MV(12, 17.1); LN(12, 17.3);
        break;
    case IC_POWER:
        MV(12, 4); LN(12, 12);
        AR(12, 12.1, 6.6, -130.3, -410.9, 24, 1);
        break;
    case IC_EYE: {
        int i;
        MV(2.8, 12);
        for (i = 1; i <= 12; i++) {
            double t = i / 12.0, u = 1 - t;
            double px = u * u * 2.8 + 2 * u * t * 12 + t * t * 21.2;
            double py = u * u * 12 + 2 * u * t * 4.6 + t * t * 12;
            LN(px, py);
        }
        for (i = 1; i <= 12; i++) {
            double t = i / 12.0, u = 1 - t;
            double px = u * u * 21.2 + 2 * u * t * 12 + t * t * 2.8;
            double py = u * u * 12 + 2 * u * t * 19.4 + t * t * 12;
            LN(px, py);
        }
        AR(12, 12, 2.7, 0, 360, 16, 1);
        break;
    }
    case IC_FOLDER:
        MV(3.5, 8.5); AR(5.5, 8.5, 2, 180, 270, 5, 0); LN(8.7, 6.5); LN(10.5, 8.7);
        LN(18.5, 8.7); AR(18.5, 10.7, 2, 270, 360, 5, 0); LN(20.5, 17.5);
        AR(18.5, 17.5, 2, 0, 90, 5, 0); LN(5.5, 19.5); AR(5.5, 17.5, 2, 90, 180, 5, 0);
        LN(3.5, 8.5);
        MV(3.5, 11.5); LN(20.5, 11.5);
        break;
    case IC_TEXT:
        /* 设计稿 i-text：衬线 T */
        MV(5, 6.5); LN(5, 5); LN(19, 5); LN(19, 6.5);
        MV(12, 5); LN(12, 19);
        MV(9, 19); LN(15, 19);
        break;
    case IC_LINK:
        /* 设计稿 i-link：两段 45° 链环（90° 弧 + 半圆） */
        MV(10.2, 13.8); AR(12.75, 11.259, 3.6, 135, 45, 8, 0);
        LN(18.2, 10.9); AR(15.65, 8.35, 3.606, 45, -135, 10, 0);
        LN(11.8, 7.1);
        MV(13.8, 10.2); AR(11.25, 12.741, 3.6, -45, -135, 8, 0);
        LN(5.8, 13.1); AR(8.35, 15.65, 3.606, 225, 45, 10, 0);
        LN(12.2, 16.9);
        break;
    case IC_PATH:
        /* 设计稿 i-path：文件夹轮廓（无中线） */
        MV(3.5, 7.5); AR(5.5, 7.5, 2, 180, 270, 5, 0); LN(8.7, 5.5); LN(10.5, 7.7);
        LN(18.5, 7.7); AR(18.5, 9.7, 2, 270, 360, 5, 0); LN(20.5, 17.5);
        AR(18.5, 17.5, 2, 0, 90, 5, 0); LN(5.5, 19.5); AR(5.5, 17.5, 2, 90, 180, 5, 0);
        LN(3.5, 7.5);
        break;
    case IC_NUM:
        /* 设计稿 i-num：井号 */
        MV(9.5, 4); LN(7.5, 20);
        MV(16.5, 4); LN(14.5, 20);
        MV(4.5, 9); LN(19.5, 9);
        MV(3.5, 15); LN(18.5, 15);
        break;
    }
#undef IX
#undef IY
#undef MV
#undef LN
#undef AR
    if (ip.p) {
        if (pen) GdipDrawPath(g, pen, ip.p);
        GdipDeletePath(ip.p);
    }
    gp_pen_free(pen);
    gp_end(g);
}

static COLORREF brightc(COLORREF c, double f)
{
    int r = (int)(GetRValue(c) * f), g = (int)(GetGValue(c) * f), b = (int)(GetBValue(c) * f);
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return RGB(r, g, b);
}

/* CSS filter: brightness(b) saturate(s) 的逐通道等价（主按钮 hover 用） */
static COLORREF sat_bright(COLORREF c, double b, double s)
{
    int r = (int)(GetRValue(c) * b), g = (int)(GetGValue(c) * b), bl = (int)(GetBValue(c) * b);
    int lum, rr, gg, bb;
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (bl > 255) bl = 255;
    lum = (r * 299 + g * 587 + bl * 114) / 1000;
    rr = (int)(lum + (r - lum) * s);
    gg = (int)(lum + (g - lum) * s);
    bb = (int)(lum + (bl - lum) * s);
    if (rr < 0) rr = 0;
    if (rr > 255) rr = 255;
    if (gg < 0) gg = 0;
    if (gg > 255) gg = 255;
    if (bb < 0) bb = 0;
    if (bb > 255) bb = 255;
    return RGB(rr, gg, bb);
}

/* ---- 浮层专用字体（尺寸同设计稿 px） ---- */
static void ov_fonts(void)
{
    static double lastScale = -1;
    if (lastScale == g_scale && g_fontMenu) return;
    lastScale = g_scale;
    if (g_fontMenu)   { DeleteObject(g_fontMenu);   g_fontMenu = NULL; }
    if (g_fontMenuSm) { DeleteObject(g_fontMenuSm); g_fontMenuSm = NULL; }
    if (g_fontDlgT)   { DeleteObject(g_fontDlgT);   g_fontDlgT = NULL; }
    if (g_fontDlgB)   { DeleteObject(g_fontDlgB);   g_fontDlgB = NULL; }
    if (g_fontMicro)  { DeleteObject(g_fontMicro);  g_fontMicro = NULL; }
    if (g_fontTiny)   { DeleteObject(g_fontTiny);   g_fontTiny = NULL; }
    if (g_fontMonoMd) { DeleteObject(g_fontMonoMd); g_fontMonoMd = NULL; }
#define MKF(v,w,pitch,face) CreateFontW(-(int)((v) * g_scale + 0.5), 0, 0, 0, w, \
    FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, \
    CLEARTYPE_QUALITY, pitch, face)
    g_fontMenu   = MKF(12,   FW_NORMAL,   DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontMenuSm = MKF(11.5, FW_NORMAL,   DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontDlgT   = MKF(14,   FW_SEMIBOLD, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontDlgB   = MKF(12,   FW_SEMIBOLD, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontMicro  = MKF(10.5, FW_NORMAL,   DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontTiny   = MKF(9.5,  FW_NORMAL,   DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontMonoMd = MKF(10.5, FW_NORMAL,   FIXED_PITCH,   L"Consolas");
#undef MKF
}

static void ov_free(void)
{
    if (g_tlDc)  { gp_forget(); DeleteDC(g_tlDc); g_tlDc = NULL; }
    if (g_tlBmp) { DeleteObject(g_tlBmp); g_tlBmp = NULL; }
    g_tlKey[0] = 0;
    if (g_fontMenu)   { DeleteObject(g_fontMenu);   g_fontMenu = NULL; }
    if (g_fontMenuSm) { DeleteObject(g_fontMenuSm); g_fontMenuSm = NULL; }
    if (g_fontDlgT)   { DeleteObject(g_fontDlgT);   g_fontDlgT = NULL; }
    if (g_fontDlgB)   { DeleteObject(g_fontDlgB);   g_fontDlgB = NULL; }
    if (g_fontMicro)  { DeleteObject(g_fontMicro);  g_fontMicro = NULL; }
    if (g_fontTiny)   { DeleteObject(g_fontTiny);   g_fontTiny = NULL; }
    if (g_fontMonoMd) { DeleteObject(g_fontMonoMd); g_fontMonoMd = NULL; }
}

/* ---- 1x1 alpha 源：scrim 与投影共用 ---- */
static HDC alpha_src(COLORREF c)
{
    static HDC dc[2] = {NULL, NULL};
    static HBITMAP bm[2] = {NULL, NULL};
    static COLORREF cc[2] = {RGB(0, 0, 0), RGB(6, 9, 16)};
    int i;
    for (i = 0; i < 2; i++) if (cc[i] == c) break;
    if (i == 2) return NULL;
    if (!dc[i]) {
        BITMAPINFO bi;
        void *bits = NULL;
        HDC ref = GetDC(NULL);
        memset(&bi, 0, sizeof(bi));
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = 1;
        bi.bmiHeader.biHeight = -1;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        bm[i] = CreateDIBSection(ref, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        ReleaseDC(NULL, ref);
        if (!bm[i]) return NULL;
        dc[i] = CreateCompatibleDC(NULL);
        SelectObject(dc[i], bm[i]);
        if (bits) {
            unsigned char *p = (unsigned char *)bits;
            p[0] = GetBValue(c); p[1] = GetGValue(c); p[2] = GetRValue(c); p[3] = 255;
        }
    }
    return dc[i];
}

static void alpha_over(HDC hdc, int x, int y, int w, int h, COLORREF c, int alpha)
{
    BLENDFUNCTION bf;
    HDC src = alpha_src(c);
    if (!src || alpha <= 0) return;
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = (BYTE)alpha;
    bf.AlphaFormat = AC_SRC_ALPHA;
    AlphaBlend(hdc, x, y, w, h, src, 0, 0, 1, 1, bf);
}

/* 投影：五层递扩的圆角矩形叠 alpha，近似 drop-shadow 的高斯衰减 */
static void ov_shadow(HDC hdc, int x, int y, int w, int h, int r, double strength)
{
    static const int pad[5] = {20, 14, 9, 5, 2};
    static const int oy[5]  = {10, 8, 6, 4, 2};
    static const int al[5]  = {18, 28, 40, 55, 70};
    int k;
    for (k = 0; k < 5; k++) {
        int p = S(pad[k]);
        HRGN rg = sq_rgn(w + 2 * p, h + 2 * p, r + p, SQ_SMOOTH);
        int saved;
        if (!rg) continue;
        OffsetRgn(rg, x - p, y - p + S(oy[k]));
        saved = SaveDC(hdc);
        SelectClipRgn(hdc, rg);
        alpha_over(hdc, x - p, y - p + S(oy[k]), w + 2 * p, h + 2 * p,
                   RGB(0, 0, 0), (int)(al[k] * strength));
        RestoreDC(hdc, saved);
        DeleteObject(rg);
    }
}

/* ---- 设置持久化（仅设置，不动 history.dat 格式） ---- */
static void ov_settings_save(void)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\ClipHist", 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    RegSetValueExW(k, L"ThemeMode", 0, REG_DWORD, (BYTE *)&g_themeMode, sizeof(DWORD));
    RegSetValueExW(k, L"PasteOnClick", 0, REG_DWORD, (BYTE *)&g_pasteOnClick, sizeof(DWORD));
    RegCloseKey(k);
}

static void ov_settings_load(void)
{
    HKEY k;
    DWORD v, sz = sizeof(v);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\ClipHist", 0,
                      KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return;
    if (RegQueryValueExW(k, L"ThemeMode", NULL, NULL, (BYTE *)&v, &sz) == ERROR_SUCCESS
        && v <= 2) g_themeMode = (int)v;
    sz = sizeof(v);
    if (RegQueryValueExW(k, L"PasteOnClick", NULL, NULL, (BYTE *)&v, &sz) == ERROR_SUCCESS)
        g_pasteOnClick = (v != 0);
    RegCloseKey(k);
}

/* ---- toast ---- */
static void toast_show(const wchar_t *tx, const wchar_t *mo, int icon,
                       COLORREF kc, int undo)
{
    wcsncpy(g_toastTx, tx, 159); g_toastTx[159] = 0;
    wcsncpy(g_toastMo, mo ? mo : L"", 95); g_toastMo[95] = 0;
    g_toastIcon = icon;
    g_toastKc = kc;
    g_toastUndo = undo;
    g_toastUndoHover = 0;
    g_toastState = 1;
    g_toastT0 = GetTickCount64();
    g_toastDur = undo ? 6000 : 2200;
    g_tlKey[0] = 0;
    if (g_panel) {
        SetTimer(g_panel, IDT_TOAST, 33, NULL);
        InvalidateRect(g_panel, NULL, FALSE);
    }
}

static void toast_layout(void)
{
    HDC hdc;
    SIZE a, b, u;
    int w, h, uw = 0;
    ov_fonts();
    hdc = GetDC(NULL);
    SelectObject(hdc, g_fontMenu);
    GetTextExtentPoint32W(hdc, g_toastTx, (int)wcslen(g_toastTx), &a);
    SelectObject(hdc, g_fontMonoMd);
    GetTextExtentPoint32W(hdc, g_toastMo, (int)wcslen(g_toastMo), &b);
    if (g_toastUndo) {
        SelectObject(hdc, g_fontMenuSm);
        GetTextExtentPoint32W(hdc, L"撤销", 2, &u);
        uw = u.cx + S(18);
    }
    ReleaseDC(NULL, hdc);
    h = S(32);
    w = S(26) + S(16) + S(9) + a.cx + (g_toastMo[0] ? b.cx : 0)
        + (g_toastUndo ? S(4) + uw : 0);
    g_toastW = w;
    g_toastH = h;
}

static void toast_build_layer(void)
{
    wchar_t key[320];
    HDC ref;
    BITMAPINFO bi;
    void *bits = NULL;
    int M, lw, lh, x, y, uw = 0;
    SIZE a, b, u;
    HRGN rg;
    int px, py;
    _snwprintf(key, 320, L"%d|%s|%s|%d|%d|%d|%d|%.3f", g_dark, g_toastTx, g_toastMo,
               g_toastIcon, g_toastUndo, g_toastUndoHover, (int)g_toastKc, g_scale);
    if (g_tlDc && wcscmp(key, g_tlKey) == 0) return;
    wcsncpy(g_tlKey, key, 319); g_tlKey[319] = 0;
    toast_layout();
    M = S(24);
    g_tlMargin = M;
    lw = g_toastW + 2 * M;
    lh = g_toastH + 2 * M;
    if (g_tlDc && (g_tlW != lw || g_tlH != lh)) {
        gp_forget();
        DeleteDC(g_tlDc); g_tlDc = NULL;
        DeleteObject(g_tlBmp); g_tlBmp = NULL;
        g_tlBits = NULL;
    }
    if (!g_tlDc) {
        ref = GetDC(NULL);
        memset(&bi, 0, sizeof(bi));
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = lw;
        bi.bmiHeader.biHeight = -lh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        g_tlBmp = CreateDIBSection(ref, &bi, DIB_RGB_COLORS, &g_tlBits, NULL, 0);
        ReleaseDC(NULL, ref);
        if (!g_tlBmp) return;
        g_tlDc = CreateCompatibleDC(NULL);
        SelectObject(g_tlDc, g_tlBmp);
        g_tlW = lw; g_tlH = lh;
    }
    bits = g_tlBits;
    /* 清成全透明 */
    {
        RECT all = {0, 0, lw, lh};
        HBRUSH zb = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(g_tlDc, &all, zb);
        DeleteObject(zb);
    }
    /* GDI 画进 32bpp DIB 会把 alpha 留 0：先记下卡片区域，画完补 alpha=255 */
    ov_shadow(g_tlDc, M, M, g_toastW, g_toastH, S(11), 0.45);
    round_rect(g_tlDc, M, M, g_toastW, g_toastH, S(11), TH.card, TH.border);
    x = M + S(13);
    y = M + (g_toastH - S(16)) / 2;
    st_icon(g_tlDc, g_toastIcon, x, y, S(16), g_toastKc);
    x += S(16) + S(9);
    SetBkMode(g_tlDc, TRANSPARENT);
    SelectObject(g_tlDc, g_fontMenu);
    GetTextExtentPoint32W(g_tlDc, g_toastTx, (int)wcslen(g_toastTx), &a);
    SetTextColor(g_tlDc, TH.text);
    {
        RECT t = {x, M, x + a.cx, M + g_toastH};
        DrawTextW(g_tlDc, g_toastTx, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }
    x += a.cx;
    if (g_toastMo[0]) {
        SelectObject(g_tlDc, g_fontMonoMd);
        GetTextExtentPoint32W(g_tlDc, g_toastMo, (int)wcslen(g_toastMo), &b);
        SetTextColor(g_tlDc, TH.sub2);
        {
            RECT t = {x, M, x + b.cx, M + g_toastH};
            DrawTextW(g_tlDc, g_toastMo, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
        x += b.cx;
    }
    if (g_toastUndo) {
        int uh = S(21);
        int uy = M + (g_toastH - uh) / 2;
        x += S(4);
        SelectObject(g_tlDc, g_fontMenuSm);
        GetTextExtentPoint32W(g_tlDc, L"撤销", 2, &u);
        uw = u.cx + S(18);
        g_rectToastUndoBase.left = x - M;
        g_rectToastUndoBase.right = x - M + uw;
        g_rectToastUndoBase.top = uy - M;
        g_rectToastUndoBase.bottom = uy - M + uh;
        round_rect(g_tlDc, x, uy, uw, uh, uh / 2,
                   g_toastUndoHover ? brightc(TH.accentSoft, 1.25) : TH.accentSoft,
                   g_toastUndoHover ? brightc(TH.accentSoft, 1.25) : TH.accentSoft);
        SetTextColor(g_tlDc, TH.accent);
        {
            RECT t = {x, uy, x + uw, uy + uh};
            DrawTextW(g_tlDc, L"撤销", -1, &t, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        }
    } else {
        g_rectToastUndoBase.left = g_rectToastUndoBase.right = 0;
    }
    /* 卡片圆角区域内补 alpha=255（GDI 不留 alpha）；外扩 1px 保住描边 */
    rg = sq_rgn(g_toastW + 2, g_toastH + 2, S(11) + 1, SQ_SMOOTH);
    if (rg && bits) {
        OffsetRgn(rg, M - 1, M - 1);
        for (py = 0; py < lh; py++) {
            unsigned char *row = (unsigned char *)bits + (size_t)py * lw * 4;
            for (px = 0; px < lw; px++) {
                POINT pt = {px, py};
                if (PtInRegion(rg, pt.x, pt.y)) row[px * 4 + 3] = 255;
            }
        }
        DeleteObject(rg);
    }
}

static void toast_draw(HDC hdc, int W, int H)
{
    ULONGLONG e = GetTickCount64() - g_toastT0;
    double a = 1, slide = 0;
    int x, y, alpha;
    BLENDFUNCTION bf;
    if (!g_toastState) return;
    if (g_toastState == 1) {
        a = e / 220.0;
        if (a >= 1) {
            a = 1;
            g_toastState = 2;
            g_toastT0 = GetTickCount64();
            /* 停留阶段画面完全静止：换成一次性定时器，到点再叫醒自己。
               以前是 33ms 一直空转，2.2s 要白醒 66 次。 */
            SetTimer(g_panel, IDT_TOAST, (UINT)g_toastDur, NULL);
        }
        slide = S(10) * (1 - a);
    } else if (g_toastState == 3) {
        a = 1 - e / 220.0;
        if (a <= 0) {
            g_toastState = 0;
            KillTimer(g_panel, IDT_TOAST);
            return;
        }
        slide = S(10) * (1 - a);
    }
    toast_build_layer();
    if (!g_tlDc) return;
    x = (W - g_toastW) / 2;
    y = H - S(58) - g_toastH + (int)slide;
    alpha = (int)(a * 255);
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = (BYTE)alpha;
    bf.AlphaFormat = AC_SRC_ALPHA;
    AlphaBlend(hdc, x - g_tlMargin, y - g_tlMargin, g_tlW, g_tlH,
               g_tlDc, 0, 0, g_tlW, g_tlH, bf);
    /* 撤销按钮命中矩形换算到面板坐标（淡出阶段不可点，同设计稿 pointer-events） */
    if (g_toastUndo && g_toastState != 3) {
        g_rectToastUndo = g_rectToastUndoBase;
        OffsetRect(&g_rectToastUndo, x, y);
    } else {
        g_rectToastUndo.left = g_rectToastUndo.right = 0;
    }
}

static void toast_tick(void)
{
    ULONGLONG now = GetTickCount64();
    if (g_trashTick && now - g_trashTick > 6000) {
        trash_release();
    }
    if (!g_toastState) return;
    if (g_toastState == 2) {
        /* 停留阶段画面是静止的：只等时长，不再逐帧重绘 */
        if (now - g_toastT0 >= (ULONGLONG)g_toastDur) {
            g_toastState = 3;
            g_toastT0 = now;
            SetTimer(g_panel, IDT_TOAST, 33, NULL);   /* 淡出才需要逐帧 */
            InvalidateRect(g_panel, NULL, FALSE);
        }
        return;
    }
    InvalidateRect(g_panel, NULL, FALSE);
}

/* ---- 删除撤销 ---- */
static void trash_release(void)
{
    int i;
    if (g_trash.data) free(g_trash.data);
    if (g_trash.extra) {
        for (i = 0; i < g_trash.nExtra; i++) free(g_trash.extra[i].data);
        free(g_trash.extra);
    }
    if (g_trash.thumb) DeleteObject(g_trash.thumb);
    memset(&g_trash, 0, sizeof(g_trash));
    g_trashTick = 0;
    g_trashId = -1;
}

/* 返回 1=已存下可撤销；0=内存不足，调用方应放弃这次删除 */
static int trash_store(int idx)
{
    Item *it = &g_items[idx];
    if (g_trashTick) trash_release();
    g_trash = *it;
    g_trash.data = (unsigned char *)malloc((size_t)it->len + 2);
    if (!g_trash.data) { memset(&g_trash, 0, sizeof(g_trash)); return 0; }
    memcpy(g_trash.data, it->data, (size_t)it->len);
    memset(g_trash.data + it->len, 0, 2);

    /* 附加格式与缩略图的所有权一起移交，避免删除时被 item_free 二次释放 */
    it->extra = NULL;
    it->nExtra = 0;
    g_trash.thumb = it->thumb;
    it->thumb = NULL;
    g_trashId = it->id;
    g_trashTick = GetTickCount64();
    return 1;
}

static void trash_undo(void)
{
    int pos, i;
    if (!g_trashTick) return;
    if (g_count >= MAX_ITEMS) items_remove_at(g_count - 1);
    items_reserve(g_count + 1);

    /* 按时间戳插回原来的位置：显示是按 ft 排的，插到最前面会让它"穿越"到今天 */
    pos = 0;
    while (pos < g_count && g_items[pos].ft > g_trash.ft) pos++;
    for (i = g_count; i > pos; i--) g_items[i] = g_items[i - 1];
    g_items[pos] = g_trash;
    g_count++;
    memset(&g_trash, 0, sizeof(g_trash));
    g_trashTick = 0;
    g_trashId = -1;
    stats_rebuild();
    set_sel(pos);
    build_view();
    history_touch();
    toast_show(L"已恢复 1 条", L"", IC_UNDO, TH.ok, 0);
    InvalidateRect(g_panel, NULL, FALSE);
}

/* ---- 菜单 ---- */
static void ov_add(int kind, int icon, const wchar_t *label, int act,
                   int dis, int dgr, int checked)
{
    if (g_ovN >= 24) return;
    memset(&g_ov[g_ovN], 0, sizeof(OvItem));
    g_ov[g_ovN].kind = kind;
    g_ov[g_ovN].icon = icon;
    g_ov[g_ovN].label = label;
    g_ov[g_ovN].act = act;
    g_ov[g_ovN].dis = dis;
    g_ov[g_ovN].dgr = dgr;
    g_ov[g_ovN].checked = checked;
    g_ovN++;
}

static int ov_text_w(HDC hdc, HFONT f, const wchar_t *s, int ls)
{
    SIZE sz;
    int w;
    SelectObject(hdc, f);
    GetTextExtentPoint32W(hdc, s, (int)wcslen(s), &sz);
    w = sz.cx;
    if (ls) w += (int)wcslen(s) * ls;
    return w;
}

static void ov_layout(void)
{
    HDC hdc = GetDC(NULL);
    int i, w = S(216), y = S(5), ls = S(1.33);
    ov_fonts();
    for (i = 0; i < g_ovN; i++) {
        OvItem *m = &g_ov[i];
        if (m->kind == OVI_MI) {
            int mw = S(10) + S(14) + S(9)
                     + ov_text_w(hdc, g_fontMenu, m->label, 0)
                     + S(9) + S(12) + S(10);
            if (mw + S(10) > w) w = mw + S(10);
        } else if (m->kind == OVI_LABEL) {
            int mw = ov_text_w(hdc, g_fontTiny, m->label, ls) + S(20);
            if (mw + S(10) > w) w = mw + S(10);
        }
    }
    g_ovW = w;
    for (i = 0; i < g_ovN; i++) {
        OvItem *m = &g_ov[i];
        if (m->kind == OVI_MI) {
            m->r.left = S(5); m->r.right = w - S(5);
            m->r.top = y; m->r.bottom = y + S(30);
            y += S(30);
        } else if (m->kind == OVI_SEP) {
            m->r.left = S(8); m->r.right = w - S(8);
            m->r.top = y + S(4); m->r.bottom = y + S(5);
            y += S(9);
        } else if (m->kind == OVI_LABEL) {
            m->r.left = S(10); m->r.right = w - S(10);
            m->r.top = y + S(5); m->r.bottom = y + S(5) + S(12);
            y += S(20);
        } else {
            m->r.left = S(8); m->r.right = w - S(8);
            m->r.top = y; m->r.bottom = y + S(24);
            y += S(24) + S(5);
        }
    }
    g_ovH = y + S(5);
    ReleaseDC(NULL, hdc);
}

static RECT ov_theme_rect(int j)
{
    RECT r;
    int bw = (g_ovW - S(16) - S(8)) / 3;
    int i, y = 0;
    for (i = 0; i < g_ovN; i++)
        if (g_ov[i].kind == OVI_THEME) { y = g_ov[i].r.top; break; }
    r.left = S(8) + j * (bw + S(4));
    r.right = r.left + bw;
    r.top = y;
    r.bottom = y + S(24);
    return r;
}

static void ov_clamp_place(int x, int y)
{
    int W = S(PANEL_W_BASE), H = S(PANEL_H_BASE);
    if (x < S(6)) x = S(6);
    if (y < S(6)) y = S(6);
    if (x > W - g_ovW - S(6)) x = W - g_ovW - S(6);
    if (y > H - g_ovH - S(6)) y = H - g_ovH - S(6);
    g_ovX = x; g_ovY = y;
}

static void ov_open_app(void)
{
    g_ovN = 0;
    ov_add(OVI_MI, IC_CLIP, L"打开历史面板", 101, 0, 0, 0);
    ov_add(OVI_SEP, 0, NULL, 0, 0, 0, 0);
    ov_add(OVI_MI, IC_POWER, L"开机自启动", 102, 0, 0, g_autostart);
    ov_add(OVI_MI, IC_PASTE, L"单击条目直接粘贴", 103, 0, 0, g_pasteOnClick);
    ov_add(OVI_MI, IC_EYE, L"界面材质…", 111, 0, 0, 0);
    ov_add(OVI_SEP, 0, NULL, 0, 0, 0, 0);
    ov_add(OVI_MI, IC_EYE, L"找回图标（弹一次提示）", 105, 0, 0, 0);
    ov_add(OVI_MI, IC_FOLDER, L"让图标常驻任务栏…", 106, 0, 0, 0);
    ov_add(OVI_SEP, 0, NULL, 0, 0, 0, 0);
    ov_add(OVI_MI, IC_EYE, L"暂停记录剪贴板", 110, 0, 0, g_paused);
    ov_add(OVI_MI, IC_TRASH, L"清空全部历史", 107, 0, 1, 0);
    ov_add(OVI_MI, IC_FOLDER, L"打开数据目录", 108, 0, 0, 0);
    ov_add(OVI_SEP, 0, NULL, 0, 0, 0, 0);
    ov_add(OVI_LABEL, 0, L"主题", 0, 0, 0, 0);
    ov_add(OVI_THEME, 0, NULL, 0, 0, 0, 0);
    ov_add(OVI_SEP, 0, NULL, 0, 0, 0, 0);
    ov_add(OVI_MI, IC_POWER, L"退出", 109, 0, 1, 0);
    ov_layout();
    ov_clamp_place(g_rectMore.right - g_ovW, g_rectMore.bottom + S(4));
    g_ovKind = OV_APP;
    g_ovHover = -1;
    g_ovThHover = -1;
    g_menuOpen = 1;
    InvalidateRect(g_panel, NULL, FALSE);
}

static void ov_open_ctx(int viewIdx, POINT pt)
{
    int idx;
    if (viewIdx < 0 || viewIdx >= g_viewCount) return;
    idx = g_view[viewIdx];
    set_sel(idx);
    g_ctxId = g_items[idx].id;      /* 菜单期间即使有新复制插入，也按 id 找回来 */
    g_ovN = 0;
    ov_add(OVI_MI, IC_COPY, L"复制回剪贴板", 201, 0, 0, 0);
    ov_add(OVI_MI, IC_PASTE, L"粘贴为纯文本（去格式）", 202,
           g_items[idx].type != ITEM_TEXT, 0, 0);
    if (g_items[idx].type == ITEM_IMAGE)
        ov_add(OVI_MI, IC_ZOOM, L"查看大图（用照片应用打开）", 203, 0, 0, 0);
    ov_add(OVI_SEP, 0, NULL, 0, 0, 0, 0);
    ov_add(OVI_MI, IC_TRASH, L"删除这条", 204, 0, 1, 0);
    ov_add(OVI_SEP, 0, NULL, 0, 0, 0, 0);
    ov_add(OVI_MI, IC_X, L"复制并关闭面板", 205, 0, 0, 0);
    ov_layout();
    ov_clamp_place(pt.x, pt.y);
    g_ovKind = OV_CTX;
    g_ovHover = -1;
    g_menuOpen = 1;
    InvalidateRect(g_panel, NULL, FALSE);
}

static void ov_close(void)
{
    if (g_ovKind == OV_NONE) return;
    g_ovKind = OV_NONE;
    g_ovHover = -1;
    g_ovThHover = -1;
    g_menuOpen = 0;
    InvalidateRect(g_panel, NULL, FALSE);
}

static void ov_draw(HDC hdc)
{
    int i;
    if (g_ovKind == OV_NONE) return;
    ov_fonts();
    ov_shadow(hdc, g_ovX, g_ovY, g_ovW, g_ovH, S(11), 0.5);
    round_rect(hdc, g_ovX, g_ovY, g_ovW, g_ovH, S(11), TH.card, TH.border);
    SetBkMode(hdc, TRANSPARENT);
    for (i = 0; i < g_ovN; i++) {
        OvItem *m = &g_ov[i];
        RECT r = m->r;
        OffsetRect(&r, g_ovX, g_ovY);
        if (m->kind == OVI_MI) {
            int hov = (g_ovHover == i && !m->dis);
            COLORREF ic, lc, sf, st;
            /* 设计稿 .menu 设 --sqs:var(--border)，sqp 子元素继承 → 每个 mi 都有描边 */
            sf = hov ? (m->dgr ? TH.dangerSoft : TH.accentSoft) : TH.card;
            st = m->dis ? sq_mix(TH.card, TH.border, 0.5) : TH.border;
            round_rect(hdc, r.left, r.top, r.right - r.left, r.bottom - r.top,
                       S(7), sf, st);
            ic = m->dis ? sq_mix(TH.card, m->dgr ? TH.danger : TH.sub, 0.5)
                        : (m->dgr ? TH.danger : (hov ? TH.accent : TH.sub));
            lc = m->dis ? sq_mix(TH.card, TH.sub2, 0.5)
                        : ((m->dgr && hov) ? TH.danger : TH.text);
            st_icon(hdc, m->icon, r.left + S(10),
                    r.top + (S(30) - S(14)) / 2, S(14), ic);
            SelectObject(hdc, g_fontMenu);
            SetTextColor(hdc, lc);
            {
                RECT t = r;
                t.left += S(10) + S(14) + S(9);
                t.right -= S(10) + S(12) + S(9);
                DrawTextW(hdc, m->label, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            }
            if (m->checked)
                st_icon(hdc, IC_CHECK, r.right - S(10) - S(12),
                        r.top + (S(30) - S(12)) / 2, S(12), TH.accent);
        } else if (m->kind == OVI_SEP) {
            hline(hdc, r.left, r.right, r.top, TH.sep);
        } else if (m->kind == OVI_LABEL) {
            /* letter-spacing .14em：逐字加间距 */
            const wchar_t *p = m->label;
            int x = r.left, ls = S(1.33);
            SelectObject(hdc, g_fontTiny);
            SetTextColor(hdc, TH.sub2);
            while (*p) {
                SIZE sz;
                RECT cr;
                GetTextExtentPoint32W(hdc, p, 1, &sz);
                cr.left = x; cr.top = r.top;
                cr.right = x + sz.cx + S(3);
                cr.bottom = r.bottom;
                DrawTextW(hdc, p, 1, &cr,
                          DT_SINGLELINE | DT_LEFT | DT_TOP | DT_NOPREFIX);
                x += sz.cx + ls;
                p++;
            }
        } else {
            int j;
            for (j = 0; j < 3; j++) {
                RECT b = ov_theme_rect(j);
                int on = (g_themeMode == j);
                COLORREF f = on ? TH.accent : TH.pane;
                COLORREF s = on ? TH.accent : TH.border;
                const wchar_t *nm = j == 0 ? L"跟随系统" : (j == 1 ? L"深色" : L"浅色");
                OffsetRect(&b, g_ovX, g_ovY);
                round_rect(hdc, b.left, b.top, b.right - b.left, b.bottom - b.top,
                           S(6), f, s);
                SelectObject(hdc, g_fontMicro);
                SetTextColor(hdc, on ? best_on(TH.accent) : TH.sub);
                DrawTextW(hdc, nm, -1, &b, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
            }
        }
    }
}

/* 命中：返回 mi 下标；主题按钮返回 1000+j；菜单外 -1 */
static int ov_hit(POINT pt)
{
    int i;
    if (g_ovKind == OV_NONE) return -1;
    if (pt.x < g_ovX || pt.x > g_ovX + g_ovW ||
        pt.y < g_ovY || pt.y > g_ovY + g_ovH) return -1;
    for (i = 0; i < g_ovN; i++) {
        OvItem *m = &g_ov[i];
        if (m->kind == OVI_MI) {
            RECT r = m->r;
            OffsetRect(&r, g_ovX, g_ovY);
            if (PtInRect(&r, pt)) return m->dis ? -2 : i;
        } else if (m->kind == OVI_THEME) {
            int j;
            for (j = 0; j < 3; j++) {
                RECT b = ov_theme_rect(j);
                OffsetRect(&b, g_ovX, g_ovY);
                if (PtInRect(&b, pt)) return 1000 + j;
            }
        }
    }
    return -2;   /* 菜单内但非条目：吞掉点击，不穿透 */
}

static void ov_copy_plain(int idx)
{
    Item *it;
    wchar_t *buf;
    int i, n = 0, sp = 0;
    if (idx < 0 || idx >= g_count) return;
    it = &g_items[idx];
    if (it->type != ITEM_TEXT) return;
    buf = (wchar_t *)malloc((size_t)it->len + 2);
    if (!buf) return;
    for (i = 0; i < it->chars; i++) {
        wchar_t ch = ((const wchar_t *)it->data)[i];
        if (ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' || ch == L'\v' || ch == L'\f') {
            sp = 1;
            continue;
        }
        if (n && sp) buf[n++] = L' ';
        sp = 0;
        buf[n++] = ch;
    }
    buf[n] = 0;
    if (!open_clipboard_retry(10, 5)) { free(buf); return; }
    EmptyClipboard();
    set_clip_bytes(CF_UNICODETEXT, buf, (int)((n + 1) * sizeof(wchar_t)));
    CloseClipboard();
    g_ownSeq = GetClipboardSequenceNumber();
    free(buf);
}

static void ov_copy_toast(int idx)
{
    Item *it = &g_items[idx];
    if (it->type == ITEM_IMAGE) {
        wchar_t mo[64];
        _snwprintf(mo, 64, L"%d×%d PNG", it->tw, it->th);
        toast_show(L"已复制图片 ", mo, IC_COPY, kind_color(item_kind(it)), 0);
    } else {
        wchar_t mo[48];
        _snwprintf(mo, 48, L"%d 字符", it->chars);
        toast_show(L"已复制 ", mo, IC_COPY, kind_color(item_kind(it)), 0);
    }
}

static void dlg_open(void);

static void ov_act(int act)
{
    int idx = index_of_id(g_ctxId);
    ov_close();
    switch (act) {
    case 101: if (!g_panelVisible) show_panel(); break;
    case 102:
        set_autostart(!g_autostart);
        ov_settings_save();
        toast_show(g_autostart ? L"开机自启动：开" : L"开机自启动：关",
                   L"", IC_POWER, TH.accent, 0);
        break;
    case 103:
        g_pasteOnClick = !g_pasteOnClick;
        ov_settings_save();
        toast_show(g_pasteOnClick ? L"单击条目直接粘贴：开" : L"单击条目直接粘贴：关",
                   L"", IC_PASTE, TH.accent, 0);
        break;
    case 111:
        mat_open();
        break;
    case 105:
        tray_balloon(L"我在这里", L"点击这个剪贴板图标即可打开历史面板");
        toast_show(L"已在托盘弹出一次提示", L"", IC_EYE, TH.accent, 0);
        break;
    case 106:
        open_tray_settings();
        g_modalOpen = 1;
        MessageBoxW(g_main,
            L"请在打开的页面里找到「剪贴板历史」，把开关设为「开」。\n\n"
            L"设好之后图标就会常驻在任务栏通知区，和 ATK 等图标并排显示，重启也不会再被折叠。",
            APP_NAME, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
        g_modalOpen = 0;
        toast_show(L"已打开任务栏通知区设置", L"", IC_FOLDER, TH.accent, 0);
        break;
    case 107: dlg_open(); break;
    case 110:
        g_paused = !g_paused;
        toast_show(g_paused ? L"已暂停记录" : L"已恢复记录",
                   g_paused ? L"复制的内容不会进历史" : L"", IC_EYE,
                   g_paused ? TH.danger : TH.ok, 0);
        break;
    case 108:
        {
            wchar_t path[MAX_PATH];
            SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, path);
            wcscat(path, L"\\ClipHist");
            ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
        }
        toast_show(L"%APPDATA%\\ClipHist\\", L"", IC_FOLDER, TH.kPath, 0);
        break;
    case 109:
        save_history();
        DestroyWindow(g_main);
        break;
    case 201:
        if (idx >= 0 && idx < g_count) {
            if (put_item_to_clipboard(idx, 0)) ov_copy_toast(0);
        }
        break;
    case 202:
        if (idx >= 0 && idx < g_count) {
            ov_copy_plain(idx);
            toast_show(L"已复制纯文本 ", L"去格式", IC_PASTE, TH.accent, 0);
        }
        break;
    case 203:
        if (idx >= 0 && idx < g_count) open_image_viewer(idx);
        break;
    case 204:
        if (idx >= 0 && idx < g_count) {
            int v;
            for (v = 0; v < g_viewCount; v++)
                if (g_view[v] == idx) { delete_row(v); break; }
        }
        break;
    case 205:
        if (idx >= 0 && idx < g_count) {
            put_item_to_clipboard(idx, 0);
            hide_panel();
        }
        break;
    }
}

/* ---- 清空确认框 ---- */
static void dlg_open(void)
{
    g_dlgOpen = 1;
    g_dlgNoHover = 0;
    g_dlgYesHover = 0;
    g_modalOpen = 1;
    InvalidateRect(g_panel, NULL, FALSE);
}

static void dlg_close(void)
{
    g_dlgOpen = 0;
    g_dlgNoHover = 0;
    g_dlgYesHover = 0;
    g_modalOpen = 0;
    InvalidateRect(g_panel, NULL, FALSE);
}

/* 富文本段落：按字贪心换行，bold 段用 g_fontDlgB */
typedef struct { const wchar_t *s; int bold; } DlgSeg;

static int dlg_draw_p(HDC hdc, int x, int y, int maxW, DlgSeg *segs, int nseg, int draw)
{
    int i, cx = 0, cy = 0, lineH = S(21);
    for (i = 0; i < nseg; i++) {
        const wchar_t *p = segs[i].s;
        HFONT f = segs[i].bold ? g_fontDlgB : g_fontMenu;
        SelectObject(hdc, f);
        while (*p) {
            SIZE sz;
            GetTextExtentPoint32W(hdc, p, 1, &sz);
            if (cx + sz.cx > maxW && cx > 0) { cx = 0; cy += lineH; }
            if (draw) {
                RECT cr;
                cr.left = x + cx; cr.top = y + cy;
                cr.right = cr.left + sz.cx + S(3);
                cr.bottom = cr.top + lineH;
                DrawTextW(hdc, p, 1, &cr,
                          DT_SINGLELINE | DT_LEFT | DT_TOP | DT_NOPREFIX);
            }
            cx += sz.cx;
            p++;
        }
    }
    return cy + lineH;
}

static void dlg_draw(HDC hdc, int W, int H)
{
    int w = S(344), pad = S(20);
    int h, x, y, ph, by, bw, nw, yw;
    wchar_t nbuf[24], sbuf[48];
    static wchar_t tail[128];
    DlgSeg segs[5], s2;
    SIZE sz;
    COLORREF noF, noS, yesF;
    if (!g_dlgOpen) return;
    ov_fonts();
    _snwprintf(nbuf, 24, L"%d", g_count);
    fmt_size(g_totalBytes, sbuf, 48);
    segs[0].s = L"此操作不可撤销。将删除 "; segs[0].bold = 0;
    segs[1].s = nbuf; segs[1].bold = 1;
    segs[2].s = L" 条记录，释放 "; segs[2].bold = 0;
    segs[3].s = sbuf; segs[3].bold = 1;
    segs[4].s = L" 存储空间。"; segs[4].bold = 0;
    /* 第二行单独一段（设计稿里的 <br>） */
    {
        wcsncpy(tail, L"「开机自启动」等设置不受影响。", 127); tail[127] = 0;
        s2.s = tail; s2.bold = 0;
        ph = dlg_draw_p(hdc, 0, 0, w - 2 * pad, segs, 5, 0);
        ph += dlg_draw_p(hdc, 0, 0, w - 2 * pad, &s2, 1, 0);
        h = pad + S(22) + S(9) + ph + S(17) + S(30) + pad;
        x = (W - w) / 2;
        y = (H - h) / 2;
        g_rectDlg.left = x; g_rectDlg.top = y;
        g_rectDlg.right = x + w; g_rectDlg.bottom = y + h;
        alpha_over(hdc, 0, 0, W, H, RGB(6, 9, 16), 140);
        ov_shadow(hdc, x, y, w, h, S(14), 0.55);
        round_rect(hdc, x, y, w, h, S(14), TH.card, TH.border);
        SetBkMode(hdc, TRANSPARENT);
        /* 警告图标块 */
        round_rect(hdc, x + pad, y + pad, S(22), S(22), S(7), TH.dangerSoft, TH.dangerSoft);
        st_icon(hdc, IC_WARN, x + pad + S(5), y + pad + S(5), S(12), TH.danger);
        SelectObject(hdc, g_fontDlgT);
        SetTextColor(hdc, TH.text);
        {
            RECT t = {x + pad + S(22) + S(9), y + pad, x + w - pad, y + pad + S(22)};
            DrawTextW(hdc, L"清空全部历史记录？", -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
        SetTextColor(hdc, TH.sub);
        {
            int py = y + pad + S(22) + S(9);
            int used = dlg_draw_p(hdc, x + pad, py, w - 2 * pad, segs, 5, 1);
            dlg_draw_p(hdc, x + pad, py + used, w - 2 * pad, &s2, 1, 1);
        }
        by = y + h - pad - S(30);
        SelectObject(hdc, g_fontMenu);
        GetTextExtentPoint32W(hdc, L"清空全部", 4, &sz);
        yw = sz.cx + S(32);
        GetTextExtentPoint32W(hdc, L"取消", 2, &sz);
        nw = sz.cx + S(24);
        bw = yw;
        g_rectDlgYes.left = x + w - pad - yw;
        g_rectDlgYes.right = x + w - pad;
        g_rectDlgYes.top = by;
        g_rectDlgYes.bottom = by + S(30);
        g_rectDlgNo.left = g_rectDlgYes.left - S(8) - nw;
        g_rectDlgNo.right = g_rectDlgYes.left - S(8);
        g_rectDlgNo.top = by;
        g_rectDlgNo.bottom = by + S(30);
        noF = g_dlgNoHover ? brightc(TH.pvCard, 1.16) : TH.pvCard;
        noS = g_dlgNoHover ? brightc(TH.pvBorder, 1.16) : TH.pvBorder;
        {
            int byN = by + (g_actPress == 4 ? S(1) : 0);
            int byY = by + (g_actPress == 5 ? S(1) : 0);
            RECT rn = g_rectDlgNo, ry = g_rectDlgYes;
            rn.top = byN; rn.bottom = byN + S(30);
            ry.top = byY; ry.bottom = byY + S(30);
            round_rect(hdc, rn.left, byN, nw, S(30), S(9), noF, noS);
            SetTextColor(hdc, brightc(TH.text, g_dlgNoHover ? 1.16 : 1.0));
            DrawTextW(hdc, L"取消", -1, &rn, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
            yesF = g_dlgYesHover ? brightc(TH.danger, 1.16) : TH.danger;
            round_rect(hdc, ry.left, byY, bw, S(30), S(9), yesF, yesF);
            SetTextColor(hdc, brightc(best_on(TH.danger), g_dlgYesHover ? 1.16 : 1.0));
            DrawTextW(hdc, L"清空全部", -1, &ry, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        }
    }
}

/* 命中：1 取消 / 2 清空 / 0 框内其它 / -1 scrim */
static int dlg_hit(POINT pt)
{
    if (!g_dlgOpen) return -1;
    if (PtInRect(&g_rectDlgNo, pt)) return 1;
    if (PtInRect(&g_rectDlgYes, pt)) return 2;
    if (PtInRect(&g_rectDlg, pt)) return 0;
    return -1;
}

static void dlg_yes(void)
{
    int n = g_count;
    wchar_t tx[64];
    dlg_close();
    clear_all_keep_pinned(0);
    if (g_trashTick) trash_release();
    _snwprintf(tx, 64, L"已清空 %d 条记录", n);
    toast_show(tx, L"", IC_TRASH, TH.danger, 0);
}
