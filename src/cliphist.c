/* ClipHist - Windows 剪贴板历史管理器
 * 纯 C + 原生 Win32 API，单文件常驻托盘，点击弹出历史面板。
 * 特性：文本/图片历史、磁盘持久化、搜索、收藏置顶、深色/浅色双主题、开机自启。
 *
 * 2026-10-11 第五轮：日期分组细化 + 图片可看大图
 *   - 日期分组不再只有「今天/昨天/更早」：改成按真实日期一天一组，
 *     「更早」直接标成「10月9日 周四」（今年的省年份，跨年补「2025年」）。
 *     列表同时改为严格按时间倒序显示 —— 原来数组是「最近点用过的排最前」、
 *     时间戳却是「复制进剪贴板的时刻」，两者不一致会让同一个日期反复冒出来。
 *   - 图片条目新增「查看大图」：把内存里的 DIB 落成临时 .bmp，
 *     交给系统默认看图程序（本机是 Windows 照片）打开。
 *     入口有三个：右栏操作行按钮 / 条目右键菜单 / 双击右栏大图。
 *
 * 2026-10-11 第四轮：改成双栏「列表 + 预览」布局
 *   - 面板 452x620 -> 740x580；左侧 400 宽列表 + 右侧预览栏。
 *   - 右栏按类型渲染预览：文本给全文卡片（超长自动截断加省略号）、
 *     图片给等比大图、链接/路径用等宽字体；统一配 2x2 元信息网格。
 *   - 左栏新增筛选胶囊（全部/文本/图片）与日期分组（今天/昨天/更早），
 *     行高 68/78 -> 统一 50，一屏能多看两条。
 *   - 纯文本再细分成 文本/链接/路径/数字 四种，各有专属徽标配色。
 *   - **移除收藏功能**（数据结构、置顶排序、星标、右键菜单项、持久化字段全清）。
 *   - **移除全部键盘快捷操作**（Esc 关闭 / Enter 复制 / ↑↓ 选择），
 *     改为纯鼠标：单击选中并预览、双击复制、右栏按钮复制或删除。
 *     搜索框仍可正常打字。
 *
 * 2026-10-09 第三轮：界面重构 + 找 bug + 优化
 *   - 全新视觉：标题栏（图标/标题/计数胶囊/更多按钮，可拖动）、胶囊搜索框
 *     （放大镜 + 清除按钮）、卡片式列表项（类型徽标 / 两行预览 / 圆角缩略图 /
 *     时间 / 收藏星 / 悬停删除）、底栏（统计 + 清空胶囊按钮）、空状态插画、
 *     系统投影（CS_DROPSHADOW）。
 *   - 修 bug：缩略图按 biSize 取像素偏移（V4/V5 头不再画花）、高 DPI 响应
 *     WM_DPICHANGED、去重上移时刷新时间戳、trim_ws 由 O(n^2) 改 O(n)、
 *     load_history 补总量配额、窗口类画刷与字体句柄泄漏、确认框弹出时面板被误隐藏。
 *   - 优化：后台缓冲位图缓存（原来每次重绘都新建整窗位图）、画笔/画刷按颜色缓存、
 *     合并多余的 InvalidateRect、两行预览用 GetTextExtentExPointW 一次算断点。
 */
#define UNICODE
#define _UNICODE
#define WINVER 0x0600
#define _WIN32_WINNT 0x0600
/* >=0x600 才会暴露 NOTIFYICONDATAW.guidItem（托盘图标的持久 GUID） */
#define _WIN32_IE 0x0600

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
/* GDI+：只用来做抗锯齿的路径填充 / 描边 / 任意角度渐变。
   gdiplus.dll 是系统组件，不增加分发依赖。 */
#include <gdiplus.h>
#include "dw_text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <stdarg.h>
#include <math.h>
#include <io.h>
/* 「来源应用」追踪：剪贴板更新时记下前台窗口的进程名 */
#include "cliphist_source.h"

#ifndef WM_CLIPBOARDUPDATE
#define WM_CLIPBOARDUPDATE 0x031D
#endif
#ifndef NIN_SELECT
#define NIN_SELECT 0x0400
#endif
#ifndef NIN_KEYSELECT
#define NIN_KEYSELECT 0x0401
#endif
#ifndef NIF_SHOWTIP
#define NIF_SHOWTIP 0x00000080
#endif
#ifndef NIF_GUID
#define NIF_GUID 0x00000020
#endif
/* WINVER 0x600 的头文件里没有它（0x603 才引入），自己补一个 */
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

#define APP_NAME      L"剪贴板历史"
#define MAIN_CLASS    L"ClipHistMainWindow"
#define PANEL_CLASS   L"ClipHistPanelWindow"
#define MUTEX_NAME    L"ClipHist_SingleInstance_v1"

#define ITEM_TEXT    1
#define ITEM_IMAGE   2

#define MAX_TEXT_BYTES   (1024 * 1024)
#define MAX_IMAGE_BYTES  (24 * 1024 * 1024)
#define MAX_ITEMS        800
#define MAX_IMAGE_ITEMS  80
#define MAX_TOTAL_BYTES  (64 * 1024 * 1024)

#define TRAY_MSG        (WM_APP + 1)
#define IDT_SAVE        1
#define IDT_TRAY_WATCH  2   /* 定时检查托盘图标是否还在，掉了就自动补 */
#define IDT_CARET       3   /* 搜索框自绘插入符的闪烁定时器 */
#define IDT_PASTE       6   /* 「粘贴到光标处」：把按键注入延后一拍，不阻塞 UI */
/* 7 号留给玻璃拖动 —— 2026-11-30 起拖动不再走定时器（SetTimer 的 15.6ms 粒度
   让 20ms 实际变成 31ms，玻璃永远慢半拍），改成鼠标消息驱动 + 按帧耗时节流，
   见 cliphist_glass.h。IDT_GLASS 因此删除，7 号空着不复用，避免和旧日志混淆。 */
#define IDT_SHEEN       8   /* 空闲时缓慢流动的玻璃高光 */

/* ---- 版式常量（均为 96 DPI 基准值，实际尺寸一律过 S() 缩放） ----
   2026-11-28 第六轮：按新 UI 设计稿重排版式
     - 标题栏 54 -> 60，搜索框 40 -> 48 并与标题栏严格相接（60..108）
     - 类型筛选条从「左栏顶部」提到「全宽工具条」（108..148），横跨左右两栏
     - 左右分栏 400 -> 344（设计稿的 G344 对齐轨），详情区 396
     - 列表行高 50 -> 56，类型徽标 34 -> 32，页脚 44 -> 48
   与 ui/ClipHist-UI-设计稿.html 的对齐轨一一对应：
     垂直 G16/G28/G72/G344/G360/G724，水平 60/108/148/532。 */
#define PANEL_W_BASE    740
#define PANEL_H_BASE    580
#define HEADER_H_BASE   60
#define SEARCH_H_BASE   48
#define FILTER_H_BASE   40    /* 全宽类型筛选条（108..148） */
#define BOTTOM_H_BASE   48
#define LEFT_W_BASE     344   /* 左栏宽度，右栏 396 */
#define ROW_H_BASE      56    /* 列表行高（不含日期分组标题） */
#define GROUP_H_BASE    26    /* 日期分组标题「今天 / 昨天 / 10月9日 周四」的高度 */
#define BADGE_BASE      32    /* 行首类型徽标 / 图片缩略图边长 */
#define CORNER_BASE     16

/* 条目「种类」——纯文本里再按内容细分成几种，纯粹为了给徽标上色、让右栏换个说法。
   不改变数据本身，每次绘制时现算。 */
#define KIND_TEXT   0
#define KIND_LINK   1
#define KIND_PATH   2
#define KIND_NUM    3
#define KIND_IMAGE  4

/* ======================= 数据结构 ======================= */

/* 同一条剪贴板内容的「其它格式」。
   复制 Excel 单元格 / Word 段落 / 网页时，剪贴板里同时有 text + DIB + HTML + RTF，
   只留一种会让"粘贴"永远掉保真度（表格变纯文本、图片丢）。这里把其余格式原样
   存下来，粘回去时整包回放，行为与用户当初复制时一致。 */
typedef struct {
    UINT           fmt;
    int            len;
    unsigned char *data;
} ClipFmt;

typedef struct {
    long long      id;       /* 稳定身份：UI 状态只认 id，不再靠数组下标 */
    int            type;
    int            kind;     /* 入队时算好，绘制/筛选不再逐条扫字符串 */
    int            dateKey;  /* 本地日期 YYYYMMDD，入队时算好 */
    int            chars;    /* 文本字符数（不含结尾 0），图片为 0 */
    long long      ft;       /* FILETIME */
    int            len;
    unsigned char *data;
    unsigned       hash;     /* 内容哈希：去重先比它，避免每次 memcmp 整段数据 */
    ClipFmt       *extra;    /* 同一条的其它格式，可为 NULL */
    int            nExtra;
    HBITMAP        thumb;    /* 缩略图缓存 */
    int            tw, th;   /* 图片原始尺寸 */
} Item;

static Item  *g_items = NULL;
static int    g_count = 0;
static int    g_cap   = 0;
static long long g_nextId = 1;
static long long g_lastAddFt = 0;   /* 最近一次新增/复用条目用到的时间戳（给来源应用用） */
static int       g_lastAddChanged = 0;  /* 本次回调是否真的写入了条目 */

static HWND   g_main  = NULL;
static HWND   g_panel = NULL;
static HWND   g_edit  = NULL;
static HBRUSH g_brushEdit = NULL;
static HBRUSH g_brushPanelClass = NULL;   /* 面板窗口类背景刷（退出时释放，原来直接泄漏） */
static HICON  g_icon  = NULL;
static HFONT  g_fontBody = NULL, g_fontSub = NULL, g_fontEdit = NULL,
              g_fontTitle = NULL, g_fontMono = NULL, g_fontMonoSm = NULL;
static int    g_lineH = 20;               /* 正文字体行高（像素），create_fonts 里算一次 */

static wchar_t g_exePath[MAX_PATH];
static wchar_t g_dataDir[MAX_PATH];
static wchar_t g_dataFile[MAX_PATH];
static wchar_t g_dataTmp[MAX_PATH];
static wchar_t g_dataBak[MAX_PATH];

static int   g_dark = 0;
static double g_scale = 1.0;

static int   g_view[2048];
static int   g_viewCount = 0;
static int   g_viewDay[2048];   /* 与 g_view 平行：该条的日期分组键（YYYYMMDD，同一天同组） */
static int   g_rowY[2048];      /* 与 g_view 平行：该行在内容坐标里的顶部（build_view 算好） */
static int   g_contentH = 0;    /* 内容总高（含分组标题），build_view 算好，不再每帧遍历 */
static int   g_scroll = 0;
static int   g_hover = -1;
static int   g_sel = -1;        /* 右栏正在预览的条目（g_items 下标，-1 = 无） */
static long long g_selId = -1;  /* 选中项的稳定 id：下标失效时靠它找回 */
static long long g_trashId = -1;/* 撤销缓冲里那条的 id */
static int   g_filter = 0;      /* 左栏筛选：0 全部 / 1 文本 / 2 链接 / 3 路径 / 4 数字 / 5 图片 */
static int   g_filterCount[6] = {0};  /* 筛选条上的计数，build_view 算好 */
static long long g_totalBytes = 0;    /* 全部条目字节数，增删时维护 */
static long long g_kindBytes[5] = {0};/* 按种类分组的字节数（页脚存储条） */
static int   g_panelVisible = 0;
static DWORD g_ownSeq = 0;      /* 自己写剪贴板后的序列号：比布尔标记更可靠 */
static int   g_paused = 0;      /* 暂停记录（托盘/设置菜单开关，纯鼠标） */
static int   g_autostart = 0;
static int   g_pasteOnClick = 0;   /* 单击条目直接粘贴（默认关） */
static int   g_themeMode = 0;      /* 0 跟随系统 / 1 深色 / 2 浅色（设置里持久化） */
static int   g_pinned = 1;         /* 常驻窗口：固定开启，面板只能点标题栏叉号关闭 */
static DWORD g_dirtyTick = 0;      /* 最近一次数据变动的时间（落盘去抖用） */
static int   g_saveArmed = 0;      /* 保存定时器是否已挂上（连续复制时不再重置） */
static HWND  g_prevFocus = NULL;
static int   g_caretOn = 1;         /* 自绘插入符当前相位：1=亮 / 0=灭 */
static UINT  g_caretBlinkMs = 0;    /* 闪烁半周期（取系统设置）；0 = 系统关掉了闪烁 */
static int   g_caretTimerOn = 0;    /* 闪烁定时器是否在跑 */
static wchar_t g_search[1024] = {0};   /* BUG FIX: 原来只有 256，粘贴长串时被截断 */
static int   g_menuOpen = 0;
static int   g_modalOpen = 0;       /* 自己弹的确认框/信息框开着时，别把面板当"失活"藏掉 */
static UINT  g_msgTaskbarCreated = 0;
static HWND  g_nextViewer = NULL;   /* SetClipboardViewer 回退链 */

/* 条目命中：行高恒定，只需按 y 二分，不再缓存 64 个矩形（原来第 65 行起点不中） */
static RECT  g_btnClear = {0, 0, 0, 0};        /* 底栏「清空」按钮 */
static RECT  g_rectMore = {0, 0, 0, 0};        /* 标题栏「设置」按钮 */
static RECT  g_rectClose = {0, 0, 0, 0};       /* 标题栏「关闭」按钮 */
static RECT  g_rectSearchClear = {0, 0, 0, 0}; /* 搜索框「清除」按钮 */
static RECT  g_rectFilter[6] = {{0}};          /* 左栏六个筛选胶囊：全部/文本/链接/路径/数字/图片 */
static RECT  g_rectCopy = {0, 0, 0, 0};        /* 右栏「复制到剪贴板」 */
static RECT  g_rectPaste = {0, 0, 0, 0};       /* 右栏「粘贴到光标处」 */
static RECT  g_rectOpen = {0, 0, 0, 0};        /* 右栏「查看大图」（仅图片条目） */
static RECT  g_rectImgPrev = {0, 0, 0, 0};     /* 右栏图片预览区（双击它也看大图） */
static RECT  g_rectDel = {0, 0, 0, 0};         /* 右栏「删除这条」 */
static int   g_btnHover = 0;
static int   g_moreHover = 0;
static int   g_closeHover = 0;
static int   g_searchClearHover = 0;
static int   g_filterHover = -1;               /* 悬停中的筛选胶囊下标 */
static int   g_copyHover = 0;
static int   g_pasteHover = 0;
static int   g_openHover = 0;
static int   g_delHover = 0;
static int   g_actPress = 0;   /* .abtn:active 下移 1px：1复制 2大图 3删除 4dlg取消 5dlg清空 */

/* ---------------- DirectWrite 接管文字 ----------------
   GDI 的 DrawTextW 做大标题/正文时有明显的网格拟合和字重偏差。
   这里把 DrawTextW 与 GetTextExtentPoint32W 全部转到 DirectWrite：
   布局、换行、省略号、文字宽度测量都来自同一套引擎，画出来和 Edge 一致。
   初始化失败（极老系统）则自动退回 GDI。 */
typedef int  (WINAPI *PFN_DrawTextW)(HDC, LPCWSTR, int, LPRECT, UINT);
typedef BOOL (WINAPI *PFN_GetExtent)(HDC, LPCWSTR, int, LPSIZE);
static PFN_DrawTextW g_gdiDrawText = DrawTextW;
static PFN_GetExtent g_gdiGetExtent = GetTextExtentPoint32W;

static void text_surface(HDC hdc, int *w, int *h)
{
    HBITMAP bmp = (HBITMAP)GetCurrentObject(hdc, OBJ_BITMAP);
    BITMAP bm;
    *w = *h = 0;
    if (bmp && GetObjectW(bmp, sizeof(bm), &bm)) {
        *w = bm.bmWidth;
        *h = bm.bmHeight;
    }
    if (*w <= 0 || *h <= 0) {
        *w = GetDeviceCaps(hdc, HORZRES);
        *h = GetDeviceCaps(hdc, VERTRES);
    }
    if (*w <= 0) *w = 1024;
    if (*h <= 0) *h = 768;
}

static int dw_draw_text(HDC hdc, LPCWSTR str, int count, LPRECT rc, UINT flags)
{
    int sw, sh;
    HFONT font;
    if (!str || !rc) return 0;
    font = (HFONT)GetCurrentObject(hdc, OBJ_FONT);
    text_surface(hdc, &sw, &sh);
    if (dw_draw(hdc, str, count, rc, flags, GetTextColor(hdc),
                font, (float)g_scale, sw, sh))
        return 1;
    return g_gdiDrawText(hdc, str, count, rc, flags);
}

static BOOL dw_extent(HDC hdc, LPCWSTR str, int count, LPSIZE sz)
{
    HFONT font;
    int w, h;
    if (!str || !sz) return FALSE;
    font = (HFONT)GetCurrentObject(hdc, OBJ_FONT);
    if (dw_measure(hdc, str, count, font, (float)g_scale, 100000, 100000,
                   DT_SINGLELINE | DT_NOPREFIX, &w, &h)) {
        sz->cx = w;
        sz->cy = h;
        return TRUE;
    }
    return g_gdiGetExtent(hdc, str, count, sz);
}

#define DrawTextW            dw_draw_text
#define GetTextExtentPoint32W dw_extent

typedef struct {
    COLORREF bg, header, card, hover, text, sub, sub2, border, accent, accent2,
             accentSoft, search, scroll, danger, dangerSoft, sep,
             pane, pv, pvCard, pvBorder,      /* 左栏底 / 右栏底 / 预览卡片底与描边 */
             selA, selB,                      /* 选中行渐变（左 -> 右） */
             kText, kLink, kPath, kNum, kImg; /* 五种类型的徽标配色 */
    COLORREF ok;                       /* 语义成功色（toast 恢复图标），两主题同值 */
} Theme;
static Theme TH;

/* 托盘图标的持久 GUID。
   用 GUID 注册的好处：系统会在「通知区域图标」设置里为它留一个固定条目，
   用户把该项设为「显示」后，重启也不再被折叠。
   注意：NIF_GUID 时必须把 uID 设为 0，否则 Shell 只认 uID、忽略 GUID。 */
static const GUID g_trayGuid = {
    0x6f8b2a91, 0x4c17, 0x4e5d, {0x93, 0xa2, 0x7c, 0x51, 0x0d, 0xe4, 0xf8, 0x63}
};
static int g_useGuid = 0;   /* 首次 NIM_ADD 成功后置 1 */
static int g_trayOk   = 0;  /* 图标当前是否真的挂在通知区 */

typedef BOOL (WINAPI *PFN_AddClip)(HWND);
typedef BOOL (WINAPI *PFN_RemClip)(HWND);
static PFN_AddClip pAddListener = NULL;
static PFN_RemClip pRemListener = NULL;

/* ======================= 小工具 ======================= */

static void *xmalloc(size_t n) { void *p = malloc(n); if (!p) ExitProcess(1); return p; }
static void *xrealloc(void *p, size_t n) { void *q = realloc(p, n); if (!q) ExitProcess(1); return q; }

static int mini(int a, int b) { return a < b ? a : b; }
static int maxi(int a, int b) { return a > b ? a : b; }

static int S(int v) { return (int)(v * g_scale + 0.5); }

/* ---- 稳定 id：插入/删除会让下标全部错位，UI 状态一律存 id 再反查 ---- */
static int index_of_id(long long id)
{
    int i;
    if (id < 0) return -1;
    for (i = 0; i < g_count; i++) if (g_items[i].id == id) return i;
    return -1;
}

/* 每次增删之后调用：把"选中的是谁"从 id 重新翻译成当前下标 */
static void ids_sync(void)
{
    g_sel = index_of_id(g_selId);
    if (g_sel < 0) g_selId = -1;
}

/* 改选中项的唯一入口（顺带记住 id） */
static void set_sel(int idx)
{
    g_sel = (idx >= 0 && idx < g_count) ? idx : -1;
    g_selId = (g_sel >= 0) ? g_items[g_sel].id : -1;
}

/* 页脚与筛选条要的统计量：增删时算一次，绘制时直接读。
   原来 draw_footer 每帧遍历全部条目、draw_filterbar 每帧做一遍全文搜索。 */
static void stats_rebuild(void)
{
    int i, k, j;
    g_totalBytes = 0;
    for (k = 0; k < 5; k++) g_kindBytes[k] = 0;
    for (i = 0; i < g_count; i++) {
        long long n = g_items[i].len;
        int kind = g_items[i].kind;
        for (j = 0; j < g_items[i].nExtra; j++) n += g_items[i].extra[j].len;
        g_totalBytes += n;
        if (kind < 0 || kind > 4) kind = 0;
        g_kindBytes[kind] += n;
    }
}

/* 搜索框几何（全部走 S() 缩放） */
#define SEARCH_X()    S(16)
#define SEARCH_Y()    (S(HEADER_H_BASE))       /* 与标题栏严格相接：60 */
#define SEARCH_W()    (S(PANEL_W_BASE) - S(32))
#define SEARCH_H()    S(SEARCH_H_BASE)         /* 48 -> 60..108 */
#define SEARCH_TX()   (SEARCH_X() + S(38))   /* 搜索文字左边界（给放大镜留位） */

/* 主体区（左列表 + 右预览）几何 */
#define MAIN_TOP()    (SEARCH_Y() + SEARCH_H())              /* 108 */
#define MAIN_BOTTOM() (S(PANEL_H_BASE) - S(BOTTOM_H_BASE))   /* 532 */
#define LIST_TOP()    (MAIN_TOP() + S(FILTER_H_BASE))         /* 148 */
#define LEFT_W()      S(LEFT_W_BASE)
#define PANE_PAD()    S(14)                  /* 右栏左右内边距 */
#define ROW_H()       S(ROW_H_BASE)
#define GROUP_H()     S(GROUP_H_BASE)
#define BADGE()       S(BADGE_BASE)

/* 前向声明 */
static void build_view(void);
static void show_panel(void);
static void hide_panel(void);
static void clear_all_keep_pinned(int keepPinned);
static void save_history(void);
static void show_app_menu(int sx, int sy);
static void create_fonts(void);
static void gc_reset(void);
static void panel_anim_frame(void);   /* 定义在分层绘制段：悬停动画只画脏区域 */
static int  glass_blit_to(HDC mem, int w, int h);
static void glass_capture_screen(void);
static void glass_mark_dirty(void);
static void glass_drag_press(void);
static int  glass_drag_follow(void);
static void glass_drag_end(void);
static void glass_drag_abort(void);
static void glass_free_all(void);
static void lay_update(void);
static int  glass_is_busy(void);
static void mat_open(void);
static void mat_close(void);
static void mat_draw(HDC hdc, int w, int h);
static int  mat_mouse_down(HWND hwnd, POINT pt);
static void mat_mouse_move(POINT pt);
static int  mat_mouse_up(HWND hwnd);
static void sheen_start(void);
static void sheen_stop(void);
static void sheen_tick(void);
static void traylog(const char *fmt, ...);   /* 定义在托盘段，启动/崩溃日志用 */
/* STRATA 连续曲率引擎（定义见下方 #include "cliphist_strata.h"） */
static void sq_reset(void);
static void sq_fill(HDC hdc, int x, int y, int w, int h, int r, double s, COLORREF fill, COLORREF stroke);
static void sq_line(HDC hdc, int x, int y, int w, int h, int r, double s, COLORREF stroke);
static COLORREF sq_mix(COLORREF a, COLORREF b, double t);
static void gp_forget(void);   /* 定义在 cliphist_strata.h：释放缓存的 GpGraphics */

static int image_count(void)
{
    int i, n = 0;
    for (i = 0; i < g_count; i++) if (g_items[i].type == ITEM_IMAGE) n++;
    return n;
}

/* ---- 搜索用的字符折叠 --------------------------------------------------
   原实现每个字符都调一次 CRT 的 towlower()，而搜索是"每敲一个键就把所有条目
   重扫一遍"的：只要历史里存过几段几百 KB 的粘贴内容，按键就会明显卡。
   下面把最常见的字符（ASCII / CJK / 谚文）变成直接返回，只有真正存在
   大小写区分的非 ASCII 字符（拉丁扩展、希腊、西里尔…）才落回 towlower。 */
#define SEARCH_SCAN_MAX 8192    /* 单条最多扫描的字符数：预览本身也只渲染前 8K，搜更远没有意义 */

static wchar_t fold_case(wchar_t c)
{
    if (c < 0x80) return (c >= L'A' && c <= L'Z') ? (wchar_t)(c + 32) : c;
    if (c < 0x0100) return (wchar_t)towlower(c);    /* 拉丁扩展-A（含 0x80~0xFF） */
    if (c >= 0x2E80) return c;                      /* CJK/谚文/全角：无大小写映射 */
    if (c < 0x0250) return (wchar_t)towlower(c);
    return c;
}

/* 大小写不敏感子串查找 */
static const wchar_t *wcsistr(const wchar_t *hay, const wchar_t *needle)
{
    size_t i;
    int scan = SEARCH_SCAN_MAX;
    if (!*needle) return hay;
    for (; *hay && scan-- > 0; hay++) {
        for (i = 0; needle[i]; i++) {
            if (!hay[i]) break;                     /* 干草堆已到末尾，不必再比 */
            if (fold_case(hay[i]) != fold_case(needle[i])) break;
        }
        if (!needle[i]) return hay;
    }
    return NULL;
}

/* 去首尾空白。
   原实现每剥掉一个前导空白就 wcslen + memmove 一次整串，最坏 O(n^2)。
   改成先找到第一个非空白、整体前移一次（O(n)）。 */
static void trim_ws(wchar_t *s)
{
    size_t i = 0, n;
    while (s[i] == L' ' || s[i] == L'\t' || s[i] == L'\r' || s[i] == L'\n') i++;
    n = wcslen(s);
    if (i > 0) memmove(s, s + i, (n - i + 1) * sizeof(wchar_t));
    n = wcslen(s);
    while (n > 0 && (s[n - 1] == L' ' || s[n - 1] == L'\t' || s[n - 1] == L'\r' || s[n - 1] == L'\n'))
        s[--n] = 0;
}

/* ======================= 主题 ======================= */

static int detect_dark(void)
{
    HKEY k;
    DWORD v = 1, sz = sizeof(v);
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
        RegQueryValueExW(k, L"AppsUseLightTheme", NULL, NULL, (BYTE *)&v, &sz);
        RegCloseKey(k);
    }
    return (v == 0);
}

/* 缩略图把底色和尺寸烤进了位图：主题或 DPI 一变就必须整体丢弃重画 */
static void drop_thumbs(void)
{
    int i;
    for (i = 0; i < g_count; i++) {
        if (g_items[i].thumb) { DeleteObject(g_items[i].thumb); g_items[i].thumb = NULL; }
    }
}

/* BUG FIX 2026-11-28：图片缩略图把背景色烤进了位图（make_thumb 里按
   g_dark 填底），但缩略图缓存在 Item.thumb 里，切主题时没人丢弃它，
   于是深色切浅色后缩略图仍是一块旧底色。这里统一丢缓存重画。 */
static void apply_theme(void)
{
    /* 主题三态：0 跟随系统（读注册表 AppsUseLightTheme）/ 1 强制深色 / 2 强制浅色 */
    g_dark = (g_themeMode == 1) || (g_themeMode == 0 && detect_dark());
    if (g_brushEdit) { DeleteObject(g_brushEdit); g_brushEdit = NULL; }

    /* 三层明度阶梯：① 框架 bg ② 画布 pane/pv（压深）③ 卡片 card/pvCard（浮起）
       旧版浅色这三层是 255 / 251 / 248，L* 只差 1.3 / 0.7，所以「整个界面都是白色的」。
       现在浅色 L* = 92.6 / 84.9 / 96.4，深色 = 12.8 / 7.3 / 19.0。 */
    if (g_dark) {
        TH.bg         = RGB( 27,  33,  48);   /* #1B2130 */
        TH.header     = RGB( 27,  33,  48);   /* #1B2130 */
        TH.pane       = RGB( 17,  22,  33);   /* #111621 */
        TH.pv         = RGB( 17,  22,  33);   /* #111621 */
        TH.card       = RGB( 37,  46,  66);   /* #252E42 */
        TH.pvCard     = RGB( 37,  46,  66);   /* #252E42 */
        TH.search     = RGB( 37,  46,  66);   /* #252E42 */
        TH.hover      = RGB( 33,  42,  59);   /* #212A3B */
        TH.border     = RGB( 56,  67,  92);   /* #38435C */
        TH.pvBorder   = RGB( 58,  69,  96);   /* #3A4560 */
        TH.sep        = RGB( 43,  52,  71);   /* #2B3447 */
        TH.scroll     = RGB( 74,  86, 112);   /* #4A5670 */
        TH.text       = RGB(233, 237, 247);   /* #E9EDF7 */
        TH.sub        = RGB(154, 165, 190);   /* #9AA5BE */
        TH.sub2       = RGB(142, 153, 179);   /* #8E99B3 */
        TH.accent     = RGB(124, 147, 255);   /* #7C93FF */
        TH.accent2    = RGB(169, 139, 255);   /* #A98BFF */
        TH.accentSoft = RGB( 37,  48,  76);   /* #25304C */
        TH.selA       = RGB( 40,  52,  79);   /* #28344F */
        TH.selB       = RGB( 46,  42,  82);   /* #2E2A52 */
        TH.danger     = RGB(255, 128, 128);   /* #FF8080 */
        TH.dangerSoft = RGB( 46,  26,  28);   /* #2E1A1C */
        TH.kText      = RGB(122, 176, 255);   /* #7AB0FF */
        TH.kLink      = RGB( 79, 216, 200);   /* #4FD8C8 */
        TH.kPath      = RGB(183, 156, 255);   /* #B79CFF */
        TH.kNum       = RGB( 74, 222, 159);   /* #4ADE9F */
        TH.kImg       = RGB(251, 197,  90);   /* #FBC55A */
        TH.ok         = RGB( 74, 222, 159);   /* #4ADE9F */
    } else {
        TH.bg         = RGB(228, 234, 246);   /* #E4EAF6 */
        TH.header     = RGB(228, 234, 246);   /* #E4EAF6 */
        TH.pane       = RGB(201, 213, 233);   /* #C9D5E9 */
        TH.pv         = RGB(201, 213, 233);   /* #C9D5E9 */
        TH.card       = RGB(240, 245, 252);   /* #F0F5FC */
        TH.pvCard     = RGB(240, 245, 252);   /* #F0F5FC */
        TH.search     = RGB(240, 245, 252);   /* #F0F5FC */
        TH.hover      = RGB(228, 235, 247);   /* #E4EBF7 */
        TH.border     = RGB(191, 203, 228);   /* #BFCBE4 */
        TH.pvBorder   = RGB(180, 194, 222);   /* #B4C2DE */
        TH.sep        = RGB(178, 192, 219);   /* #B2C0DB */
        TH.scroll     = RGB(100, 116, 154);   /* #64749A */
        TH.text       = RGB( 20,  25,  34);   /* #141922 */
        TH.sub        = RGB( 57,  66,  90);   /* #39425A */
        TH.sub2       = RGB( 79,  89, 117);   /* #4F5975 */
        TH.accent     = RGB( 51,  80, 216);   /* #3350D8 */
        TH.accent2    = RGB(101,  62, 236);   /* #653EEC */
        TH.accentSoft = RGB(207, 220, 251);   /* #CFDCFB */
        TH.selA       = RGB(207, 220, 250);   /* #CFDCFA */
        TH.selB       = RGB(214, 214, 250);   /* #D6D6FA */
        TH.danger     = RGB(201,  42,  42);   /* #C92A2A */
        TH.dangerSoft = RGB(250, 235, 235);   /* #FAEBEB */
        TH.kText      = RGB( 26,  84, 198);   /* #1A54C6 */
        TH.kLink      = RGB(  5,  98,  84);   /* #056254 */
        TH.kPath      = RGB(101,  36, 206);   /* #6524CE */
        TH.kNum       = RGB(  3,  98,  74);   /* #03624A */
        TH.kImg       = RGB(130,  75,   4);   /* #824B04 */
        TH.ok         = RGB( 74, 222, 159);   /* #4ADE9F（设计稿两主题同值） */
    }
    gc_reset();   /* 换了主题必须清缓存，否则会复用旧颜色的画笔/画刷 */
    sq_reset();   /* 圆角顶点缓存也要清（R/s 或 DPI 变化时同理） */

    /* 缩略图里烤进了底色，换主题必须丢弃重画 */
    drop_thumbs();
}

/* 类型色淡底：徽标 / 类型胶囊统一用这个，保证文字 ≥4.5:1
   ksoft = mix(深色 ? pane : card, 类型色, 0.10) */
static COLORREF kind_soft(int kind)
{
    COLORREF kc[5];
    kc[0] = TH.kText; kc[1] = TH.kLink; kc[2] = TH.kPath;
    kc[3] = TH.kNum;  kc[4] = TH.kImg;
    if (kind < 0 || kind > 4) kind = 0;
    return sq_mix(g_dark ? TH.pane : TH.card, kc[kind], 0.10);
}

/* 按钮前景自适应：白字压浅色强调只有 2.81:1，必须按亮度选 */
static COLORREF best_on(COLORREF c)
{
    double y = 0.2126 * GetRValue(c) / 255.0
             + 0.7152 * GetGValue(c) / 255.0
             + 0.0722 * GetBValue(c) / 255.0;
    return y > 0.42 ? RGB(11, 16, 32) : RGB(255, 255, 255);
}

/* ======================= GDI 对象缓存 + 后台缓冲 =======================
   原来每画一个圆角矩形都要 CreateSolidBrush + CreatePen 再 DeleteObject，
   鼠标一动就是几十次 GDI 建/销；更糟的是 panel_draw 每次都 CreateCompatibleBitmap
   一张整窗大小的位图。这里把"按颜色复用画笔/画刷"和"复用后台位图"都做掉。 */

#define GCACHE_N 64
typedef struct { COLORREF c; HPEN p; HBRUSH b; int used; } GCEntry;
static GCEntry g_gc[GCACHE_N];
static int g_gcNext = 0;

static void gc_reset(void)
{
    int i;
    for (i = 0; i < GCACHE_N; i++) {
        if (g_gc[i].p) { DeleteObject(g_gc[i].p); g_gc[i].p = NULL; }
        if (g_gc[i].b) { DeleteObject(g_gc[i].b); g_gc[i].b = NULL; }
        g_gc[i].c = 0;
        g_gc[i].used = 0;
    }
    g_gcNext = 0;
}

static GCEntry *gc_get(COLORREF c)
{
    int i;
    for (i = 0; i < GCACHE_N; i++)
        if (g_gc[i].used && g_gc[i].c == c) return &g_gc[i];
    /* 轮转淘汰；所有调用点都保证此刻没有缓存对象被选进 DC（round_rect 用完即还原） */
    i = g_gcNext++ % GCACHE_N;
    if (g_gc[i].p) { DeleteObject(g_gc[i].p); g_gc[i].p = NULL; }
    if (g_gc[i].b) { DeleteObject(g_gc[i].b); g_gc[i].b = NULL; }
    g_gc[i].used = 1;
    g_gc[i].c = c;
    return &g_gc[i];
}
static HBRUSH gc_brush(COLORREF c) { GCEntry *e = gc_get(c); if (!e->b) e->b = CreateSolidBrush(c); return e->b; }
static HPEN   gc_pen(COLORREF c)   { GCEntry *e = gc_get(c); if (!e->p) e->p = CreatePen(PS_SOLID, 1, c); return e->p; }

static HDC     g_bufDC = NULL;
static HBITMAP g_bufBmp = NULL, g_bufOld = NULL;
static int     g_bufW = 0, g_bufH = 0;

static void buf_free(void)
{
    if (g_bufDC) {
        gp_forget();                 /* 缓存里的 GpGraphics 正指着这个 DC */
        if (g_bufOld) SelectObject(g_bufDC, g_bufOld);
        if (g_bufBmp) DeleteObject(g_bufBmp);
        DeleteDC(g_bufDC);
    }
    g_bufDC = NULL; g_bufBmp = NULL; g_bufOld = NULL;
    g_bufW = g_bufH = 0;
}

static HDC buf_get(HDC ref, int w, int h)
{
    if (g_bufDC && g_bufW == w && g_bufH == h) return g_bufDC;
    buf_free();
    g_bufDC = CreateCompatibleDC(ref);
    g_bufBmp = CreateCompatibleBitmap(ref, w, h);
    g_bufOld = (HBITMAP)SelectObject(g_bufDC, g_bufBmp);
    g_bufW = w; g_bufH = h;
    return g_bufDC;
}

/* ======================= 条目管理 ======================= */

static void item_free(Item *it)
{
    int i;
    if (it->data) free(it->data);
    if (it->extra) {
        for (i = 0; i < it->nExtra; i++) free(it->extra[i].data);
        free(it->extra);
    }
    if (it->thumb) DeleteObject(it->thumb);
    memset(it, 0, sizeof(*it));
}

static void items_remove_at(int idx)
{
    int i;
    if (idx < 0 || idx >= g_count) return;
    item_free(&g_items[idx]);
    /* 整体前移一位（早期版本这里写错成 g_items[idx + 1]，会串数据 + 双重释放） */
    for (i = idx; i < g_count - 1; i++) g_items[i] = g_items[i + 1];
    g_count--;
    memset(&g_items[g_count], 0, sizeof(Item));   /* 清掉尾部残留，不留悬空指针 */
    stats_rebuild();
    ids_sync();
}

/* 按配额淘汰（数组是"最近用过在前"，所以丢尾部 = LRU 淘汰）。
   总数走增量统计，不再每次重新遍历求和。 */
static void enforce_quota(void)
{
    int i;
    while (g_count > MAX_ITEMS) items_remove_at(g_count - 1);
    while (image_count() > MAX_IMAGE_ITEMS) {
        for (i = g_count - 1; i >= 0; i--)
            if (g_items[i].type == ITEM_IMAGE) { items_remove_at(i); break; }
        if (i < 0) break;
    }
    while (g_totalBytes > MAX_TOTAL_BYTES && g_count > 1)
        items_remove_at(g_count - 1);
}

static int item_kind_raw(const Item *it);
static int date_key(long long ft);

static unsigned hash_bytes(const void *p, int n)
{
    const unsigned char *s = (const unsigned char *)p;
    unsigned h = 2166136261u;
    int i;
    for (i = 0; i < n; i++) { h ^= s[i]; h *= 16777619u; }
    return h ? h : 1u;
}

/* 数组容量不够就扩（load_history / trash_undo 共用） */
static void items_reserve(int need)
{
    if (need <= g_cap) return;
    g_cap = need * 2;
    if (g_cap < 64) g_cap = 64;
    g_items = (Item *)xrealloc(g_items, (size_t)g_cap * sizeof(Item));
}

/* 新条目插到最前；返回 1=新增，2=已有内容提到最前，0=未变。
   extra/nExtra 是同一份剪贴板的其它格式（可为 NULL/0）。 */
static int add_item_full(int type, const void *data, int len, int tw, int th,
                         const ClipFmt *extra, int nExtra){
    int i;
    FILETIME ft;
    SYSTEMTIME st;
    long long now;
    unsigned hh;

    if (len <= 0) return 0;
    hh = hash_bytes(data, len);

    GetSystemTime(&st);
    SystemTimeToFileTime(&st, &ft);
    now = ((long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime;

    /* 与最新一条完全相同则跳过（去重，同时屏蔽自己写回剪贴板造成的回环） */
    if (g_count > 0 && g_items[0].type == type && g_items[0].len == len &&
        g_items[0].hash == hh && memcmp(g_items[0].data, data, len) == 0)
        return 0;

    /* 历史上已存在完全相同的内容 -> 提到最前而不是新增。
       顺带刷新时间戳：否则"昨天复制过、今天又复制一次"会一直显示昨天的时间，
       看起来像历史没更新。 */
    for (i = 0; i < g_count; i++) {
        if (g_items[i].type == type && g_items[i].len == len &&
            g_items[i].hash == hh && memcmp(g_items[i].data, data, len) == 0) {
            Item tmp = g_items[i];
            tmp.ft = now;
            tmp.dateKey = date_key(now);
            for (; i > 0; i--) g_items[i] = g_items[i - 1];
            g_items[0] = tmp;
            g_lastAddFt = now;
            g_lastAddChanged = 1;
            ids_sync();
            return 2;
        }
    }

    if (g_count >= MAX_ITEMS) items_remove_at(g_count - 1);
    enforce_quota();

    items_reserve(g_count + 1);
    for (i = g_count; i > 0; i--) g_items[i] = g_items[i - 1];
    g_count++;
    memset(&g_items[0], 0, sizeof(Item));
    g_items[0].id      = g_nextId++;
    g_items[0].type    = type;
    g_items[0].ft      = now;
    g_items[0].len     = len;
    g_items[0].data    = (unsigned char *)xmalloc(len);
    memcpy(g_items[0].data, data, len);
    g_items[0].hash    = hh;
    g_items[0].thumb   = NULL;
    g_items[0].tw = tw;
    g_items[0].th = th;
    g_items[0].chars = (type == ITEM_TEXT) ? (len / 2 - 1) : 0;
    if (g_items[0].chars < 0) g_items[0].chars = 0;
    g_items[0].dateKey = date_key(now);
    g_items[0].kind = item_kind_raw(&g_items[0]);

    if (extra && nExtra > 0) {
        g_items[0].extra = (ClipFmt *)xmalloc((size_t)nExtra * sizeof(ClipFmt));
        memset(g_items[0].extra, 0, (size_t)nExtra * sizeof(ClipFmt));
        for (i = 0; i < nExtra; i++) {
            if (!extra[i].data || extra[i].len <= 0) continue;
            g_items[0].extra[g_items[0].nExtra].fmt = extra[i].fmt;
            g_items[0].extra[g_items[0].nExtra].len = extra[i].len;
            g_items[0].extra[g_items[0].nExtra].data = (unsigned char *)xmalloc(extra[i].len);
            memcpy(g_items[0].extra[g_items[0].nExtra].data, extra[i].data, extra[i].len);
            g_items[0].nExtra++;
        }
    }

    g_lastAddFt = now;
    g_lastAddChanged = 1;
    stats_rebuild();
    /* 新条目本身也可能把总量顶过配额，插完再收敛一次（丢的是尾部旧条目） */
    enforce_quota();
    ids_sync();
    return 1;
}

/* 新条目插到最前。 */

/* ======================= 持久化 ======================= */

static void init_paths(void)
{
    wchar_t appdata[MAX_PATH];
    GetModuleFileNameW(NULL, g_exePath, MAX_PATH);
    if (SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, SHGFP_TYPE_CURRENT, appdata) != S_OK) {
        GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
    }
    _snwprintf(g_dataDir, MAX_PATH, L"%s\\ClipHist", appdata);
    _snwprintf(g_dataFile, MAX_PATH, L"%s\\history.dat", g_dataDir);
    _snwprintf(g_dataTmp, MAX_PATH, L"%s\\history.tmp", g_dataDir);
    _snwprintf(g_dataBak, MAX_PATH, L"%s\\history.bak", g_dataDir);
    _snwprintf(g_srcFile, MAX_PATH, L"%s\\src.dat", g_dataDir);
    CreateDirectoryW(g_dataDir, NULL);
    src_cleanup_legacy(g_dataDir);
}

static void save_history(void)
{
    FILE *f;
    int i, k, ok;
    static const char magic[8] = "CLIPHS2";
    DWORD cnt;

    CreateDirectoryW(g_dataDir, NULL);
    /* 写临时文件 -> 强制落盘 -> 原子替换。ReplaceFile 还会把上一版留成
       history.bak，主文件万一读不出来可以回退。 */
    f = _wfopen(g_dataTmp, L"wb");
    if (!f) return;
    fwrite(magic, 1, 8, f);
    cnt = (DWORD)g_count;
    fwrite(&cnt, 4, 1, f);
    for (i = 0; i < g_count; i++) {
        Item *it = &g_items[i];
        unsigned char t = (unsigned char)it->type;
        unsigned char fl = 0;   /* 收藏功能已移除；这个字节保留仅为兼容旧文件格式 */
        unsigned short ne = (unsigned short)it->nExtra;
        long long ft = it->ft;
        DWORD len = (DWORD)it->len;
        DWORD hh = it->hash;
        fwrite(&t, 1, 1, f);
        fwrite(&fl, 1, 1, f);
        fwrite(&ne, 2, 1, f);
        fwrite(&ft, 8, 1, f);
        fwrite(&len, 4, 1, f);
        fwrite(&hh, 4, 1, f);
        fwrite(it->data, 1, len, f);
        for (k = 0; k < it->nExtra; k++) {
            DWORD ef = (DWORD)it->extra[k].fmt;
            DWORD el = (DWORD)it->extra[k].len;
            fwrite(&ef, 4, 1, f);
            fwrite(&el, 4, 1, f);
            fwrite(it->extra[k].data, 1, el, f);
        }
    }
    ok = (ferror(f) == 0);
    if (ok) { fflush(f); _commit(_fileno(f)); }   /* 不给系统留"还在缓存里"的窗口 */
    ok = ok && (ferror(f) == 0);
    fclose(f);
    if (ok) {
        if (!ReplaceFileW(g_dataFile, g_dataTmp, g_dataBak,
                          REPLACEFILE_WRITE_THROUGH, NULL, NULL)) {
            /* 目标不存在（首次运行）或文件系统不支持时退回普通替换 */
            if (!MoveFileExW(g_dataTmp, g_dataFile,
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                DeleteFileW(g_dataTmp);
        }
    } else {
        DeleteFileW(g_dataTmp);      /* 写坏的临时文件绝不能拿去替换好数据 */
    }
    src_save();                       /* 「来源应用」表一起落盘 */
}

/* 数据变了：挂一个保存定时器。已在跑就不再重置 ——
   原来每复制一次都 KillTimer + SetTimer，连续复制时永远等不到那 2.5s 静默，
   于是一整段会话都可能没落盘。 */
static void history_touch(void)
{
    g_dirtyTick = GetTickCount();
    if (!g_saveArmed) {
        g_saveArmed = 1;
        SetTimer(g_main, IDT_SAVE, 2500, NULL);
    }
}

/* 读一个历史文件；返回读进来的条数，格式不认/开不了返回 -1。
   CLIPHS1（旧）与 CLIPHS2（当前）都能读；单条损坏只跳过这一条，不再像以前
   那样 break 掉后面全部。 */
#define MAX_EXTRAS 8

static int load_history_file(const wchar_t *path)
{
    FILE *f;
    char magic[8];
    DWORD cnt = 0, i;
    int legacy = 0, loaded = 0;
    long long sum = 0;

    f = _wfopen(path, L"rb");
    if (!f) return -1;
    if (fread(magic, 1, 8, f) != 8) { fclose(f); return -1; }
    if (memcmp(magic, "CLIPHS2", 7) == 0)      legacy = 0;
    else if (memcmp(magic, "CLIPHS1", 7) == 0) legacy = 1;
    else { fclose(f); return -1; }
    if (fread(&cnt, 4, 1, f) != 1) { fclose(f); return -1; }
    if (cnt > MAX_ITEMS) cnt = MAX_ITEMS;

    for (i = 0; i < cnt; i++) {
        unsigned char t = 0, fl = 0;
        unsigned short ne = 0;
        long long ft = 0;
        DWORD len = 0, hh = 0;
        unsigned int j;
        Item it;

        if (fread(&t, 1, 1, f) != 1) break;
        if (fread(&fl, 1, 1, f) != 1) break;
        if (!legacy && fread(&ne, 2, 1, f) != 1) break;
        if (fread(&ft, 8, 1, f) != 1) break;
        if (fread(&len, 4, 1, f) != 1) break;
        if (!legacy && fread(&hh, 4, 1, f) != 1) break;

        /* 头字段本身先做合法性判断：类型只有 1/2，长度不能为 0 或超上限 */
        if (len == 0 || len > MAX_IMAGE_BYTES) break;
        if (t != ITEM_TEXT && t != ITEM_IMAGE) break;
        if (ne > MAX_EXTRAS) break;
        if (sum + (long long)len > MAX_TOTAL_BYTES) break;   /* 累计超配额就不再往里读 */

        memset(&it, 0, sizeof(it));
        it.type = t;
        it.ft = ft;
        it.len = (int)len;
        it.data = (unsigned char *)xmalloc(len);
        if (fread(it.data, 1, len, f) != len) { free(it.data); break; }
        sum += len;

        /* v2 存了内容哈希：对不上说明这条坏了，整条丢掉但继续读后面的 */
        if (!legacy) {
            if (it.data && hash_bytes(it.data, (int)len) != (unsigned)hh) {
                free(it.data);
                /* 把这条的附加格式也吃掉，保证文件指针对齐 */
                for (j = 0; j < ne; j++) {
                    DWORD ef = 0, el = 0;
                    if (fread(&ef, 4, 1, f) != 1 || fread(&el, 4, 1, f) != 1) break;
                    if (el > MAX_IMAGE_BYTES) break;
                    fseek(f, (long)el, SEEK_CUR);
                }
                continue;
            }
        }

        if (it.type == ITEM_IMAGE) {
            BITMAPINFOHEADER *bh = (BITMAPINFOHEADER *)it.data;
            if (len >= (DWORD)sizeof(BITMAPINFOHEADER)) {
                it.tw = bh->biWidth;
                it.th = abs(bh->biHeight);
            }
        }
        if (!legacy && ne > 0) {
            int got = 0;
            it.extra = (ClipFmt *)xmalloc((size_t)ne * sizeof(ClipFmt));
            memset(it.extra, 0, (size_t)ne * sizeof(ClipFmt));
            for (j = 0; j < ne; j++) {
                DWORD ef = 0, el = 0;
                if (fread(&ef, 4, 1, f) != 1) break;
                if (fread(&el, 4, 1, f) != 1) break;
                if (ef == 0 || el == 0 || el > MAX_IMAGE_BYTES) break;
                it.extra[got].fmt = (UINT)ef;
                it.extra[got].len = (int)el;
                it.extra[got].data = (unsigned char *)xmalloc(el);
                if (fread(it.extra[got].data, 1, el, f) != el) {
                    free(it.extra[got].data);
                    break;
                }
                got++;
            }
            it.nExtra = got;
        }

        /* 附加格式也算进总配额：否则一条带 8 个格式的记录能悄悄把内存撑爆 */
        {
            long long eb = 0;
            for (j = 0; j < (unsigned)it.nExtra; j++) eb += it.extra[j].len;
            if (sum + eb > MAX_TOTAL_BYTES) { item_free(&it); break; }
            sum += eb;
        }

        it.id = g_nextId++;
        it.hash = legacy ? hash_bytes(it.data, (int)len) : (unsigned)hh;
        it.chars = (it.type == ITEM_TEXT) ? (it.len / 2 - 1) : 0;
        if (it.chars < 0) it.chars = 0;
        it.dateKey = date_key(it.ft);
        it.kind = item_kind_raw(&it);

        items_reserve(g_count + 1);
        g_items[g_count++] = it;
        loaded++;
    }
    fclose(f);
    return loaded;
}

static void load_history(void)
{
    int n;
    while (g_count > 0) items_remove_at(g_count - 1);   /* 只应启动时调一次，保险起见先清空 */
    n = load_history_file(g_dataFile);
    if (n < 0) {
        n = load_history_file(g_dataBak);               /* 主文件读不出来就回退上一版 */
    }
    stats_rebuild();
    enforce_quota();
    g_sel = -1;    g_selId = -1;
}

/* ======================= 剪贴板 ======================= */

/* 同一份剪贴板的"其它格式"收集袋 */
typedef struct { ClipFmt f[MAX_EXTRAS]; int n; } FmtBag;

static void bag_add(FmtBag *b, UINT fmt, unsigned char *data, DWORD len)
{
    if (!data || !len) { free(data); return; }
    if (b->n >= MAX_EXTRAS) { free(data); return; }
    b->f[b->n].fmt = fmt;
    b->f[b->n].len = (int)len;
    b->f[b->n].data = data;
    b->n++;
}

/* 把一个格式的 HGLOBAL 整块复制出来（调用时剪贴板必须已打开） */
static unsigned char *clip_dup_format(UINT fmt, DWORD *outLen)
{
    HANDLE h = GetClipboardData(fmt);
    void *p;
    unsigned char *copy;
    DWORD sz;

    *outLen = 0;
    if (!h) return NULL;
    sz = (DWORD)GlobalSize(h);
    if (sz == 0 || sz > MAX_IMAGE_BYTES) return NULL;
    p = GlobalLock(h);
    if (!p) return NULL;
    copy = (unsigned char *)xmalloc(sz);
    memcpy(copy, p, sz);
    GlobalUnlock(h);
    *outLen = sz;
    return copy;
}

static void add_text_item_ex(const wchar_t *ws, const ClipFmt *extra, int nExtra)
{
    wchar_t *copy;
    size_t n;
    if (!ws) return;
    n = wcslen(ws);
    copy = (wchar_t *)xmalloc((n + 1) * sizeof(wchar_t));
    memcpy(copy, ws, (n + 1) * sizeof(wchar_t));
    trim_ws(copy);
    if (!*copy) { free(copy); return; }
    n = wcslen(copy);
    if ((n + 1) * sizeof(wchar_t) > MAX_TEXT_BYTES) copy[MAX_TEXT_BYTES / 2 - 1] = 0;
    add_item_full(ITEM_TEXT, copy, (int)((wcslen(copy) + 1) * sizeof(wchar_t)), 0, 0,
                  extra, nExtra);
    free(copy);
}

static void add_text_item(const wchar_t *ws)
{
    add_text_item_ex(ws, NULL, 0);
}

static void add_dib_item_ex(const unsigned char *dib, DWORD size, int tw, int th,
                            const ClipFmt *extra, int nExtra)
{
    if (size > MAX_IMAGE_BYTES) return;
    add_item_full(ITEM_IMAGE, dib, (int)size, tw, th, extra, nExtra);
}

static void add_dib_item(const unsigned char *dib, DWORD size, int tw, int th)
{
    add_dib_item_ex(dib, size, tw, th, NULL, 0);
}

static void capture_bitmap_item(HBITMAP hb)
{
    BITMAP bm;
    HDC hdc;
    BITMAPINFOHEADER bi;
    DWORD rowBytes, bitsSize, total;
    unsigned char *buf;
    int w, h;

    if (!GetObjectW(hb, sizeof(bm), &bm)) return;
    w = bm.bmWidth; h = bm.bmHeight;
    if (w <= 0 || h <= 0) return;
    rowBytes = ((DWORD)w * 3 + 3) & ~3u;
    if ((long long)rowBytes * (long long)h > (long long)MAX_IMAGE_BYTES) return;
    bitsSize = rowBytes * (DWORD)h;
    total = sizeof(BITMAPINFOHEADER) + bitsSize;
    buf = (unsigned char *)xmalloc(total);
    memset(buf, 0, total);
    memset(&bi, 0, sizeof(bi));
    bi.biSize = sizeof(bi);
    bi.biWidth = w;
    bi.biHeight = h;
    bi.biPlanes = 1;
    bi.biBitCount = 24;
    bi.biCompression = BI_RGB;
    bi.biSizeImage = bitsSize;
    memcpy(buf, &bi, sizeof(bi));
    hdc = GetDC(NULL);
    if (!GetDIBits(hdc, hb, 0, h, buf + sizeof(BITMAPINFOHEADER),
                   (BITMAPINFO *)&bi, DIB_RGB_COLORS)) {
        ReleaseDC(NULL, hdc);
        free(buf);
        return;
    }
    ReleaseDC(NULL, hdc);
    add_dib_item(buf, total, w, h);
    free(buf);
}

/* 打开剪贴板：别的进程可能正拿着它，重试 50ms 而不是直接丢掉这次复制 */
static int open_clipboard_retry(int tries, int waitMs)
{
    int i;
    for (i = 0; i < tries; i++) {
        if (OpenClipboard(g_main)) return 1;
        Sleep(waitMs);
    }
    return 0;
}

/* 系统与密码管理器提供的"别记录我"信号。
   KeePass / 1Password / 银行控件都会置这些格式，忽略它们等于把密码记进明文历史。 */
static int clipboard_is_sensitive(void)
{
    static UINT fExcl = 0, fInc = 0, fIgnore = 0;
    if (!fExcl) {
        fExcl   = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
        fInc    = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
        fIgnore = RegisterClipboardFormatW(L"Clipboard Viewer Ignore");
    }
    if (fExcl && IsClipboardFormatAvailable(fExcl)) return 1;
    if (fIgnore && IsClipboardFormatAvailable(fIgnore)) return 1;
    if (fInc && IsClipboardFormatAvailable(fInc)) {
        HANDLE h = GetClipboardData(fInc);
        if (h && GlobalSize(h) >= sizeof(DWORD)) {
            DWORD *p = (DWORD *)GlobalLock(h);
            int no = (p && *p == 0);
            GlobalUnlock(h);
            if (no) return 1;
        }
    }
    return 0;
}

static void bag_free(FmtBag *b)
{
    int i;
    for (i = 0; i < b->n; i++) free(b->f[i].data);
    b->n = 0;
}

/* 收集除主格式以外的格式：位图 / HTML / RTF / 文件列表。
   Excel 复制单元格 = text + DIB + HTML；Word = text + RTF + HTML；资源管理器 = HDROP。
   全存下来，粘回去才和当初复制时一致。 */
static void collect_extra_formats(FmtBag *bag, int skipDib)
{
    static UINT fHtml = 0, fRtf = 0;
    DWORD n;
    unsigned char *d;

    if (!fHtml) {
        fHtml = RegisterClipboardFormatW(L"HTML Format");
        fRtf  = RegisterClipboardFormatW(L"Rich Text Format");
    }
    if (!skipDib && IsClipboardFormatAvailable(CF_DIB)) {
        d = clip_dup_format(CF_DIB, &n);
        bag_add(bag, CF_DIB, d, n);
    }
    if (fHtml && IsClipboardFormatAvailable(fHtml)) {
        d = clip_dup_format(fHtml, &n);
        bag_add(bag, fHtml, d, n);
    }
    if (fRtf && IsClipboardFormatAvailable(fRtf)) {
        d = clip_dup_format(fRtf, &n);
        bag_add(bag, fRtf, d, n);
    }
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        d = clip_dup_format(CF_HDROP, &n);
        bag_add(bag, CF_HDROP, d, n);
    }
}

static void on_clipboard_update(void)
{
    HANDLE h;
    wchar_t srcName[SRC_NAME_MAX];
    DWORD seq = GetClipboardSequenceNumber();
    FmtBag bag;

    if (g_paused) return;
    if (g_ownSeq && seq == g_ownSeq) return;   /* 自己刚写回的那次，直接忽略 */

    /* 先记下「来源应用」：此刻前台窗口就是用户复制内容的那个程序。
       必须抢在 OpenClipboard 之前取，否则窗口焦点会先被我们自己抢走。 */
    src_foreground_name(srcName, SRC_NAME_MAX);
    bag.n = 0;
    g_lastAddFt = 0;
    g_lastAddChanged = 0;

    if (!open_clipboard_retry(10, 5)) return;   /* 50ms 内拿不到才算失败 */
    if (clipboard_is_sensitive()) { CloseClipboard(); return; }

    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            wchar_t *ws = (wchar_t *)GlobalLock(h);
            if (ws) {
                collect_extra_formats(&bag, 0);
                add_text_item_ex(ws, bag.f, bag.n);
                bag_free(&bag);
                GlobalUnlock(h);
            }
        }
    } else if (IsClipboardFormatAvailable(CF_DIB)) {
        unsigned char *p;
        DWORD sz;
        h = GetClipboardData(CF_DIB);
        if (h) {
            p = (unsigned char *)GlobalLock(h);
            if (p) {
                sz = (DWORD)GlobalSize(h);
                if (sz >= sizeof(BITMAPINFOHEADER)) {
                    BITMAPINFOHEADER *bh = (BITMAPINFOHEADER *)p;
                    collect_extra_formats(&bag, 1);   /* DIB 已是主格式，不重复存 */
                    add_dib_item_ex(p, sz, bh->biWidth, abs(bh->biHeight), bag.f, bag.n);
                    bag_free(&bag);
                }
                GlobalUnlock(h);
            }
        }
    } else if (IsClipboardFormatAvailable(CF_BITMAP)) {
        h = GetClipboardData(CF_BITMAP);
        if (h) capture_bitmap_item((HBITMAP)h);
    } else if (IsClipboardFormatAvailable(CF_TEXT)) {
        char *s;
        int n;
        wchar_t *ws;
        h = GetClipboardData(CF_TEXT);
        if (h) {
            s = (char *)GlobalLock(h);
            if (s) {
                n = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
                ws = (wchar_t *)xmalloc((n + 1) * sizeof(wchar_t));
                MultiByteToWideChar(CP_ACP, 0, s, -1, ws, n);
                add_text_item(ws);
                free(ws);
                GlobalUnlock(h);
            }
        }
    } else if (IsClipboardFormatAvailable(CF_HDROP)) {
        /* 「在资源管理器里复制文件」：把文件列表按行拼成文本入库，
           item_kind 会把它识别成 KIND_PATH；同时保留原始 HDROP，
           粘回资源管理器时仍然是"粘贴文件"而不是一段路径字符串。 */
        HDROP drop = (HDROP)GetClipboardData(CF_HDROP);
        if (drop) {
            UINT n = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
            if (n > 0 && n < 4096) {
                wchar_t *buf = (wchar_t *)xmalloc((size_t)(n + 1) * (MAX_PATH + 2) * sizeof(wchar_t));
                wchar_t *p = buf;
                UINT i;
                for (i = 0; i < n; i++) {
                    UINT len = DragQueryFileW(drop, i, p, MAX_PATH + 1);
                    if (!len) continue;
                    p += len;
                    *p++ = L'\n';
                }
                *p = 0;
                {
                    DWORD n2;
                    unsigned char *d = clip_dup_format(CF_HDROP, &n2);
                    bag_add(&bag, CF_HDROP, d, n2);
                }
                add_text_item_ex(buf, bag.f, bag.n);
                bag_free(&bag);
                free(buf);
            }
        }
    }
    CloseClipboard();

    /* 只有本次真的写入了条目，才把来源应用绑到那个时间戳上。
       否则"复制了一份自定义格式"会把上一条的来源改成当前程序。 */
    if (g_lastAddChanged && g_lastAddFt && srcName[0]) src_add(g_lastAddFt, srcName);

    if (g_lastAddChanged) {
        if (g_panelVisible) { g_scroll = 0; build_view(); InvalidateRect(g_panel, NULL, FALSE); }
        history_touch();
    }
}

/* 往剪贴板放一块字节；失败自己释放，绝不留未初始化内存给系统 */
static int set_clip_bytes(UINT fmt, const void *data, int len)
{
    HGLOBAL hg;
    void *dst;
    if (!data || len <= 0) return 0;
    hg = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)len);
    if (!hg) return 0;
    dst = GlobalLock(hg);
    if (!dst) { GlobalFree(hg); return 0; }
    memcpy(dst, data, (size_t)len);
    GlobalUnlock(hg);
    if (!SetClipboardData(fmt, hg)) { GlobalFree(hg); return 0; }
    return 1;
}

static int put_item_to_clipboard(int idx, int text_only)
{
    Item *it;
    int i, k, ok = 0;

    if (idx < 0 || idx >= g_count) return 0;
    it = &g_items[idx];
    if (text_only && it->type != ITEM_TEXT) return 0;

    if (!open_clipboard_retry(10, 5)) return 0;
    EmptyClipboard();
    /* 附加格式先写、主格式最后写：Office / 浏览器会优先拿最具体的那个 */
    for (k = 0; k < it->nExtra; k++)
        set_clip_bytes(it->extra[k].fmt, it->extra[k].data, it->extra[k].len);
    if (it->type == ITEM_TEXT)
        ok = set_clip_bytes(CF_UNICODETEXT, it->data, it->len);   /* len 已含结尾 0，正好 */
    else
        ok = set_clip_bytes(CF_DIB, it->data, it->len);
    CloseClipboard();

    if (!ok) return 0;
    /* 记下序列号：下一次 WM_CLIPBOARDUPDATE 就是自己写的，跳过即可。
       比布尔标记可靠 —— 消息没到也不会吞掉用户的下一次真实复制。 */
    g_ownSeq = GetClipboardSequenceNumber();

    /* 提到最前；选中项靠 id 找回，不再手工修正下标 */
    if (idx > 0) {
        Item tmp = g_items[idx];
        for (i = idx; i > 0; i--) g_items[i] = g_items[i - 1];
        g_items[0] = tmp;
        ids_sync();
        build_view();
        history_touch();
    }
    return 1;
}

/* 把 Ctrl+V 送到指定窗口。
   用 SendInput 而不是已废弃的 keybd_event：前者能带上正确的扫描码/时间戳，
   对 Electron / UWP / 远程桌面一类窗口更靠得住；失败再退回 keybd_event。
   具体实现在 overlay 之后（要用 toast/icons）：先起两拍定时器，不阻塞 UI 线程。 */
static HWND g_pasteTarget = NULL;
static void paste_begin(HWND target);

/* ======================= 图片缩略图 ======================= */

/* DIB 像素数据的起始偏移。
   原来是写死的 sizeof(BITMAPINFOHEADER)=40，但剪贴板里的 DIB 头不一定是
   BITMAPINFOHEADER：有些程序（Chrome、部分截图工具）给的是 V4/V5 头
   （biSize=108/124）。按 40 去取像素就会从调色板/掩码中间开始读，缩略图直接画花。
   正确做法是以 biSize 为准，再加上色彩掩码与调色板。 */
static int dib_pixel_offset(const BITMAPINFOHEADER *bh, int len)
{
    int off = (int)bh->biSize;
    if (off < (int)sizeof(BITMAPINFOHEADER)) off = (int)sizeof(BITMAPINFOHEADER);
    if (bh->biCompression == BI_BITFIELDS && bh->biSize == sizeof(BITMAPINFOHEADER))
        off += 12;                                   /* V3 头的三色掩码紧跟在头后面 */
    if (bh->biClrUsed) off += (int)bh->biClrUsed * 4;
    else if (bh->biBitCount <= 8) off += (1 << bh->biBitCount) * 4;
    if (off <= 0 || off >= len) return -1;
    return off;
}

static HBITMAP make_thumb(Item *it, int box)
{
    BITMAPINFOHEADER *bh;
    HDC hdc, mem;
    HBITMAP hb, old;
    unsigned char *bits;
    int off, w, h, dw, dh, dx, dy;
    RECT r;

    if (it->type != ITEM_IMAGE || it->len < (int)sizeof(BITMAPINFOHEADER)) return NULL;
    bh = (BITMAPINFOHEADER *)it->data;
    w = bh->biWidth;
    h = bh->biHeight < 0 ? -bh->biHeight : bh->biHeight;
    if (w <= 0 || h <= 0) return NULL;

    off = dib_pixel_offset(bh, it->len);
    if (off < 0) return NULL;
    bits = it->data + off;

    dw = box; dh = box;
    if (w > h) dh = maxi(1, box * h / w);
    else if (h > w) dw = maxi(1, box * w / h);
    dx = (box - dw) / 2;
    dy = (box - dh) / 2;

    hdc = GetDC(NULL);
    hb = CreateCompatibleBitmap(hdc, box, box);
    mem = CreateCompatibleDC(hdc);
    old = (HBITMAP)SelectObject(mem, hb);
    r.left = 0; r.top = 0; r.right = box; r.bottom = box;
    FillRect(mem, &r, gc_brush(g_dark ? RGB(52, 56, 66) : RGB(236, 237, 241)));
    SetStretchBltMode(mem, HALFTONE);
    SetBrushOrgEx(mem, 0, 0, NULL);
    StretchDIBits(mem, dx, dy, dw, dh, 0, 0, w, h, bits, (BITMAPINFO *)bh, DIB_RGB_COLORS, SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(NULL, hdc);
    return hb;
}

/* ======================= 用「照片」打开大图 =======================

   剪贴板里的图片在内存里是裸 DIB，系统看图程序只认文件，所以先把它写成
   一个标准 .bmp（14 字节 BITMAPFILEHEADER + 原样的 DIB），再用 ShellExecute
   交给默认看图程序 —— 本机 .bmp 关联的就是 Windows 自带的「照片」。

   文件落在 %APPDATA%\ClipHist\view\ 下，每次打开顺手把两分钟前留下的旧图
   清掉，避免越攒越多（被照片占着的删不掉也无所谓，下一次再清）。 */

static void wr_le16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

static void wr_le32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static void open_image_viewer(int idx)
{
    Item *it;
    BITMAPINFOHEADER *bh;
    int off;
    wchar_t dir[MAX_PATH], path[MAX_PATH], pat[MAX_PATH];
    unsigned char hdr[14];
    FILE *f;
    HINSTANCE r;
    SHELLEXECUTEINFOW sei;
    static unsigned seq = 0;

    if (idx < 0 || idx >= g_count) return;
    it = &g_items[idx];
    if (it->type != ITEM_IMAGE || it->len < (int)sizeof(BITMAPINFOHEADER)) return;
    bh = (BITMAPINFOHEADER *)it->data;
    off = dib_pixel_offset(bh, it->len);
    if (off < 0) return;

    CreateDirectoryW(g_dataDir, NULL);
    _snwprintf(dir, MAX_PATH, L"%s\\view", g_dataDir);
    CreateDirectoryW(dir, NULL);

    /* 清掉旧图：只删两分钟前写下的，避免动到正在被照片打开的那张 */
    _snwprintf(pat, MAX_PATH, L"%s\\*.bmp", dir);
    {
        WIN32_FIND_DATAW fd;
        HANDLE hf = FindFirstFileW(pat, &fd);
        if (hf != INVALID_HANDLE_VALUE) {
            FILETIME nowft;
            ULARGE_INTEGER now, t;
            GetSystemTimeAsFileTime(&nowft);
            now.LowPart  = nowft.dwLowDateTime;
            now.HighPart = nowft.dwHighDateTime;
            do {
                wchar_t old[MAX_PATH];
                t.LowPart  = fd.ftLastWriteTime.dwLowDateTime;
                t.HighPart = fd.ftLastWriteTime.dwHighDateTime;
                if (now.QuadPart > t.QuadPart &&
                    now.QuadPart - t.QuadPart > 120LL * 10000000LL) {
                    _snwprintf(old, MAX_PATH, L"%s\\%s", dir, fd.cFileName);
                    DeleteFileW(old);
                }
            } while (FindNextFileW(hf, &fd));
            FindClose(hf);
        }
    }

    /* 文件名带 tick 与序号，保证每次都是全新的文件，不会被上次的占用挡住 */
    _snwprintf(path, MAX_PATH, L"%s\\clip_%08x_%u.bmp", dir,
               (unsigned)GetTickCount(), ++seq);

    /* BMP 文件头：'BM' + 总长度 + 保留字 + 像素数据偏移 */
    hdr[0] = 'B'; hdr[1] = 'M';
    wr_le32(hdr + 2, (unsigned)(14 + (unsigned)it->len));
    wr_le16(hdr + 6, 0);
    wr_le16(hdr + 8, 0);
    wr_le32(hdr + 10, (unsigned)(14 + (unsigned)off));

    f = _wfopen(path, L"wb");
    if (!f) return;
    fwrite(hdr, 1, 14, f);
    fwrite(it->data, 1, (size_t)it->len, f);
    if (ferror(f)) { fclose(f); DeleteFileW(path); return; }
    fclose(f);

    /* 这里必须用 ShellExecuteEx + SEE_MASK_INVOKEIDLIST（资源管理器双击同款路径），
       不能用普通的 ShellExecuteW：后者走的是"找关联命令行 → CreateProcess"的老路，
       对 UWP 应用（本机 .bmp 默认就是「照片」）支持不好，实测会退化成
       「选取应用」对话框。带上 INVOKEIDLIST 才会像双击文件一样直接把照片拉起来。 */
    memset(&sei, 0, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask  = SEE_MASK_INVOKEIDLIST | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = path;
    sei.nShow  = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        /* 极少数环境（没有 UWP 关联、纯 Win32 看图软件）兜一道普通打开 */
        r = ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
        if ((UINT_PTR)r <= 32) {
            wchar_t msg[MAX_PATH + 160];
            _snwprintf(msg, MAX_PATH + 160,
                       L"没能调起系统看图程序。\n\n图片已经导出到：\n%s", path);
            MessageBoxW(g_panel, msg, APP_NAME, MB_OK | MB_ICONINFORMATION);
        }
    }
}

/* ======================= 视图（筛选 + 日期分组） ======================= */

/* 把纯文本再细分成几种「长得不一样」的种类。
   只影响徽标配色和右栏的措辞，不改动数据本身。
   注意：只在入队/加载时算一次（Item.kind），绘制与筛选不再逐条扫字符串。 */
static int item_kind_raw(const Item *it)
{
    const wchar_t *s;
    int i, n;
    if (it->type == ITEM_IMAGE) return KIND_IMAGE;
    s = (const wchar_t *)it->data;
    if (!s || !s[0]) return KIND_TEXT;
    /* http / https */
    if ((s[0]==L'h'||s[0]==L'H') && (s[1]==L't'||s[1]==L'T') &&
        (s[2]==L't'||s[2]==L'T') && (s[3]==L'p'||s[3]==L'P')) return KIND_LINK;
    /* 盘符路径 C:\... 或 UNC \\server\share */
    if (((s[0]>=L'A'&&s[0]<=L'Z')||(s[0]>=L'a'&&s[0]<=L'z')) &&
        s[1]==L':' && (s[2]==L'\\'||s[2]==L'/')) return KIND_PATH;
    if (s[0]==L'\\' && s[1]==L'\\') return KIND_PATH;
    /* 纯数字（电话号码 / 验证码 / 卡号之类） */
    n = 0;
    for (i = 0; s[i] && i < 32; i++) {
        if (s[i] >= L'0' && s[i] <= L'9') n++;
        else break;
    }
    if (n >= 6 && s[n] == 0) return KIND_NUM;
    return KIND_TEXT;
}

static int item_kind(const Item *it)
{
    return it->kind;
}

static const wchar_t *kind_name(int k)
{
    switch (k) {
    case KIND_LINK:  return L"链接";
    case KIND_PATH:  return L"路径";
    case KIND_NUM:   return L"数字";
    case KIND_IMAGE: return L"图片";
    default:         return L"文本";
    }
}

static COLORREF kind_color(int k)
{
    switch (k) {
    case KIND_LINK:  return TH.kLink;
    case KIND_PATH:  return TH.kPath;
    case KIND_NUM:   return TH.kNum;
    case KIND_IMAGE: return TH.kImg;
    default:         return TH.kText;
    }
}

/* ---- 日期分组 ----------------------------------------------------------
   老版本把历史只分成「今天 / 昨天 / 更早」三桶：一进"更早"就再也看不出
   具体是哪一天。现在改成按真实日期分组 —— 分组键 = 本地日期的 YYYYMMDD
   整数，同一天就是同一组；标题文字再决定叫「今天」「昨天」还是直接标出
   日期（今年省掉年份、跨年补上），顺带带上星期几，方便回忆"那天是周几"。 */

/* 分组键：本地日期压成 YYYYMMDD（只比日期不比时刻，自然就忽略了时分秒） */
static int date_key(long long ft)
{
    FILETIME f, lf;
    SYSTEMTIME st;
    f.dwHighDateTime = (DWORD)(ft >> 32);
    f.dwLowDateTime  = (DWORD)(ft & 0xFFFFFFFF);
    if (!FileTimeToLocalFileTime(&f, &lf)) return 0;
    if (!FileTimeToSystemTime(&lf, &st)) return 0;
    return st.wYear * 10000 + st.wMonth * 100 + st.wDay;
}

/* 相对今天偏移 days 天的日期键（0=今天 1=昨天），用来判断某组是不是"今天/昨天" */
static int date_key_offset(int days)
{
    SYSTEMTIME st;
    FILETIME ft;
    ULARGE_INTEGER u;
    GetLocalTime(&st);
    st.wHour = st.wMinute = st.wSecond = st.wMilliseconds = 0;
    if (!SystemTimeToFileTime(&st, &ft)) return 0;
    u.LowPart  = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    u.QuadPart -= (long long)days * 864000000000LL;   /* 一天 = 86400 秒 */
    ft.dwLowDateTime  = u.LowPart;
    ft.dwHighDateTime = u.HighPart;
    if (!FileTimeToSystemTime(&ft, &st)) return 0;
    return st.wYear * 10000 + st.wMonth * 100 + st.wDay;
}

static const wchar_t *weekday_of(int key)
{
    static const wchar_t *wd[7] = { L"周日", L"周一", L"周二", L"周三",
                                    L"周四", L"周五", L"周六" };
    SYSTEMTIME st;
    FILETIME ft;
    memset(&st, 0, sizeof(st));
    st.wYear  = key / 10000;
    st.wMonth = (key / 100) % 100;
    st.wDay   = key % 100;
    if (!SystemTimeToFileTime(&st, &ft)) return L"";
    if (!FileTimeToSystemTime(&ft, &st)) return L"";
    return wd[st.wDayOfWeek % 7];
}

/* 分组标题：今天 / 昨天 / 10月9日 周四 / 2025年12月31日 周三 */
static void day_label(int key, wchar_t *out, int outLen)
{
    int today = date_key_offset(0);
    int m = (key / 100) % 100, d = key % 100;
    if (key == today) {
        _snwprintf(out, outLen, L"今天");
    } else if (key == date_key_offset(1)) {
        _snwprintf(out, outLen, L"昨天");
    } else if (key / 10000 == today / 10000) {
        _snwprintf(out, outLen, L"%d月%d日 %s", m, d, weekday_of(key));
    } else {
        _snwprintf(out, outLen, L"%d年%d月%d日 %s", key / 10000, m, d, weekday_of(key));
    }
}

/* 单条是否命中当前的搜索词 + 类型筛选 */
static int search_hit(const Item *it)
{
    if (!g_search[0]) return 1;
    if (it->type == ITEM_TEXT)
        return wcsistr((const wchar_t *)it->data, g_search) != NULL;
    return wcsistr(L"图片 image", g_search) != NULL;
}

static void build_view(void)
{
    int i, j, y;

    g_viewCount = 0;
    memset(g_filterCount, 0, sizeof(g_filterCount));

    /* 一遍扫描同时完成：搜索命中、筛选条计数、类型筛选。
       命中判定只用一次，不再像以前那样绘制时又搜一遍。 */
    for (i = 0; i < g_count && g_viewCount < 2048; i++) {
        int k;
        if (!search_hit(&g_items[i])) continue;
        g_filterCount[0]++;
        k = g_items[i].kind;
        if (k < 0 || k > 4) k = 0;
        g_filterCount[k + 1]++;
        if (g_filter > 0 && k != g_filter - 1) continue;
        g_view[g_viewCount] = i;
        g_viewDay[g_viewCount] = g_items[i].dateKey;
        g_viewCount++;
    }

    /* 按时间重排（新 -> 旧）。数组本身是"最近用过在前"，与 ft 顺序不一致；
       不重排的话同一个日期会反复冒出来。条数上限 800，最坏 32 万次比较。 */
    for (i = 1; i < g_viewCount; i++) {
        int v = g_view[i], d = g_viewDay[i];
        long long f = g_items[v].ft;
        for (j = i - 1; j >= 0 && g_items[g_view[j]].ft < f; j--) {
            g_view[j + 1] = g_view[j];
            g_viewDay[j + 1] = g_viewDay[j];
        }
        g_view[j + 1] = v;
        g_viewDay[j + 1] = d;
    }

    /* 行布局一次算好：绘制、滚动、命中都直接读，不再每帧遍历求高度 */
    y = 0;
    for (i = 0; i < g_viewCount; i++) {
        if (i == 0 || g_viewDay[i] != g_viewDay[i - 1]) y += GROUP_H();
        if (i < 2048) g_rowY[i] = y;
        y += ROW_H();
    }
    g_contentH = y;

    /* 右栏正在预览的那条如果被搜索/筛选挤掉了，就退回当前视图的第一条。
       注意这里按 id 找回，插入/删除不会让预览跳到隔壁那条。 */
    if (g_selId >= 0) {
        int found = 0;
        g_sel = index_of_id(g_selId);
        for (i = 0; i < g_viewCount; i++) if (g_view[i] == g_sel) { found = 1; break; }
        if (!found) set_sel(g_viewCount > 0 ? g_view[0] : -1);
    } else {
        set_sel(g_viewCount > 0 ? g_view[0] : -1);
    }
}

/* 所有行等高；第 i 行前面若需要日期分组标题，还要多占 GROUP_H() */
static int group_start(int i)
{
    return i == 0 || g_viewDay[i] != g_viewDay[i - 1];
}

static int content_height(void)
{
    return g_contentH;
}

/* 按内容坐标 y 二分命中行；点在分组标题上返回 -1。
   行高恒定，所以这是一次 O(log n)，也不再依赖"上一次绘制留下的矩形"，
   滚轮滚完立刻点击不会选错行。 */
static int hit_row(int yContent)
{
    int lo = 0, hi = g_viewCount - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (g_rowY[mid] <= yContent) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    if (best >= 0 && yContent < g_rowY[best] + ROW_H()) return best;
    return -1;
}

/* 把 FILETIME 转成本地时间字符串 */
static void fmt_time(long long ft, wchar_t *out, int outLen)
{
    FILETIME f, lf;
    SYSTEMTIME st;
    f.dwHighDateTime = (DWORD)(ft >> 32);
    f.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFF);
    if (!FileTimeToLocalFileTime(&f, &lf)) { _snwprintf(out, outLen, L""); return; }
    FileTimeToSystemTime(&lf, &st);
    _snwprintf(out, outLen, L"%02d-%02d %02d:%02d", st.wMonth, st.wDay, st.wHour, st.wMinute);
}

/* 完整日期时间（含秒），给右栏顶部时间用（设计稿 fmtFull） */
static void fmt_time_full(long long ft, wchar_t *out, int outLen)
{
    FILETIME f, lf;
    SYSTEMTIME st;
    f.dwHighDateTime = (DWORD)(ft >> 32);
    f.dwLowDateTime  = (DWORD)(ft & 0xFFFFFFFF);
    if (!FileTimeToLocalFileTime(&f, &lf)) { if (outLen > 0) out[0] = 0; return; }
    FileTimeToSystemTime(&lf, &st);
    _snwprintf(out, outLen, L"%04d-%02d-%02d %02d:%02d:%02d",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
}

/* 仅时分秒，给右栏「记录时间」卡片用（设计稿 p2(h)+':'+p2(m)+':'+p2(s)） */
static void fmt_clock(long long ft, wchar_t *out, int outLen)
{
    FILETIME f, lf;
    SYSTEMTIME st;
    f.dwHighDateTime = (DWORD)(ft >> 32);
    f.dwLowDateTime  = (DWORD)(ft & 0xFFFFFFFF);
    if (!FileTimeToLocalFileTime(&f, &lf)) { if (outLen > 0) out[0] = 0; return; }
    FileTimeToSystemTime(&lf, &st);
    _snwprintf(out, outLen, L"%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
}

/* 字节数 → 人类可读 */
static void fmt_size(long long bytes, wchar_t *out, int outLen)
{
    if (bytes >= 1024 * 1024)     _snwprintf(out, outLen, L"%.1f MB", bytes / 1048576.0);
    else if (bytes >= 1024)       _snwprintf(out, outLen, L"%.1f KB", bytes / 1024.0);
    else                          _snwprintf(out, outLen, L"%d B", (int)bytes);
}

/* 预览文本：换行→空格，压缩连续空格 */
static void make_preview(const wchar_t *src, wchar_t *dst, int dstLen)
{
    int i = 0, j = 0, lastSpace = 0;
    if (dstLen <= 0) return;
    for (i = 0; src[i] && j < dstLen - 1; i++) {
        wchar_t c = src[i];
        if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
        if (c == L' ') {
            if (lastSpace) continue;
            lastSpace = 1;
        } else lastSpace = 0;
        dst[j++] = c;
    }
    dst[j] = 0;
}

/* ======================= 绘制：几何辅助 ======================= */

/* 左栏列表区（不含顶部筛选条） */
static RECT list_rect(void)
{
    RECT r;
    r.left   = 0;
    r.top    = LIST_TOP();
    r.right  = LEFT_W();
    r.bottom = MAIN_BOTTOM();
    return r;
}

/* 滚动位置不超出内容范围。命中测试前也调一次，保证"没重绘也能点对行"。 */
static void scroll_clamp(void)
{
    RECT lr = list_rect();
    int maxS = maxi(0, g_contentH - (lr.bottom - lr.top));
    if (g_scroll > maxS) g_scroll = maxS;
    if (g_scroll < 0) g_scroll = 0;
}

/* 右栏预览区 */
static RECT pv_rect(void){
    RECT r;
    r.left   = LEFT_W();
    r.top    = LIST_TOP();
    r.right  = S(PANEL_W_BASE);
    r.bottom = MAIN_BOTTOM();
    return r;
}

/* ======================= 绘制：基础图元 ======================= */

static void hline(HDC hdc, int x1, int x2, int y, COLORREF c)
{
    HPEN pen = gc_pen(c);
    HPEN op = (HPEN)SelectObject(hdc, pen);
    MoveToEx(hdc, x1, y, NULL);
    LineTo(hdc, x2, y);
    SelectObject(hdc, op);
}

/* 横向渐变填充（选中行的底）。GradientFill 在 msimg32，链接里已经有了。 */
static void fill_grad_h(HDC hdc, const RECT *r, COLORREF left, COLORREF right)
{
    TRIVERTEX v[2];
    GRADIENT_RECT g;
    v[0].x = r->left;  v[0].y = r->top;
    v[0].Red   = (COLOR16)(GetRValue(left)  << 8);
    v[0].Green = (COLOR16)(GetGValue(left)  << 8);
    v[0].Blue  = (COLOR16)(GetBValue(left)  << 8);
    v[0].Alpha = 0;
    v[1].x = r->right; v[1].y = r->bottom;
    v[1].Red   = (COLOR16)(GetRValue(right) << 8);
    v[1].Green = (COLOR16)(GetGValue(right) << 8);
    v[1].Blue  = (COLOR16)(GetBValue(right) << 8);
    v[1].Alpha = 0;
    g.UpperLeft = 0; g.LowerRight = 1;
    GradientFill(hdc, v, 2, &g, 1, GRADIENT_FILL_RECT_H);
}

/* STRATA 连续曲率圆角引擎：sq_fill / sq_line / sq_grad_h / sq_rgn / sq_ambient。
   放在 gc_brush / gc_pen / fill_grad_h 之后，依赖它们。 */
#include "cliphist_strata.h"

/* round_rect / round_rect_line：签名不变，内部改走连续曲率引擎，调用点一行不用改。 */
static int g_glassSurfaces = 0;   /* 1 = 主界面圆角面叠半透明玻璃 */
static int g_glassDrawDirect = 0; /* 1 = 直接画进 g_layDC，省掉一次整幅中转 */
/* 整帧耗时的两段细分（只用 CLIPHIST_GLASS_PERF 日志看）：UI 绘制 / alpha+上传 */
static double g_frameDrawMs = 0, g_framePresentMs = 0;
static int    g_perfWant = -1;    /* -1 未探测，0/1 = CLIPHIST_GLASS_PERF 是否开着 */
static double frame_now_ms(void)
{
    static double qpf = 0;
    LARGE_INTEGER t;
    if (qpf <= 0.0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        qpf = (double)f.QuadPart;
    }
    QueryPerformanceCounter(&t);
    return qpf > 0.0 ? (double)t.QuadPart * 1000.0 / qpf : 0.0;
}
static void round_rect(HDC hdc, int x, int y, int w, int h, int r, COLORREF fill, COLORREF stroke)
{
    if (g_glassSurfaces) {
        /* 小控件更实一点保证可读；大卡片留更多玻璃 */
        int a = (w * h >= 30000) ? 178 : 205;
        sq_fill_a(hdc, x, y, w, h, r, SQ_SMOOTH, fill, a, stroke, 235);
    } else {
        sq_fill(hdc, x, y, w, h, r, SQ_SMOOTH, fill, stroke);
    }
}

/* 只描边、不填充的圆角矩形。
   注意别用 round_rect 代替：那个是「填充 + 描边」，画在图片上面会把图片整个盖掉。 */
static void round_rect_line(HDC hdc, int x, int y, int w, int h, int r, COLORREF stroke)
{
    sq_line(hdc, x, y, w, h, r, SQ_SMOOTH, stroke);
}

#include "cliphist_overlay.h"
#include "cliphist_material.h"

/* ---- 粘贴回目标窗口：两拍定时器，不阻塞消息循环 ---- */
static void paste_send(void)
{
    INPUT in[4];

    if (!g_pasteTarget || !IsWindow(g_pasteTarget)) return;
    /* 前台没抢到就别盲发按键，否则会把内容粘进别的窗口 */
    if (GetForegroundWindow() != g_pasteTarget) {
        toast_show(L"目标窗口未激活，内容已复制", L"", IC_COPY, TH.accent, 0);
        return;
    }

    memset(in, 0, sizeof(in));
    in[0].type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_CONTROL;
    in[1].type = INPUT_KEYBOARD;
    in[1].ki.wVk = (WORD)'V';
    in[2].type = INPUT_KEYBOARD;
    in[2].ki.wVk = (WORD)'V';
    in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].type = INPUT_KEYBOARD;
    in[3].ki.wVk = VK_CONTROL;
    in[3].ki.dwFlags = KEYEVENTF_KEYUP;

    if (SendInput(4, in, sizeof(INPUT)) == 4) return;

    keybd_event(VK_CONTROL, 0, 0, 0);
    keybd_event((BYTE)'V', 0, 0, 0);
    keybd_event((BYTE)'V', 0, KEYEVENTF_KEYUP, 0);
    keybd_event(VK_CONTROL, 0, KEYEVENTF_KEYUP, 0);
}

static void paste_begin(HWND target)
{
    if (!target || !IsWindow(target)) return;
    g_pasteTarget = target;
    SetForegroundWindow(target);
    SetTimer(g_panel, IDT_PASTE, 120, NULL);
}

/* 自动换行 + 按高度裁剪。
   右栏预览要把整条内容尽量铺出来，但高度有限。做法：先用 DT_CALCRECT 量出
   真正需要多高；超了就用二分找「能塞进 maxH 的最长前缀」，再补一个省略号。
   每帧最多十来次 DrawText，量级可以忽略。 */
static void draw_wrapped_clip(HDC hdc, const wchar_t *s, const RECT *area, int maxH)
{
    RECT calc, r;
    int len, lo, hi, best, n;
    wchar_t *buf;

    if (!s || !*s || area->right <= area->left || maxH <= 0) return;

    calc = *area;
    DrawTextW(hdc, s, -1, &calc, DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
    if (calc.bottom - calc.top <= maxH) {
        r = *area; r.bottom = r.top + maxH;
        DrawTextW(hdc, s, -1, &r, DT_WORDBREAK | DT_NOPREFIX);
        return;
    }

    len = (int)wcslen(s);
    buf = (wchar_t *)xmalloc((size_t)(len + 2) * sizeof(wchar_t));
    lo = 0; hi = len - 1; best = -1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (mid > 0) { memcpy(buf, s, (size_t)mid * sizeof(wchar_t)); buf[mid] = L'…'; buf[mid + 1] = 0; }
        else         { buf[0] = L'…'; buf[1] = 0; }
        calc = *area;
        DrawTextW(hdc, buf, -1, &calc, DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
        if (calc.bottom - calc.top <= maxH) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    n = best > 0 ? best : 0;
    if (n > 0) { memcpy(buf, s, (size_t)n * sizeof(wchar_t)); buf[n] = L'…'; buf[n + 1] = 0; }
    else       { buf[0] = L'…'; buf[1] = 0; }
    r = *area; r.bottom = r.top + maxH;
    DrawTextW(hdc, buf, -1, &r, DT_WORDBREAK | DT_NOPREFIX);
    free(buf);
}

/* ======================= 绘制：标题栏 ======================= */

static void draw_logo(HDC hdc, int x, int y, int sz)
{
    /* 设计稿 .app-ic：accent→accent2 135° 对角渐变 + 连续曲率方块 + 白色剪贴板 */
    sq_grad_a(hdc, x, y, sz, sz, S(9), SQ_SMOOTH, TH.accent, TH.accent2, 135.0f);
    st_icon(hdc, IC_CLIP, x + (sz - S(17)) / 2, y + (sz - S(17)) / 2, S(17),
            RGB(255, 255, 255));
}

/* 设计稿 .hairline：顶边 1px 三段渐变（transparent→ambc 22%→accent2 62%→transparent），opacity .55。
   以前是每帧逐像素 SetPixel（740 次 GDI 调用 × 30fps）；现在按 (宽度, 环境色, 底色)
   缓存成一条 1px 高的 DIB，命中后只剩一次 BitBlt。 */
static HBITMAP g_hairBmp = NULL;
static int     g_hairW = 0;
static COLORREF g_hairAmb = 0, g_hairBg = 0;

static void draw_hairline(HDC hdc, int w, COLORREF ambc)
{
    int L = S(22), R = w - S(22), px;
    HDC mem;
    HBITMAP old;

    if (w <= 0 || R <= L) return;
    if (!g_hairBmp || g_hairW != w || g_hairAmb != ambc || g_hairBg != TH.bg) {
        BITMAPINFO bi;
        void *bits = NULL;
        HDC ref;
        if (g_hairBmp) { DeleteObject(g_hairBmp); g_hairBmp = NULL; }
        memset(&bi, 0, sizeof(bi));
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -1;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        ref = GetDC(NULL);
        g_hairBmp = CreateDIBSection(ref, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        ReleaseDC(NULL, ref);
        if (!g_hairBmp || !bits) { if (g_hairBmp) { DeleteObject(g_hairBmp); g_hairBmp = NULL; } return; }
        g_hairW = w; g_hairAmb = ambc; g_hairBg = TH.bg;
        for (px = 0; px < w; px++) {
            BYTE *p = (BYTE *)bits + (size_t)px * 4;
            COLORREF c = TH.bg;
            if (px >= L && px < R) {
                double t = (double)(px - L) / (double)(R - L);
                if (t < 0.22)      c = sq_mix(TH.bg, ambc, t / 0.22);
                else if (t < 0.62) c = sq_mix(ambc, TH.accent2, (t - 0.22) / 0.40);
                else               c = sq_mix(TH.accent2, TH.bg, (t - 0.62) / 0.38);
                c = sq_mix(TH.bg, c, 0.55);
            }
            p[0] = GetBValue(c); p[1] = GetGValue(c); p[2] = GetRValue(c); p[3] = 255;
        }
    }
    mem = CreateCompatibleDC(hdc);
    old = (HBITMAP)SelectObject(mem, g_hairBmp);
    BitBlt(hdc, 0, S(1), w, 1, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
}

static void draw_header(HDC hdc, int w)
{
    RECT hr, tr;
    int hh = S(HEADER_H_BASE);
    int ic = S(30), ix = S(16), iy = (hh - ic) / 2;
    int bs = S(30), gap = S(6);
    wchar_t cnt[64];
    SIZE sz;
    int chipW, chipH, chipX, chipR, titleW;

    hr.left = 0; hr.top = 0; hr.right = w; hr.bottom = hh;
    if (!g_glassSurfaces) FillRect(hdc, &hr, gc_brush(TH.bg));
    hline(hdc, 0, w, hh - 1, TH.sep);

    /* 应用图标 —— 设计稿 .app-ic：accent→accent2 对角渐变连续曲率方块 + 白色剪贴板 */
    draw_logo(hdc, ix, iy, ic);

    /* 右侧两个按钮：设置（三点）+ 关闭（叉） */
    g_rectClose.right  = w - S(12);
    g_rectClose.left   = g_rectClose.right - bs;
    g_rectClose.top    = (hh - bs) / 2;
    g_rectClose.bottom = g_rectClose.top + bs;

    g_rectMore.right   = g_rectClose.left - gap;
    g_rectMore.left    = g_rectMore.right - bs;
    g_rectMore.top     = g_rectClose.top;
    g_rectMore.bottom  = g_rectClose.bottom;

    /* 常驻按钮（图钉）：设计稿 .ib#bPin，排在三点左边 */
    g_rectPin.right    = g_rectMore.left - gap;
    g_rectPin.left     = g_rectPin.right - bs;
    g_rectPin.top      = g_rectMore.top;
    g_rectPin.bottom   = g_rectMore.bottom;

    /* 标题（.hdr-t 16px/600），紧跟图标 gap 10 */
    SelectObject(hdc, g_fontTitle);
    SetTextColor(hdc, TH.text);
    SetBkMode(hdc, TRANSPARENT);
    tr.left = ix + ic + S(10);
    tr.right = w - S(120);
    tr.top = 0; tr.bottom = hh;
    DrawTextW(hdc, APP_NAME, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    GetTextExtentPoint32W(hdc, APP_NAME, (int)wcslen(APP_NAME), &sz);
    titleW = sz.cx;

    /* 计数胶囊：设计稿 .cnt 贴在标题右边 gap 10，不在右侧 */
    _snwprintf(cnt, 64, L"%d 条", g_count);
    SelectObject(hdc, g_fontSub);
    GetTextExtentPoint32W(hdc, cnt, (int)wcslen(cnt), &sz);
    chipH = S(22);
    chipW = sz.cx + S(18);
    chipX = ix + ic + S(10) + titleW + S(10);
    chipR = chipX + chipW;
    round_rect(hdc, chipX, (hh - chipH) / 2, chipW, chipH, chipH / 2,
               TH.accentSoft, TH.accentSoft);
    SetTextColor(hdc, TH.accent);
    tr.left = chipX; tr.right = chipR;
    tr.top = 0; tr.bottom = hh;
    DrawTextW(hdc, cnt, -1, &tr, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);

    /* 关闭按钮（.ib.close:hover = 危险色实底 + 反色叉），背景/颜色都走 160ms 过渡 */
    {
        float cv = g_hfClose.v;
        int cx = (g_rectClose.left + g_rectClose.right) / 2;
        int cy = (g_rectClose.top + g_rectClose.bottom) / 2;
        if (cv > 0.01f) {
            COLORREF bg = sq_mix(TH.bg, TH.danger, cv);
            round_rect(hdc, g_rectClose.left, g_rectClose.top, bs, bs, S(8), bg, bg);
        }
        st_icon(hdc, IC_X, cx - S(15) / 2, cy - S(15) / 2, S(15),
                sq_mix(TH.sub, best_on(TH.danger), cv));
    }

    /* 设置按钮（三点） */
    {
        float mv = g_hfMore.v;
        int cx = (g_rectMore.left + g_rectMore.right) / 2;
        int cy = (g_rectMore.top + g_rectMore.bottom) / 2;
        int rr = maxi(1, S(2));
        int k;
        COLORREF c = sq_mix(TH.sub, TH.text, mv);
        if (mv > 0.01f) {
            COLORREF bg = sq_mix(TH.bg, TH.hover, mv);
            round_rect(hdc, g_rectMore.left, g_rectMore.top, bs, bs, S(8), bg, bg);
        }
        for (k = -1; k <= 1; k++)
            sq_dot(hdc, cx + k * S(7), cy, rr, c);
    }

    /* 常驻按钮：on = accentSoft 底 + accent 图钉（.ib.on 优先于 :hover） */
    {
        float pv = g_hfPin.v;
        if (g_pinned) {
            round_rect(hdc, g_rectPin.left, g_rectPin.top, bs, bs, S(9),
                       TH.accentSoft, TH.accentSoft);
        } else if (pv > 0.01f) {
            COLORREF bg = sq_mix(TH.bg, TH.hover, pv);
            round_rect(hdc, g_rectPin.left, g_rectPin.top, bs, bs, S(9), bg, bg);
        }
        st_icon(hdc, IC_PIN,
                g_rectPin.left + (bs - S(15)) / 2, g_rectPin.top + (bs - S(15)) / 2,
                S(15), g_pinned ? TH.accent : sq_mix(TH.sub, TH.text, pv));
    }
}

/* ======================= 绘制：搜索框 ======================= */

static void draw_search(HDC hdc)
{
    int x = SEARCH_X(), y = SEARCH_Y(), w = SEARCH_W(), h = SEARCH_H();
    int cx = x + S(20), cy = y + h / 2, r = S(6);
    int focused = (g_edit && GetFocus() == g_edit);
    RECT ph, clr;
    int textR;

    /* 聚焦时不能填 TH.bg —— 那正是标题栏的底色，框会「陷」进背景里看不出边界。
       两种状态统一填 TH.search，靠描边区分（聚焦蓝 / 常态灰）。 */
    round_rect(hdc, x, y, w, h, S(11), TH.search,
               focused ? TH.accent : TH.border);

    /* 放大镜：圆 + 手柄 */
    {
        HBRUSH ob = (HBRUSH)SelectObject(hdc, GetStockObject(NULL_BRUSH));
        HPEN op = (HPEN)SelectObject(hdc, gc_pen(focused ? TH.accent : TH.sub2));
        Ellipse(hdc, cx - r, cy - r, cx + r, cy + r);
        MoveToEx(hdc, cx + r - S(1), cy + r - S(1), NULL);
        LineTo(hdc, cx + r + S(3), cy + r + S(3));
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
    }

    /* 清除按钮（有内容时才出现） */
    g_rectSearchClear.left = g_rectSearchClear.right = 0;
    if (g_search[0]) {
        int bs = S(19);
        clr.left = x + w - S(10) - bs;
        clr.right = clr.left + bs;
        clr.top = cy - bs / 2;
        clr.bottom = clr.top + bs;
        g_rectSearchClear = clr;
        if (g_searchClearHover)
            round_rect(hdc, clr.left, clr.top, bs, bs, bs / 2, TH.hover, TH.hover);
        {
            int px = (clr.left + clr.right) / 2, py = (clr.top + clr.bottom) / 2;
            int d = S(4);
            HPEN op = (HPEN)SelectObject(hdc, gc_pen(g_searchClearHover ? TH.text : TH.sub2));
            MoveToEx(hdc, px - d, py - d, NULL); LineTo(hdc, px + d, py + d);
            MoveToEx(hdc, px - d, py + d, NULL); LineTo(hdc, px + d, py - d);
            SelectObject(hdc, op);
        }
        /* 命中胶囊（.hits）：搜索框内、清除按钮左边，pane 底 + sub 字 */
        {
            wchar_t hb[32];
            SIZE hs;
            int hw, hh2 = S(19), hx;
            _snwprintf(hb, 32, L"%d 命中", g_viewCount);
            SelectObject(hdc, g_fontMicro);
            GetTextExtentPoint32W(hdc, hb, (int)wcslen(hb), &hs);
            hw = hs.cx + S(14);
            hx = clr.left - S(9) - hw;
            round_rect(hdc, hx, cy - hh2 / 2, hw, hh2, hh2 / 2, TH.pane, TH.pane);
            SetTextColor(hdc, TH.sub);
            {
                RECT t = {hx, cy - hh2 / 2, hx + hw, cy + hh2 / 2};
                DrawTextW(hdc, hb, -1, &t, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
            }
            textR = hx - S(9);
        }
    } else {
        textR = x + w - S(12);
    }

    ph.left = SEARCH_TX();
    ph.right = textR;
    ph.top = y; ph.bottom = y + h;
    SelectObject(hdc, g_fontBody);
    SetBkMode(hdc, TRANSPARENT);
    if (g_search[0]) {
        SetTextColor(hdc, TH.text);
        DrawTextW(hdc, g_search, -1, &ph, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    } else {
        SetTextColor(hdc, TH.sub2);
        DrawTextW(hdc, L"搜索历史记录…", -1, &ph, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }

    /* 插入符（自绘竖线，位置 = 文字左边界 + 插入点之前那一段的宽度） */
    if (focused && g_caretOn) {
        DWORD sel = (DWORD)SendMessageW(g_edit, EM_GETSEL, 0, 0);
        int caret = (int)LOWORD(sel);
        int tlen = (int)wcslen(g_search);
        int ccx, ccy, hh, pw, half;
        SIZE sz;
        TEXTMETRICW tm;
        if (caret < 0) caret = 0;
        if (caret > tlen) caret = tlen;
        if (caret > 0) GetTextExtentPoint32W(hdc, g_search, caret, &sz);
        else sz.cx = 0;
        GetTextMetricsW(hdc, &tm);
        pw = maxi(1, S(1));
        ccx = ph.left + sz.cx;
        if (ccx > ph.right - pw) ccx = ph.right - pw;
        ccy = y + h / 2;
        hh = tm.tmHeight / 2;
        half = S(6);
        if (hh < half) hh = half;
        {
            HPEN op = (HPEN)SelectObject(hdc, gc_pen(TH.accent));
            MoveToEx(hdc, ccx, ccy - hh, NULL);
            LineTo(hdc, ccx, ccy + hh);
            SelectObject(hdc, op);
        }
    }
}

/* ======================= 绘制：左栏筛选条 ======================= */

static void draw_filterbar(HDC hdc)
{
    int x = S(16), y = MAIN_TOP() + S(7), h = S(26), i;
    const int *counts = g_filterCount;   /* build_view 里一次算好，绘制不再重扫 */

    for (i = 0; i < 6; i++) {
        const wchar_t *nm = (i == 0) ? L"全部" : kind_name(i - 1);
        COLORREF col = (i == 0) ? TH.accent : kind_color(i - 1);
        wchar_t num[16];
        SIZE szL, szN;
        int cw, tx, on = (g_filter == i);
        float hv = (g_filterHover == i) ? g_hfFilter.v
                 : (i == g_hfFiltOldIdx ? g_hfFilterOld.v : 0.0f);
        COLORREF fill, stroke, labCol, numCol;

        _snwprintf(num, 16, L"%d", counts[i]);
        SelectObject(hdc, g_fontSub);
        GetTextExtentPoint32W(hdc, nm, (int)wcslen(nm), &szL);
        SelectObject(hdc, g_fontMonoSm);
        GetTextExtentPoint32W(hdc, num, (int)wcslen(num), &szN);
        cw = S(7) + szL.cx + S(4) + szN.cx + S(7);

        g_rectFilter[i].left = x;
        g_rectFilter[i].right = x + cw;
        g_rectFilter[i].top = y;
        g_rectFilter[i].bottom = y + h;

        if (on) {
            fill = col; stroke = col; labCol = best_on(col);
            numCol = sq_mix(col, labCol, 0.78);
        } else if (hv > 0.01f) {
            fill = sq_mix(TH.card, TH.hover, hv);
            stroke = TH.border;
            labCol = sq_mix(TH.sub, TH.text, hv);
            numCol = sq_mix(fill, col, 0.78);
        } else {
            fill = TH.card; stroke = TH.border; labCol = TH.sub;
            numCol = sq_mix(fill, col, 0.78);
        }
        round_rect(hdc, x, y, cw, h, S(7), fill, stroke);

        SetBkMode(hdc, TRANSPARENT);
        tx = x + S(7);
        {
            RECT t = g_rectFilter[i];
            t.left = tx; t.right = tx + szL.cx;
            SelectObject(hdc, g_fontSub);
            SetTextColor(hdc, labCol);
            DrawTextW(hdc, nm, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
        {
            RECT t = g_rectFilter[i];
            t.left = tx + szL.cx + S(4); t.right = t.left + szN.cx;
            SelectObject(hdc, g_fontMonoSm);
            SetTextColor(hdc, numCol);
            DrawTextW(hdc, num, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
        x += cw + S(5);
    }
}

/* ======================= 绘制：左栏列表 ======================= */

/* 行首徽标：图片走缩略图，其余画一个圆角方块 + 类型图形 */
static void draw_badge(HDC hdc, const RECT *b, Item *it, int kind)
{
    COLORREF c = kind_color(kind);
    int w = b->right - b->left, h = b->bottom - b->top;

    if (it->type == ITEM_IMAGE) {
        if (!it->thumb) it->thumb = make_thumb(it, w);
        if (it->thumb) {
            int saved = SaveDC(hdc);
            HRGN rr = sq_rgn(w, h, S(9), SQ_SMOOTH);
            OffsetRgn(rr, b->left, b->top);
            HDC mem = CreateCompatibleDC(hdc);
            HBITMAP oldb = (HBITMAP)SelectObject(mem, it->thumb);
            ExtSelectClipRgn(hdc, rr, RGN_AND);
            BitBlt(hdc, b->left, b->top, w, h, mem, 0, 0, SRCCOPY);
            SelectObject(mem, oldb);
            DeleteDC(mem);
            DeleteObject(rr);
            RestoreDC(hdc, saved);
            return;
        }
        round_rect(hdc, b->left, b->top, w, h, S(9), TH.accentSoft, TH.border);
        SelectObject(hdc, g_fontSub);
        SetTextColor(hdc, TH.accent);
        SetBkMode(hdc, TRANSPARENT);
        {
            RECT t = *b;
            DrawTextW(hdc, L"图", -1, &t, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        }
        return;
    }

    /* 底色 = 类型色淡底（深色混到 pane、浅色混到 card，10%），同设计稿 --ksoft */
    {
        COLORREF tint = kind_soft(kind);
        round_rect(hdc, b->left, b->top, w, h, S(9), tint, tint);
    }
    {
        int cx = (b->left + b->right) / 2, cy = (b->top + b->bottom) / 2;
        int id = kind == KIND_LINK ? IC_LINK : kind == KIND_PATH ? IC_PATH :
                 kind == KIND_NUM  ? IC_NUM  : IC_TEXT;
        st_icon(hdc, id, cx - S(15) / 2, cy - S(15) / 2, S(15), c);
    }
}

static void draw_list(HDC hdc, RECT *lr)
{
    int y, i, ch, viewH, maxScroll;
    HRGN rgn;

    ch = content_height();
    viewH = lr->bottom - lr->top;
    maxScroll = maxi(0, ch - viewH);
    if (g_scroll > maxScroll) g_scroll = maxScroll;
    if (g_scroll < 0) g_scroll = 0;

    rgn = CreateRectRgn(lr->left, lr->top, lr->right, lr->bottom);
    SelectClipRgn(hdc, rgn);

    /* GDI+ 不继承 HDC 裁剪区：列表内所有抗锯齿表面手动套上同一个矩形，
       否则滚动到边界外的行会画到搜索框/底栏上 */
    g_gpClip = *lr;
    g_gpClipOn = 1;

    /* 时间轴脊：1px 竖线贯穿列表，脊点逐行画在它上面（同设计稿 .spine） */
    {
        int sx = lr->left + S(11);
        HPEN op = (HPEN)SelectObject(hdc, gc_pen(TH.sep));
        MoveToEx(hdc, sx, lr->top, NULL);
        LineTo(hdc, sx, lr->bottom);
        SelectObject(hdc, op);
    }

    g_rectQcopy.left = g_rectQcopy.right = 0;

    /* 只画可见的那几行：内容坐标二分出首行，向下画到视口底部为止。
       原来 800 条要全部迭代一遍，滚到哪都一样慢。 */
    {
        int lo = 0, hi = g_viewCount - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (g_rowY[mid] + ROW_H() <= g_scroll) lo = mid + 1;
            else hi = mid - 1;
        }
        i = lo > 0 ? lo - 1 : 0;      /* 多退一行：它的分组标题可能还露在视口里 */
    }

    for (; i < g_viewCount; i++) {
        Item *it = &g_items[g_view[i]];
        int rowTop = lr->top - g_scroll + g_rowY[i];
        int kind = item_kind(it);
        int hovered = (g_hover == i);
        float hv = hovered ? g_hfRow.v : (i == g_hfRowOldIdx ? g_hfRowOld.v : 0.0f);
        int selected = (g_sel == g_view[i]);
        RECT ir, bd, l1, l2;

        if (rowTop >= lr->bottom) break;
        y = rowTop - (group_start(i) ? GROUP_H() : 0);

        /* 日期分组标题 */
        if (group_start(i)) {
            if (y + GROUP_H() >= lr->top && y <= lr->bottom) {
                RECT gr;
                wchar_t dn[48], cn[24];
                SIZE sz, szC;
                int cnt = 0, jj, lineL, lineR, cyc = y + GROUP_H() / 2;
                for (jj = i; jj < g_viewCount && g_viewDay[jj] == g_viewDay[i]; jj++) cnt++;
                _snwprintf(cn, 24, L"%d 条", cnt);
                gr.left = lr->left + S(22);
                gr.top = y;
                gr.bottom = y + GROUP_H();
                gr.right = lr->right - S(16);
                SetBkMode(hdc, TRANSPARENT);
                day_label(g_viewDay[i], dn, 48);
                SelectObject(hdc, g_fontSub);
                GetTextExtentPoint32W(hdc, dn, (int)wcslen(dn), &sz);
                SelectObject(hdc, g_fontMonoSm);
                GetTextExtentPoint32W(hdc, cn, (int)wcslen(cn), &szC);
                /* 右端条数：小号等宽，sub2 按 .8 不透明度压到 pane 上 */
                {
                    RECT t = gr;
                    t.left = gr.right - szC.cx;
                    SetTextColor(hdc, sq_mix(TH.pane, TH.sub2, 0.8));
                    DrawTextW(hdc, cn, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                }
                /* 左端日期标签 */
                SelectObject(hdc, g_fontSub);
                SetTextColor(hdc, TH.sub2);
                {
                    RECT t = gr;
                    t.right = t.left + sz.cx;
                    DrawTextW(hdc, dn, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                }
                /* 中间装饰横线：留不出空档就不画，免得压字 */
                lineL = gr.left + sz.cx + S(8);
                lineR = gr.right - szC.cx - S(8);
                if (lineL < lineR) hline(hdc, lineL, lineR, cyc, TH.border);
                /* 脊上短横 tick（.ghead::before） */
                hline(hdc, lr->left + S(8), lr->left + S(15), cyc, TH.sep);
            }
            y += GROUP_H();
        }

        if (y + ROW_H() < lr->top || y > lr->bottom) continue;

        ir.left   = lr->left + S(22);
        ir.right  = lr->right - S(8);
        ir.top    = y + S(2);
        ir.bottom = y + ROW_H() - S(2);

        if (selected) {
            /* 设计稿：选中行 = accentSoft 底 + 左侧 3px 强调条。
               旧版是整行 selA->selB 渐变，视觉噪音太大，压过了正文。 */
            round_rect(hdc, ir.left, ir.top, ir.right - ir.left, ir.bottom - ir.top,
                       S(10), TH.accentSoft, TH.accentSoft);
            {
                int bh = (ir.bottom - ir.top) - S(16);
                if (bh > S(8))
                    round_rect(hdc, ir.left, ir.top + S(8), maxi(3, S(3)), bh, S(2),
                               TH.accent, TH.accent);
            }
        } else if (hv > 0.01f) {
            COLORREF hb = sq_mix(TH.pane, TH.hover, hv);
            round_rect(hdc, ir.left, ir.top, ir.right - ir.left, ir.bottom - ir.top,
                       S(10), hb, hb);
        }

        /* 时间轴脊点：默认半透明类型色，悬停更实，选中实心 + pane/kind 双环 */
        {
            int cx = lr->left + S(11), cy = (ir.top + ir.bottom) / 2;
            COLORREF kc = kind_color(kind);
            if (selected) {
                sq_dot(hdc, cx, cy, S(7), kc);
                sq_dot(hdc, cx, cy, S(6), TH.pane);
                sq_dot(hdc, cx, cy, S(3), kc);
            } else {
                sq_dot(hdc, cx, cy, S(3), sq_mix(TH.pane, kc, hovered ? 0.95 : 0.5));
            }
        }

        bd.left = ir.left + S(9);
        bd.top = ir.top + ((ir.bottom - ir.top) - BADGE()) / 2;
        bd.right = bd.left + BADGE();
        bd.bottom = bd.top + BADGE();
        draw_badge(hdc, &bd, it, kind);

        l1.left = bd.right + S(10);
        l1.right = ir.right - (hovered ? S(36) : S(10));
        l1.top = ir.top + S(8);
        l1.bottom = l1.top + g_lineH;
        l2 = l1;
        l2.top += g_lineH;
        l2.bottom += g_lineH;

        {
            COLORREF selMid = sq_mix(TH.selA, TH.selB, 0.5);
            COLORREF onsel  = best_on(selMid);
            COLORREF l1Col  = selected ? onsel : TH.text;
            COLORREF knCol  = selected ? sq_mix(selMid, kind_color(kind), 0.76) : kind_color(kind);
            COLORREF tmCol  = selected ? sq_mix(selMid, onsel, 0.76) : TH.sub2;
            COLORREF spCol  = selected ? sq_mix(selMid, onsel, 0.38)
                                       : sq_mix(hovered ? TH.hover : TH.pane, TH.sub2, 0.5);
            wchar_t line[512];

            if (it->type == ITEM_IMAGE) {
                wchar_t szb[48];
                fmt_size(it->len, szb, 48);
                _snwprintf(line, 512, L"图片  %d × %d  ·  %s", it->tw, it->th, szb);
            } else {
                make_preview((const wchar_t *)it->data, line, 512);
            }
            SelectObject(hdc, g_fontBody);
            SetBkMode(hdc, TRANSPARENT);
            {
                const wchar_t *m = (g_search[0] && it->type != ITEM_IMAGE)
                                   ? wcsistr(line, g_search) : NULL;
                if (!m) {
                    SetTextColor(hdc, l1Col);
                    DrawTextW(hdc, line, -1, &l1, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                } else {
                    /* 搜索命中高亮：同设计稿 mark（强调色 + 2px 淡底下划线） */
                    int pos = (int)(m - line), ml = (int)wcslen(g_search);
                    COLORREF mc = selected ? onsel : TH.accent;
                    COLORREF uc = selected ? TH.accent : TH.accentSoft;
                    SIZE s0, s1;
                    int w0, w1, xcur = l1.left, rem = l1.right - l1.left;
                    RECT t;
                    GetTextExtentPoint32W(hdc, line, pos, &s0);
                    GetTextExtentPoint32W(hdc, line + pos, ml, &s1);
                    w0 = s0.cx; w1 = s1.cx;
                    t = l1; t.left = xcur; SetTextColor(hdc, l1Col);
                    DrawTextW(hdc, line, pos, &t, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                    if (w0 < rem) {
                        xcur += w0; rem -= w0;
                        t = l1; t.left = xcur; SetTextColor(hdc, mc);
                        DrawTextW(hdc, line + pos, ml, &t, DT_SINGLELINE | DT_NOPREFIX);
                        {
                            RECT ul;
                            ul.left = xcur; ul.right = xcur + w1;
                            ul.top = l1.bottom - S(4); ul.bottom = l1.bottom - S(2);
                            FillRect(hdc, &ul, gc_brush(uc));
                        }
                        if (w1 < rem) {
                            xcur += w1;
                            t = l1; t.left = xcur; SetTextColor(hdc, l1Col);
                            DrawTextW(hdc, line + pos + ml, -1, &t,
                                      DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                        }
                    }
                }
            }

            /* 第二行：类型名（类型色）· 时间（小号等宽），同设计稿 .kn / .sp / .tm */
            {
                wchar_t tbuf[64];
                const wchar_t *kn = kind_name(kind);
                SIZE sk, ss;
                int x2 = l2.left;
                fmt_time(it->ft, tbuf, 64);
                SelectObject(hdc, g_fontSub);
                GetTextExtentPoint32W(hdc, kn, (int)wcslen(kn), &sk);
                GetTextExtentPoint32W(hdc, L"·", 1, &ss);
                SetTextColor(hdc, knCol);
                {
                    RECT t = l2; t.right = x2 + sk.cx;
                    DrawTextW(hdc, kn, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                }
                x2 += sk.cx + S(5);
                SetTextColor(hdc, spCol);
                {
                    RECT t = l2; t.left = x2; t.right = x2 + ss.cx;
                    DrawTextW(hdc, L"·", -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                }
                x2 += ss.cx + S(5);
                SelectObject(hdc, g_fontMonoSm);
                SetTextColor(hdc, tmCol);
                {
                    SIZE st2;
                    RECT t = l2; t.left = x2;
                    GetTextExtentPoint32W(hdc, tbuf, (int)wcslen(tbuf), &st2);
                    DrawTextW(hdc, tbuf, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                    /* 来源应用（设计稿新增）：时间后面跟一个来源程序名 */
                    {
                        const wchar_t *sn = src_lookup(it->ft);
                        if (sn && sn[0]) {
                            int sx = x2 + st2.cx + S(5);
                            if (sx < l2.right - S(8)) {
                                SIZE ss2;
                                RECT t2 = l2; t2.left = sx;
                                GetTextExtentPoint32W(hdc, L"·", 1, &ss2);
                                SetTextColor(hdc, spCol);
                                t2.right = sx + ss2.cx;
                                DrawTextW(hdc, L"·", -1, &t2, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                                sx += ss2.cx + S(5);
                                SetTextColor(hdc, spCol);
                                t2.left = sx; t2.right = l2.right - S(4);
                                DrawTextW(hdc, sn, -1, &t2,
                                          DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
                            }
                        }
                    }
                }
            }
        }

        /* 行内快速复制（.qcopy）：仅悬停行显示；hover 时 accentSoft 底 + accent 描边 */
        if (hovered) {
            int qw = S(26);
            int qx = ir.right - S(6) - qw;
            int qy = (ir.top + ir.bottom) / 2 - qw / 2;
            g_rectQcopy.left = qx; g_rectQcopy.right = qx + qw;
            g_rectQcopy.top = qy; g_rectQcopy.bottom = qy + qw;
            if (g_qcopyHover)
                round_rect(hdc, qx, qy, qw, qw, S(8), TH.accentSoft, TH.accent);
            else
                round_rect_line(hdc, qx, qy, qw, qw, S(8), TH.border);
            st_icon(hdc, IC_COPY, qx + (qw - S(12)) / 2, qy + (qw - S(12)) / 2,
                    S(12), g_qcopyHover ? TH.accent : TH.sub);
        }

    }

    SelectClipRgn(hdc, NULL);
    DeleteObject(rgn);
    g_gpClipOn = 0;

    /* 滚动条：细圆角，只在需要时出现；悬停/拖拽变 accent（同设计稿 .sb-th） */
    g_rectSbTh.left = g_rectSbTh.right = 0;
    g_rectSbTrack.left = g_rectSbTrack.right = 0;
    if (ch > viewH) {
        int sbw = S(5);
        int trackTop = lr->top + S(2);
        int trackH = viewH - S(4);
        int thumbH = maxi(S(24), (int)((long long)trackH * viewH / ch));
        int thumbTop = trackTop + (int)((long long)(trackH - thumbH) * g_scroll / maxi(1, maxScroll));
        COLORREF sc = (g_sbDrag || g_sbHover) ? TH.accent : TH.scroll;
        g_rectSbTrack.left = lr->right - sbw - S(3);
        g_rectSbTrack.right = g_rectSbTrack.left + sbw;
        g_rectSbTrack.top = trackTop;
        g_rectSbTrack.bottom = trackTop + trackH;
        g_rectSbTh.left = g_rectSbTrack.left;
        g_rectSbTh.right = g_rectSbTrack.right;
        g_rectSbTh.top = thumbTop;
        g_rectSbTh.bottom = thumbTop + thumbH;
        round_rect(hdc, g_rectSbTh.left, thumbTop, sbw, thumbH, sbw / 2, sc, sc);
    }
}

/* ======================= 绘制：底栏 / 空状态 ======================= */

static void draw_footer(HDC hdc, int w, int h)
{
    RECT br, tr;
    wchar_t buf[160], sb[48], st[64];
    int bh = S(28), bw = S(84);
    int storeX = S(16), storeW = S(132);
    int cy, storeTop, barTop, barH = S(5), j;
    const long long *per = g_kindBytes;          /* 增删时维护好的分类型字节数 */
    long long tot = g_totalBytes;
    const long long CAP = 64LL * 1048576;

    br.left = 0; br.top = h - S(BOTTOM_H_BASE); br.right = w; br.bottom = h;
    if (g_glassSurfaces)
        sq_rect_a(hdc, 0, br.top, w, br.bottom - br.top, TH.bg, 190);
    else
        FillRect(hdc, &br, gc_brush(TH.bg));
    hline(hdc, 0, w, br.top, TH.sep);
    SetBkMode(hdc, TRANSPARENT);

    /* 左侧存储计量：标题行 + 5px 分段胶囊条，分母固定 64MB（同设计稿 .store） */
    cy = br.top + S(BOTTOM_H_BASE) / 2;
    storeTop = cy - S(11);
    barTop = storeTop + S(12) + S(4);
    {
        SIZE szl;
        fmt_size(tot, sb, 48);
        _snwprintf(st, 64, L"%s / 64 MB", sb);
        SelectObject(hdc, g_fontSub);
        GetTextExtentPoint32W(hdc, L"存储", 2, &szl);
        SetTextColor(hdc, TH.sub2);
        {
            RECT t; t.left = storeX; t.right = storeX + szl.cx;
            t.top = storeTop; t.bottom = storeTop + S(12);
            DrawTextW(hdc, L"存储", -1, &t, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
        SelectObject(hdc, g_fontMonoSm);
        SetTextColor(hdc, TH.sub);
        {
            RECT t; t.left = storeX + szl.cx + S(5); t.right = storeX + storeW;
            t.top = storeTop; t.bottom = storeTop + S(12);
            DrawTextW(hdc, st, -1, &t, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }
    {
        int sx = storeX, saved = SaveDC(hdc);
        HRGN pill = sq_rgn(storeW, barH, barH / 2, SQ_SMOOTH);
        RECT bg;
        OffsetRgn(pill, storeX, barTop);
        ExtSelectClipRgn(hdc, pill, RGN_AND);
        bg.left = storeX; bg.top = barTop; bg.right = storeX + storeW; bg.bottom = barTop + barH;
        FillRect(hdc, &bg, gc_brush(TH.pane));
        for (j = 0; j < 5; j++) {
            int sw = (int)(per[j] * storeW / CAP);
            RECT sg;
            if (sw <= 0) continue;
            sg.left = sx; sg.right = sx + sw; sg.top = barTop; sg.bottom = barTop + barH;
            FillRect(hdc, &sg, gc_brush(kind_color(j)));
            sx += sw + S(1);
        }
        RestoreDC(hdc, saved);
        DeleteObject(pill);
    }

    /* 中部摘要：共 N 条 · 占用 X */
    fmt_size(tot, sb, 48);
    _snwprintf(buf, 160, L"共 %d 条 · 占用 %s", g_count, sb);
    tr.left = storeX + storeW + S(12);
    tr.right = w - S(14) - bw - S(12);
    tr.top = br.top; tr.bottom = br.bottom;
    SetTextColor(hdc, TH.sub2);
    SelectObject(hdc, g_fontSub);
    DrawTextW(hdc, buf, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);

    /* 右侧清空按钮：常态 card 底 / border 描边，悬停实心 danger + 自适应文字 */
    g_btnClear.left   = w - S(14) - bw;
    g_btnClear.right  = w - S(14);
    g_btnClear.top    = br.top + (S(BOTTOM_H_BASE) - bh) / 2;
    g_btnClear.bottom = g_btnClear.top + bh;
    {
        float cv = g_hfClear.v;
        COLORREF cf = sq_mix(TH.card, TH.danger, cv);
        COLORREF cb = sq_mix(TH.border, TH.danger, cv);
        round_rect(hdc, g_btnClear.left, g_btnClear.top, bw, bh, bh / 2, cf, cb);
        SetTextColor(hdc, sq_mix(TH.sub, best_on(TH.danger), cv));
    }
    DrawTextW(hdc, L"清空全部", -1, &g_btnClear,
              DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
}

static void draw_empty(HDC hdc, RECT *lr, int filtered)
{
    int cx = (lr->left + lr->right) / 2;
    int cy = (lr->top + lr->bottom) / 2 - S(16);
    RECT tr;

    /* 空状态也保留时间轴脊（同设计稿 renderList 空分支仍画 .spine） */
    {
        int sx = lr->left + S(11);
        HPEN op = (HPEN)SelectObject(hdc, gc_pen(TH.sep));
        MoveToEx(hdc, sx, lr->top, NULL);
        LineTo(hdc, sx, lr->bottom);
        SelectObject(hdc, op);
    }

    {
        int w = S(50), h = S(58);
        int x = cx - w / 2, y = cy - h / 2;
        RECT bar;
        HBRUSH b = gc_brush(TH.border);
        round_rect(hdc, x, y + S(6), w, h - S(6), S(9), TH.pane, TH.border);
        round_rect(hdc, cx - S(10), y, S(20), S(13), S(5), TH.pane, TH.border);
        bar.left = x + S(12); bar.right = x + w - S(12);
        bar.top = y + S(25); bar.bottom = bar.top + maxi(1, S(3)); FillRect(hdc, &bar, b);
        bar.top = y + S(35); bar.bottom = bar.top + maxi(1, S(3)); FillRect(hdc, &bar, b);
        bar.right = x + S(12) + S(16); bar.top = y + S(45); bar.bottom = bar.top + maxi(1, S(3));
        FillRect(hdc, &bar, b);
    }

    tr.left = lr->left + S(16);
    tr.right = lr->right - S(16);
    tr.top = cy + S(44);
    tr.bottom = lr->bottom;
    SetTextColor(hdc, TH.sub2);
    SetBkMode(hdc, TRANSPARENT);
    SelectObject(hdc, g_fontSub);
    if (filtered)
        DrawTextW(hdc, L"没有匹配的记录", -1, &tr,
                  DT_CENTER | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
    else
        DrawTextW(hdc, L"还没有记录\n复制文字或图片后会自动出现在这里", -1, &tr,
                  DT_CENTER | DT_TOP | DT_NOPREFIX);
}

/* ======================= 绘制：右栏预览 ======================= */

/* 2x2 元信息网格 */
static void draw_meta_grid(HDC hdc, int x, int y, int w,
                           const wchar_t *l1, const wchar_t *v1,
                           const wchar_t *l2, const wchar_t *v2,
                           const wchar_t *l3, const wchar_t *v3,
                           const wchar_t *l4, const wchar_t *v4)
{
    const wchar_t *lb[4], *vl[4];
    int cw, chh = S(42), gap = S(7), i;
    RECT c;

    lb[0] = l1; vl[0] = v1; lb[1] = l2; vl[1] = v2;
    lb[2] = l3; vl[2] = v3; lb[3] = l4; vl[3] = v4;
    cw = (w - gap) / 2;

    for (i = 0; i < 4; i++) {
        c.left = x + (i % 2) * (cw + gap);
        c.right = c.left + cw;
        c.top = y + (i / 2) * (chh + gap);
        c.bottom = c.top + chh;
        round_rect(hdc, c.left, c.top, cw, chh, S(9), TH.pvCard, TH.pvBorder);
        SetBkMode(hdc, TRANSPARENT);
        {
            RECT t = c;
            t.left += S(10); t.right -= S(8);
            t.top = c.top + S(6); t.bottom = t.top + S(14);
            SelectObject(hdc, g_fontTiny);
            SetTextColor(hdc, TH.sub2);
            DrawTextW(hdc, lb[i], -1, &t, DT_SINGLELINE | DT_LEFT | DT_NOPREFIX);
        }
        {
            RECT t = c;
            t.left += S(10); t.right -= S(8);
            t.top = c.top + S(22); t.bottom = c.bottom - S(5);
            SelectObject(hdc, g_fontBody);
            SetTextColor(hdc, TH.text);
            DrawTextW(hdc, vl[i], -1, &t,
                      DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
    }
}

/* 把 DIB 等比缩放居中画进 r（图片预览用，不走缩略图缓存） */
static void draw_dib_fit(HDC hdc, Item *it, const RECT *r)
{
    BITMAPINFOHEADER *bh;
    int off, iw, ih, dw, dh, dx, dy;
    RECT f = *r;

    if (it->type != ITEM_IMAGE || it->len < (int)sizeof(BITMAPINFOHEADER)) return;
    bh = (BITMAPINFOHEADER *)it->data;
    iw = bh->biWidth;
    ih = bh->biHeight < 0 ? -bh->biHeight : bh->biHeight;
    if (iw <= 0 || ih <= 0) return;
    off = dib_pixel_offset(bh, it->len);
    if (off < 0) return;

    FillRect(hdc, &f, gc_brush(TH.hover));
    dw = f.right - f.left;
    dh = f.bottom - f.top;
    if ((long long)iw * dh > (long long)ih * dw) dh = maxi(1, dw * ih / iw);
    else                                         dw = maxi(1, dh * iw / ih);
    dx = f.left + ((f.right - f.left) - dw) / 2;
    dy = f.top + ((f.bottom - f.top) - dh) / 2;

    SetStretchBltMode(hdc, HALFTONE);
    SetBrushOrgEx(hdc, 0, 0, NULL);
    StretchDIBits(hdc, dx, dy, dw, dh, 0, 0, iw, ih, it->data + off,
                  (BITMAPINFO *)bh, DIB_RGB_COLORS, SRCCOPY);
}

/* 画一个圆角矩形的渐变底（主按钮用） */
static void round_rect_grad(HDC hdc, const RECT *r, COLORREF left, COLORREF right, int rad)
{
    sq_grad_h(hdc, r->left, r->top, r->right - r->left, r->bottom - r->top,
              rad, SQ_SMOOTH, left, right);
}

static void draw_preview(HDC hdc)
{
    RECT pr = pv_rect();
    int pad = PANE_PAD();
    int x = pr.left + pad;
    int w = (pr.right - pad) - x;
    int y, actH = S(34);
    int actY = pr.bottom - S(14) - actH;
    int bodyBottom = actY - S(12);
    int metaH = S(42) * 2 + S(7);
    Item *it = NULL;
    int kind = 0;

    /* 命中区每帧重算：先清空，免得上次的坐标残留下来还能被点到 */
    g_rectOpen.left = g_rectOpen.right = 0;
    g_rectImgPrev.left = g_rectImgPrev.right = 0;
    g_rectCopy.left = g_rectCopy.right = 0;
    g_rectPaste.left = g_rectPaste.right = 0;
    g_rectDel.left = g_rectDel.right = 0;

    if (!g_glassSurfaces) FillRect(hdc, &pr, gc_brush(TH.pv));
    if (g_sel >= 0 && g_sel < g_count) it = &g_items[g_sel];
    kind = it ? item_kind(it) : 0;
    /* 类型色环境光：右栏顶部 190px；玻璃模式下不铺实色渐变 */
    if (!g_glassSurfaces)
        sq_ambient(hdc, pr.left, pr.top, pr.right - pr.left, S(190),
                   it ? kind_color(kind) : TH.accent, 0.10);

    if (!it) {
        RECT t = pr;
        t.left += pad; t.right -= pad;
        t.top = (pr.top + pr.bottom) / 2 - S(12);
        t.bottom = t.top + S(24);
        SelectObject(hdc, g_fontBody);
        SetTextColor(hdc, TH.sub2);
        SetBkMode(hdc, TRANSPARENT);
        DrawTextW(hdc, L"选中左侧任意一条即可预览", -1, &t,
                  DT_SINGLELINE | DT_CENTER | DT_TOP | DT_NOPREFIX);
        return;
    }

    /* 顶部：类型胶囊 + 时间 */
    {
        RECT chip, tm;
        wchar_t kn[16], tbuf[64];
        SIZE sz;
        int cw, chh = S(22);
        _snwprintf(kn, 16, L"%s", kind_name(kind));
        SelectObject(hdc, g_fontSub);
        GetTextExtentPoint32W(hdc, kn, (int)wcslen(kn), &sz);
        cw = sz.cx + S(32);
        chip.left = x; chip.top = pr.top + S(15);
        chip.right = chip.left + cw; chip.bottom = chip.top + chh;
        /* 设计稿 .tp：类型色淡底、无描边、文字用类型色 */
        round_rect(hdc, chip.left, chip.top, cw, chh, chh / 2,
                   kind_soft(kind), kind_soft(kind));
        {
            int cx = chip.left + S(11), cy = (chip.top + chip.bottom) / 2;
            sq_dot(hdc, cx, cy, S(3), kind_color(kind));
        }
        SetTextColor(hdc, kind_color(kind));
        SetBkMode(hdc, TRANSPARENT);
        {
            RECT t = chip;
            t.left += S(19); t.right -= S(10);
            DrawTextW(hdc, kn, -1, &t, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_NOPREFIX);
        }
        fmt_time_full(it->ft, tbuf, 64);
        tm.left = chip.right; tm.right = pr.right - pad;
        tm.top = chip.top; tm.bottom = chip.bottom;
        SelectObject(hdc, g_fontMonoMd);
        SetTextColor(hdc, TH.sub2);
        DrawTextW(hdc, tbuf, -1, &tm, DT_SINGLELINE | DT_RIGHT | DT_VCENTER | DT_NOPREFIX);
    }

    y = pr.top + S(15) + S(22) + S(13);

    /* 正文 */
    if (it->type == ITEM_IMAGE) {
        int avail = bodyBottom - y - S(10) - metaH;
        int bh = mini(w * 10 / 16, S(196));
        RECT b;
        wchar_t szb[48], dimb[48], ftb[48];
        if (bh > avail) bh = maxi(S(60), avail);
        b.left = x; b.top = y; b.right = x + w; b.bottom = y + bh;
        g_rectImgPrev = b;      /* 双击这块大图 = 用照片打开看大图 */
        {
            int saved = SaveDC(hdc);
            HRGN rg = sq_rgn(b.right - b.left, b.bottom - b.top, S(11), SQ_SMOOTH);
            OffsetRgn(rg, b.left, b.top);
            SelectClipRgn(hdc, rg);
            draw_dib_fit(hdc, it, &b);
            RestoreDC(hdc, saved);
            DeleteObject(rg);
        }
        round_rect_line(hdc, b.left, b.top, b.right - b.left, b.bottom - b.top,
                        S(11), TH.pvBorder);
        fmt_size(it->len, szb, 48);
        _snwprintf(dimb, 48, L"%d × %d", it->tw, it->th);
        fmt_clock(it->ft, ftb, 48);
        draw_meta_grid(hdc, x, b.bottom + S(10), w,
                       L"尺寸", dimb,
                       L"体积", szb,
                       L"来源应用", srcNameOf(it->ft),
                       L"记录时间", ftb);
    } else {
        int avail = bodyBottom - y - S(10) - metaH;
        int need, chh;
        RECT b, t;
        wchar_t szb[48], cntb[32], ftb[48];

        b.left = x; b.top = y; b.right = x + w;
        t.left = b.left + S(13); t.right = b.right - S(13);
        t.top = b.top + S(11);
        /* 量高必须用实际绘制字体，否则量到的行高和画出来的对不上，
           卡片会矮一截、正文被二次裁成省略号 */
        SelectObject(hdc, (kind == KIND_PATH || kind == KIND_LINK) ? g_fontMono : g_fontBody);
        {
            RECT m;
            m.left = t.left; m.right = t.right; m.top = 0; m.bottom = 0;
            DrawTextW(hdc, (const wchar_t *)it->data, -1, &m,
                      DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
            need = (m.bottom - m.top) + S(22);
        }
        chh = mini(need, avail);
        if (chh < S(52)) chh = S(52);
        b.bottom = b.top + chh;

        round_rect(hdc, b.left, b.top, w, chh, S(11), TH.pvCard, TH.pvBorder);
        t.bottom = b.bottom - S(11);
        SelectObject(hdc, (kind == KIND_PATH || kind == KIND_LINK) ? g_fontMono : g_fontBody);
        SetTextColor(hdc, kind == KIND_LINK ? TH.accent : TH.text);
        SetBkMode(hdc, TRANSPARENT);
        draw_wrapped_clip(hdc, (const wchar_t *)it->data, &t, t.bottom - t.top);

        fmt_size(it->len, szb, 48);
        _snwprintf(cntb, 32, L"%d", it->chars);
        fmt_clock(it->ft, ftb, 48);
        draw_meta_grid(hdc, x, b.bottom + S(10), w,
                       L"字符数", cntb,
                       L"体积", szb,
                       L"来源应用", srcNameOf(it->ft),
                       L"记录时间", ftb);
    }

    /* 操作按钮：复制（主）+ 查看大图（图片专属）+ 删除 */
    {
        int delW  = S(46);
        int openW = (it->type == ITEM_IMAGE) ? S(84) : 0;
        int pasteW = S(84);

        g_rectDel.right  = pr.right - pad;
        g_rectDel.left   = g_rectDel.right - delW;
        g_rectDel.top    = actY;
        g_rectDel.bottom = actY + actH;

        if (openW) {
            g_rectOpen.right = g_rectDel.left - S(7);
            g_rectOpen.left  = g_rectOpen.right - openW;
        } else {
            g_rectOpen.left = g_rectOpen.right = 0;
        }
        g_rectOpen.top    = actY;
        g_rectOpen.bottom = actY + actH;

        /* 「粘贴到光标处」：复制按钮右边、（图片时）查看大图左边 */
        g_rectPaste.right = (openW ? g_rectOpen.left : g_rectDel.left) - S(7);
        g_rectPaste.left  = g_rectPaste.right - pasteW;
        g_rectPaste.top    = actY;
        g_rectPaste.bottom = actY + actH;

        g_rectCopy.left   = x;
        g_rectCopy.right  = g_rectPaste.left - S(7);
        g_rectCopy.top    = actY;
        g_rectCopy.bottom = actY + actH;

        /* 主按钮：gBtn 渐变；hover = brightness(1.12) saturate(1.1)；active 下移 1px */
        {
            float bv = g_hfCopy.v;
            COLORREF g0 = sat_bright(TH.accent, 1.0 + 0.12 * bv, 1.0 + 0.10 * bv);
            COLORREF g1 = sat_bright(TH.accent2, 1.0 + 0.12 * bv, 1.0 + 0.10 * bv);
            COLORREF tc = best_on(sq_mix(TH.accent, TH.accent2, 0.5));
            RECT rc = g_rectCopy;
            if (g_actPress == 1) OffsetRect(&rc, 0, S(1));
            round_rect_grad(hdc, &rc, g0, g1, S(9));
            SetTextColor(hdc, tc);
            SetBkMode(hdc, TRANSPARENT);
            /* 设计稿 .abtn.main：13px 复制图标 + gap 7 + 12px/600 文字，整组居中 */
            SelectObject(hdc, g_fontDlgB);
            {
                SIZE ts;
                int gw, sx;
                GetTextExtentPoint32W(hdc, L"复制到剪贴板", 6, &ts);
                gw = S(13) + S(7) + ts.cx;
                sx = rc.left + (rc.right - rc.left - gw) / 2;
                st_icon(hdc, IC_COPY, sx, rc.top + (actH - S(13)) / 2, S(13), tc);
                {
                    RECT t = rc;
                    t.left = sx + S(13) + S(7);
                    DrawTextW(hdc, L"复制到剪贴板", -1, &t,
                              DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_NOPREFIX);
                }
            }
        }

        /* 「粘贴到光标处」：次按钮 (pvCard 底 / pvBorder 描边)，
           点击 = 复制该条 + 关面板 + 向前台窗口发 Ctrl+V */
        {
            float pv = g_hfPaste.v;
            COLORREF f = sq_mix(TH.pvCard, brightc(TH.pvCard, 1.16), pv);
            COLORREF b = sq_mix(TH.pvBorder, brightc(TH.pvBorder, 1.16), pv);
            COLORREF t = sq_mix(TH.text, brightc(TH.text, 1.16), pv);
            RECT rp = g_rectPaste;
            if (g_actPress == 6) OffsetRect(&rp, 0, S(1));
            round_rect(hdc, rp.left, rp.top,
                       rp.right - rp.left, actH, S(9), f, b);
            SetTextColor(hdc, t);
            SetBkMode(hdc, TRANSPARENT);
            SelectObject(hdc, g_fontMenu);
            {
                SIZE ts;
                int gw, sx;
                GetTextExtentPoint32W(hdc, L"粘贴", 2, &ts);
                gw = S(13) + S(7) + ts.cx;
                sx = rp.left + ((rp.right - rp.left) - gw) / 2;
                st_icon(hdc, IC_PASTE, sx, rp.top + (actH - S(13)) / 2, S(13), t);
                {
                    RECT tt = rp;
                    tt.left = sx + S(13) + S(7);
                    DrawTextW(hdc, L"粘贴", -1, &tt,
                              DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_NOPREFIX);
                }
            }
        }

        /* 「查看大图」：pvCard 底 / pvBorder 描边 / text 字；hover 整体提亮 1.16 */
        if (openW) {
            float ov = g_hfOpen.v;
            COLORREF f = sq_mix(TH.pvCard, brightc(TH.pvCard, 1.16), ov);
            COLORREF b = sq_mix(TH.pvBorder, brightc(TH.pvBorder, 1.16), ov);
            COLORREF t = sq_mix(TH.text, brightc(TH.text, 1.16), ov);
            RECT ro = g_rectOpen;
            if (g_actPress == 2) OffsetRect(&ro, 0, S(1));
            round_rect(hdc, ro.left, ro.top, openW, actH, S(9), f, b);
            SetTextColor(hdc, t);
            SetBkMode(hdc, TRANSPARENT);
            SelectObject(hdc, g_fontMenu);
            {
                SIZE ts;
                int gw, sx;
                GetTextExtentPoint32W(hdc, L"查看大图", 4, &ts);
                gw = S(13) + S(7) + ts.cx;
                sx = ro.left + (openW - gw) / 2;
                st_icon(hdc, IC_ZOOM, sx, ro.top + (actH - S(13)) / 2, S(13), t);
                {
                    RECT tt = ro;
                    tt.left = sx + S(13) + S(7);
                    DrawTextW(hdc, L"查看大图", -1, &tt,
                              DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_NOPREFIX);
                }
            }
        }

        /* 删除：hover = 实心 danger + 反色图标（.abtn.del:hover） */
        {
            RECT rd = g_rectDel;
            float dv = g_hfDel.v;
            COLORREF df = sq_mix(TH.pvCard, TH.danger, dv);
            COLORREF db = sq_mix(TH.pvBorder, TH.danger, dv);
            if (g_actPress == 3) OffsetRect(&rd, 0, S(1));
            round_rect(hdc, rd.left, rd.top,
                       rd.right - rd.left, actH, S(9), df, db);
            {
                int cx = (rd.left + rd.right) / 2;
                int cy = (rd.top + rd.bottom) / 2;
                COLORREF c = sq_mix(TH.sub, best_on(TH.danger), dv);
                st_icon(hdc, IC_TRASH, cx - S(13) / 2, cy - S(13) / 2, S(13), c);
            }
        }
    }
}

/* ======================= 绘制：整块面板 ======================= */

static void panel_draw(HDC hdc)
{
    HDC mem;
    RECT cr, lr;
    int w, h;

    GetClientRect(g_panel, &cr);
    w = cr.right - cr.left;
    h = cr.bottom - cr.top;

    mem = g_glassDrawDirect ? hdc : buf_get(hdc, w, h);
    SetBkMode(mem, TRANSPARENT);
    ov_fonts();

    /* 液态玻璃底：与屏幕对齐的磨砂桌面；失败时退回主题底色 */
    if (!glass_blit_to(mem, w, h))
        FillRect(mem, &cr, gc_brush(TH.bg));
    g_glassSurfaces = 1;

    draw_header(mem, w);
    draw_hairline(mem, w, g_sel >= 0 && g_sel < g_count
                          ? kind_color(item_kind(&g_items[g_sel])) : TH.accent);
    draw_search(mem);

    /* 主体上下两条分隔线 */
    hline(mem, 0, w, MAIN_TOP(), TH.sep);
    hline(mem, 0, w, MAIN_BOTTOM(), TH.sep);

    /* 左栏：筛选条 + 列表；玻璃底直接透上来，不再铺实色 pane */
    draw_filterbar(mem);

    lr = list_rect();
    draw_list(mem, &lr);
    if (g_viewCount == 0) draw_empty(mem, &lr, g_count > 0);

    /* 设计稿左右栏同色，不画竖分隔线；两栏靠环境光与内容区分 */

    draw_preview(mem);
    draw_footer(mem, w, h);

    /* 面板 1px 内描边（同设计稿 .panel 的 stroke:var(--border)）。
       宽度给 2：外半圈被窗体区域裁掉，正好留 1px 在内部。 */
    sq_stroke(mem, 0, 0, w, h, S(SQ_CORNER_BASE), SQ_SMOOTH, TH.border, 2.0f);

    /* 材质弹层：盖在主界面之上，浮层菜单/toast 仍然最后画 */
    if (g_matOpen) mat_draw(mem, w, h);

    /* 浮层族：scrim+确认框(z20) → 菜单(z30) → toast(z40)，同设计稿层序。
       浮层保持实色，避免半透明叠半透明后不可读。 */
    g_glassSurfaces = 0;
    dlg_draw(mem, w, h);
    ov_draw(mem);
    toast_draw(mem, w, h);

    if (!g_glassDrawDirect)
        BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
}

/* 悬停动画专用：只重画正在过渡的区域，其余像素留在后台位图里。
   分层窗口每帧都要整帧上传，全窗重画会让 CPU 飙到 40%+。 */
static void union_rect(RECT *a, const RECT *b)
{
    if (b->right <= b->left || b->bottom <= b->top) return;
    if (a->right <= a->left || a->bottom <= a->top) { *a = *b; return; }
    if (b->left   < a->left)   a->left   = b->left;
    if (b->top    < a->top)    a->top    = b->top;
    if (b->right  > a->right)  a->right  = b->right;
    if (b->bottom > a->bottom) a->bottom = b->bottom;
}

static void panel_draw_fast(HDC hdc, RECT *dirty)
{
    HDC mem;
    RECT cr, lr, fb, r;
    int w, h;
    int fh, fl, ff, ffo, fp;

    dirty->left = dirty->top = dirty->right = dirty->bottom = 0;

    fh  = hf_busy(&g_hfPin) || hf_busy(&g_hfMore) || hf_busy(&g_hfClose);
    fl  = hf_busy(&g_hfRow) || hf_busy(&g_hfRowOld);
    ff  = hf_busy(&g_hfFilter) || hf_busy(&g_hfFilterOld);
    ffo = hf_busy(&g_hfClear);
    fp  = hf_busy(&g_hfCopy) || hf_busy(&g_hfOpen) || hf_busy(&g_hfDel) ||
          hf_busy(&g_hfPaste);
    if (!fh && !fl && !ff && !ffo && !fp) return;

    GetClientRect(g_panel, &cr);
    w = cr.right - cr.left;
    h = cr.bottom - cr.top;
    mem = buf_get(hdc, w, h);
    SetBkMode(mem, TRANSPARENT);

    if (fh) {
        draw_header(mem, w);
        draw_hairline(mem, w, g_sel >= 0 && g_sel < g_count
                              ? kind_color(item_kind(&g_items[g_sel])) : TH.accent);
        r.left = 0; r.top = 0; r.right = w; r.bottom = S(HEADER_H_BASE) + S(2);
        union_rect(dirty, &r);
    }

    lr = list_rect();
    if (ff) {
        fb.left = 0; fb.top = MAIN_TOP();
        fb.right = w; fb.bottom = LIST_TOP();
        FillRect(mem, &fb, gc_brush(TH.bg));
        draw_filterbar(mem);
        union_rect(dirty, &fb);
    }
    if (fl) {
        FillRect(mem, &lr, gc_brush(TH.pane));
        if (g_viewCount == 0) draw_empty(mem, &lr, g_count > 0);
        else                  draw_list(mem, &lr);
        union_rect(dirty, &lr);
    }
    if (fp) { draw_preview(mem); r = pv_rect(); union_rect(dirty, &r); }
    if (ffo) {
        draw_footer(mem, w, h);
        r.left = 0; r.top = h - S(BOTTOM_H_BASE); r.right = w; r.bottom = h;
        union_rect(dirty, &r);
    }

    /* 只把脏区搬回图层：其余像素上一帧已经是对的，不用整幅重拷 */
    if (dirty->right > dirty->left && dirty->bottom > dirty->top) {
        BitBlt(hdc, dirty->left, dirty->top,
               dirty->right - dirty->left, dirty->bottom - dirty->top,
               mem, dirty->left, dirty->top, SRCCOPY);
    }
}
/* ======================= 分层窗口：AA 圆角 + 自绘柔和投影 =======================
   面板做成 per-pixel alpha 的分层窗口，圆角由 GDI+ 覆盖率掩码直接写 alpha，
   外圈不再被 SetWindowRgn 切出硬边。
   投影放在一个独立的、点击穿透的分层窗口里，位于面板下方：
   搜索框的原生 EDIT 只是隐藏的键盘输入控件，不参与绘制，因此不受分层影响。 */

#define SHADOW_CLASS   L"ClipHistShadowWindow"
#define SHADOW_MARGIN  S(80)
#define SHADOW_OFFY    S(18)
#define SHADOW_ALPHA   158       /* 0.62 · 255 */

static HWND    g_shadow = NULL;
static HDC     g_layDC = NULL, g_mskDC = NULL, g_shadowDC = NULL;
static HBITMAP g_layBmp = NULL, g_mskBmp = NULL, g_shadowBmp = NULL;
static void   *g_layBits = NULL, *g_mskBits = NULL, *g_shadowBits = NULL;
static int     g_layW = 0, g_layH = 0;
static int     g_shadowW = 0, g_shadowH = 0, g_shadowKey = -1;

static int dib_make(HDC *dc, HBITMAP *bmp, void **bits, int w, int h)
{
    BITMAPINFO bi;
    HDC ref;
    void *b = NULL;
    if (w <= 0 || h <= 0) return 0;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;          /* top-down，和 GDI 行序一致 */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    ref = GetDC(NULL);
    *bmp = CreateDIBSection(ref, &bi, DIB_RGB_COLORS, &b, NULL, 0);
    ReleaseDC(NULL, ref);
    if (!*bmp) return 0;
    *dc = CreateCompatibleDC(NULL);
    if (!*dc) { DeleteObject(*bmp); *bmp = NULL; return 0; }
    SelectObject(*dc, *bmp);
    *bits = b;
    return 1;
}

static void dib_free(HDC *dc, HBITMAP *bmp, void **bits)
{
    if (*dc) { gp_forget(); DeleteDC(*dc); *dc = NULL; }
    if (*bmp) { DeleteObject(*bmp); *bmp = NULL; }
    *bits = NULL;
}

/* 每行"半透明像素"的区间：区间外 alpha 恒为 255。
   整窗只有圆角和右/下 1px 边缘是半透明的，预乘循环因此可以只跑那一小段。 */
static int *g_maskA0 = NULL, *g_maskA1 = NULL;
static int  g_maskRows = 0;

static void lay_free(void)
{
    dib_free(&g_layDC, &g_layBmp, &g_layBits);
    dib_free(&g_mskDC, &g_mskBmp, &g_mskBits);
    g_layW = g_layH = 0;
    free(g_maskA0); free(g_maskA1);
    g_maskA0 = NULL; g_maskA1 = NULL; g_maskRows = 0;
}

/* 内容位图 + 圆角覆盖率掩码。掩码只在尺寸/DPI 变化时重建。 */
static int lay_ensure(int w, int h)
{
    RECT all;
    if (w <= 0 || h <= 0) return 0;
    if (g_layDC && g_layW == w && g_layH == h) return 1;
    lay_free();
    if (!dib_make(&g_layDC, &g_layBmp, &g_layBits, w, h)) return 0;
    if (!dib_make(&g_mskDC, &g_mskBmp, &g_mskBits, w, h)) { lay_free(); return 0; }
    g_layW = w; g_layH = h;

    all.left = 0; all.top = 0; all.right = w; all.bottom = h;
    FillRect(g_mskDC, &all, gc_brush(RGB(0, 0, 0)));
    /* 白 = 不透明。GDI+ 的 AA 覆盖直接成为掩码的 R 通道；
       窗口外缘用 8x8 采样，避免 1x 下只剩一级过渡像素 */
    g_gpAA8 = 1;
    sq_fill(g_mskDC, 0, 0, w, h, S(SQ_CORNER_BASE), SQ_SMOOTH,
            RGB(255, 255, 255), RGB(255, 255, 255));
    g_gpAA8 = 0;

    g_maskA0 = (int *)malloc((size_t)h * sizeof(int));
    g_maskA1 = (int *)malloc((size_t)h * sizeof(int));
    g_maskRows = (g_maskA0 && g_maskA1) ? h : 0;
    if (g_maskRows == h) {
        int x, y;
        BYTE *m = (BYTE *)g_mskBits;
        for (y = 0; y < h; y++) {
            BYTE *row = m + (size_t)y * w * 4;
            int a0 = w, a1 = 0;
            for (x = 0; x < w; x++) {
                if (row[x * 4 + 2] != 255) {
                    if (x < a0) a0 = x;
                    a1 = x + 1;
                }
            }
            g_maskA0[y] = a0;
            g_maskA1[y] = a1;
        }
    }
    return 1;
}

/* 套上圆角 alpha 并上传。dirty 非空时只处理该矩形内的像素：
   其它像素上一帧已经算过，内容没变就不用重算。 */
static void lay_present_rect(const RECT *dirty)
{
    int w = g_layW, h = g_layH;
    int x0 = 0, y0 = 0, x1 = w, y1 = h, y;
    BYTE *px, *mk;
    SIZE sz;
    POINT src;
    BLENDFUNCTION bf;
    HDC sdc;

    if (!g_layDC || w <= 0 || h <= 0) return;
    if (dirty) {
        if (dirty->left   > x0) x0 = dirty->left;
        if (dirty->top    > y0) y0 = dirty->top;
        if (dirty->right  < x1) x1 = dirty->right;
        if (dirty->bottom < y1) y1 = dirty->bottom;
        if (x1 <= x0 || y1 <= y0) return;
    }
    px = (BYTE *)g_layBits;
    mk = (BYTE *)g_mskBits;

    for (y = y0; y < y1; y++) {
        BYTE *row  = px + (size_t)y * w * 4;
        BYTE *mrow = mk + (size_t)y * w * 4;
        int m0 = x0, m1 = x0, x;
        if (g_maskRows == h) {
            m0 = g_maskA0[y];
            m1 = g_maskA1[y];
            if (m1 <= m0) { m0 = m1 = x0; }     /* 整行不透明，只补 alpha */
            if (m0 < x0) m0 = x0;
            if (m1 > x1) m1 = x1;
            if (m1 < m0) m1 = m0;
        } else {
            m1 = x1;
        }
        for (x = x0; x < m0; x++) row[x * 4 + 3] = 255;
        for (x = m0; x < m1; x++) {
            unsigned a = mrow[x * 4 + 2];       /* R 通道 = 覆盖率 */
            if (a >= 255) {
                row[x * 4 + 3] = 255;
            } else if (a == 0) {
                /* 圆角外的透明像素必须把 RGB 也清零：AC_SRC_ALPHA 使用预乘
                   alpha，alpha=0 但 RGB 非零时 DWM 会在圆角外露出浅色方块。 */
                row[x * 4 + 0] = 0;
                row[x * 4 + 1] = 0;
                row[x * 4 + 2] = 0;
                row[x * 4 + 3] = 0;
            } else {
                /* AC_SRC_ALPHA 需要预乘，否则边缘会发亮 */
                row[x * 4 + 0] = (BYTE)(row[x * 4 + 0] * a / 255);
                row[x * 4 + 1] = (BYTE)(row[x * 4 + 1] * a / 255);
                row[x * 4 + 2] = (BYTE)(row[x * 4 + 2] * a / 255);
                row[x * 4 + 3] = (BYTE)a;
            }
        }
        for (x = m1; x < x1; x++) row[x * 4 + 3] = 255;
    }

    sz.cx = w; sz.cy = h;
    src.x = 0; src.y = 0;
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    sdc = GetDC(NULL);
    UpdateLayeredWindow(g_panel, sdc, NULL, &sz, g_layDC, &src, 0, &bf, ULW_ALPHA);
    ReleaseDC(NULL, sdc);
}

static void lay_present(void)
{
    lay_present_rect(NULL);
}

static void lay_update(void)
{
    RECT cr;
    int w, h;
    if (!g_panel) return;
    GetClientRect(g_panel, &cr);
    w = cr.right - cr.left;
    h = cr.bottom - cr.top;
    if (!lay_ensure(w, h)) return;
    /* 只为一个可选日志花 4 次 QPC（纳秒级），换来「帧时间到底花在哪」可测 */
    if (g_perfWant) g_frameDrawMs = -frame_now_ms();
    g_glassDrawDirect = 1;
    panel_draw(g_layDC);
    g_glassDrawDirect = 0;
    if (g_perfWant) {
        g_frameDrawMs += frame_now_ms();
        g_framePresentMs = -frame_now_ms();
    }
    lay_present();
    if (g_perfWant) g_framePresentMs += frame_now_ms();
}

/* 悬停动画帧：只重画过渡区域，只处理这块区域的 alpha，再上传 */
static void __attribute__((unused)) lay_update_fast(void)
{
    RECT d;
    if (!g_layDC) return;
    panel_draw_fast(g_layDC, &d);
    if (d.right > d.left && d.bottom > d.top) lay_present_rect(&d);
}

static void panel_anim_frame(void)
{
    if (!g_panel || !g_panelVisible || !g_layDC) return;
    /* 有菜单/确认框/toast 时不做局部重绘，交给正常整帧绘制 */
    if (g_ovKind != OV_NONE || g_dlgOpen || g_toastState != 0) return;
    /* 玻璃面是半透明的，局部重绘会叠加旧底色；整帧重画但复用玻璃底 */
    lay_update();
}

#include "cliphist_glass.h"

/* ---- 投影：三次盒式模糊近似 CSS 的 0 18px 40px rgba(0,0,0,.62) ---- */
static void blur_pass(const unsigned short *in, unsigned short *out,
                      unsigned short *tmp, int w, int h, int r)
{
    int x, y, i, sum, win = 2 * r + 1;
    for (y = 0; y < h; y++) {
        const unsigned short *row = in + (size_t)y * w;
        unsigned short *o = tmp + (size_t)y * w;
        sum = 0;
        for (i = -r; i <= r; i++) {
            int xx = i < 0 ? 0 : (i >= w ? w - 1 : i);
            sum += row[xx];
        }
        for (x = 0; x < w; x++) {
            int x0 = x - r, x1 = x + r + 1;
            o[x] = (unsigned short)(sum / win);
            if (x0 < 0) x0 = 0;
            if (x1 >= w) x1 = w - 1;
            sum += row[x1] - row[x0];
        }
    }
    for (x = 0; x < w; x++) {
        sum = 0;
        for (i = -r; i <= r; i++) {
            int yy = i < 0 ? 0 : (i >= h ? h - 1 : i);
            sum += tmp[(size_t)yy * w + x];
        }
        for (y = 0; y < h; y++) {
            int y0 = y - r, y1 = y + r + 1;
            out[(size_t)y * w + x] = (unsigned short)(sum / win);
            if (y0 < 0) y0 = 0;
            if (y1 >= h) y1 = h - 1;
            sum += tmp[(size_t)y1 * w + x] - tmp[(size_t)y0 * w + x];
        }
    }
}

static void shadow_free(void)
{
    dib_free(&g_shadowDC, &g_shadowBmp, &g_shadowBits);
    g_shadowW = g_shadowH = 0;
    g_shadowKey = -1;
}

static void shadow_build(void)
{
    int w = S(PANEL_W_BASE), h = S(PANEL_H_BASE);
    int m = SHADOW_MARGIN, dy = SHADOW_OFFY;
    int sw = w + 2 * m, sh = h + 2 * m;
    int key = (w << 16) ^ h ^ (int)(g_scale * 1000);
    unsigned short *a, *b, *t;
    int x, y, pass, r;
    BYTE *mk, *row;

    if (g_shadowDC && g_shadowKey == key && g_shadowW == sw && g_shadowH == sh) return;
    if (!lay_ensure(w, h)) return;
    shadow_free();
    if (!dib_make(&g_shadowDC, &g_shadowBmp, &g_shadowBits, sw, sh)) return;
    g_shadowW = sw; g_shadowH = sh; g_shadowKey = key;

    a = (unsigned short *)calloc((size_t)sw * sh, sizeof(unsigned short));
    b = (unsigned short *)calloc((size_t)sw * sh, sizeof(unsigned short));
    t = (unsigned short *)calloc((size_t)sw * sh, sizeof(unsigned short));
    if (!a || !b || !t) { free(a); free(b); free(t); return; }

    /* 把面板覆盖率搬到画布上，并向下偏移 18px */
    mk = (BYTE *)g_mskBits;
    for (y = 0; y < h; y++) {
        int yy = y + dy + m;
        if (yy < 0 || yy >= sh) continue;
        for (x = 0; x < w; x++)
            a[(size_t)yy * sw + (x + m)] = (unsigned short)mk[(size_t)y * w * 4 + x * 4 + 2];
    }

    r = S(20); if (r < 1) r = 1;
    for (pass = 0; pass < 3; pass++) {
        blur_pass(a, b, t, sw, sh, r);
        memcpy(a, b, (size_t)sw * sh * sizeof(unsigned short));
    }

    for (y = 0; y < sh; y++) {
        row = (BYTE *)g_shadowBits + (size_t)y * sw * 4;
        for (x = 0; x < sw; x++) {
            unsigned v = a[(size_t)y * sw + x] * SHADOW_ALPHA / 255;
            row[x * 4 + 0] = 0;
            row[x * 4 + 1] = 0;
            row[x * 4 + 2] = 0;
            row[x * 4 + 3] = (BYTE)v;
        }
    }
    free(a); free(b); free(t);
}

static LRESULT CALLBACK shadow_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void shadow_create(HINSTANCE hi)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = shadow_proc;
    wc.hInstance = hi;
    wc.lpszClassName = SHADOW_CLASS;
    RegisterClassExW(&wc);
    g_shadow = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
                               WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                               SHADOW_CLASS, L"", WS_POPUP, 0, 0, 10, 10,
                               NULL, NULL, hi, NULL);
}

static void shadow_show(int px, int py)
{
    int m = SHADOW_MARGIN;
    SIZE sz;
    POINT src;
    BLENDFUNCTION bf;
    HDC sdc;
    if (!g_shadow) return;
    shadow_build();
    if (!g_shadowDC) return;
    SetWindowPos(g_shadow, g_panel, px - m, py - m, g_shadowW, g_shadowH,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    sz.cx = g_shadowW; sz.cy = g_shadowH;
    src.x = 0; src.y = 0;
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    sdc = GetDC(NULL);
    UpdateLayeredWindow(g_shadow, sdc, NULL, &sz, g_shadowDC, &src, 0, &bf, ULW_ALPHA);
    ReleaseDC(NULL, sdc);
}

static void shadow_hide(void)
{
    if (g_shadow) ShowWindow(g_shadow, SW_HIDE);
}

static void shadow_follow(void)
{
    RECT wr;
    int m = SHADOW_MARGIN;
    if (!g_shadow || !g_panel || !IsWindowVisible(g_shadow)) return;
    GetWindowRect(g_panel, &wr);
    SetWindowPos(g_shadow, NULL, wr.left - m, wr.top - m, g_shadowW, g_shadowH,
                 SWP_NOACTIVATE | SWP_NOZORDER);
}

static void shadow_destroy(void)
{
    shadow_hide();
    if (g_shadow) { DestroyWindow(g_shadow); g_shadow = NULL; }
    shadow_free();
}

/* 绘制拆成"拿到 DC 之后的部分"，这样 WM_PRINTCLIENT 也能复用 */
static void panel_paint(void)
{
    PAINTSTRUCT ps;
    BeginPaint(g_panel, &ps);
    lay_update();
    EndPaint(g_panel, &ps);
}


/* ======================= 面板窗口 ======================= */

static void caret_invalidate(void)
{
    RECT sq;
    if (!g_panel) return;
    sq.left = SEARCH_X();
    sq.top = SEARCH_Y();
    sq.right = SEARCH_X() + SEARCH_W();
    sq.bottom = SEARCH_Y() + SEARCH_H();
    InvalidateRect(g_panel, &sq, FALSE);
}

/* 立刻点亮并重新计时（打字/点击时调用） */
static void caret_kick(void)
{
    if (g_panel && g_caretTimerOn && g_caretBlinkMs) {
        KillTimer(g_panel, IDT_CARET);
        SetTimer(g_panel, IDT_CARET, g_caretBlinkMs, NULL);
    }
    g_caretOn = 1;
    caret_invalidate();
}

/* 根据"面板是否可见 + 焦点是否在搜索框"决定闪烁定时器的开与关 */
static void caret_sync(void)
{
    int want;
    UINT bl;

    if (!g_panel) return;
    want = (g_panelVisible && g_edit && GetFocus() == g_edit);

    if (want) {
        bl = GetCaretBlinkTime();
        if (bl == 0 || bl == (UINT)-1) bl = 0;   /* 系统关闭了闪烁 -> 常亮 */
        g_caretBlinkMs = bl;
        if (g_caretTimerOn) { KillTimer(g_panel, IDT_CARET); g_caretTimerOn = 0; }
        if (bl) {
            SetTimer(g_panel, IDT_CARET, bl, NULL);
            g_caretTimerOn = 1;
        }
        g_caretOn = 1;
    } else {
        if (g_caretTimerOn) { KillTimer(g_panel, IDT_CARET); g_caretTimerOn = 0; }
        g_caretOn = 1;
    }
    caret_invalidate();
}

static void hide_panel(void)
{
    HWND back, fg;
    if (!g_panelVisible) return;
    g_panelVisible = 0;
    glass_drag_abort();
    sheen_stop();
    if (g_matOpen) mat_close();
    g_hover = -1;
    g_filterHover = -1;
    g_actPress = 0;
    g_copyHover = 0;
    g_pasteHover = 0;
    g_openHover = 0;
    g_delHover = 0;
    g_btnHover = 0;
    g_moreHover = 0;
    g_closeHover = 0;
    g_searchClearHover = 0;
    g_pinHover = 0;
    g_qcopyHover = 0;
    g_sbHover = 0;
    g_sbDrag = 0;
    g_toastUndoHover = 0;
    g_tlKey[0] = 0;
    hf_reset();
    ov_close();
    if (g_dlgOpen) dlg_close();
    shadow_hide();
    ShowWindow(g_panel, SW_HIDE);
    caret_sync();

    /* 面板是前台窗口、键盘焦点还挂在那个不可见的 EDIT 上。
       直接隐藏后按键会落进这个看不见的窗口，所以把前台焦点还给原窗口。
       只在"前台仍是我们"时才还，避免把用户刚点到别的窗口的焦点抢回来。 */
    back = g_prevFocus;
    g_prevFocus = NULL;
    fg = GetForegroundWindow();
    if (back && back != g_panel && back != g_main && IsWindow(back) &&
        (fg == g_panel || fg == g_main || fg == NULL))
        SetForegroundWindow(back);
}

static void show_panel(void)
{
    int pw, ph;
    RECT wa;
    int x, y;
    POINT cp;
    MONITORINFO mi;

    /* 面板已经可见时只提到前台，不再切换隐藏：面板只能由标题栏叉号关闭 */
    if (g_panelVisible) { SetForegroundWindow(g_panel); return; }
    g_prevFocus = GetForegroundWindow();
    pw = S(PANEL_W_BASE);
    ph = S(PANEL_H_BASE);
    /* 贴在鼠标所在那块屏幕的工作区右下角（多显示器时不再永远跑回主屏）。
       从托盘点开时鼠标就在任务栏上，所以面板会出现在图标上方附近。 */
    GetCursorPos(&cp);
    memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromPoint(cp, MONITOR_DEFAULTTONEAREST), &mi))
        wa = mi.rcWork;
    else
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    x = wa.right - pw - S(12);
    y = wa.bottom - ph - S(12);
    if (x < wa.left) x = wa.left + S(8);
    if (y < wa.top) y = wa.top + S(8);

    /* 重新显示时保留滚动位置、选中项、搜索词 */
    g_hover = -1;
    build_view();
    /* 面板/阴影隐藏：抓一张整屏快照；拖动时只按新位置重采样，不重抓 */
    glass_capture_screen();
    g_glassDirty = 1;
    /* 分层窗口：先把内容画进图层再显示，避免出现一帧空白/硬边 */
    SetWindowPos(g_panel, HWND_TOPMOST, x, y, pw, ph, SWP_NOACTIVATE);
    lay_update();
    g_panelVisible = 1;
    shadow_show(x, y);
    SetWindowPos(g_panel, HWND_TOPMOST, x, y, pw, ph,
                 SWP_SHOWWINDOW | SWP_NOACTIVATE);
    SetForegroundWindow(g_panel);
    InvalidateRect(g_panel, NULL, FALSE);
    caret_sync();
    sheen_start();
}

/* 清空全部。收藏功能已移除，参数保留只是为了不改动各处调用点。 */
static void clear_all_keep_pinned(int keepPinned)
{
    (void)keepPinned;
    while (g_count > 0) items_remove_at(g_count - 1);
    set_sel(-1);
    g_hover = -1;
    build_view();
    history_touch();
    if (g_panelVisible) InvalidateRect(g_panel, NULL, FALSE);
}

/* 命中列表行：返回「视图下标」，未命中返回 -1。
   直接按 y 算，不依赖上一次绘制留下的矩形 —— 滚动后立刻点击也不会选错。 */
static int hit_test(POINT pt)
{
    RECT lr = list_rect();
    scroll_clamp();
    if (pt.x < lr.left + S(22) || pt.x >= lr.right - S(8)) return -1;
    if (pt.y < lr.top || pt.y >= lr.bottom) return -1;
    return hit_row(pt.y - lr.top + g_scroll);
}

/* 删除第 viewIdx 行。选中项靠 id 找回，不再手工修正下标 */
static void delete_row(int viewIdx)
{
    int idx;
    wchar_t sn[512], mo[80];
    if (viewIdx < 0 || viewIdx >= g_viewCount) return;
    idx = g_view[viewIdx];
    /* 撤销缓冲：先留副本（缩略图/附加格式所有权移交），6s 内可恢复 */
    if (g_items[idx].type == ITEM_IMAGE)
        _snwprintf(sn, 512, L"图片  %d × %d", g_items[idx].tw, g_items[idx].th);
    else
        make_preview((const wchar_t *)g_items[idx].data, sn, 512);
    if (wcslen(sn) > 18) { sn[18] = L'…'; sn[19] = 0; }
    wcsncpy(mo, sn, 79); mo[79] = 0;
    if (!trash_store(idx)) return;      /* 内存不足就不删，避免删了没法撤销 */
    items_remove_at(idx);
    g_hover = -1;
    build_view();
    history_touch();
    toast_show(L"已删除 1 条 ", mo, IC_TRASH, TH.danger, 1);
    InvalidateRect(g_panel, NULL, FALSE);
}

/* EDIT 子类化：现在只负责「打字」这一件事。
   按需求去掉了全部键盘快捷操作（Esc 关闭 / Enter 复制 / ↑↓ 选择），
   面板改成纯鼠标操作，所以这里不再拦截任何按键。 */
static LRESULT CALLBACK edit_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    WNDPROC old = (WNDPROC)GetWindowLongPtr(hwnd, GWLP_USERDATA);
    (void)wp; (void)lp;
    switch (msg) {
    case WM_KEYDOWN:
    case WM_CHAR:
        caret_kick();
        break;
    case WM_SETFOCUS:
        caret_sync();
        break;
    case WM_NCDESTROY:
        SetWindowLongPtr(hwnd, GWLP_WNDPROC, (LONG_PTR)old);
        break;
    }
    return CallWindowProc(old, hwnd, msg, wp, lp);
}

/* 按当前 g_scale 重新摆 EDIT（DPI 变化时用）。圆角改由分层图层的 alpha 负责。 */
static void panel_relayout(void)
{
    if (!g_panel) return;
    if (g_edit)
        MoveWindow(g_edit, SEARCH_X(), SEARCH_Y(), SEARCH_W(), SEARCH_H(), TRUE);
    InvalidateRect(g_panel, NULL, FALSE);
}


static LRESULT CALLBACK panel_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        HINSTANCE hi = ((LPCREATESTRUCT)lp)->hInstance;
        /* EDIT 不可见：只用来接收键盘输入，绘制由 panel_draw 全权负责 */
        g_edit = CreateWindowExW(0, L"EDIT", L"",
                                 WS_CHILD | ES_AUTOHSCROLL,
                                 SEARCH_X(), SEARCH_Y(), SEARCH_W(), SEARCH_H(),
                                 hwnd, NULL, hi, NULL);
        SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_fontEdit, TRUE);
        SendMessageW(g_edit, EM_LIMITTEXT, (WPARAM)(sizeof(g_search) / sizeof(wchar_t)) - 1, 0);
        SetWindowLongPtr(g_edit, GWLP_USERDATA, (LONG_PTR)GetWindowLongPtr(g_edit, GWLP_WNDPROC));
        SetWindowLongPtr(g_edit, GWLP_WNDPROC, (LONG_PTR)edit_proc);
        return 0;
    }
    case WM_DPICHANGED: {
        /* 清单里声明了 permonitorv2，系统不会帮我们缩放，必须自己处理：
           否则把面板拖到不同缩放比的显示器上，尺寸/字体会全错。 */
        RECT *pr = (RECT *)lp;
        int dpi = HIWORD(wp);
        g_scale = dpi / 96.0;
        if (g_scale < 1.0) g_scale = 1.0;
        if (g_scale > 2.5) g_scale = 2.5;
        sq_reset();
        create_fonts();
        /* create_fonts 已经把旧 HFONT 删了，EDIT 还握着那个句柄 ——
           不重设的话搜索框会退回系统字体，行高和自绘文字对不上。 */
        if (g_edit) SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_fontEdit, TRUE);
        drop_thumbs();     /* 缩略图是按旧缩放生成的，换 DPI 后要重画 */
        buf_free();
        ov_close();
        if (g_dlgOpen) dlg_close();
        g_tlKey[0] = 0;
        lay_free();
        shadow_free();
        SetWindowPos(hwnd, NULL, pr->left, pr->top, S(PANEL_W_BASE), S(PANEL_H_BASE),
                     SWP_NOZORDER | SWP_NOACTIVATE);
        panel_relayout();
        build_view();          /* 行高/分组高都随 DPI 变了，行布局要重算 */
        if (g_panelVisible) {
            lay_update();
            shadow_show(pr->left, pr->top);
        }
        return 0;
    }
    case WM_COMMAND:
        if (HIWORD(wp) == EN_CHANGE && (HWND)lp == g_edit) {
            wchar_t tmp[1024];
            GetWindowTextW(g_edit, tmp, (int)(sizeof(tmp) / sizeof(wchar_t)) - 1);
            /* EN_CHANGE 在光标/选区变化时也可能发；文字没变就别整表重筛 */
            if (wcscmp(tmp, g_search) != 0) {
                wcscpy(g_search, tmp);
                g_scroll = 0;
                g_hover = -1;
                build_view();
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;
    case WM_TIMER:
        if (wp == IDT_CARET) {
            g_caretOn = !g_caretOn;
            caret_invalidate();
        } else if (wp == IDT_TOAST) {
            toast_tick();
        } else if (wp == IDT_HOVER) {
            hf_tick();
        } else if (wp == IDT_PASTE) {
            KillTimer(g_panel, IDT_PASTE);
            paste_send();
        } else if (wp == IDT_SHEEN) {
            sheen_tick();
        }
        return 0;
    case WM_SETFOCUS:
        /* 设计稿：输入框只在被点击时聚焦，面板激活不自动抢焦点 */
        caret_sync();
        return 0;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wp;
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, TH.text);
        if (!g_brushEdit) g_brushEdit = CreateSolidBrush(TH.search);
        return (LRESULT)g_brushEdit;
    }
    case WM_NCHITTEST: {
        /* 2026-11-30：标题栏不再交给系统拖（原来返回 HTCAPTION）。
           系统拖窗走的是模态移动循环，期间窗口只是被合成器整体挪走、窗口
           过程基本收不到消息 —— 玻璃里那张"桌面缩略图"就跟着窗口一起平移，
           看着像一张贴纸黏在鼠标上，松手才补一帧。
           现在一律 HTCLIENT，按住空白处自己算拖动（glass_drag_press/follow），
           每次鼠标移动都按新的屏幕位置重采样玻璃，和 Rocky 主卡片一致。 */
        (void)lp;
        return HTCLIENT;
    }
    case WM_MOUSEMOVE: {
        POINT pt;
        int idx, v, k, changed = 0;
        TRACKMOUSEEVENT tme;
        /* 标题栏拖动：自己算。窗口已经跟着光标搬好了，这里只按节流重画玻璃。 */
        if (g_dragCan) { glass_drag_follow(); return 0; }
        /* 必须登记 TME_LEAVE，系统才会派发 WM_MOUSELEAVE */
        memset(&tme, 0, sizeof(tme));
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE;
        tme.hwndTrack = hwnd;
        TrackMouseEvent(&tme);
        pt.x = LOWORD(lp);
        pt.y = HIWORD(lp);
        if (g_matOpen && g_matDrag >= 0) {
            mat_mouse_move(pt);
            return 0;
        }

        idx = hit_test(pt);
        if (idx != g_hover) { g_hover = idx; changed = 1; }

        v = PtInRect(&g_btnClear, pt) ? 1 : 0;
        if (v != g_btnHover) { g_btnHover = v; changed = 1; }

        v = PtInRect(&g_rectMore, pt) ? 1 : 0;
        if (v != g_moreHover) { g_moreHover = v; changed = 1; }

        v = PtInRect(&g_rectClose, pt) ? 1 : 0;
        if (v != g_closeHover) { g_closeHover = v; changed = 1; }

        v = (g_rectSearchClear.right > g_rectSearchClear.left &&
             PtInRect(&g_rectSearchClear, pt)) ? 1 : 0;
        if (v != g_searchClearHover) { g_searchClearHover = v; changed = 1; }

        v = PtInRect(&g_rectCopy, pt) ? 1 : 0;
        if (v != g_copyHover) { g_copyHover = v; changed = 1; }

        v = PtInRect(&g_rectPaste, pt) ? 1 : 0;
        if (v != g_pasteHover) { g_pasteHover = v; changed = 1; }

        v = PtInRect(&g_rectDel, pt) ? 1 : 0;
        if (v != g_delHover) { g_delHover = v; changed = 1; }

        v = (g_rectOpen.right > g_rectOpen.left &&
             PtInRect(&g_rectOpen, pt)) ? 1 : 0;
        if (v != g_openHover) { g_openHover = v; changed = 1; }

        v = -1;
        for (k = 0; k < 6; k++)
            if (g_rectFilter[k].right > g_rectFilter[k].left &&
                PtInRect(&g_rectFilter[k], pt)) { v = k; break; }
        if (v != g_filterHover) { g_filterHover = v; changed = 1; }

        v = PtInRect(&g_rectPin, pt) ? 1 : 0;
        if (v != g_pinHover) { g_pinHover = v; changed = 1; }

        v = (g_rectQcopy.right > g_rectQcopy.left && PtInRect(&g_rectQcopy, pt)) ? 1 : 0;
        if (v != g_qcopyHover) { g_qcopyHover = v; changed = 1; }

        v = (g_rectSbTh.right > g_rectSbTh.left && PtInRect(&g_rectSbTh, pt)) ? 1 : 0;
        if (v != g_sbHover) { g_sbHover = v; changed = 1; }

        /* 滚动条拖拽：位移按 (内容高-视口高)/(轨高-拇指高) 换算 */
        if (g_sbDrag) {
            RECT lr2 = list_rect();
            int trackH = g_rectSbTrack.bottom - g_rectSbTrack.top;
            int thumbH = g_rectSbTh.bottom - g_rectSbTh.top;
            int maxS = maxi(0, content_height() - (lr2.bottom - lr2.top));
            int dy = pt.y - g_sbDragY;
            g_scroll = g_sbDragScroll + (int)((long long)dy * maxS / maxi(1, trackH - thumbH));
            if (g_scroll < 0) g_scroll = 0;
            if (g_scroll > maxS) g_scroll = maxS;
            changed = 1;
        }

        if (g_ovKind != OV_NONE) {
            int h = ov_hit(pt);
            int mi = (h >= 0 && h < 1000) ? h : -1;
            int th = (h >= 1000) ? h - 1000 : -1;
            if (mi != g_ovHover) { g_ovHover = mi; changed = 1; }
            if (th != g_ovThHover) { g_ovThHover = th; changed = 1; }
        }
        if (g_dlgOpen) {
            v = PtInRect(&g_rectDlgNo, pt) ? 1 : 0;
            if (v != g_dlgNoHover) { g_dlgNoHover = v; changed = 1; }
            v = PtInRect(&g_rectDlgYes, pt) ? 1 : 0;
            if (v != g_dlgYesHover) { g_dlgYesHover = v; changed = 1; }
        }
        v = (g_rectToastUndo.right > g_rectToastUndo.left &&
             PtInRect(&g_rectToastUndo, pt)) ? 1 : 0;
        if (v != g_toastUndoHover) { g_toastUndoHover = v; g_tlKey[0] = 0; changed = 1; }

        /* 可点元素上用手型指针（设计稿 cursor:pointer） */
        {
            int hand = g_pinHover || g_moreHover || g_closeHover || g_searchClearHover ||
                       g_filterHover != -1 || g_copyHover || g_openHover || g_delHover ||
                       g_pasteHover ||
                       g_btnHover || g_qcopyHover || g_sbHover || g_sbDrag ||
                       g_ovHover >= 0 || g_ovThHover >= 0 || g_dlgNoHover || g_dlgYesHover ||
                       g_toastUndoHover || g_hover != -1;
            SetCursor(LoadCursorW(NULL, hand ? IDC_HAND : IDC_ARROW));
        }

        if (changed) {
            hf_sync();                                    /* 更新悬停过渡目标 */
            InvalidateRect(hwnd, NULL, FALSE);            /* 合并成一次重绘 */
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_hover != -1 || g_btnHover || g_moreHover || g_closeHover ||
            g_searchClearHover || g_filterHover != -1 || g_copyHover ||
            g_pasteHover ||
            g_openHover || g_delHover || g_pinHover || g_qcopyHover || g_sbHover ||
            g_ovHover != -1 || g_ovThHover != -1 || g_dlgNoHover || g_dlgYesHover ||
            g_toastUndoHover || g_actPress) {
            g_hover = -1;
            g_btnHover = 0;
            g_moreHover = 0;
            g_closeHover = 0;
            g_searchClearHover = 0;
            g_filterHover = -1;
            g_copyHover = 0;
            g_pasteHover = 0;
            g_openHover = 0;
            g_delHover = 0;
            g_pinHover = 0;
            g_qcopyHover = 0;
            g_sbHover = 0;
            g_ovHover = -1;
            g_ovThHover = -1;
            g_dlgNoHover = 0;
            g_dlgYesHover = 0;
            g_toastUndoHover = 0;
            g_actPress = 0;
            g_tlKey[0] = 0;
            hf_sync();
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        POINT pt;
        pt.x = LOWORD(lp);
        pt.y = HIWORD(lp);
        if (mat_mouse_down(hwnd, pt)) return 0;
        /* 标题栏空白：开始自己算拖动（浮层/弹层打开时不拖，让它们照常收点击） */
        if (g_ovKind == OV_NONE && !g_dlgOpen && !g_matOpen &&
            pt.y < S(HEADER_H_BASE) &&
            !PtInRect(&g_rectPin, pt) && !PtInRect(&g_rectMore, pt) &&
            !PtInRect(&g_rectClose, pt)) {
            glass_drag_press();
            return 0;
        }
        /* 滚动条拇指：按下开始拖拽 */
        if (g_rectSbTh.right > g_rectSbTh.left && PtInRect(&g_rectSbTh, pt)) {
            g_sbDrag = 1;
            g_sbDragY = pt.y;
            g_sbDragScroll = g_scroll;
            SetCapture(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        /* .abtn:active —— 按下即下移 1px，抬起还原 */
        if (g_ovKind == OV_NONE) {
            if (g_dlgOpen) {
                if (PtInRect(&g_rectDlgNo, pt)) g_actPress = 4;
                else if (PtInRect(&g_rectDlgYes, pt)) g_actPress = 5;
            } else if (PtInRect(&g_rectCopy, pt)) g_actPress = 1;
            else if (PtInRect(&g_rectPaste, pt)) g_actPress = 6;
            else if (g_rectOpen.right > g_rectOpen.left && PtInRect(&g_rectOpen, pt)) g_actPress = 2;
            else if (PtInRect(&g_rectDel, pt)) g_actPress = 3;
            if (g_actPress) InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT pt;
        int idx, k;
        pt.x = LOWORD(lp);
        pt.y = HIWORD(lp);
        /* 标题栏那一按：不管拖没拖动都到这里收尾（拖过的话松手补一帧干净画面） */
        if (g_dragCan) { glass_drag_end(); return 0; }
        if (mat_mouse_up(hwnd)) return 0;
        if (g_actPress) { g_actPress = 0; InvalidateRect(hwnd, NULL, FALSE); }

        /* 浮层优先：toast 撤销 → 菜单 → 确认框（同设计稿 z 序） */
        if (g_rectToastUndo.right > g_rectToastUndo.left && PtInRect(&g_rectToastUndo, pt)) {
            trash_undo();
            return 0;
        }
        if (g_ovKind != OV_NONE) {
            int h;
            /* 菜单打开时再点「三个点」= 收起菜单；否则会重新 ov_open_app */
            if (PtInRect(&g_rectMore, pt)) {
                ov_close();
                return 0;
            }
            h = ov_hit(pt);
            if (h >= 1000) {
                g_themeMode = h - 1000;
                ov_settings_save();
                apply_theme();
                glass_mark_dirty();    /* 玻璃底是按主题染色的，必须重建 */
                ov_open_app();          /* 切主题后重建菜单，同设计稿 openApp 再跑一遍 */
                if (g_panelVisible) lay_update();
                else InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (h >= 0) { ov_act(g_ov[h].act); return 0; }
            if (h == -2) return 0;      /* 菜单内空白：吞掉，不穿透 */
            ov_close();                 /* 菜单外：关掉，本次点击继续穿透 */
        }
        if (g_dlgOpen) {
            int h = dlg_hit(pt);
            if (h == 1) { dlg_close(); return 0; }
            if (h == 2) { dlg_yes(); return 0; }
            if (h == 0) return 0;
            dlg_close();                /* 点 scrim = 取消 */
            return 0;
        }
        if (g_sbDrag) {
            g_sbDrag = 0;
            ReleaseCapture();
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        /* 标题栏：常驻（固定）/ 设置 / 关闭 */
        if (PtInRect(&g_rectPin, pt)) {
            toast_show(L"面板已常驻：只能点叉号关闭", L"", IC_PIN, TH.accent, 0);
            return 0;
        }
        if (PtInRect(&g_rectMore, pt)) {
            ov_open_app();
            return 0;
        }
        if (PtInRect(&g_rectClose, pt)) { hide_panel(); return 0; }

        /* 滚动条轨道点击 = 跳转（拇指拖拽在 DOWN 里起） */
        if (g_rectSbTrack.right > g_rectSbTrack.left && PtInRect(&g_rectSbTrack, pt) &&
            !PtInRect(&g_rectSbTh, pt)) {
            RECT lr2 = list_rect();
            int trackH = g_rectSbTrack.bottom - g_rectSbTrack.top;
            int maxS = maxi(0, content_height() - (lr2.bottom - lr2.top));
            double f = (double)(pt.y - g_rectSbTrack.top) / maxi(1, trackH);
            g_scroll = (int)(f * maxS);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        /* 行内快速复制：选中 + 复制 + toast，面板不关 */
        if (g_rectQcopy.right > g_rectQcopy.left && PtInRect(&g_rectQcopy, pt)) {
            idx = hit_test(pt);
            if (idx >= 0) {
                int item = g_view[idx];
                set_sel(item);
                if (put_item_to_clipboard(item, 0))
                    ov_copy_toast(0);   /* put 会把这条提到 0，用旧下标会显示成隔壁那条 */
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }

        /* 搜索框：清除按钮 / 把焦点交回输入框 */
        {
            RECT sq;
            sq.left = SEARCH_X();
            sq.top = SEARCH_Y();
            sq.right = SEARCH_X() + SEARCH_W();
            sq.bottom = SEARCH_Y() + SEARCH_H();
            if (PtInRect(&sq, pt)) {
                if (g_rectSearchClear.right > g_rectSearchClear.left &&
                    PtInRect(&g_rectSearchClear, pt)) {
                    if (g_edit) { SetWindowTextW(g_edit, L""); SetFocus(g_edit); }
                    g_search[0] = 0;
                    g_scroll = 0; g_hover = -1;
                    build_view();
                } else if (g_edit) {
                    SetFocus(g_edit);
                }
                caret_kick();
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
        }

        /* 左栏筛选胶囊 */
        for (k = 0; k < 6; k++) {
            if (g_rectFilter[k].right > g_rectFilter[k].left &&
                PtInRect(&g_rectFilter[k], pt)) {
                if (g_filter != k) {
                    g_filter = k;
                    g_scroll = 0;
                    g_hover = -1;
                    build_view();
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
        }

        /* 底栏「清空全部」：STRATA 确认框（scrim + dlg），不再用系统 MessageBox */
        if (PtInRect(&g_btnClear, pt)) {
            dlg_open();
            return 0;
        }

        /* 右栏「复制到剪贴板」：设计稿行为 = 复制 + toast，面板保留 */
        if (PtInRect(&g_rectCopy, pt)) {
            if (g_sel >= 0 && g_sel < g_count) {
                if (put_item_to_clipboard(g_sel, 0)) ov_copy_toast(0);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }

        /* 右栏「粘贴到光标处」：复制该条 -> 关面板 -> 向前台窗口发 Ctrl+V */
        if (PtInRect(&g_rectPaste, pt)) {
            HWND back = g_prevFocus;
            if (g_sel >= 0 && g_sel < g_count) {
                if (!put_item_to_clipboard(g_sel, 0)) return 0;   /* 写不进剪贴板就别关面板 */
                hide_panel();
                paste_begin(back);
            }
            return 0;
        }

        /* 右栏「查看大图」（只有图片条目才有这个按钮） */
        if (g_rectOpen.right > g_rectOpen.left && PtInRect(&g_rectOpen, pt)) {
            if (g_sel >= 0 && g_sel < g_count && g_items[g_sel].type == ITEM_IMAGE)
                open_image_viewer(g_sel);
            return 0;
        }

        /* 右栏「删除这条」 */
        if (PtInRect(&g_rectDel, pt)) {
            int i;
            for (i = 0; i < g_viewCount; i++)
                if (g_view[i] == g_sel) { delete_row(i); break; }
            return 0;
        }

        /* 左栏列表：单击 = 选中并在右栏预览。
           （开了「单击条目直接粘贴」= 复制 + toast，面板保留，同设计稿 copyItem(it,false)） */
        idx = hit_test(pt);
        if (idx >= 0) {
            int item = g_view[idx];
            if (g_pasteOnClick) {
                set_sel(item);
                if (put_item_to_clipboard(item, 0)) ov_copy_toast(0);
                InvalidateRect(hwnd, NULL, FALSE);
            } else if (g_sel != item) {
                set_sel(item);
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        POINT pt;
        int idx;
        pt.x = LOWORD(lp);
        pt.y = HIWORD(lp);
        idx = hit_test(pt);
        if (idx >= 0) {
            HWND back = g_prevFocus;
            int  wantPaste = g_pasteOnClick;
            if (!put_item_to_clipboard(g_view[idx], 0)) return 0;
            hide_panel();
            if (wantPaste) paste_begin(back);
        } else if (g_rectImgPrev.right > g_rectImgPrev.left &&
                   PtInRect(&g_rectImgPrev, pt) &&
                   g_sel >= 0 && g_sel < g_count &&
                   g_items[g_sel].type == ITEM_IMAGE) {
            /* 双击右栏那张大图 = 用系统照片应用打开看原图 */
            open_image_viewer(g_sel);
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        POINT pt;
        int idx;
        pt.x = LOWORD(lp);
        pt.y = HIWORD(lp);
        idx = hit_test(pt);
        if (idx >= 0) ov_open_ctx(idx, pt);
        return 0;
    }

    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (g_ovKind != OV_NONE || g_dlgOpen) return 0;
        g_scroll -= (delta / WHEEL_DELTA) * S(64);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    case WM_ACTIVATE:
        /* 点击面板外部不再自动收起：面板只能由标题栏叉号关闭。
           失活时记下最后激活的外部窗口，供「粘贴到光标处」使用。 */
        if (LOWORD(wp) == WA_INACTIVE && !g_menuOpen && !g_modalOpen) {
            HWND fg = GetForegroundWindow();
            if (fg && fg != g_panel && fg != g_main) g_prevFocus = fg;
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOVE:
        shadow_follow();          /* 拖动标题栏时投影跟着走 */
        if (g_panelVisible && !g_dragMoving) {
            /* 不是我们自己在拖（DPI 变化、托盘定位等程序化移动）：按新位置补一帧 */
            g_glassLastMove = GetTickCount();
            glass_mark_dirty();
            lay_update();
        }
        return 0;
    case WM_NCCALCSIZE:
        if (wp) return 0;
        break;
    case WM_PRINTCLIENT:
        panel_draw((HDC)wp);
        return 0;
    case WM_PAINT:
        panel_paint();
        return 0;
    case WM_NCACTIVATE:
        return DefWindowProc(hwnd, msg, wp, lp);
    case WM_CLOSE:
        /* 面板只能点标题栏叉号关闭：Alt+F4 / 系统关闭消息一律忽略 */
        return 0;
    case WM_DESTROY:
        sheen_stop();
        glass_free_all();
        buf_free();
        lay_free();
        shadow_destroy();
        ov_free();
        if (g_hairBmp) { DeleteObject(g_hairBmp); g_hairBmp = NULL; g_hairW = 0; }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ======================= 托盘 ======================= */

static void traylog(const char *fmt, ...);   /* 前置声明，见下方定义 */

/* 结构大小：V2 = 无 guidItem/szInfoFlags 扩展；V3 = 到 hBalloonIcon */
#define NID_V2_SIZE  ((UINT)FIELD_OFFSET(NOTIFYICONDATAW, guidItem))
#define NID_V3_SIZE  ((UINT)sizeof(NOTIFYICONDATAW))

static void tray_add(void)
{
    NOTIFYICONDATAW nid;
    BOOL ok;

    traylog("tray_add: g_main=%p icon=%p sizeof(NID)=%u v2=%u",
            (void *)g_main, (void *)g_icon,
            (unsigned)sizeof(NOTIFYICONDATAW), (unsigned)NID_V2_SIZE);
    if (!g_main || !g_icon) { traylog("tray_add: ABORT (null hwnd/icon)"); return; }

    /* 方案 A：传统 uID 方式，V2 结构大小（兼容性最好，先试它） */
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = NID_V2_SIZE;
    nid.hWnd = g_main;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = TRAY_MSG;
    nid.hIcon = g_icon;
    _snwprintf(nid.szTip, 128, L"剪贴板历史 · 单击打开");
    SetLastError(0);
    ok = Shell_NotifyIconW(NIM_ADD, &nid);
    traylog("A: NIM_ADD uID=1 cbSize=V2 -> ok=%d err=%lu", (int)ok, GetLastError());
    if (ok) { g_useGuid = 0; g_trayOk = 1; return; }

    /* 方案 B：传统 uID 方式，完整结构大小 */
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = NID_V3_SIZE;
    nid.hWnd = g_main;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = TRAY_MSG;
    nid.hIcon = g_icon;
    _snwprintf(nid.szTip, 128, L"剪贴板历史 · 单击打开");
    SetLastError(0);
    ok = Shell_NotifyIconW(NIM_ADD, &nid);
    traylog("B: NIM_ADD uID=1 cbSize=V3 -> ok=%d err=%lu", (int)ok, GetLastError());
    if (ok) { g_useGuid = 0; g_trayOk = 1; return; }

    /* 方案 C：纯 GUID（需要完整结构大小才能读到 guidItem） */
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = NID_V3_SIZE;
    nid.hWnd = g_main;
    nid.uID = 0;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP | NIF_GUID;
    nid.uCallbackMessage = TRAY_MSG;
    nid.hIcon = g_icon;
    nid.guidItem = g_trayGuid;
    _snwprintf(nid.szTip, 128, L"剪贴板历史 · 单击打开");
    SetLastError(0);
    ok = Shell_NotifyIconW(NIM_ADD, &nid);
    traylog("C: NIM_ADD GUID cbSize=V3 -> ok=%d err=%lu", (int)ok, GetLastError());
    if (ok) { g_useGuid = 1; g_trayOk = 1; return; }

    traylog("tray_add: ALL FAILED");
    g_useGuid = 0;
}

static void tray_delete(void)
{
    NOTIFYICONDATAW nid;
    /* 两种标识都删一遍，覆盖不同注册方式留下的图标 */
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = g_main;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = g_main;
    nid.uID = 0;
    nid.uFlags = NIF_GUID;
    nid.guidItem = g_trayGuid;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

/* 诊断日志：把托盘注册的每一步结果写进 %APPDATA%\ClipHist\tray.log
   注意：只写纯 ASCII，不走宽字符流，避免 MinGW msvcrt 的 %ls 崩溃。 */
static void traylog(const char *fmt, ...)
{
    wchar_t p[MAX_PATH];
    FILE *f;
    va_list ap;
    if (!g_dataDir[0]) return;
    _snwprintf(p, MAX_PATH, L"%s\\tray.log", g_dataDir);
    CreateDirectoryW(g_dataDir, NULL);
    /* 日志只用于排障：超过 256KB 就重来，避免几年后攒成几十兆 */
    {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(p, GetFileExInfoStandard, &fad) &&
            fad.nFileSizeHigh == 0 && fad.nFileSizeLow > 256 * 1024)
            DeleteFileW(p);
    }
    f = _wfopen(p, L"ab");
    if (!f) return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fflush(f);
    fclose(f);
}

/* 弹气泡：既能告诉用户程序在跑，也会让 Win11 把图标临时提升到任务栏可见区 */
static void tray_balloon(const wchar_t *title, const wchar_t *text)
{
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = g_main;
    nid.uID = g_useGuid ? 0 : 1;
    nid.uFlags = NIF_INFO | (g_useGuid ? NIF_GUID : 0);
    if (g_useGuid) nid.guidItem = g_trayGuid;
    nid.dwInfoFlags = NIIF_INFO;
    wcsncpy(nid.szInfoTitle, title, 63);
    wcsncpy(nid.szInfo, text, 255);
    SetLastError(0);
    {
        BOOL ok = Shell_NotifyIconW(NIM_MODIFY, &nid);
        traylog("NIM_MODIFY balloon -> ok=%d err=%lu useGuid=%d",
                (int)ok, GetLastError(), g_useGuid);
    }
}

/* 打开系统「选择在任务栏上显示哪些图标」页面 */
static void open_tray_settings(void)
{
    HINSTANCE r = ShellExecuteW(NULL, L"open",
        L"shell:::{05d7b0f4-2121-4eff-bf6b-ed3f69b894d9}", NULL, NULL, SW_SHOW);
    if ((UINT_PTR)r <= 32)   /* 老路径不通（Win11 可能改版），退回设置应用 */
        ShellExecuteW(NULL, L"open", L"ms-settings:personalization-taskbar", NULL, NULL, SW_SHOW);
}

/* ---- 让图标常驻任务栏通知区 ------------------------------------------ */
static int ensure_promoted(void)
{
    HKEY root;
    DWORD idx, count;
    wchar_t subName[256];
    DWORD subLen;
    int found = 0;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings",
                      0, KEY_ALL_ACCESS | KEY_ENUMERATE_SUB_KEYS, &root) != ERROR_SUCCESS)
        return 1;

    if (RegQueryInfoKeyW(root, NULL, NULL, NULL, &count, NULL, NULL, NULL,
                         NULL, NULL, NULL, NULL) == ERROR_SUCCESS) {
        for (idx = 0; idx < count; idx++) {
            HKEY sub;
            wchar_t path[MAX_PATH * 2];
            DWORD size = sizeof(path), type = 0;
            subLen = 256;
            if (RegEnumKeyExW(root, idx, subName, &subLen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
                continue;
            if (RegOpenKeyExW(root, subName, 0, KEY_ALL_ACCESS, &sub) != ERROR_SUCCESS)
                continue;
            if (RegQueryValueExW(sub, L"ExecutablePath", NULL, &type, (BYTE *)path, &size) == ERROR_SUCCESS) {
                if (_wcsicmp(path, g_exePath) == 0) {
                    DWORD one = 1;
                    RegSetValueExW(sub, L"IsPromoted", 0, REG_DWORD, (BYTE *)&one, sizeof(one));
                    {
                        char kn[256];
                        WideCharToMultiByte(CP_ACP, 0, subName, -1, kn, 256, NULL, NULL);
                        traylog("ensure_promoted: matched key '%s' -> IsPromoted=1", kn);
                    }
                    found = 1;
                }
            }
            RegCloseKey(sub);
        }
    }

    {
        char ep[MAX_PATH * 2];
        WideCharToMultiByte(CP_ACP, 0, g_exePath, -1, ep, sizeof(ep), NULL, NULL);
        traylog("ensure_promoted: total=%u found=%d", (unsigned)count, found);
        traylog("ensure_promoted: exe=%s", ep);
    }

    /* 系统还没给这个程序建过条目，就自己建一条 */
    if (!found) {
        HKEY sub;
        wchar_t newName[64];
        DWORD one = 1;
        int n = 1;
        do {
            _snwprintf(newName, 64, L"%u", (unsigned)(0x40000000u + n));
            n++;
        } while (RegOpenKeyExW(root, newName, 0, KEY_QUERY_VALUE, &sub) == ERROR_SUCCESS &&
                 (RegCloseKey(sub), 1));

        if (RegCreateKeyExW(root, newName, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &sub, NULL) == ERROR_SUCCESS) {
            DWORD uid = 1;
            RegSetValueExW(sub, L"UID", 0, REG_DWORD, (BYTE *)&uid, sizeof(uid));
            RegSetValueExW(sub, L"ExecutablePath", 0, REG_SZ, (BYTE *)g_exePath,
                           (DWORD)((wcslen(g_exePath) + 1) * sizeof(wchar_t)));
            RegSetValueExW(sub, L"InitialTooltip", 0, REG_SZ, (BYTE *)L"剪贴板历史",
                           (DWORD)((wcslen(L"剪贴板历史") + 1) * sizeof(wchar_t)));
            RegSetValueExW(sub, L"IsPromoted", 0, REG_DWORD, (BYTE *)&one, sizeof(one));
            RegCloseKey(sub);
        }
    }

    RegCloseKey(root);
    return 0;
}

/* 记一个标记文件，便于日后判断这个用户是不是第一次用 */
static void mark_guided(void)
{
    wchar_t p[MAX_PATH];
    FILE *f;
    _snwprintf(p, MAX_PATH, L"%s\\guided", g_dataDir);
    CreateDirectoryW(g_dataDir, NULL);
    f = _wfopen(p, L"wb");
    if (f) fclose(f);
}

/* ======================= 开机自启 ======================= */

static int get_autostart(void)
{
    HKEY k;
    wchar_t buf[MAX_PATH];
    DWORD sz = sizeof(buf);
    int res = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, L"ClipHist", NULL, NULL, (BYTE *)buf, &sz) == ERROR_SUCCESS) res = 1;
        RegCloseKey(k);
    }
    return res;
}

static void set_autostart(int on)
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
        if (on) {
            wchar_t cmd[MAX_PATH + 16];
            _snwprintf(cmd, MAX_PATH + 16, L"\"%s\"", g_exePath);
            RegSetValueExW(k, L"ClipHist", 0, REG_SZ, (BYTE *)cmd, (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
        } else {
            RegDeleteValueW(k, L"ClipHist");
        }
        RegCloseKey(k);
    }
    g_autostart = get_autostart();
}

/* ======================= 应用菜单（托盘 / 面板标题栏共用） ======================= */

static void show_app_menu(int sx, int sy)
{
    HMENU m;
    int cmd;

    m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 10, L"打开历史面板");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (g_autostart ? MF_CHECKED : 0), 11, L"开机自启动");
    AppendMenuW(m, MF_STRING | (g_pasteOnClick ? MF_CHECKED : 0), 12, L"单击条目直接粘贴");
    AppendMenuW(m, MF_STRING | (g_paused ? MF_CHECKED : 0), 14, L"暂停记录剪贴板");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 18, L"找回图标（弹一次提示）");
    AppendMenuW(m, MF_STRING, 19, L"让图标常驻任务栏…");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 13, L"清空全部历史");
    AppendMenuW(m, MF_STRING, 15, L"打开数据目录");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, 17, L"退出");

    SetForegroundWindow(g_main);
    g_menuOpen = 1;
    cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, sx, sy, 0, g_main, NULL);
    g_menuOpen = 0;
    DestroyMenu(m);
    PostMessageW(g_main, WM_NULL, 0, 0);

    switch (cmd) {
    case 10: show_panel(); break;
    case 11: set_autostart(!g_autostart); break;
    case 12: g_pasteOnClick = !g_pasteOnClick; ov_settings_save(); break;
    case 14:
        g_paused = !g_paused;
        if (g_paused) {
            g_modalOpen = 1;
            MessageBoxW(g_main, L"已暂停记录：复制的内容不会进入历史，重启后自动恢复。",
                        APP_NAME, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
            g_modalOpen = 0;
        }
        break;
    case 13:
        {
            int r;
            g_modalOpen = 1;
            r = MessageBoxW(g_main, L"清空全部历史记录？此操作不可撤销。", APP_NAME,
                            MB_YESNO | MB_ICONWARNING);
            g_modalOpen = 0;
            if (r == IDYES) clear_all_keep_pinned(0);
        }
        break;
    case 15:
        ShellExecuteW(NULL, L"open", g_dataDir, NULL, NULL, SW_SHOW);
        break;
    case 18:
        tray_balloon(L"我在这里", L"点击这个剪贴板图标即可打开历史面板");
        break;
    case 19:
        open_tray_settings();
        {
            g_modalOpen = 1;
            MessageBoxW(g_main,
                L"请在打开的页面里找到「剪贴板历史」，把开关设为「开」。\n\n"
                L"设好之后图标就会常驻在任务栏通知区，和 ATK 等图标并排显示，重启也不会再被折叠。",
                APP_NAME, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
            g_modalOpen = 0;
        }
        break;
    case 17:
        save_history();
        tray_delete();
        PostQuitMessage(0);
        break;
    }
}

static void show_tray_menu(void)
{
    POINT pt;
    GetCursorPos(&pt);
    show_app_menu(pt.x, pt.y);
}

/* ======================= 主窗口 ======================= */

static void create_fonts(void)
{
    /* 本函数会被多次调用（WinMain、WM_CREATE、WM_DPICHANGED），
       不先释放旧句柄就会白泄 HFONT，长期换主题/换显示器会累积。 */
    if (g_fontBody)  { DeleteObject(g_fontBody);  g_fontBody = NULL; }
    if (g_fontSub)   { DeleteObject(g_fontSub);   g_fontSub = NULL; }
    if (g_fontEdit)  { DeleteObject(g_fontEdit);  g_fontEdit = NULL; }
    if (g_fontTitle) { DeleteObject(g_fontTitle); g_fontTitle = NULL; }
    if (g_fontMono)  { DeleteObject(g_fontMono);  g_fontMono = NULL; }
    if (g_fontMonoSm){ DeleteObject(g_fontMonoSm);g_fontMonoSm = NULL; }

    g_fontBody = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontSub = CreateFontW(-S(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontEdit = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    g_fontTitle = CreateFontW(-S(16), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    /* 路径 / 链接的预览用等宽字体，一眼能看出「这不是普通文本」 */
    g_fontMono = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    /* 筛选计数 / 分组条数 / 存储读数：小号等宽，对齐设计稿的 9.5–10px 数字 */
    g_fontMonoSm = CreateFontW(-S(10), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");

    /* 行高：两行预览要按它排版，算一次缓存住 */
    {
        HDC hdc = GetDC(NULL);
        HFONT old = (HFONT)SelectObject(hdc, g_fontBody);
        TEXTMETRICW tm;
        if (GetTextMetricsW(hdc, &tm)) g_lineH = tm.tmHeight + S(3);
        SelectObject(hdc, old);
        ReleaseDC(NULL, hdc);
        if (g_lineH < S(14)) g_lineH = S(18);
    }
}

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE:
        /* WM_CREATE 是在 CreateWindowExW 返回“之前”同步派发的，
           那时全局 g_main 还没被赋值。必须先把真实句柄存进来，
           否则 tray_add() 会用 NULL 句柄调 Shell_NotifyIconW 而失败。 */
        g_main = hwnd;
        create_fonts();
        apply_theme();
        init_paths();
        traylog("==== WM_CREATE: dataDir ready ====");
        load_history();
        src_load();
        build_view();
        tray_add();
        /* 托盘图标自愈：主要靠 TaskbarCreated 广播；这里只做 60s 一次的兜底，
           不再像以前那样 5s 一醒 —— 常驻程序不该把机器挡在低功耗状态外。 */
        SetTimer(hwnd, IDT_TRAY_WATCH, 60000, NULL);
        if (pAddListener) pAddListener(hwnd);
        else SetClipboardViewer(hwnd);
        return 0;
    case WM_CLIPBOARDUPDATE:
        on_clipboard_update();
        return 0;
    case WM_DRAWCLIPBOARD:
        on_clipboard_update();
        if (g_nextViewer) SendMessageW(g_nextViewer, msg, wp, lp);
        return 0;
    case WM_CHANGECBCHAIN:
        if ((HWND)wp == g_nextViewer) g_nextViewer = (HWND)lp;
        else if (g_nextViewer) SendMessageW(g_nextViewer, msg, wp, lp);
        return 0;
    case WM_TIMER:
        if (wp == IDT_SAVE) {
            /* 去抖：定时器只在"第一次变脏"时挂上，之后不再重置；
               所以连续复制也最多 2.5s 就会落一次盘，不会整段会话都不写。 */
            KillTimer(hwnd, IDT_SAVE);
            g_saveArmed = 0;
            if (g_dirtyTick) { g_dirtyTick = 0; save_history(); }
        }
        else if (wp == IDT_TRAY_WATCH) {
            /* 顺手清掉过期的撤销缓冲：没有 toast 在跑时没人做这件事 */
            if (g_trashTick && GetTickCount64() - g_trashTick > 6000) trash_release();
            if (g_trayOk) {
                /* 用 FindWindow 判断任务栏在不在：不在说明图标肯定丢了 */
                if (!FindWindowW(L"Shell_TrayWnd", NULL)) g_trayOk = 0;
            }
            if (!g_trayOk) {
                static int tries = 0;
                tray_add();
                if (g_trayOk) {
                    traylog("tray watch: recovered after %d tries", tries + 1);
                    tries = 0;
                    tray_balloon(L"剪贴板历史",
                        L"托盘图标已就位：单击打开剪贴板历史面板");
                } else if (++tries % 12 == 0) {
                    traylog("tray watch: still failing (%d tries)", tries);
                }
            }
        }
        return 0;
    case WM_APP + 3:   /* 由第二个实例转发过来的“清空”指令 */
        clear_all_keep_pinned(0);
        return 0;
    case TRAY_MSG:
        if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_RBUTTONUP ||
            LOWORD(lp) == NIN_SELECT || LOWORD(lp) == NIN_KEYSELECT || LOWORD(lp) == WM_LBUTTONDBLCLK) {
            if (LOWORD(lp) == WM_RBUTTONUP) show_tray_menu();
            else show_panel();
        } else if (LOWORD(lp) == WM_CONTEXTMENU) {
            show_tray_menu();
        }
        return 0;
    case WM_SETTINGCHANGE:
        if (lp && _wcsicmp((const wchar_t *)lp, L"ImmersiveColorSet") == 0) {
            apply_theme();
            glass_mark_dirty();
            if (g_panelVisible) lay_update();
        }
        return 0;
    case WM_DESTROY:
        save_history();
        tray_delete();
        if (pRemListener) pRemListener(hwnd);
        else if (g_nextViewer) ChangeClipboardChain(hwnd, g_nextViewer);
        if (g_brushPanelClass) { DeleteObject(g_brushPanelClass); g_brushPanelClass = NULL; }
        gc_reset();
        buf_free();
        if (g_fontBody)  { DeleteObject(g_fontBody);  g_fontBody = NULL; }
        if (g_fontSub)   { DeleteObject(g_fontSub);   g_fontSub = NULL; }
        if (g_fontEdit)  { DeleteObject(g_fontEdit);  g_fontEdit = NULL; }
        if (g_fontTitle) { DeleteObject(g_fontTitle); g_fontTitle = NULL; }
        if (g_fontMono)  { DeleteObject(g_fontMono);  g_fontMono = NULL; }
        if (g_fontMonoSm){ DeleteObject(g_fontMonoSm);g_fontMonoSm = NULL; }
        if (g_brushEdit) { DeleteObject(g_brushEdit); g_brushEdit = NULL; }
        PostQuitMessage(0);
        return 0;
    case WM_QUERYENDSESSION:
        save_history();
        return TRUE;
    case WM_ENDSESSION:
        save_history();
        return 0;
    }
    if (msg == g_msgTaskbarCreated && g_msgTaskbarCreated) {
        traylog("WM_TASKBARCREATED -> re-add tray");
        tray_delete();
        tray_add();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ======================= 入口 ======================= */

/* 崩溃兜底：把异常码和地址写进 tray.log，方便定位（正常路径不会走到这里） */
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep)
{
    if (ep && ep->ExceptionRecord)
        traylog("!! CRASH code=%08lx addr=%p",
                (unsigned long)ep->ExceptionRecord->ExceptionCode,
                ep->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_EXECUTE_HANDLER;
}

/* /dump：把当前分层位图原样写成 32bpp BMP。用于离线检查绘制结果，
   不依赖窗口是否真的显示出来（自动化测试/回归时很有用）。 */
static int dump_layer_bmp(const wchar_t *path)
{
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih;
    FILE *f;
    DWORD imgSize;

    if (!g_layBits || g_layW <= 0 || g_layH <= 0) return 0;
    imgSize = (DWORD)g_layW * (DWORD)g_layH * 4;
    memset(&fh, 0, sizeof(fh));
    memset(&ih, 0, sizeof(ih));
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + imgSize;
    ih.biSize = sizeof(ih);
    ih.biWidth = g_layW;
    ih.biHeight = -g_layH;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biCompression = BI_RGB;
    ih.biSizeImage = imgSize;
    f = _wfopen(path, L"wb");
    if (!f) return 0;
    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    fwrite(g_layBits, 1, imgSize, f);
    fclose(f);
    return 1;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR cmdLine, int nShow)
{
    WNDCLASSEXW wc;
    MSG msg;
    HANDLE hMutex;
    int i;
    int doClear = 0, doExit = 0, doShow = 0, doDump = 0;
    LPWSTR *argv = NULL;
    int argc = 0;

    (void)hPrev; (void)cmdLine; (void)nShow;
    SetUnhandledExceptionFilter(crash_filter);

    argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (i = 1; i < argc; i++) {
            if (_wcsicmp(argv[i], L"/clear") == 0) doClear = 1;
            else if (_wcsicmp(argv[i], L"/exit") == 0) doExit = 1;
            else if (_wcsicmp(argv[i], L"/show") == 0) doShow = 1;
            else if (_wcsicmp(argv[i], L"/dump") == 0) doDump = 1;
        }
    }

    hMutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(MAIN_CLASS, NULL);
        if (existing) {
            if (doExit) PostMessageW(existing, WM_CLOSE, 0, 0);
            else if (doClear) PostMessageW(existing, WM_APP + 3, 0, 0);
            else PostMessageW(existing, TRAY_MSG, 0, MAKELONG(WM_LBUTTONUP, 0));
        }
        if (argv) LocalFree(argv);
        CloseHandle(hMutex);
        return 0;
    }

    pAddListener = (PFN_AddClip)GetProcAddress(GetModuleHandleW(L"user32.dll"), "AddClipboardFormatListener");
    pRemListener = (PFN_RemClip)GetProcAddress(GetModuleHandleW(L"user32.dll"), "RemoveClipboardFormatListener");

    gp_init();                 /* GDI+ 抗锯齿表面；失败则自动退回 GDI */
    dw_init();                 /* DirectWrite 文字；失败则自动退回 GDI 的 DrawTextW */

    InitCommonControls();
    g_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = main_proc;
    wc.hInstance = hInst;
    wc.lpszClassName = MAIN_CLASS;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassExW(&wc);

    /* 面板窗口类：投影与圆角现在由分层窗口自绘，不再用 CS_DROPSHADOW */
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;   /* CS_DBLCLKS：列表双击复制要用 */
    wc.lpfnWndProc = panel_proc;
    wc.hInstance = hInst;
    wc.lpszClassName = PANEL_CLASS;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    g_brushPanelClass = CreateSolidBrush(RGB(249, 249, 251));
    wc.hbrBackground = g_brushPanelClass;
    RegisterClassExW(&wc);

    g_icon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    if (!g_icon) g_icon = LoadIconW(NULL, IDI_APPLICATION);

    /* 先用主显示器的 DPI 定缩放（多显示器切换由 WM_DPICHANGED 再校正） */
    {
        HDC hdc = GetDC(NULL);
        int dpi = GetDeviceCaps(hdc, LOGPIXELSY);
        ReleaseDC(NULL, hdc);
        if (dpi < 96) dpi = 96;
        g_scale = dpi / 96.0;
        if (g_scale < 1.0) g_scale = 1.0;
        if (g_scale > 2.5) g_scale = 2.5;
    }
    create_fonts();
    ov_settings_load();
    apply_theme();

    /* WS_EX_TOOLWINDOW：这个窗口只是消息宿主，永远不该出现在任务栏/Alt+Tab 里 */
    g_main = CreateWindowExW(WS_EX_TOOLWINDOW, MAIN_CLASS, APP_NAME, WS_OVERLAPPED,
                             CW_USEDEFAULT, CW_USEDEFAULT, 200, 120,
                             NULL, NULL, hInst, NULL);
    if (!g_main) { if (argv) LocalFree(argv); dw_shutdown(); gp_shutdown(); return 1; }

    g_panel = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED, PANEL_CLASS, L"",
                              WS_POPUP, 0, 0, S(PANEL_W_BASE), S(PANEL_H_BASE),
                              g_main, NULL, hInst, NULL);
    traylog("panel created %p (main=%p)", (void *)g_panel, (void *)g_main);
    shadow_create(hInst);

    /* 读取自启状态。
       原来 g_autostart 只在 set_autostart() 里被赋值，启动时永远是 0，
       于是托盘菜单里「开机自启动」这一项即使已经开了也显示为未勾选。 */
    g_autostart = get_autostart();

    {
        int firstRun = (GetFileAttributesW(g_dataFile) == INVALID_FILE_ATTRIBUTES);
        if (g_autostart) {
            /* 已开启就每次刷新一次路径：换了 exe 位置后自启项才会指向新路径
               （原实现只在"首次运行"时写，移动位置后自启一直指向旧路径） */
            set_autostart(1);
        } else if (firstRun) {
            /* 首次运行：默认写入开机自启（否则 Win11 会把它收进折叠区） */
            set_autostart(1);
        }
        /* 气泡只在首次运行弹：它本来是 Win11 提升托盘图标的辅助手段，
           但每次登录都弹会盖住面板右下角，正好压着"复制/粘贴"按钮。 */
        if (firstRun)
            tray_balloon(L"剪贴板历史已启动",
                L"单击任务栏托盘里的剪贴板图标打开历史面板。若看不到图标，右键它选「让图标常驻任务栏…」");
    }

    ensure_promoted();
    mark_guided();

    if (doDump) {
        wchar_t p[MAX_PATH];
        /* /dump 是离屏自检：面板没显示，正好可以安全地抓一张桌面快照，
           这样 dump 出来的位图里带的是真玻璃，而不是主题底色。 */
        glass_capture_screen();
        lay_update();
        _snwprintf(p, MAX_PATH, L"%s\\dump.bmp", g_dataDir);
        traylog("dump layer %dx%d ok=%d", g_layW, g_layH, dump_layer_bmp(p));
        if (argv) LocalFree(argv);
        tray_delete();
        dw_shutdown(); gp_shutdown();
        return 0;
    }

    if (doClear) clear_all_keep_pinned(0);
    if (doShow) show_panel();
    if (doExit) { save_history(); tray_delete(); dw_shutdown(); gp_shutdown(); return 0; }

    if (argv) LocalFree(argv);

    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CloseHandle(hMutex);
    dw_shutdown();
    gp_shutdown();
    return (int)msg.wParam;
}
