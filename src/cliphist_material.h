/* ClipHist 原生材质弹层：两个滑块 + 两个开关 + 缓慢流动高光。
   在 cliphist_overlay.h 之后 include；复用浮层字体和 STRATA 圆角。 */
#ifndef CLIPHIST_MATERIAL_H
#define CLIPHIST_MATERIAL_H

static int g_matOpen = 0;
static int g_matDrag = -1;       /* -1 无，0 模糊，1 通透度 */
static int g_matBlur = 58;       /* 0..100，映射 1..5 次 1/8 模糊 */
static int g_matTint = 58;       /* 30..80，玻璃底染色混入比例 */
static int g_matSheen = 1;
static int g_matDisp = 1;
static int g_sheenPhase = 0;
static int g_sheenTimerOn = 0;

static RECT g_matRect = {0,0,0,0};
static RECT g_matClose = {0,0,0,0};
static RECT g_matBlurTrack = {0,0,0,0};
static RECT g_matTintTrack = {0,0,0,0};
static RECT g_matSheenSw = {0,0,0,0};
static RECT g_matDispSw = {0,0,0,0};
static RECT g_matReset = {0,0,0,0};

static void mat_rect(RECT *r, int x, int y, int w, int h)
{
    r->left = x; r->top = y; r->right = x + w; r->bottom = y + h;
}

static void mat_text(HDC hdc, HFONT f, COLORREF c, int x, int y, int w, int h,
                     const wchar_t *s, int align)
{
    RECT r;
    mat_rect(&r, x, y, w, h);
    SelectObject(hdc, f);
    SetTextColor(hdc, c);
    DrawTextW(hdc, s, -1, &r, DT_SINGLELINE | DT_VCENTER | align | DT_NOPREFIX);
}

static void mat_commit(void)
{
    glass_mark_dirty();
    if (g_panel && g_panelVisible) InvalidateRect(g_panel, NULL, FALSE);
}

static void sheen_stop(void)
{
    if (g_sheenTimerOn && g_panel) KillTimer(g_panel, IDT_SHEEN);
    g_sheenTimerOn = 0;
}

static void sheen_start(void)
{
    if (!g_panel || !g_panelVisible || !g_matSheen) return;
    if (!g_sheenTimerOn) {
        SetTimer(g_panel, IDT_SHEEN, 100, NULL);
        g_sheenTimerOn = 1;
    }
}

static void sheen_tick(void)
{
    if (!g_panelVisible || !g_matSheen) { sheen_stop(); return; }
    if (glass_is_busy()) return;          /* 拖动帧优先，不叠加两层定时器 */
    g_sheenPhase = (g_sheenPhase + 1) % 260;
    glass_mark_dirty();
    lay_update();
}

static void mat_open(void)
{
    g_matOpen = 1;
    g_matDrag = -1;
    sheen_start();
    if (g_panel) InvalidateRect(g_panel, NULL, FALSE);
}

static void mat_close(void)
{
    if (g_matDrag >= 0) {
        g_matDrag = -1;
        ReleaseCapture();
    }
    g_matOpen = 0;
    if (g_panel) InvalidateRect(g_panel, NULL, FALSE);
}

static int mat_hit(POINT pt, const RECT *r)
{
    return r->right > r->left && PtInRect(r, pt);
}

static void mat_slider_draw(HDC hdc, int x, int y, int w,
                            const wchar_t *label, int val, int minv, int maxv,
                            RECT *track)
{
    wchar_t buf[24];
    int pct = (val - minv) * 100 / (maxv - minv);
    int ty = y + S(22);
    int fillw;
    mat_text(hdc, g_fontMenu, TH.text, x, y, w - S(50), S(16), label, DT_LEFT);
    _snwprintf(buf, 24, L"%d%%", val);
    mat_text(hdc, g_fontMonoMd, TH.accent, x + w - S(50), y, S(50), S(16), buf, DT_RIGHT);

    round_rect(hdc, x, ty, w, S(4), S(2), TH.pane, TH.pvBorder);
    fillw = w * pct / 100;
    if (fillw > S(2))
        round_rect(hdc, x, ty, fillw, S(4), S(2), TH.accent, TH.accent);

    {
        int ks = S(14);
        int kx = x + fillw - ks / 2;
        int ky = ty + S(2) - ks / 2;
        if (kx < x - ks / 2) kx = x - ks / 2;
        if (kx > x + w - ks / 2) kx = x + w - ks / 2;
        round_rect(hdc, kx, ky, ks, ks, ks / 2, TH.card, TH.pvBorder);
    }
    mat_rect(track, x, ty - S(9), w, S(22));
}

static void mat_switch_draw(HDC hdc, int x, int y, int w,
                            const wchar_t *label, int on, RECT *hit)
{
    int sw = S(38), sh = S(22);
    int sx = x + w - sw, sy = y - S(2);
    int ks = S(16);

    mat_text(hdc, g_fontMenu, TH.text, x, y, w - sw - S(10), S(20), label, DT_LEFT);
    round_rect(hdc, sx, sy, sw, sh, sh / 2,
               on ? TH.accent : TH.pane,
               on ? TH.accent : TH.pvBorder);
    round_rect(hdc, on ? sx + sw - ks - S(3) : sx + S(3), sy + S(3),
               ks, ks, ks / 2, TH.card, TH.pvBorder);
    mat_rect(hit, sx - S(4), sy - S(4), sw + S(8), sh + S(8));
}

static void mat_draw(HDC hdc, int w, int h)
{
    int save = g_glassSurfaces;
    int pw = S(300), ph = S(286);
    int x = w - pw - S(10);
    int y = S(64) + S(8);
    int cx, cy, cw;

    if (x < S(8)) x = S(8);
    if (y + ph > h - S(8)) y = h - ph - S(8);
    mat_rect(&g_matRect, x, y, pw, ph);
    g_glassSurfaces = 0;
    ov_fonts();

    round_rect(hdc, x, y, pw, ph, S(14), TH.card, TH.pvBorder);
    hline(hdc, x + S(12), x + pw - S(12), y + S(1), TH.sep);

    mat_text(hdc, g_fontDlgB, TH.text, x + S(14), y + S(10), pw - S(60), S(20),
             L"界面材质", DT_LEFT);
    mat_text(hdc, g_fontTiny, TH.sub, x + S(14), y + S(29), pw - S(60), S(15),
             L"拖动滑块，实时改变液态玻璃", DT_LEFT);
    mat_rect(&g_matClose, x + pw - S(30), y + S(8), S(22), S(22));
    st_icon(hdc, IC_X, g_matClose.left + S(5), g_matClose.top + S(5), S(12), TH.sub);

    cx = x + S(14);
    cw = pw - S(28);
    cy = y + S(54);
    mat_slider_draw(hdc, cx, cy, cw, L"模糊强度", g_matBlur, 0, 100, &g_matBlurTrack);
    cy += S(52);
    mat_slider_draw(hdc, cx, cy, cw, L"材质通透度", g_matTint, 30, 80, &g_matTintTrack);

    cy = y + S(156);
    mat_switch_draw(hdc, cx, cy, cw, L"流动高光", g_matSheen, &g_matSheenSw);
    cy += S(36);
    mat_switch_draw(hdc, cx, cy, cw, L"透镜色散", g_matDisp, &g_matDispSw);

    mat_rect(&g_matReset, x + S(14), y + ph - S(34), S(78), S(24));
    round_rect(hdc, g_matReset.left, g_matReset.top, S(78), S(24), S(12), TH.pane, TH.pvBorder);
    mat_text(hdc, g_fontMicro, TH.sub, g_matReset.left, g_matReset.top,
             S(78), S(24), L"恢复默认", DT_CENTER);
    mat_text(hdc, g_fontTiny, TH.sub2, x + S(100), y + ph - S(30),
             pw - S(114), S(18), L"更改即时生效", DT_RIGHT);

    g_glassSurfaces = save;
}

static void mat_set_from_x(int which, int px)
{
    RECT *tr = which == 0 ? &g_matBlurTrack : &g_matTintTrack;
    int span = tr->right - tr->left;
    int rel;
    if (span <= 0) return;
    if (px < tr->left) px = tr->left;
    if (px > tr->right) px = tr->right;
    rel = px - tr->left;
    if (which == 0) g_matBlur = rel * 100 / span;
    else g_matTint = 30 + rel * 50 / span;
    mat_commit();
}

static int mat_mouse_down(HWND hwnd, POINT pt)
{
    if (!g_matOpen) return 0;
    if (!PtInRect(&g_matRect, pt)) {
        mat_close();
        return 0;   /* 关闭后把这次点击还给下层控件 */
    }
    if (mat_hit(pt, &g_matClose)) { mat_close(); return 1; }
    if (mat_hit(pt, &g_matReset)) {
        g_matBlur = 58;
        g_matTint = 58;
        g_matSheen = 1;
        g_matDisp = 1;
        sheen_start();
        mat_commit();
        return 1;
    }
    if (mat_hit(pt, &g_matSheenSw)) {
        g_matSheen = !g_matSheen;
        if (g_matSheen) sheen_start();
        else sheen_stop();
        mat_commit();
        return 1;
    }
    if (mat_hit(pt, &g_matDispSw)) {
        g_matDisp = !g_matDisp;
        mat_commit();
        return 1;
    }
    if (mat_hit(pt, &g_matBlurTrack)) {
        g_matDrag = 0;
        SetCapture(hwnd);
        mat_set_from_x(0, pt.x);
        return 1;
    }
    if (mat_hit(pt, &g_matTintTrack)) {
        g_matDrag = 1;
        SetCapture(hwnd);
        mat_set_from_x(1, pt.x);
        return 1;
    }
    return 1;
}

static void mat_mouse_move(POINT pt)
{
    if (g_matDrag >= 0) mat_set_from_x(g_matDrag, pt.x);
}

static int mat_mouse_up(HWND hwnd)
{
    if (g_matDrag < 0) return 0;
    g_matDrag = -1;
    ReleaseCapture();
    (void)hwnd;
    return 1;
}

#endif
