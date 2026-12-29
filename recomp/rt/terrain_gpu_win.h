/* terrain_gpu_win.h: the terrain's surface drawn by the GPU (terrain_gpu_win.c, Windows only) */
#ifndef TG_TERRAIN_GPU_WIN_H
#define TG_TERRAIN_GPU_WIN_H
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include <d3d11.h>
#include <d3dcompiler.h>
#include "terrain.h"

typedef struct tgpu tgpu;
tgpu *tgpu_new(ID3D11Device *dev, ID3D11DeviceContext *ctx);   /* NULL: not available (the CPU's mesh stays) */
void tgpu_free(tgpu *g);
/* the surface and the cloud layer onto rtv (rt_w x rt_h), where viewport vp shows the frame (fw x fh, frame_srv) drawn with
 * what each pixel is in alpha (1 terrain, 2 clouds) */
void tgpu_draw(tgpu *g, ID3D11RenderTargetView *rtv, int rt_w, int rt_h, const D3D11_VIEWPORT *vp, int fw, int fh,
               ID3D11ShaderResourceView *frame_srv, const terrain_gview *v);
int tgpu_shots_init(void);                                     /* TG_GPU_SHOTS=WxH: pictures without the window */
void tgpu_shot(const uint32_t *px, int w, int h, const char *path);

#endif
