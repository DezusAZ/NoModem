/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "lcd.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "font.h"

/* LilyGo T-Embed CC1101 (schematic + repo TFT_eSPI Setup214): ST7789 320x170, inversion on. */
#define PIN_SCLK 11
#define PIN_MOSI 9
#define PIN_CS 41
#define PIN_DC 16
#define PIN_RST 40	/* schematic LCD_RES; the repo's TFT_eSPI uses -1 (power-on reset) -- verify on device */
#define PIN_BL 21
#define LCD_HOST SPI2_HOST
#define LCD_HZ (40 * 1000 * 1000)
#define LCD_GAP_X 0	/* 170x320 panel offset in landscape: tune on device if the image is shifted */
#define LCD_GAP_Y 35

static esp_lcd_panel_handle_t s_panel;
#define STRIP 10	/* rows per strip (divides LCD_H=170): 320*10*2 = 6.25 KB internal DMA; radio keeps the rest */
static uint16_t *s_fb;	/* one strip: rows s_y0 .. s_y0 + STRIP - 1 */
static int s_y0;
static uint16_t *s_shadow[2];	/* double-buffered full-frame copy in PSRAM, for the `shot` console command */
static volatile int s_shadow_front = -1;	/* last completed frame, -1 = none */

const uint16_t *lcd_shadow(void) { return s_shadow_front < 0 ? NULL : s_shadow[s_shadow_front]; }
static SemaphoreHandle_t s_done;

static bool trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
	(void)io, (void)e, (void)ctx;
	BaseType_t woken = pdFALSE;
	xSemaphoreGiveFromISR(s_done, &woken);
	return woken == pdTRUE;
}

int lcd_init(void)
{
	s_fb = heap_caps_malloc(LCD_W * STRIP * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
	s_done = xSemaphoreCreateBinary();
	if (!s_fb || !s_done) return -1;
	s_shadow[0] = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_SPIRAM); /* optional: NULL disables `shot` */
	s_shadow[1] = heap_caps_malloc(LCD_W * LCD_H * 2, MALLOC_CAP_SPIRAM);
	memset(s_fb, 0, LCD_W * STRIP * 2);
	xSemaphoreGive(s_done);

	ledc_timer_config_t t = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
				 .timer_num = LEDC_TIMER_0, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK};
	ledc_timer_config(&t);
	ledc_channel_config_t c = {.gpio_num = PIN_BL, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0,
				   .timer_sel = LEDC_TIMER_0, .duty = 0};
	ledc_channel_config(&c);

	spi_bus_config_t bus = {.sclk_io_num = PIN_SCLK, .mosi_io_num = PIN_MOSI, .miso_io_num = -1,
				.quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = LCD_W * STRIP * 2};
	if (spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return -2;
	esp_lcd_panel_io_handle_t io;
	esp_lcd_panel_io_spi_config_t ioc = {.dc_gpio_num = PIN_DC, .cs_gpio_num = PIN_CS, .pclk_hz = LCD_HZ,
					     .lcd_cmd_bits = 8, .lcd_param_bits = 8, .spi_mode = 0,
					     .trans_queue_depth = 4, .on_color_trans_done = trans_done};
	if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &ioc, &io) != ESP_OK) return -3;
	esp_lcd_panel_dev_config_t pc = {.reset_gpio_num = PIN_RST, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
					 .bits_per_pixel = 16};
	if (esp_lcd_new_panel_st7789(io, &pc, &s_panel) != ESP_OK) return -4;
	esp_lcd_panel_reset(s_panel);
	esp_lcd_panel_init(s_panel);
	esp_lcd_panel_invert_color(s_panel, true); /* T-Embed panel: inversion on */
	esp_lcd_panel_swap_xy(s_panel, true);	   /* native 170x320 -> landscape 320x170 */
	esp_lcd_panel_mirror(s_panel, false, true); /* 180 deg: USB/encoder at the ... (flip both axes) */
	esp_lcd_panel_set_gap(s_panel, LCD_GAP_X, LCD_GAP_Y);
	for (int y = 0; y < LCD_H; y += STRIP) { /* black, before the panel comes on */
		xSemaphoreTake(s_done, portMAX_DELAY);
		esp_lcd_panel_draw_bitmap(s_panel, 0, y, LCD_W, y + STRIP, s_fb);
	}
	xSemaphoreTake(s_done, portMAX_DELAY);
	xSemaphoreGive(s_done);
	esp_lcd_panel_disp_on_off(s_panel, true);
	return 0;
}

void lcd_backlight(int pct)
{
	if (pct < 0) pct = 0;
	if (pct > 100) pct = 100;
	ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (uint32_t)(pct * 1023 / 100));
	ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void lcd_off(void)
{
	lcd_backlight(0);
	if (s_panel) esp_lcd_panel_disp_on_off(s_panel, false);
}

void lcd_render(void (*draw)(void))
{
	if (!s_panel) return;
	const int back = s_shadow[0] ? (s_shadow_front == 0 ? 1 : 0) : -1; /* write the frame the reader is not using */
	for (s_y0 = 0; s_y0 < LCD_H; s_y0 += STRIP) {
		xSemaphoreTake(s_done, portMAX_DELAY); /* the previous strip is out: the buffer is ours again */
		draw();
		if (back >= 0) memcpy(s_shadow[back] + s_y0 * LCD_W, s_fb, LCD_W * STRIP * 2);
		esp_lcd_panel_draw_bitmap(s_panel, 0, s_y0, LCD_W, s_y0 + STRIP, s_fb);
	}
	if (back >= 0) s_shadow_front = back; /* publish the complete frame atomically */
	xSemaphoreTake(s_done, portMAX_DELAY);
	xSemaphoreGive(s_done);
	s_y0 = 0;
}

void gfx_clear(uint16_t c) { gfx_fill(0, 0, LCD_W, LCD_H, c); }

void gfx_fill(int x, int y, int w, int h, uint16_t c)
{
	if (x < 0) w += x, x = 0;
	if (y < 0) h += y, y = 0;
	if (x + w > LCD_W) w = LCD_W - x;
	if (y < s_y0) h -= s_y0 - y, y = s_y0;
	if (y + h > s_y0 + STRIP) h = s_y0 + STRIP - y;
	if (w <= 0 || h <= 0) return;
	for (int j = y - s_y0; j < y - s_y0 + h; j++)
		for (int i = x; i < x + w; i++) s_fb[j * LCD_W + i] = c;
}

void gfx_pixel(int x, int y, uint16_t c)
{
	if ((unsigned)x < LCD_W && y >= s_y0 && y < s_y0 + STRIP) s_fb[(y - s_y0) * LCD_W + x] = c;
}

void gfx_hline(int x, int y, int w, uint16_t c) { gfx_fill(x, y, w, 1, c); }
void gfx_vline(int x, int y, int h, uint16_t c) { gfx_fill(x, y, 1, h, c); }

void gfx_rect(int x, int y, int w, int h, uint16_t c)
{
	gfx_hline(x, y, w, c);
	gfx_hline(x, y + h - 1, w, c);
	gfx_vline(x, y, h, c);
	gfx_vline(x + w - 1, y, h, c);
}

int gfx_text_scaled(int x, int y, const char *s, uint16_t fg, bool bold, int scale)
{
	for (; *s; s++, x += (GFX_CW + (bold ? 1 : 0)) * scale) {
		unsigned ch = (unsigned char)*s;
		if (ch < 0x20 || ch > 0x7E) ch = '?';
		if (y + FONT6_H * scale <= s_y0 || y >= s_y0 + STRIP) continue; /* not in this strip */
		const uint8_t *g = font6[ch - 0x20];
		for (int r = 0; r < FONT6_H; r++)
			for (int b = 0; b < FONT6_W; b++)
				if (g[r] & (0x80 >> b)) {
					gfx_fill(x + b * scale, y + r * scale, scale, scale, fg);
					if (bold) gfx_fill(x + b * scale + 1, y + r * scale, scale, scale, fg);
				}
	}
	return x;
}

int gfx_text(int x, int y, const char *s, uint16_t fg, bool bold) { return gfx_text_scaled(x, y, s, fg, bold, 1); }

int gfx_printf(int x, int y, uint16_t fg, bool bold, const char *fmt, ...)
{
	char b[48];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	return gfx_text(x, y, b, fg, bold);
}

void gfx_center_scaled(int y, const char *s, uint16_t fg, bool bold, int scale)
{
	const int w = (int)strlen(s) * (GFX_CW + (bold ? 1 : 0)) * scale;
	gfx_text_scaled((LCD_W - w) / 2, y, s, fg, bold, scale);
}

void gfx_center(int y, const char *s, uint16_t fg, bool bold) { gfx_center_scaled(y, s, fg, bold, 1); }
