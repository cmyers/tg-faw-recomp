/*
 * Movie frames scaled on the GPU (tgvm.ini movie_filter=smooth; Windows). The game's movies are
 * 320x200 frames of 5-6-5 pixels from a block codec: most of the picture is flat 2x2, 4x4 and 8x8
 * blocks, and the 5-bit colour shows as steps in dark gradients. The game doubles each pixel
 * across and draws every other line; here the frame the game decoded (video.c movie_blit) is
 * scaled to its place in the window instead, in two passes:
 *   1. at 320x200: an edge-preserving smoothing (bilateral, 5x5): neighbours whose colour is
 *      within a few 5-bit steps are averaged in, so block edges and colour steps flatten out while
 *      real edges (larger differences) stay;
 *   2. at the window's size: a cubic B-spline, which has no ringing and does not show the 2-pixel
 *      staircase of the codec's blocks along edges, plus a fine dither so the 8-bit output does not
 *      band.
 * (Tried on the intro and the first campaign movie, scaled to 1920x1200: Catmull-Rom and Mitchell
 * kept the blocks' staircase on edges; a smoothing threshold of 0.05 left block steps in the
 * ground; 0.10 removed them and kept the exhaust and logo edges.)
 */
#include "rtint.h"
#include "movie_gpu_win.h"
#include <d3dcompiler.h>

static const char shader_src[] =
    "cbuffer C : register(b0) { float2 src_size; float2 seed; };\n"
    "Texture2D T : register(t0);\n"
    "struct V { float4 p : SV_POSITION; float2 uv : TEXCOORD0; };\n"
    "V vs_main(uint id : SV_VertexID) { V o; float2 uv = float2((id << 1) & 2, id & 2);\n"
    "  o.uv = uv; o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
    "float3 px(int2 q) { return T.Load(int3(clamp(q, int2(0, 0), int2(src_size) - 1), 0)).rgb; }\n"
    /* pass 1: edge-preserving smoothing at the frame's own size */
    "float4 ps_clean(V i) : SV_TARGET {\n"
    "  int2 p = int2(i.p.xy); float3 c0 = px(p), s = 0; float ws = 0;\n"
    "  [unroll] for (int y = -2; y <= 2; y++) [unroll] for (int x = -2; x <= 2; x++) {\n"
    "    float3 c = px(p + int2(x, y)), d = c - c0;\n"
    "    float w = exp(-(x * x + y * y) * (1.0 / (2 * 1.2 * 1.2)) - dot(d, d) * (1.0 / (2 * 0.1 * 0.1)));\n"
    "    s += c * w; ws += w; }\n"
    "  return float4(s / ws, 1);\n"
    "}\n"
    /* pass 2: cubic B-spline to the window, and a dither of +-1 output step (triangular) */
    "float4 w4(float f) { float g = 1 - f, f2 = f * f, f3 = f2 * f;\n"
    "  return float4(g * g * g, 4 - 6 * f2 + 3 * f3, 1 + 3 * f + 3 * f2 - 3 * f3, f3) / 6; }\n"
    "float hash(float2 p) { p = frac(p * float2(0.1031, 0.1030)); p += dot(p, p.yx + 33.33); return frac((p.x + p.y) * p.x); }\n"
    "float4 ps_scale(V i) : SV_TARGET {\n"
    "  float2 t = i.uv * src_size - 0.5, f = frac(t); int2 b = int2(floor(t)) - 1;\n"
    "  float4 wx = w4(f.x), wy = w4(f.y); float3 c = 0;\n"
    "  [unroll] for (int y = 0; y < 4; y++) {\n"
    "    float3 r = px(b + int2(0, y)) * wx.x + px(b + int2(1, y)) * wx.y + px(b + int2(2, y)) * wx.z + px(b + int2(3, y)) * wx.w;\n"
    "    c += r * wy[y]; }\n"
    "  float n = hash(i.p.xy + seed) - hash(i.p.yx + seed + 17.0);\n"
    "  return float4(saturate(c + n / 255.0), 1);\n"
    "}\n";

struct mgpu {
    ID3D11Device *dev;
    ID3D11Texture2D *src, *mid;
    ID3D11ShaderResourceView *src_srv, *mid_srv;
    ID3D11RenderTargetView *mid_rtv;
    ID3D11VertexShader *vs; ID3D11PixelShader *ps_clean, *ps_scale;
    ID3D11Buffer *cb;
    long seq;                         /* the movie frame in src/mid (-1: none) */
};

typedef HRESULT (WINAPI *compile_fn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT,
                                     ID3DBlob **, ID3DBlob **);
static ID3DBlob *compile(compile_fn fn, const char *entry, const char *target) {
    ID3DBlob *b = NULL, *err = NULL;
    if (FAILED(fn(shader_src, sizeof shader_src - 1, "movie", NULL, NULL, entry, target, 0, 0, &b, &err))) {
        lg("movie_gpu: %s: %s\n", entry, err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
        if (err) ID3D10Blob_Release(err);
        return NULL;
    }
    return b;
}
mgpu *mgpu_create(ID3D11Device *dev) {
    HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
    compile_fn fn = dc ? (compile_fn)(void *)GetProcAddress(dc, "D3DCompile") : NULL;
    if (!fn) { lg("movie_gpu: no shader compiler\n"); return NULL; }
    mgpu *g = calloc(1, sizeof *g); g->dev = dev; g->seq = -1;
    ID3DBlob *bv = compile(fn, "vs_main", "vs_4_0"), *b1 = compile(fn, "ps_clean", "ps_4_0"), *b2 = compile(fn, "ps_scale", "ps_4_0");
    int ok = bv && b1 && b2;
    if (ok) {
        ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(bv), ID3D10Blob_GetBufferSize(bv), NULL, &g->vs);
        ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b1), ID3D10Blob_GetBufferSize(b1), NULL, &g->ps_clean);
        ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(b2), ID3D10Blob_GetBufferSize(b2), NULL, &g->ps_scale);
    }
    if (bv) ID3D10Blob_Release(bv);
    if (b1) ID3D10Blob_Release(b1);
    if (b2) ID3D10Blob_Release(b2);
    D3D11_TEXTURE2D_DESC td; memset(&td, 0, sizeof td);
    td.Width = MOVIE_W; td.Height = MOVIE_H; td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.Usage = D3D11_USAGE_DYNAMIC; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ok = ok && SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &g->src))
            && SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g->src, NULL, &g->src_srv));
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; td.Usage = D3D11_USAGE_DEFAULT; td.CPUAccessFlags = 0;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    ok = ok && SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &g->mid))
            && SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g->mid, NULL, &g->mid_srv))
            && SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)g->mid, NULL, &g->mid_rtv));
    D3D11_BUFFER_DESC bd; memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ok = ok && SUCCEEDED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &g->cb));
    if (!ok) { lg("movie_gpu: not available; movies are shown doubled\n"); return NULL; }   /* (a few objects leak: once) */
    lg("movie_gpu: ready\n");
    return g;
}

/* 5-6-5 to 8-bit, each channel's full range (31 -> 255) */
static void upload(mgpu *g, ID3D11DeviceContext *ctx, const movie_pic *m) {
    D3D11_MAPPED_SUBRESOURCE r;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g->src, 0, D3D11_MAP_WRITE_DISCARD, 0, &r))) return;
    for (int y = 0; y < MOVIE_H; y++) {
        uint32_t *o = (uint32_t *)((uint8_t *)r.pData + (size_t)y * r.RowPitch);
        const uint16_t *s = m->px + y * MOVIE_W;
        for (int x = 0; x < MOVIE_W; x++) {
            uint32_t p = s[x], r5 = p >> 11, g6 = (p >> 5) & 63, b5 = p & 31;
            o[x] = 0xFF000000u | ((r5 << 3 | r5 >> 2) << 16) | ((g6 << 2 | g6 >> 4) << 8) | (b5 << 3 | b5 >> 2);
        }
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g->src, 0);
}
static void constants(mgpu *g, ID3D11DeviceContext *ctx, float seed) {
    D3D11_MAPPED_SUBRESOURCE r;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &r))) {
        float *c = r.pData; c[0] = MOVIE_W; c[1] = MOVIE_H; c[2] = seed; c[3] = seed * 0.37f;
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g->cb, 0);
    }
}
void mgpu_draw(mgpu *g, ID3D11DeviceContext *ctx, ID3D11RenderTargetView *rtv, const movie_pic *m, float x, float y, float w, float h) {
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_VSSetShader(ctx, g->vs, NULL, 0);
    constants(g, ctx, (float)(m->seq % 1024));
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &g->cb);
    if (m->seq != g->seq) {   /* a new frame: upload and smooth it once */
        g->seq = m->seq;
        upload(g, ctx, m);
        D3D11_VIEWPORT v1 = { 0, 0, MOVIE_W, MOVIE_H, 0, 1 };
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &g->mid_rtv, NULL);
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &v1);
        ID3D11DeviceContext_PSSetShader(ctx, g->ps_clean, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &g->src_srv);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
    }
    D3D11_VIEWPORT v2 = { x, y, w, h, 0, 1 };
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &v2);
    ID3D11DeviceContext_PSSetShader(ctx, g->ps_scale, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &g->mid_srv);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
}

/* ---------- tests: TG_MOVIE_SHOTS ---------- */
void mgpu_shot(const movie_pic *m, int win_w, int win_h, const char *path) {
    static ID3D11Device *dev; static ID3D11DeviceContext *ctx; static mgpu *g; static int tried;
    if (!tried) {
        tried = 1;
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_10_0, got;
        if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &fl, 1, D3D11_SDK_VERSION, &dev, &got, &ctx))) {
            lg("movie_gpu: no Direct3D 11 device for shots\n"); return; }
        g = mgpu_create(dev);
    }
    if (!g) return;
    /* the 640x480 frame fitted 4:3 into the window (display_win.c view_rect), the movie's place in it */
    int vh = win_h, vw = vh * 4 / 3; if (vw > win_w) { vw = win_w; vh = vw * 3 / 4; }
    int ow = vw * 2 * MOVIE_W / 640, oh = vh * 2 * MOVIE_H / 480;
    D3D11_TEXTURE2D_DESC td; memset(&td, 0, sizeof td);
    td.Width = ow; td.Height = oh; td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *rt = NULL, *rb = NULL; ID3D11RenderTargetView *rtv = NULL;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt, NULL, &rtv);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &rb);
    D3D11_QUERY_DESC qd = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }; ID3D11Query *qdis, *q0, *q1;
    ID3D11Device_CreateQuery(dev, &qd, &qdis); qd.Query = D3D11_QUERY_TIMESTAMP;
    ID3D11Device_CreateQuery(dev, &qd, &q0); ID3D11Device_CreateQuery(dev, &qd, &q1);
    ID3D11DeviceContext_Begin(ctx, (ID3D11Asynchronous *)qdis);
    ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)q0);
    g->seq = -1;                      /* both passes, as for a new frame */
    mgpu_draw(g, ctx, rtv, m, 0, 0, (float)ow, (float)oh);
    ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)q1);
    ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)qdis);
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)rb, (ID3D11Resource *)rt);
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj; UINT64 t0q = 0, t1q = 0;
    while (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)qdis, &dj, sizeof dj, 0) == S_FALSE) Sleep(0);
    while (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)q0, &t0q, sizeof t0q, 0) == S_FALSE) Sleep(0);
    while (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)q1, &t1q, sizeof t1q, 0) == S_FALSE) Sleep(0);
    if (!dj.Disjoint && dj.Frequency) lg("movie_gpu: %dx%d in a %dx%d window: %.3f ms\n", ow, oh, win_w, win_h, (t1q - t0q) * 1000.0 / dj.Frequency);
    D3D11_MAPPED_SUBRESOURCE r;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)rb, 0, D3D11_MAP_READ, 0, &r))) {
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", ow, oh);
            uint8_t *line = malloc((size_t)ow * 3);
            for (int y = 0; y < oh; y++) {
                const uint8_t *s = (const uint8_t *)r.pData + (size_t)y * r.RowPitch;
                for (int x = 0; x < ow; x++) { line[x * 3] = s[x * 4 + 2]; line[x * 3 + 1] = s[x * 4 + 1]; line[x * 3 + 2] = s[x * 4]; }
                fwrite(line, 1, (size_t)ow * 3, f);
            }
            free(line); fclose(f);
        }
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)rb, 0);
    }
    ID3D11Query_Release(qdis); ID3D11Query_Release(q0); ID3D11Query_Release(q1);
    ID3D11RenderTargetView_Release(rtv); ID3D11Texture2D_Release(rt); ID3D11Texture2D_Release(rb);
}
