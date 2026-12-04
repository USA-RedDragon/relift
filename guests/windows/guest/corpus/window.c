/* A window: a registered class with its window procedure, a subclassed child, timers, GDI drawing into a DIB section, enumeration callbacks. */
#include <stdio.h>
#include <windows.h>

static int creates, timers, child_msgs;
static WNDPROC child_old;
static HWND child;

static unsigned long pixels_hash(HDC dc, HBITMAP bmp, int w, int h)
{
    (void)dc;
    BITMAP bm;
    GetObject(bmp, sizeof bm, &bm);
    const unsigned char *p = bm.bmBits;
    unsigned long x = 5381;
    for (int i = 0; i < w * h * 4; i++)
        x = x * 33 + p[i];
    return x;
}

static unsigned long draw(void)
{
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 64;
    bi.bmiHeader.biHeight = -64;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ old = SelectObject(dc, bmp);
    RECT all = { 0, 0, 64, 64 };
    HBRUSH bg = CreateSolidBrush(RGB(10, 20, 30));
    FillRect(dc, &all, bg);
    HBRUSH fg = CreateSolidBrush(RGB(200, 100, 50));
    RECT box = { 8, 8, 40, 30 };
    FillRect(dc, &box, fg);
    for (int i = 0; i < 64; i += 4)
        SetPixel(dc, i, 63 - i, RGB(i * 4, 255 - i * 4, 128));
    GdiFlush();
    printf("pixels at %06lx %06lx %06lx %06lx\n", (unsigned long)GetPixel(dc, 1, 1), (unsigned long)GetPixel(dc, 9, 9),
           (unsigned long)GetPixel(dc, 4, 59), (unsigned long)GetPixel(dc, 63, 0));
    unsigned long h = pixels_hash(dc, bmp, 64, 64);
    SelectObject(dc, old);
    DeleteObject(fg);
    DeleteObject(bg);
    DeleteObject(bmp);
    DeleteDC(dc);
    return h;
}

static LRESULT CALLBACK child_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_USER + 7) {
        child_msgs++;
        return 1234 + (LRESULT)wp;
    }
    return CallWindowProcW(child_old, w, m, wp, lp);
}

static BOOL CALLBACK count_child(HWND w, LPARAM lp)
{
    (void)w;
    (*(int *)lp)++;
    return TRUE;
}

static LRESULT CALLBACK main_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE:
        creates++;
        SetTimer(w, 1, 10, NULL);
        return 0;
    case WM_TIMER:
        if (++timers == 3) {
            KillTimer(w, 1);
            DestroyWindow(w);
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(w, &ps);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_USER + 1:
        return (LRESULT)(wp * 3 + lp);
    case WM_DESTROY:
        PostQuitMessage(7);
        return 0;
    default:
        return DefWindowProcW(w, m, wp, lp);
    }
}

int main(void)
{
    WNDCLASSEXW wc = { 0 };
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = main_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"relift_corpus_window";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    if (!RegisterClassExW(&wc))
        return 1;
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"relift", WS_OVERLAPPEDWINDOW, 10, 10, 200, 120, NULL, NULL,
                             wc.hInstance, NULL);
    child = CreateWindowExW(0, L"STATIC", L"child", WS_CHILD, 0, 0, 50, 20, w, NULL, wc.hInstance, NULL);
    child_old = (WNDPROC)SetWindowLongPtrW(child, GWLP_WNDPROC, (LONG_PTR)child_proc);
    printf("send %ld\n", (long)SendMessageW(w, WM_USER + 1, 5, 2));
    printf("child %ld\n", (long)SendMessageW(child, WM_USER + 7, 6, 0));
    int kids = 0;
    EnumChildWindows(w, count_child, (LPARAM)&kids);
    printf("children %d\n", kids);
    ShowWindow(w, SW_SHOWNOACTIVATE);
    UpdateWindow(w);
    MSG msg;
    int got;
    while ((got = GetMessageW(&msg, NULL, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    printf("quit %d creates %d timers %d child msgs %d\n", (int)msg.wParam, creates, timers, child_msgs);
    printf("pixels %lu\n", draw());
    return 0;
}
