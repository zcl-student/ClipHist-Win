/* ============================================================
   cliphist_source.h  —  剪贴板条目的「来源应用」追踪
   ------------------------------------------------------------
   2026-11-28 新增（设计稿「来源应用」指标块）

   在剪贴板更新的那一刻，取当前前台窗口的进程名（去掉 .exe），
   记到与条目时间戳绑定的表里；条目被删除/淘汰时对应记录一起过期。

   持久化：%APPDATA%\ClipHist\src.dat
       magic  "CLIPSRC2"      (8 字节)
       DWORD  count
       记录 × count:
           long long ft        (8 字节, 与 Item.ft 同源)
           DWORD  nameBytes    (UTF-16LE 字节数)
           BYTE   name[nameBytes]

   旧版残留的 sources.dat (CLIPSRC1) 无人读取，启动时清理掉。
   ============================================================ */
#ifndef CLIPHIST_SOURCE_H
#define CLIPHIST_SOURCE_H

#ifndef PROCESS_QUERY_LIMITED_INFORMATION
#define PROCESS_QUERY_LIMITED_INFORMATION 0x1000
#endif

#define SRC_MAX        1024
#define SRC_NAME_MAX   32      /* wchar 个数（进程名最长也就 20 来个字符） */

typedef struct {
    long long ft;
    wchar_t  name[SRC_NAME_MAX];
} SrcRec;

static SrcRec g_src[SRC_MAX];
static int    g_srcCount = 0;
static wchar_t g_srcFile[MAX_PATH];

/* ---- 取当前前台窗口的进程名（不含路径、不含 .exe） ---- */
static void src_foreground_name(wchar_t *out, int outLen)
{
    HWND fg;
    DWORD pid = 0;
    HANDLE hp;
    wchar_t path[MAX_PATH];
    DWORD sz = MAX_PATH;
    const wchar_t *base;
    int n;

    out[0] = 0;
    fg = GetForegroundWindow();
    if (!fg) return;
    GetWindowThreadProcessId(fg, &pid);
    if (!pid) return;
    /* 面板自己抢到前台时（用户正看着历史列表），别把来源记成 ClipHist 自己 */
    if (pid == GetCurrentProcessId()) return;

    hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) hp = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!hp) return;
    if (QueryFullProcessImageNameW(hp, 0, path, &sz)) {
        base = wcsrchr(path, L'\\');
        base = base ? base + 1 : path;
        _snwprintf(out, outLen, L"%s", base);
        n = (int)wcslen(out);
        if (n > 4 && _wcsicmp(out + n - 4, L".exe") == 0) out[n - 4] = 0;
    }
    CloseHandle(hp);
}

/* ---- 记录一条来源 ----
   g_src 始终按 ft 升序排列：捕获是按时间顺序发生的，新条目几乎总是落在末尾，
   追加就是 O(1)；真出现乱序时用二分找插入点（memmove 一次）。 */
static void src_add(long long ft, const wchar_t *name)
{
    int lo, hi, mid, i;
    if (!name || !name[0]) return;
    if (g_srcCount >= SRC_MAX) {
        int drop = SRC_MAX / 4;
        memmove(g_src, g_src + drop, (size_t)(SRC_MAX - drop) * sizeof(SrcRec));
        g_srcCount = SRC_MAX - drop;
    }
    /* 二分找第一个 ft >= 目标的位置 */
    lo = 0; hi = g_srcCount;
    while (lo < hi) { mid = (lo + hi) / 2; if (g_src[mid].ft < ft) lo = mid + 1; else hi = mid; }
    if (lo < g_srcCount && g_src[lo].ft == ft) {          /* 同一时间戳：覆盖 */
        _snwprintf(g_src[lo].name, SRC_NAME_MAX, L"%s", name);
        return;
    }
    for (i = g_srcCount; i > lo; i--) g_src[i] = g_src[i - 1];
    g_src[lo].ft = ft;
    _snwprintf(g_src[lo].name, SRC_NAME_MAX, L"%s", name);
    g_srcCount++;
}

/* ---- 按时间戳查来源；查不到返回空串 ---- */
static const wchar_t *src_lookup(long long ft)
{
    int lo = 0, hi = g_srcCount - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (g_src[mid].ft == ft) return g_src[mid].name;
        if (g_src[mid].ft < ft) lo = mid + 1; else hi = mid - 1;
    }
    return L"";
}

/* ---- 给 UI 用的来源名：查不到就显示破折号（老条目没有来源记录） ---- */
static const wchar_t *srcNameOf(long long ft)
{
    const wchar_t *n = src_lookup(ft);
    return (n && n[0]) ? n : L"—";
}

/* ---- 持久化 ---- */
static void src_save(void)
{
    FILE *f;
    int i, ok;
    DWORD cnt;
    wchar_t tmp[MAX_PATH];

    if (!g_srcFile[0]) return;
    _snwprintf(tmp, MAX_PATH, L"%s.tmp", g_srcFile);
    f = _wfopen(tmp, L"wb");
    if (!f) return;
    fwrite("CLIPSRC2", 1, 8, f);
    cnt = (DWORD)g_srcCount;
    fwrite(&cnt, 4, 1, f);
    for (i = 0; i < g_srcCount; i++) {
        DWORD nb = (DWORD)((wcslen(g_src[i].name) + 1) * sizeof(wchar_t));
        fwrite(&g_src[i].ft, 8, 1, f);
        fwrite(&nb, 4, 1, f);
        fwrite(g_src[i].name, 1, nb, f);
    }
    ok = (ferror(f) == 0);
    if (ok) { fflush(f); _commit(_fileno(f)); }
    ok = ok && (ferror(f) == 0);
    fclose(f);
    if (ok) {
        if (!ReplaceFileW(g_srcFile, tmp, NULL, REPLACEFILE_WRITE_THROUGH, NULL, NULL))
            if (!MoveFileExW(tmp, g_srcFile,
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                DeleteFileW(tmp);
    } else {
        DeleteFileW(tmp);
    }
}

static void src_load(void)
{
    FILE *f;
    char magic[8];
    DWORD cnt = 0, i;

    if (!g_srcFile[0]) return;
    f = _wfopen(g_srcFile, L"rb");
    if (!f) return;
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "CLIPSRC2", 8) != 0) { fclose(f); return; }
    if (fread(&cnt, 4, 1, f) != 1) { fclose(f); return; }
    if (cnt > SRC_MAX) cnt = SRC_MAX;
    for (i = 0; i < cnt; i++) {
        long long ft = 0;
        DWORD nb = 0;
        if (fread(&ft, 8, 1, f) != 1) break;
        if (fread(&nb, 4, 1, f) != 1) break;
        if (nb == 0 || nb > SRC_NAME_MAX * sizeof(wchar_t)) break;
        g_src[i].ft = ft;
        if (fread(g_src[i].name, 1, nb, f) != nb) break;
        g_src[i].name[SRC_NAME_MAX - 1] = 0;
    }
    g_srcCount = (int)i;
    fclose(f);
}

/* ---- 启动时清理旧版残留文件 ---- */
static void src_cleanup_legacy(const wchar_t *dataDir)
{
    wchar_t p[MAX_PATH];
    _snwprintf(p, MAX_PATH, L"%s\\sources.dat", dataDir);
    DeleteFileW(p);      /* CLIPSRC1：当前版本不读它，留着只是占地方 */
    _snwprintf(p, MAX_PATH, L"%s\\history.dat.round5bak", dataDir);
    DeleteFileW(p);      /* 早期版本的备份，26MB 白占空间 */
    _snwprintf(p, MAX_PATH, L"%s\\history.tmp", dataDir);
    DeleteFileW(p);      /* 上次写盘失败的残留临时文件 */
}

#endif /* CLIPHIST_SOURCE_H */
