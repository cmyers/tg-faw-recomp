/*
 * Window and Direct3D 11 output for the runtime (Windows only): the game picture scaled on the
 * GPU, keyboard and mouse. Settings live in settings.c.
 */
#include "rtint.h"
#include "terrain.h"
#include "display_win.h"
#include "video.h"
#include "input.h"
#include "overlay.h"
#include "settings.h"
#include "savestate.h"
#include "wide.h"
#include "terrain_gpu_win.h"
#include "movie_gpu_win.h"
#define COBJMACROS
#include <d3d11.h>
#include <dxgi1_5.h>
#include <d3dcompiler.h>

/* ---------- window and input ---------- */
HWND hwnd;
static uint32_t framebuf[1024 * 768];
static int cur_display = -1;                  /* mode the window is in now */
static void view_rect(RECT *cr, int w, int h, RECT *out) {
    int cw = cr->right, ch = cr->bottom;
    double ar = (w > 640 && h == 480) ? (double)w / h : 4.0 / 3.0;   /* widescreen frames keep their own shape */
    int ow = cw, oh = (int)(cw / ar + 0.5);
    if (oh > ch) { oh = ch; ow = (int)(ch * ar + 0.5); }
    out->left = (cw - ow) / 2; out->top = (ch - oh) / 2; out->right = out->left + ow; out->bottom = out->top + oh;
}
static void key_event(LPARAM lp, int up) {
    int sc = (lp >> 16) & 0xFF, ext = (lp >> 24) & 1;
    if (!sc) return;
    if (!ext && (sc == 0x57 || sc == 0x58)) { if (!up) ss_request = sc == 0x57 ? 1 : 2; return; }   /* F11 save, F12 load (savestate.c) */
    if (!ext && sc == 0x46) { if (!up) terrain_cycle_req = 1; return; }   /* Scroll Lock: terrain original <-> 3d (terrain.c) */
    LOCK(ilock);
    if (ov_open) { if (!up) overlay_key_locked(sc); UNLOCK(ilock); return; }   /* the controller setup screen */
    if (ext) kbd_push_locked(0xE0);
    kbd_push_locked(sc | (up ? 0x80 : 0));
    UNLOCK(ilock);
}
static void mouse_event_at(LPARAM lp, int btn_set, int btn_clear) {
    int W = (vmode == 0x101 && vw > 640) ? vw : 640;   /* widescreen: the game's 640-wide space is in the middle */
    RECT cr, vr; GetClientRect(hwnd, &cr); view_rect(&cr, W, 480, &vr);
    int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
    int gx = (x - vr.left) * W / (vr.right - vr.left + 1) - (W - 640) / 2, gy = (y - vr.top) * 480 / (vr.bottom - vr.top + 1);
    if (gx < 0) gx = 0;
    if (gx > 639) gx = 639;
    if (gy < 0) gy = 0;
    if (gy > 479) gy = 479;
    LOCK(ilock);
    if (ov_open) { mx = gx; my = gy; overlay_mouse_locked(gx, gy, btn_set); UNLOCK(ilock); return; }
    mx = gx; my = gy; mbtn = (mbtn | btn_set) & ~btn_clear; queue_mouse_locked();
    UNLOCK(ilock);
}
/* Widescreen menus are 640 wide in the middle of the screen, and the game's pointer stops at their
 * edges: while a menu is up (and the window has the focus) the mouse is kept to that area, so the
 * pointer doesn't stick at the edge while the mouse goes on into the sides. */
static int mouse_clipped;
static void mouse_confine(void) {
    int want = wide_ui && wide_on() && GetForegroundWindow() == hwnd && !IsIconic(hwnd);
    if (want) {
        RECT cr, vr; GetClientRect(hwnd, &cr); view_rect(&cr, vw, 480, &vr);
        int vwid = vr.right - vr.left, side = (vw - 640) / 2;
        RECT r = { vr.left + side * vwid / vw, vr.top, vr.left + (side + 640) * vwid / vw, vr.bottom };
        POINT a = { r.left, r.top }, b = { r.right, r.bottom };
        ClientToScreen(hwnd, &a); ClientToScreen(hwnd, &b);
        RECT s = { a.x, a.y, b.x, b.y }, cur;
        if (!mouse_clipped || !GetClipCursor(&cur) || memcmp(&cur, &s, sizeof s)) { ClipCursor(&s); mouse_clipped = 1; }
    } else if (mouse_clipped) { ClipCursor(NULL); mouse_clipped = 0; }
}
static void mouse_release(void) { if (mouse_clipped) { ClipCursor(NULL); mouse_clipped = 0; } }
static volatile int want_toggle, resized;
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: resized = 1; return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (m == WM_SYSKEYDOWN && wp == VK_F4) break;
        if (m == WM_SYSKEYDOWN && wp == VK_RETURN) { if (!(lp & (1 << 30))) want_toggle = 1; return 0; }
        key_event(lp, 0); return 0;
    case WM_KEYUP: case WM_SYSKEYUP:
        if (wp == VK_RETURN && (GetKeyState(VK_MENU) & 0x8000)) return 0;
        key_event(lp, 1); return 0;
    case WM_SYSCHAR: case WM_CHAR: return 0;
    case WM_MOUSEMOVE: mouse_event_at(lp, 0, 0); return 0;
    case WM_LBUTTONDOWN: SetCapture(h); mouse_event_at(lp, 1, 0); return 0;
    case WM_LBUTTONUP: ReleaseCapture(); mouse_event_at(lp, 0, 1); return 0;
    case WM_RBUTTONDOWN: mouse_event_at(lp, 2, 0); return 0;
    case WM_RBUTTONUP: mouse_event_at(lp, 0, 2); return 0;
    case WM_SETCURSOR: if (LOWORD(lp) == HTCLIENT) { SetCursor(NULL); return TRUE; } break;
    case WM_ACTIVATE: if (LOWORD(wp) == WA_INACTIVE && mouse_clipped) { ClipCursor(NULL); mouse_clipped = 0; } break;
    case WM_CLOSE: case WM_DESTROY: if (mouse_clipped) ClipCursor(NULL); lg("window closed\n"); fflush(logfp); ExitProcess(0);
    }
    return DefWindowProcA(h, m, wp, lp);
}

/* ---------- Direct3D 11 ---------- */
static ID3D11Device *dev; static ID3D11DeviceContext *ctx;
static IDXGISwapChain1 *swap; static ID3D11RenderTargetView *rtv;
static ID3D11Texture2D *tex; static ID3D11ShaderResourceView *srv; static int tex_w, tex_h;
static ID3D11VertexShader *vs; static ID3D11PixelShader *ps;
static ID3D11SamplerState *samp_lin, *samp_point; static ID3D11Buffer *cbuf;
static HANDLE swap_wait; static int tearing_ok;
static const char shader_src[] =
    "cbuffer C : register(b0) { float2 tex_size; float2 out_size; float mode; float3 pad; };\n"
    "Texture2D T : register(t0); SamplerState S : register(s0);\n"
    "struct V { float4 p : SV_POSITION; float2 uv : TEXCOORD0; };\n"
    "V vs_main(uint id : SV_VertexID) { V o; float2 uv = float2((id << 1) & 2, id & 2);\n"
    "  o.uv = uv; o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
    "float4 ps_main(V i) : SV_TARGET {\n"
    "  if (mode < 0.5) {                       // sharp: whole texels stay crisp, edges blend over one output pixel\n"
    "    float2 scale = max(floor(out_size / tex_size), 1.0);\n"
    "    float2 texel = i.uv * tex_size; float2 fl = floor(texel); float2 s = frac(texel) - 0.5;\n"
    "    float2 range = 0.5 - 0.5 / scale; float2 f = (s - clamp(s, -range, range)) * scale + 0.5;\n"
    "    return T.Sample(S, (fl + f) / tex_size);   // (alpha: the terrain marks, for terrain_gpu)\n"
    "  }\n"
    "  return T.Sample(S, i.uv);\n"
    "}\n";
static int d3d_shaders(void) {
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    if (!dc) { lg("display: d3dcompiler_47.dll missing\n"); return 0; }
    HRESULT (WINAPI *compile)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **) =
        (void *)GetProcAddress(dc, "D3DCompile");
    ID3DBlob *b = NULL, *err = NULL;
    if (FAILED(compile(shader_src, sizeof shader_src - 1, "tgvm", NULL, NULL, "vs_main", "vs_4_0", 0, 0, &b, &err))) {
        lg("display: vertex shader: %s\n", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?"); return 0; }
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &vs); ID3D10Blob_Release(b);
    if (FAILED(compile(shader_src, sizeof shader_src - 1, "tgvm", NULL, NULL, "ps_main", "ps_4_0", 0, 0, &b, &err))) {
        lg("display: pixel shader: %s\n", err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?"); return 0; }
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &ps); ID3D10Blob_Release(b);
    D3D11_SAMPLER_DESC sd; memset(&sd, 0, sizeof sd);
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; ID3D11Device_CreateSamplerState(dev, &sd, &samp_lin);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT; ID3D11Device_CreateSamplerState(dev, &sd, &samp_point);
    D3D11_BUFFER_DESC bd; memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 32;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &cbuf);
    return 1;
}
static void d3d_targets(void) {
    if (rtv) { ID3D11RenderTargetView_Release(rtv); rtv = NULL; }
    ID3D11Texture2D *bb;
    if (SUCCEEDED(IDXGISwapChain1_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&bb))) {
        ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &rtv); ID3D11Texture2D_Release(bb);
    }
}
static UINT swap_flags(void) {
    return DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (tearing_ok ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0) | DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
}
static int d3d_init(void) {
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_10_0, got;
    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &fl, 1, D3D11_SDK_VERSION, &dev, &got, &ctx))) {
        lg("display: no Direct3D 11 device\n"); return 0; }
    IDXGIDevice *xd; IDXGIAdapter *ad; IDXGIFactory2 *fac;
    ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&xd);
    IDXGIDevice_GetAdapter(xd, &ad); IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory2, (void **)&fac);
    IDXGIFactory5 *f5;
    if (SUCCEEDED(IDXGIFactory2_QueryInterface(fac, &IID_IDXGIFactory5, (void **)&f5))) {
        BOOL t = FALSE;
        if (SUCCEEDED(IDXGIFactory5_CheckFeatureSupport(f5, DXGI_FEATURE_PRESENT_ALLOW_TEARING, &t, sizeof t))) tearing_ok = t;
        IDXGIFactory5_Release(f5);
    }
    DXGI_SWAP_CHAIN_DESC1 sd; memset(&sd, 0, sizeof sd);
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; sd.Flags = swap_flags();
    if (FAILED(IDXGIFactory2_CreateSwapChainForHwnd(fac, (IUnknown *)dev, hwnd, &sd, NULL, NULL, &swap))) {
        lg("display: swap chain failed\n");
        return 0;
    }
    IDXGIFactory2_MakeWindowAssociation(fac, hwnd, DXGI_MWA_NO_ALT_ENTER);
    IDXGISwapChain2 *s2;
    if (SUCCEEDED(IDXGISwapChain1_QueryInterface(swap, &IID_IDXGISwapChain2, (void **)&s2))) {
        IDXGISwapChain2_SetMaximumFrameLatency(s2, 1);
        swap_wait = IDXGISwapChain2_GetFrameLatencyWaitableObject(s2);
        IDXGISwapChain2_Release(s2);
    }
    IDXGIFactory2_Release(fac); IDXGIAdapter_Release(ad); IDXGIDevice_Release(xd);
    d3d_targets();
    lg("display: Direct3D 11 ready (tearing %s)\n", tearing_ok ? "supported" : "not supported");
    return d3d_shaders();
}
static void d3d_texture(int w, int h) {
    if (tex && w == tex_w && h == tex_h) return;
    if (srv) ID3D11ShaderResourceView_Release(srv);
    if (tex) ID3D11Texture2D_Release(tex);
    D3D11_TEXTURE2D_DESC td; memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DYNAMIC; td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &tex);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)tex, NULL, &srv);
    tex_w = w; tex_h = h;
}
static tgpu *tg;                               /* terrain_gpu (terrain_gpu_win.c) */
static terrain_gview tg_view;
static int tg_have;                            /* tg_view belongs to the picture in framebuf */
static void d3d_draw(const uint32_t *px, int w, int h, int have, int snap) {
    RECT cr; GetClientRect(hwnd, &cr);
    if (cr.right <= 0 || cr.bottom <= 0 || !rtv) return;
    float black[4] = { 0, 0, 0, 1 };
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, black);
    if (!have) return;
    d3d_texture(w, h);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        for (int y = 0; y < h; y++) memcpy((uint8_t *)m.pData + y * m.RowPitch, px + y * w, w * 4);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)tex, 0);
    }
    RECT vr; view_rect(&cr, w, h, &vr);
    D3D11_VIEWPORT vp = { (float)vr.left, (float)vr.top, (float)(vr.right - vr.left), (float)(vr.bottom - vr.top), 0, 1 };
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float *c = m.pData; c[0] = (float)w; c[1] = (float)h; c[2] = vp.Width; c[3] = vp.Height; c[4] = (float)cfg.scaling;
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cbuf, 0);
    }
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cbuf);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, cfg.scaling == SCALE_PIXEL ? &samp_point : &samp_lin);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    if (tg && tg_have) tgpu_draw(tg, rtv, cr.right, cr.bottom, &vp, w, h, srv, &tg_view);
    /* a movie frame: the game's own 320x200 frame scaled over its doubled copy (movie_gpu_win.c) */
    static mgpu *mg; static int mg_tried;
    if (snap && shown_movie.ok && movie_filter == MOVIE_SMOOTH) {
        if (!mg_tried) { mg_tried = 1; mg = mgpu_create(dev); }
        if (mg) {
            float sx = vp.Width / w, sy = vp.Height / h;
            mgpu_draw(mg, ctx, rtv, &shown_movie, vp.TopLeftX + shown_movie.x * sx, vp.TopLeftY + shown_movie.y * sy,
                      2 * MOVIE_W * sx, 2 * MOVIE_H * sy);
        }
    }
}

/* ---------- display modes ---------- */
static RECT saved_window;
static void monitor_rect(RECT *r) {
    MONITORINFO mi = { .cbSize = sizeof mi }; GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi); *r = mi.rcMonitor;
}
/* Fullscreen = a borderless window covering the monitor, after switching the monitor to the
 * configured resolution (if one is set). Windows gives a full-screen flip-model window the
 * same direct path to the display as old exclusive mode, and restores the desktop mode on exit. */
static int mode_changed;
static void set_display(int mode) {
    if (cur_display == DISP_FULLSCREEN && mode != DISP_FULLSCREEN && mode_changed) {
        ChangeDisplaySettingsExA(NULL, NULL, NULL, 0, NULL);
        mode_changed = 0;
    }
    if (cur_display == DISP_WINDOWED && mode != DISP_WINDOWED) GetWindowRect(hwnd, &saved_window);
    if (mode == DISP_FULLSCREEN && cfg.width > 0 && cfg.height > 0) {
        DEVMODEA dm; memset(&dm, 0, sizeof dm); dm.dmSize = sizeof dm;
        dm.dmPelsWidth = cfg.width; dm.dmPelsHeight = cfg.height; dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        LONG r = ChangeDisplaySettingsExA(NULL, &dm, NULL, CDS_FULLSCREEN, NULL);
        if (r == DISP_CHANGE_SUCCESSFUL) mode_changed = 1;
        else lg("display: the monitor refused %dx%d (%ld); using its current resolution\n", cfg.width, cfg.height, r);
    }
    if (mode == DISP_WINDOWED) {
        SetWindowLongA(hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        RECT r = saved_window;
        if (r.right <= r.left) {               /* first time: configured size, or 85% of the screen height */
            RECT wa; SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
            int ch = cfg.height > 0 ? cfg.height : (wa.bottom - wa.top) * 85 / 100, cw = cfg.width > 0 ? cfg.width : ch * 4 / 3;
            RECT a = { 0, 0, cw, ch }; AdjustWindowRect(&a, WS_OVERLAPPEDWINDOW, FALSE);
            int ww = a.right - a.left, wh = a.bottom - a.top;
            r.left = wa.left + (wa.right - wa.left - ww) / 2;
            r.top = wa.top + (wa.bottom - wa.top - wh) / 2;
            r.right = r.left + ww;
            r.bottom = r.top + wh;
        }
        SetWindowPos(hwnd, HWND_NOTOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else {
        RECT m; monitor_rect(&m);
        SetWindowLongA(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd, HWND_TOP, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
    cur_display = mode; resized = 1;
    lg("display: %s\n", disp_names[mode]);
}
static void handle_resize(void) {
    if (!resized || !swap) return;
    resized = 0;
    if (rtv) { ID3D11DeviceContext_OMSetRenderTargets(ctx, 0, NULL, NULL); ID3D11RenderTargetView_Release(rtv); rtv = NULL; }
    IDXGISwapChain1_ResizeBuffers(swap, 0, 0, 0, DXGI_FORMAT_UNKNOWN, swap_flags());
    d3d_targets();
}

/* ---------- display thread ---------- */
DWORD WINAPI ui_thread(LPVOID p) {
    (void)p;
    atexit(mouse_release);
    WNDCLASSA wc; memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "tgvm"; wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    {   /* the game's own icon, from the player's CD (TOPGUN.ICO in the game folder) */
        char ico[MAX_PATH]; snprintf(ico, sizeof ico, "%s\\TOPGUN.ICO", gamedir);
        wc.hIcon = (HICON)LoadImageA(NULL, ico, IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE);
    }
    RegisterClassA(&wc);
    hwnd = CreateWindowA("tgvm", "Top Gun: Fire at Will", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 640, 480, NULL, NULL,
                         wc.hInstance, NULL);
    cur_display = DISP_WINDOWED; set_display(DISP_WINDOWED);
    if (!d3d_init()) die("display: Direct3D 11 is not available\n");
    tg = tgpu_new(dev, ctx); terrain_gpu_ready = tg != NULL;
    if (cfg.display != DISP_WINDOWED) set_display(cfg.display);
    int last_full = cfg.display != DISP_WINDOWED ? cfg.display : DISP_BORDERLESS;
    long shown = -1; double win_t = now_s(); long win_vb = 0;
    for (;;) {
        /* One pass per display refresh with v-sync (the swap chain's waitable object releases us
         * once per refresh); without it, one pass per finished frame or every 16 ms. */
        if (cfg.vsync && swap_wait) WaitForSingleObjectEx(swap_wait, 100, TRUE);
        else MsgWaitForMultipleObjects(1, &frame_event, FALSE, 16, QS_ALLINPUT);
        double tn = now_s();
        if (cfg.vsync) {
            vblanks++; SetEvent(vblank_event);
            if (tn - win_t >= 1.0) {   /* measured refresh rate; implausible values fall back to clock pacing */
                double hz = (vblanks - win_vb) / (tn - win_t);
                refresh_hz = (hz > 30 && hz < 500) ? hz : 0;
                static int logged; if (logged++ < 3 || !refresh_hz) lg("  display refresh %.1f Hz\n", hz);
                win_t = tn; win_vb = vblanks;
            }
        }
        MSG msg; while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        if (want_toggle) {                      /* Alt+Enter */
            want_toggle = 0;
            if (cur_display == DISP_WINDOWED) set_display(last_full); else { last_full = cur_display; set_display(DISP_WINDOWED); }
            cfg.display = cur_display; cfg_save();
        }
        handle_resize();
        mouse_confine();
        /* While frames are flowing, the frame released at this refresh is usually finished a few
         * ms later: wait for it (up to 12 ms) so it makes the next refresh, one frame per refresh. */
        if (cfg.vsync && now_s() - snap_time < 0.2 && snap_seq == shown) {
            double until = tn + 0.012;
            while (snap_seq == shown && now_s() < until) {
                MsgWaitForMultipleObjects(1, &frame_event, FALSE, (DWORD)((until - now_s()) * 1000) + 1, QS_ALLINPUT);
                while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
            }
        }
        int fresh = snap_seq != shown && now_s() - snap_time < 0.2;
        int w = 640, hh = 480, ok, snap = 1;
        /* the picture and its terrain view are taken together under the snapshot's lock: a view taken after the next
         * snapshot belonged to the next frame and drew the surface a frame out (flicker at the terrain's edges) */
        tg_have = 0;
        if (fresh) { shown = snap_seq; LOCK(slock); ok = compose_snap(framebuf, &w, &hh); tg_have = tg && terrain_gpu_view(&tg_view, 1); UNLOCK(slock); }
        else if (now_s() - snap_time >= 0.2) { ok = compose(framebuf, &w, &hh); tg_have = tg && terrain_gpu_view(&tg_view, 0); snap = 0; }   /* menus: live picture (over a paused scene the terrain stays: terrain_apply) */
        else if (cfg.vsync) { LOCK(slock); ok = compose_snap(framebuf, &w, &hh); tg_have = tg && terrain_gpu_view(&tg_view, 1); UNLOCK(slock); }   /* repeat the last frame */
        else continue;
        d3d_draw(framebuf, w, hh, ok, snap);
        UINT flags = (!cfg.vsync && tearing_ok && cur_display != DISP_FULLSCREEN) ? DXGI_PRESENT_ALLOW_TEARING : 0;
        IDXGISwapChain1_Present(swap, cfg.vsync ? 1 : 0, flags);
        if (fresh) {   /* present-timing stats for the log */
            static double lastp, maxgap, win0; static long np; double t = now_s();
            if (lastp && t - lastp > maxgap) maxgap = t - lastp;
            lastp = t; np++;
            if (!win0) win0 = t;
            if (t - win0 >= 5) {
                lg("  present: %.1f new frames/s, longest gap %.0f ms\n", np / (t - win0), maxgap * 1000);
                np = 0;
                maxgap = 0;
                win0 = t;
            }
        }
    }
    return 0;
}
