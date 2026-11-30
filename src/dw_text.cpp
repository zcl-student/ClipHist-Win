#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwrite.h>
#include <math.h>
#include <string>
#include <vector>
#include "dw_text.h"

/* ============================================================
   DirectWrite 文字渲染（Edge 同款引擎）
   ------------------------------------------------------------
   DirectWrite 负责整形/换行/对齐/省略号；字形先画到 GDI 兼容的
   IDWriteBitmapRenderTarget（32bpp DIB），再把覆盖率转成预乘 alpha，
   最后 AlphaBlend 到目标 DC。
   这样 GDI/GDI+ 的绘制顺序完全不变，同时保留 DirectWrite 的度量与字形。
   ============================================================ */

static IDWriteFactory         *g_factory = NULL;
static IDWriteGdiInterop      *g_gdi = NULL;
static IDWriteRenderingParams *g_params = NULL;

/* MinGW 的 libdwrite 不导出这两个接口 IID，手写一份 */
static const IID kIID_TextRenderer =
    {0xef8a8135, 0x5cc6, 0x45fe, {0x88, 0x25, 0xc5, 0xa0, 0x72, 0x4e, 0xb8, 0x19}};
static const IID kIID_PixelSnapping =
    {0xeaf3a2da, 0x706f, 0x4d24, {0xb3, 0xe3, 0xc3, 0xd0, 0x36, 0x1d, 0x5b, 0x0a}};

struct DwTarget {
    HDC hdc;
    int w, h;
    IDWriteBitmapRenderTarget *rt;
    BYTE *bits;       /* 32bpp DIB 像素，BGRA */
    int stride;
    int topDown;
};

struct DwFormat {
    std::wstring face;
    int lfH, weight, italic;
    int align, valign, wrap, ellipsis;
    IDWriteTextFormat *fmt;
};

/* 字符串哈希：缓存查找先比哈希再比内容，避免几百次全长 wstring 比较 */
static unsigned dw_hash(const std::wstring &s, unsigned seed)
{
    unsigned h = seed * 2654435761u + 2166136261u;
    size_t i;
    for (i = 0; i < s.size(); i++)
        h = (h ^ (unsigned)s[i]) * 16777619u;
    return h;
}

struct DwLayout {
    std::wstring text;
    unsigned h;
    int fmt;
    int maxW, maxH;
    unsigned tick;
    IDWriteTextLayout *layout;
};

static std::vector<DwTarget> g_targets;
static std::vector<DwFormat> g_formats;
static std::vector<DwLayout> g_layouts;
static unsigned g_tick = 1;

/* ---------- 字形补丁缓存 ----------
 * 拖动面板时，整块 UI 每帧都要重画同样的几十条文字，而每条文字都要
 * 「整形 → 光栅化 → 逐像素把白色覆盖率换算成预乘颜色」，一条 ~60µs，
 * 一屏 50 条就是 1.7ms —— 拖动帧里最大的一块非玻璃开销。
 *
 * 补丁是「预乘 alpha 的纯文字像素」，与底色完全无关，所以只要文本、格式、
 * 颜色、绘制目标位置都一样，像素就一样：直接贴回渲染目标，再走原来那遍
 * AlphaBlend 即可，画出来的结果与重新光栅化逐像素相同。
 */
struct DwPatch {
    std::wstring text;
    unsigned h;                  /* 文本哈希：先比哈希再比内容 */
    int fmt, wDIP, hDIP, px, py, pw, ph;
    COLORREF color;
    unsigned tick;
    std::vector<BYTE> bits;      /* 预乘 BGRA，pw*ph，自上而下 */
};
static std::vector<DwPatch> g_patches;
static size_t g_patchBytes = 0;

#define DW_PATCH_MAX      260
#define DW_PATCH_BYTES    (24u * 1024u * 1024u)

static DwPatch *patch_find(const std::wstring &text, int fmt, int wDIP, int hDIP,
                           COLORREF color, int px, int py, int pw, int ph)
{
    size_t i;
    unsigned h = dw_hash(text, (unsigned)(fmt * 31 + px * 7 + py));
    for (i = 0; i < g_patches.size(); i++) {
        DwPatch &p = g_patches[i];
        if (p.h != h) continue;
        if (p.fmt == fmt && p.wDIP == wDIP && p.hDIP == hDIP && p.px == px &&
            p.py == py && p.pw == pw && p.ph == ph && p.color == color &&
            p.text == text) {
            p.tick = ++g_tick;
            return &p;
        }
    }
    return NULL;
}

static void patch_evict(void)
{
    while (!g_patches.empty() &&
           (g_patches.size() >= DW_PATCH_MAX || g_patchBytes > DW_PATCH_BYTES)) {
        size_t oldest = 0, i;
        for (i = 1; i < g_patches.size(); i++)
            if (g_patches[i].tick < g_patches[oldest].tick) oldest = i;
        g_patchBytes -= g_patches[oldest].bits.size();
        g_patches.erase(g_patches.begin() + (long)oldest);
    }
}

static void patch_store(const std::wstring &text, int fmt, int wDIP, int hDIP,
                        COLORREF color, int px, int py, int pw, int ph,
                        const DwTarget *t, int surfH)
{
    DwPatch p;
    int y;
    p.fmt = fmt; p.wDIP = wDIP; p.hDIP = hDIP;
    p.px = px; p.py = py; p.pw = pw; p.ph = ph;
    p.color = color;
    p.tick = ++g_tick;
    p.text = text;
    p.h = dw_hash(text, (unsigned)(fmt * 31 + px * 7 + py));
    p.bits.resize((size_t)pw * ph * 4);
    for (y = 0; y < ph; y++) {
        const BYTE *row = t->topDown
            ? t->bits + (size_t)(py + y) * t->stride
            : t->bits + (size_t)(surfH - 1 - (py + y)) * t->stride;
        memcpy(&p.bits[(size_t)y * pw * 4], row + (size_t)px * 4, (size_t)pw * 4);
    }
    g_patchBytes += p.bits.size();
    g_patches.push_back(p);
    patch_evict();
}

/* ---------- 目标表面缓存（面板后台位图 / toast 位图） ---------- */
static DwTarget *target_get(HDC hdc, int w, int h)
{
    size_t i;
    IDWriteBitmapRenderTarget *rt = NULL;
    HDC mem;
    HBITMAP bmp;
    DIBSECTION ds;

    if (!g_gdi || w <= 0 || h <= 0) return NULL;
    for (i = 0; i < g_targets.size(); i++) {
        DwTarget &t = g_targets[i];
        if (t.hdc == hdc && t.w == w && t.h == h) return &t;
    }
    for (i = 0; i < g_targets.size(); ) {
        if (g_targets[i].hdc == hdc || g_targets.size() > 3) {
            if (g_targets[i].rt) g_targets[i].rt->Release();
            g_targets.erase(g_targets.begin() + i);
        } else {
            i++;
        }
    }
    if (FAILED(g_gdi->CreateBitmapRenderTarget(hdc, (UINT32)w, (UINT32)h, &rt)))
        return NULL;
    rt->SetPixelsPerDip(1.0f);          /* 直接按像素度量 */

    mem = rt->GetMemoryDC();
    bmp = (HBITMAP)GetCurrentObject(mem, OBJ_BITMAP);
    memset(&ds, 0, sizeof(ds));
    if (!bmp || GetObjectW(bmp, sizeof(ds), &ds) != sizeof(ds) ||
        !ds.dsBm.bmBits || ds.dsBmih.biBitCount != 32) {
        rt->Release();
        return NULL;
    }

    DwTarget t;
    t.hdc = hdc; t.w = w; t.h = h; t.rt = rt;
    t.bits = (BYTE *)ds.dsBm.bmBits;
    t.stride = ds.dsBm.bmWidthBytes;
    t.topDown = 1;   /* DirectWrite 目标位图实际是 top-down（biHeight 仍报正值） */
    g_targets.push_back(t);
    return &g_targets.back();
}

/* ---------- 文本格式缓存 ---------- */
static DwFormat *format_get(const LOGFONTW *lf, UINT flags)
{
    int align = 0, valign = 0, wrap = 0, ellipsis = 0;
    size_t i;
    IDWriteTextFormat *fmt = NULL;
    IDWriteInlineObject *sign = NULL;
    std::wstring face = lf->lfFaceName;

    if (flags & DT_CENTER) align = 1;
    else if (flags & DT_RIGHT) align = 2;
    if (flags & DT_VCENTER) valign = 1;
    else if (flags & DT_BOTTOM) valign = 2;
    wrap = (!(flags & DT_SINGLELINE) && (flags & DT_WORDBREAK)) ? 1 : 0;
    ellipsis = (flags & DT_END_ELLIPSIS) ? 1 : 0;

    for (i = 0; i < g_formats.size(); i++) {
        DwFormat &f = g_formats[i];
        if (f.face == face && f.lfH == lf->lfHeight && f.weight == lf->lfWeight &&
            f.italic == (lf->lfItalic != 0) && f.align == align && f.valign == valign &&
            f.wrap == wrap && f.ellipsis == ellipsis)
            return &f;
    }

    {
        float size = (float)(-lf->lfHeight);
        if (size < 1.0f) size = 1.0f;
        if (FAILED(g_factory->CreateTextFormat(
                face.c_str(), NULL, (DWRITE_FONT_WEIGHT)lf->lfWeight,
                lf->lfItalic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, size, L"zh-cn", &fmt)))
            return NULL;
        /* 多行正文对齐设计稿的 line-height:1.65（单行不受影响） */
        if (wrap) {
            float lh = size * 1.65f;
            float bl = size * 1.125f;
            fmt->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lh, bl);
        }
    }
    fmt->SetTextAlignment(align == 1 ? DWRITE_TEXT_ALIGNMENT_CENTER :
                          align == 2 ? DWRITE_TEXT_ALIGNMENT_TRAILING :
                                       DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(valign == 1 ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER :
                               valign == 2 ? DWRITE_PARAGRAPH_ALIGNMENT_FAR :
                                             DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP
                              : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (ellipsis) {
        DWRITE_TRIMMING tr;
        tr.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
        tr.delimiter = 0;
        tr.delimiterCount = 0;
        if (SUCCEEDED(g_factory->CreateEllipsisTrimmingSign(fmt, &sign))) {
            fmt->SetTrimming(&tr, sign);
            sign->Release();
        }
    }

    DwFormat f;
    f.face = face;
    f.lfH = lf->lfHeight; f.weight = lf->lfWeight; f.italic = lf->lfItalic ? 1 : 0;
    f.align = align; f.valign = valign; f.wrap = wrap; f.ellipsis = ellipsis;
    f.fmt = fmt;
    /* 格式数量很少（字体/字号/对齐组合），不做淘汰，保证 layout 索引稳定 */
    g_formats.push_back(f);
    return &g_formats.back();
}

/* ---------- 布局缓存 ---------- */
static IDWriteTextLayout *layout_get(const std::wstring &text, int fmtIdx,
                                     int maxW, int maxH)
{
    size_t i;
    IDWriteTextLayout *layout = NULL;
    unsigned h = dw_hash(text, (unsigned)fmtIdx);

    for (i = 0; i < g_layouts.size(); i++) {
        DwLayout &l = g_layouts[i];
        if (l.h == h && l.fmt == fmtIdx && l.maxW == maxW && l.maxH == maxH &&
            l.text == text) {
            l.tick = ++g_tick;
            return l.layout;
        }
    }
    if (FAILED(g_factory->CreateTextLayout(text.c_str(), (UINT32)text.size(),
                                           g_formats[fmtIdx].fmt,
                                           (float)maxW, (float)maxH, &layout)))
        return NULL;

    DwLayout l;
    l.text = text; l.h = h; l.fmt = fmtIdx; l.maxW = maxW; l.maxH = maxH;
    l.tick = ++g_tick; l.layout = layout;
    if (g_layouts.size() >= 240) {
        size_t oldest = 0;
        for (i = 1; i < g_layouts.size(); i++)
            if (g_layouts[i].tick < g_layouts[oldest].tick) oldest = i;
        g_layouts[oldest].layout->Release();
        g_layouts.erase(g_layouts.begin() + oldest);
    }
    g_layouts.push_back(l);
    return layout;
}

/* ---------- 最小 IDWriteTextRenderer：只负责 DrawGlyphRun ---------- */
class DwRenderer : public IDWriteTextRenderer {
public:
    explicit DwRenderer(IDWriteBitmapRenderTarget *rt) : m_ref(1), m_rt(rt) {}

    IFACEMETHOD(QueryInterface)(REFIID riid, void **obj) override {
        if (!obj) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) ||
            IsEqualIID(riid, kIID_TextRenderer) ||
            IsEqualIID(riid, kIID_PixelSnapping)) {
            *obj = this;
            AddRef();
            return S_OK;
        }
        *obj = NULL;
        return E_NOINTERFACE;
    }
    IFACEMETHOD_(ULONG, AddRef)() override { return InterlockedIncrement(&m_ref); }
    IFACEMETHOD_(ULONG, Release)() override { return InterlockedDecrement(&m_ref); }

    IFACEMETHOD(IsPixelSnappingDisabled)(void *, BOOL *disabled) override {
        if (!disabled) return E_POINTER;
        *disabled = TRUE;          /* 自然度量，不做像素吸附 */
        return S_OK;
    }
    IFACEMETHOD(GetCurrentTransform)(void *, DWRITE_MATRIX *m) override {
        if (!m) return E_POINTER;
        m->m11 = 1; m->m12 = 0; m->m21 = 0; m->m22 = 1; m->dx = 0; m->dy = 0;
        return S_OK;
    }
    IFACEMETHOD(GetPixelsPerDip)(void *, FLOAT *ppd) override {
        if (!ppd) return E_POINTER;
        *ppd = 1.0f;
        return S_OK;
    }

    IFACEMETHOD(DrawGlyphRun)(
        void *, FLOAT baselineOriginX, FLOAT baselineOriginY,
        DWRITE_MEASURING_MODE measuringMode,
        const DWRITE_GLYPH_RUN *glyphRun,
        const DWRITE_GLYPH_RUN_DESCRIPTION *,
        IUnknown *) override {
        /* 统一用白色画覆盖率，颜色在合成时再乘回去 */
        return m_rt->DrawGlyphRun(baselineOriginX, baselineOriginY, measuringMode,
                                  glyphRun, g_params, RGB(255, 255, 255), NULL);
    }
    IFACEMETHOD(DrawUnderline)(void *, FLOAT, FLOAT,
                               const DWRITE_UNDERLINE *, IUnknown *) override {
        return E_NOTIMPL;
    }
    IFACEMETHOD(DrawStrikethrough)(void *, FLOAT, FLOAT,
                                   const DWRITE_STRIKETHROUGH *, IUnknown *) override {
        return E_NOTIMPL;
    }
    IFACEMETHOD(DrawInlineObject)(void *, FLOAT, FLOAT, IDWriteInlineObject *,
                                  BOOL, BOOL, IUnknown *) override {
        return E_NOTIMPL;
    }

private:
    LONG m_ref;
    IDWriteBitmapRenderTarget *m_rt;
};

static int flags_supported(UINT flags)
{
    return (flags & (DT_PATH_ELLIPSIS | DT_MODIFYSTRING | DT_RTLREADING)) == 0;
}

/* ---------- 公共 API ---------- */
extern "C" int dw_init(void)
{
    if (g_factory) return 1;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                                   __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown **>(&g_factory))))
        return 0;
    if (FAILED(g_factory->GetGdiInterop(&g_gdi))) {
        g_factory->Release(); g_factory = NULL;
        return 0;
    }
    /* cleartype_level = 0：灰度 AA，覆盖率可以干净地转成 alpha */
    if (FAILED(g_factory->CreateCustomRenderingParams(
            1.0f, 1.0f, 0.0f, DWRITE_PIXEL_GEOMETRY_RGB,
            DWRITE_RENDERING_MODE_NATURAL, &g_params)))
        g_factory->CreateRenderingParams(&g_params);
    return g_params != NULL;
}

extern "C" void dw_shutdown(void)
{
    size_t i;
    for (i = 0; i < g_layouts.size(); i++) if (g_layouts[i].layout) g_layouts[i].layout->Release();
    for (i = 0; i < g_formats.size(); i++) if (g_formats[i].fmt) g_formats[i].fmt->Release();
    for (i = 0; i < g_targets.size(); i++) if (g_targets[i].rt) g_targets[i].rt->Release();
    g_layouts.clear(); g_formats.clear(); g_targets.clear();
    g_patches.clear(); g_patchBytes = 0;
    if (g_params) { g_params->Release(); g_params = NULL; }
    if (g_gdi) { g_gdi->Release(); g_gdi = NULL; }
    if (g_factory) { g_factory->Release(); g_factory = NULL; }
}

extern "C" int dw_measure(HDC hdc, const wchar_t *text, int len, HFONT font,
                          float scale, int maxW, int maxH, UINT flags,
                          int *outW, int *outH)
{
    LOGFONTW lf;
    DwFormat *f;
    IDWriteTextLayout *layout;
    DWRITE_TEXT_METRICS m;
    std::wstring s;

    (void)hdc; (void)scale;
    if (!g_factory || !text || !font || !outW || !outH) return 0;
    if (!flags_supported(flags)) return 0;
    if (!GetObjectW(font, sizeof(lf), &lf)) return 0;

    if (len < 0) len = (int)wcslen(text);
    if (len > 8192) len = 8192;   /* 预览超长文本只量/画前 8K 字，避免布局爆炸 */
    if (len == 0) { *outW = 0; *outH = 0; return 1; }
    s.assign(text, (size_t)len);

    f = format_get(&lf, flags);
    if (!f) return 0;
    if (maxW <= 0) maxW = 100000;
    if (maxH <= 0) maxH = 100000;
    layout = layout_get(s, (int)(f - &g_formats[0]), maxW, maxH);
    if (!layout) return 0;
    if (FAILED(layout->GetMetrics(&m))) return 0;

    *outW = (int)ceilf(m.widthIncludingTrailingWhitespace);
    *outH = (int)ceilf(m.height);
    return 1;
}

extern "C" int dw_draw(HDC hdc, const wchar_t *text, int len, const RECT *rc,
                       UINT flags, COLORREF color, HFONT font, float scale,
                       int surfW, int surfH)
{
    LOGFONTW lf;
    DwFormat *f;
    DwTarget *t;
    IDWriteTextLayout *layout;
    DwRenderer renderer(NULL);
    std::wstring s;
    int wDIP, hDIP, px, py, pw, ph, x, y;
    HDC mem;
    BLENDFUNCTION bf;
    BYTE cr, cg, cb;

    (void)scale;
    if (!g_factory || !text || !font || !rc) return 0;
    if (!flags_supported(flags)) return 0;
    if (!GetObjectW(font, sizeof(lf), &lf)) return 0;

    if (len < 0) len = (int)wcslen(text);
    if (len > 8192) len = 8192;   /* 同上：极端粘贴内容不让 DirectWrite 布局整段 */
    if (len == 0) return 1;
    s.assign(text, (size_t)len);

    f = format_get(&lf, flags);
    if (!f) return 0;

    wDIP = rc->right - rc->left;
    hDIP = rc->bottom - rc->top;
    if (wDIP <= 0) wDIP = 1;
    if (hDIP <= 0) hDIP = 1;

    if (flags & DT_CALCRECT) {
        int mw = (flags & DT_SINGLELINE) ? 100000 : wDIP;
        DWRITE_TEXT_METRICS m;
        RECT calc;
        layout = layout_get(s, (int)(f - &g_formats[0]), mw, 100000);
        if (!layout) return 0;
        if (FAILED(layout->GetMetrics(&m))) return 0;
        calc = *rc;
        if (flags & DT_SINGLELINE) {
            calc.right = calc.left + (int)ceilf(m.widthIncludingTrailingWhitespace);
            calc.bottom = calc.top + (int)ceilf(m.height);
        } else {
            calc.bottom = calc.top + (int)ceilf(m.height);
        }
        *(RECT *)rc = calc;
        return 1;
    }

    layout = layout_get(s, (int)(f - &g_formats[0]), wDIP, hDIP);
    if (!layout) return 0;

    t = target_get(hdc, surfW, surfH);
    if (!t) return 0;
    mem = t->rt->GetMemoryDC();
    if (!mem) return 0;

    px = rc->left - 2; py = rc->top - 2;
    pw = (rc->right - rc->left) + 4;
    ph = (rc->bottom - rc->top) + 4;
    if (px < 0) { pw += px; px = 0; }
    if (py < 0) { ph += py; py = 0; }
    if (px + pw > surfW) pw = surfW - px;
    if (py + ph > surfH) ph = surfH - py;
    if (pw <= 0 || ph <= 0) return 1;

    /* 命中缓存：同一段文字、同一格式/颜色/位置，像素一模一样，直接贴回去 */
    {
        DwPatch *hit = patch_find(s, (int)(f - &g_formats[0]), wDIP, hDIP,
                                  color, px, py, pw, ph);
        if (hit) {
            for (y = 0; y < ph; y++) {
                BYTE *row = t->topDown
                    ? t->bits + (size_t)(py + y) * t->stride
                    : t->bits + (size_t)(surfH - 1 - (py + y)) * t->stride;
                memcpy(row + (size_t)px * 4, &hit->bits[(size_t)y * pw * 4],
                       (size_t)pw * 4);
            }
        } else {
            PatBlt(mem, px, py, pw, ph, BLACKNESS);
            renderer = DwRenderer(t->rt);
            if (FAILED(layout->Draw(NULL, &renderer, (float)rc->left, (float)rc->top)))
                return 0;

            /* 白色覆盖率 -> 预乘颜色的 alpha */
            cr = GetRValue(color); cg = GetGValue(color); cb = GetBValue(color);
            for (y = py; y < py + ph; y++) {
                BYTE *row;
                if (t->topDown) row = t->bits + (size_t)y * t->stride;
                else            row = t->bits + (size_t)(surfH - 1 - y) * t->stride;
                for (x = px; x < px + pw; x++) {
                    BYTE *p = row + (size_t)x * 4;
                    unsigned cov = p[0] > p[1] ? p[0] : p[1];
                    if (p[2] > cov) cov = p[2];
                    if (cov) {
                        p[0] = (BYTE)(cb * cov / 255);
                        p[1] = (BYTE)(cg * cov / 255);
                        p[2] = (BYTE)(cr * cov / 255);
                        p[3] = (BYTE)cov;
                    } else {
                        p[3] = 0;
                    }
                }
            }
            patch_store(s, (int)(f - &g_formats[0]), wDIP, hDIP, color,
                        px, py, pw, ph, t, surfH);
        }
    }

    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    if (!AlphaBlend(hdc, px, py, pw, ph, mem, px, py, pw, ph, bf))
        return 0;
    return 1;
}
