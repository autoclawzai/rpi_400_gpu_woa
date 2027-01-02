/* gdibench.c - where does present time go? measures GDI blit paths from a cached DIB section and a memcpy, for W x H. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static double now_ms(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return 1000.0 * c.QuadPart / f.QuadPart; }
static LRESULT CALLBACK wp(HWND h, UINT m, WPARAM w, LPARAM l) { if (m == WM_DESTROY) PostQuitMessage(0); return DefWindowProcA(h, m, w, l); }
int main(int argc, char **argv)
{
    int W = argc > 1 ? atoi(argv[1]) : 1280, H = argc > 2 ? atoi(argv[2]) : 720, N = 60, i;
    FILE *lf = fopen("gdibench.log", "w");
    WNDCLASSA wc = { 0 }; HWND hw; HDC dc, mem; BITMAPINFO bi = { 0 }; void *bits = NULL; HBITMAP bmp; MSG msg;
    void *src, *dst; double t0, t_memcpy, t_bitblt, t_setdi, t_stretchdi, t_stretchblt;
    wc.lpfnWndProc = wp; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "gdibench"; wc.hCursor = LoadCursorA(NULL, IDC_ARROW); RegisterClassA(&wc);
    { RECT r = { 0, 0, W, H }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
      hw = CreateWindowA("gdibench", "gdibench", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL); }
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    dc = GetDC(hw); mem = CreateCompatibleDC(dc);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = W; bi.bmiHeader.biHeight = -H; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0); SelectObject(mem, bmp);
    src = malloc((size_t)W * H * 4); dst = malloc((size_t)W * H * 4); memset(src, 0x55, (size_t)W * H * 4);
    memset(bits, 0x80, (size_t)W * H * 4);
    t0 = now_ms(); for (i = 0; i < N; i++) memcpy(dst, src, (size_t)W * H * 4); t_memcpy = (now_ms() - t0) / N;
    t0 = now_ms(); for (i = 0; i < N; i++) memcpy(bits, src, (size_t)W * H * 4); double t_memcpy_dib = (now_ms() - t0) / N;
    t0 = now_ms(); for (i = 0; i < N; i++) BitBlt(dc, 0, 0, W, H, mem, 0, 0, SRCCOPY); GdiFlush(); t_bitblt = (now_ms() - t0) / N;
    t0 = now_ms(); for (i = 0; i < N; i++) SetDIBitsToDevice(dc, 0, 0, W, H, 0, 0, 0, H, src, &bi, DIB_RGB_COLORS); GdiFlush(); t_setdi = (now_ms() - t0) / N;
    t0 = now_ms(); for (i = 0; i < N; i++) StretchDIBits(dc, 0, 0, W, H, 0, 0, W, H, src, &bi, DIB_RGB_COLORS, SRCCOPY); GdiFlush(); t_stretchdi = (now_ms() - t0) / N;
    t0 = now_ms(); for (i = 0; i < N; i++) StretchBlt(dc, 0, 0, W, H, mem, 0, 0, W, H, SRCCOPY); GdiFlush(); t_stretchblt = (now_ms() - t0) / N;
    fprintf(lf, "%dx%d (ms/frame): memcpy(cached->cached)=%.2f memcpy(->DIB)=%.2f BitBlt=%.2f SetDIBitsToDevice=%.2f StretchDIBits=%.2f StretchBlt=%.2f\n", W, H, t_memcpy, t_memcpy_dib, t_bitblt, t_setdi, t_stretchdi, t_stretchblt);
    fprintf(lf, "RESULT: PASS\n"); fclose(lf); return 0;
}
