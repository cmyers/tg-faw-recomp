/* movie_gpu_win.h: movie frames scaled on the GPU (movie_gpu_win.c, Windows; tgvm.ini movie_filter=smooth) */
#ifndef TG_MOVIE_GPU_WIN_H
#define TG_MOVIE_GPU_WIN_H
#include "rtint.h"
#include "video.h"
#define COBJMACROS
#include <d3d11.h>

typedef struct mgpu mgpu;
mgpu *mgpu_create(ID3D11Device *dev);   /* NULL if the shaders don't build (the doubled picture stays) */
/* Draw the movie frame scaled into x, y, w, h of the render target (the doubled picture's place
 * in the window). Leaves the pipeline state changed: the caller sets its own before each draw. */
void mgpu_draw(mgpu *g, ID3D11DeviceContext *ctx, ID3D11RenderTargetView *rtv, const movie_pic *m,
               float x, float y, float w, float h);
/* Tests (TG_MOVIE_SHOTS=WxH with TG_DUMP_FRAMES): the frame as a WxH window would show it, to a PPM
 * file, on a device of its own (no window); logs the GPU time of the two passes. */
void mgpu_shot(const movie_pic *m, int win_w, int win_h, const char *path);

#endif
