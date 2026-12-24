/* Direct3D 11 renderer for the NV2A executor's decoded draws (gfx_d3d11.c). */
#ifndef GFX_D3D11_H
#define GFX_D3D11_H

#include <stdint.h>

/* Create the SDL window and D3D11 device for a width x height display surface
 * and register the executor back end. Safe to call more than once. */
void gfx_init(uint32_t width, uint32_t height);

/* A new display size (the game re-creates its device). */
void gfx_resize(uint32_t width, uint32_t height);

/* D3DDevice_Clear on the display surface: flags D3DCLEAR (Z 0x1, stencil 0x2,
 * colour 0xF0), colour 0xAARRGGBB, depth 0..1. */
void gfx_clear(uint32_t flags, uint32_t argb, float z, uint32_t stencil);

/* D3DDevice_Swap: present the frame and pump window events. */
void gfx_present(void);

/* D3DDevice_SetGammaRamp: 3 x 256 bytes (R, G, B). */
void gfx_set_gamma(const uint8_t ramp[3 * 256]);

/* The colour surface the game presents (its device's back buffer). */
void gfx_set_display_surface(uint32_t color_va);
void gfx_set_display_buffers(const uint32_t *va, uint32_t n);

/* The SDL window (SDL_Window *), for the input layer. NULL before gfx_open. */
void *gfx_window(void);

/* The window, device and swap chain alone (the launcher draws with them
 * before the game starts; gfx_init calls it too). NFL_WINDOW=<w>x<h>,
 * NFL_FULLSCREEN=1. */
void gfx_open(void);
void *gfx_d3d_device(void);        /* ID3D11Device * */
void *gfx_d3d_context(void);       /* ID3D11DeviceContext * */
void gfx_window_resized(void);     /* after the window's size changed */
void gfx_apply_window(int width, int height, int fullscreen);
/* A frame of the launcher: the back buffer cleared and bound; then Present. */
void gfx_ui_frame_begin(void);
void gfx_ui_frame_end(void);
int gfx_save_backbuffer_bmp(const char *path);
/* The next frame shown saved as a BMP (a debug aid). */
void gfx_shot_next_frame(const char *path);

#endif
