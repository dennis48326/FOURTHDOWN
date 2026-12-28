/* The game's button pictures for other controllers (pad_icons.c). */
#ifndef NFL_PAD_ICONS_H
#define NFL_PAD_ICONS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* As in nfl2k5.ini's button_icons= and NFL_BUTTON_ICONS. AUTO: by the first controller connected. */
enum { NFL_ICONS_AUTO, NFL_ICONS_XBOX, NFL_ICONS_SWITCH, NFL_ICONS_PS5, NFL_ICONS_PS4, NFL_ICONS_PS3, NFL_ICONS_COUNT };
extern const char *const nfl_icons_names[NFL_ICONS_COUNT];
int nfl_icons_from_name(const char *name);     /* AUTO when it is none of them */

/* The pictures to show now: never AUTO (input_sdl.c). */
int nfl_pad_icons(void);

/* Which of the game's sheets with buttons on it a decoded texture is: 1..PAD_SHEETS, 0 = none. hash: texel_hash. */
#define PAD_SHEETS 4
int pad_icons_sheet(uint64_t hash, uint32_t w, uint32_t h);
/* That sheet k times larger (out: w * k by h * k), the buttons drawn as `style` has them. Texels are 0xAARRGGBB. */
void pad_icons_draw(int sheet, int style, const uint32_t *in, int w, int h, int k, uint32_t *out);

#ifdef __cplusplus
}
#endif
#endif
