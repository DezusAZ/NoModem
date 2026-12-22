/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The AIPI Lite's 128x128 panel (ST7735-class, driven like XiaoZhi with esp_lcd's ST7789 driver) and a frame buffer
 * with simple drawing. Draw into the buffer, then lcd_flush(). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define LCD_W 320	/* T-Embed: 1.9" ST7789 in landscape (native 170x320) */
#define LCD_H 170

/* RGB565 from 8-bit r, g, b (stored byte-swapped: SPI sends it MSB first). */
#define RGB(r, g, b) ((uint16_t)(((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)) >> 8 | \
				 ((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)) << 8))
#define C_BLACK RGB(0, 0, 0)
#define C_WHITE RGB(255, 255, 255)
#define C_GREY RGB(110, 110, 110)
#define C_DARK RGB(35, 35, 45)
#define C_ACCENT RGB(0, 170, 255)
#define C_GREEN RGB(40, 220, 90)
#define C_YELLOW RGB(255, 200, 0)
#define C_RED RGB(255, 60, 50)
#define C_SEL RGB(0, 80, 140)

int lcd_init(void);
void lcd_backlight(int pct);	/* 0..100 */
void lcd_off(void);
/* Draw the whole screen: draw() is called once per 16-row strip (a 4 KB buffer, not 32 KB: the radio needs the
 * internal RAM), drawing clipped to that strip. draw() must not change state. */
void lcd_render(void (*draw)(void));

void gfx_clear(uint16_t c);
void gfx_fill(int x, int y, int w, int h, uint16_t c);
void gfx_rect(int x, int y, int w, int h, uint16_t c);
void gfx_hline(int x, int y, int w, uint16_t c);
void gfx_vline(int x, int y, int h, uint16_t c);
void gfx_pixel(int x, int y, uint16_t c);
/* Text in a 6x12 font. bold draws each glyph twice (1 px smear) for headings. Returns the x after the text.
 * One character advances GFX_CW * scale pixels, so GFX_CW * scale per column, GFX_CH * scale tall. */
#define GFX_CW 6
#define GFX_CH 12
int gfx_text(int x, int y, const char *s, uint16_t fg, bool bold);
int gfx_text_scaled(int x, int y, const char *s, uint16_t fg, bool bold, int scale);
int gfx_printf(int x, int y, uint16_t fg, bool bold, const char *fmt, ...) __attribute__((format(printf, 5, 6)));
/* Text width in pixels (scale 1). */
static inline int gfx_w(const char *s)
{
	int n = 0;
	while (s[n]) n++;
	return n * GFX_CW;
}
/* Text centred on the screen's width (scale 1, or scale for gfx_center_scaled). */
void gfx_center(int y, const char *s, uint16_t fg, bool bold);
void gfx_center_scaled(int y, const char *s, uint16_t fg, bool bold, int scale);
