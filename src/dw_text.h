#ifndef DW_TEXT_H
#define DW_TEXT_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* DirectWrite 文字渲染桥：
   成功返回 1，失败返回 0（调用方退回 GDI 的 DrawTextW）。
   flags 使用 DT_* 的子集：SINGLELINE / WORDBREAK / LEFT / CENTER / RIGHT /
   VCENTER / BOTTOM / NOPREFIX / END_ELLIPSIS / CALCRECT。 */
int  dw_init(void);
void dw_shutdown(void);

int  dw_draw(HDC hdc, const wchar_t *text, int len, const RECT *rc, UINT flags,
             COLORREF color, HFONT font, float scale, int surfW, int surfH);

int  dw_measure(HDC hdc, const wchar_t *text, int len, HFONT font, float scale,
                int maxW, int maxH, UINT flags, int *outW, int *outH);

#ifdef __cplusplus
}
#endif

#endif
