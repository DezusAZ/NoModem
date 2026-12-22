/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The screen and the two buttons (core 0, low priority: the PHY worker on core 0 always comes first).
 * Encoder: turn = move, press = select; side key = back, held 3 s = power off.
 * While a scan or self-test runs any button stops it. */
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app.h"
#include "board.h"
#include "lcd.h"

extern const int32_t app_all_ranges[5][2];

enum ev { EV_NONE, EV_NEXT, EV_PREV, EV_OK, EV_BACK, EV_POWER };
enum screen { S_SPLASH, S_MENU, S_BANDS, S_JOB, S_RESULTS, S_DETAIL, S_LOCK, S_SETTINGS, S_INFO, S_SURVEY, S_LOG,
	      S_METER, S_COUNT };

#define LONG_MS 500
#define POWER_MS 3000
#define STATUS_H 13	/* status bar height */
#define TOP 15		/* content start, below the status bar */
#define FOOT_Y 152	/* footer row (to the bottom of the 170 px screen) */
#define ROW 15		/* menu/list row height */
#define ROWS 9		/* visible rows (fits the whole 9-item menu on 320x170) */

static enum screen s_scr = S_SPLASH, s_lock_back = S_MENU;
static int s_sel[S_COUNT], s_top[S_COUNT];
EXT_RAM_BSS_ATTR static struct app_status s_v;	/* the snapshot being drawn (PSRAM) */
static int s_bat_mv = -1;	/* for Device info */
static int s_bat_pct = -1;
static bool s_charging, s_dimmed, s_set_dirty;
static int64_t s_last_input;
static int s_detail;		/* index into results */
static char s_msg[32];		/* a one-line notice on the menu */
static int64_t s_msg_until;

/* ---- bands the radio reaches (from scan_band over cell_scan's ranges) ---- */
static struct {
	int band;
	int32_t lo, hi;
} s_bands[16];
static int s_nbands;

static void bands_init(void)
{
	for (int r = 0; r < 5; r++)
		for (int32_t k = app_all_ranges[r][0]; k <= app_all_ranges[r][1]; k += 100) {
			const int b = scan_band(k);
			if (!b) continue;
			int i = 0;
			while (i < s_nbands && s_bands[i].band != b) i++;
			if (i == s_nbands) {
				if (s_nbands == 16) continue;
				s_bands[s_nbands].band = b, s_bands[s_nbands].lo = k, s_nbands++;
			}
			s_bands[i].hi = k;
		}
}

/* ---- input: rotary encoder (rotate = scroll) + encoder push (select) + side user key (back); either held = power.
 * The AIPI's two-button scheme is gone; the T-Embed drives the same event enum from the encoder and keys. ---- */
static struct key {
	bool down, swallow, power_fired;
	int64_t t;
} s_push, s_side;

static bool input_wake(void)
{
	if (!s_dimmed) return false;
	s_dimmed = false;
	lcd_backlight(g_set.bright);
	return true; /* this event only woke the screen; swallow it */
}

/* A push button: short release gives `shortev`; held POWER_MS gives EV_POWER. */
static enum ev key_poll(struct key *k, bool pressed, enum ev shortev)
{
	const int64_t now = esp_timer_get_time() / 1000;
	enum ev e = EV_NONE;
	if (pressed && !k->down) {
		*k = (struct key){.down = true, .t = now};
		s_last_input = esp_timer_get_time();
		if (input_wake()) k->swallow = true;
	} else if (pressed && k->down && !k->swallow) {
		if (!k->power_fired && now - k->t >= POWER_MS) k->power_fired = true, e = EV_POWER;
	} else if (!pressed && k->down) {
		if (!k->swallow && !k->power_fired && now - k->t > 30) e = shortev;
		k->down = false;
	}
	return e;
}

/* ---- drawing helpers ---- */
static void status_bar(void)
{
	gfx_fill(0, 0, LCD_W, STATUS_H, C_DARK);
	const char *what = s_v.busy == JOB_SCAN ? "SCANNING" : s_v.busy == JOB_LOCK ? "LOCK"
			 : s_v.busy == JOB_SELFTEST ? "SELFTEST" : "NoModem";
	gfx_text(2, 1, what, s_v.busy ? C_YELLOW : C_ACCENT, false);
	if (s_bat_pct >= 0) {
		const int pct = s_bat_pct < 0 ? 0 : s_bat_pct > 100 ? 100 : s_bat_pct;
		char b[8];
		snprintf(b, sizeof(b), "%d%%", pct);
		const int x = LCD_W - 3 - 14 - 3 - gfx_w(b);
		gfx_text(x, 1, b, s_charging ? C_ACCENT : C_WHITE, false);
		gfx_rect(LCD_W - 16, 2, 13, 8, C_WHITE);	/* battery body + nub */
		gfx_fill(LCD_W - 3, 4, 2, 4, C_WHITE);
		const uint16_t c = s_charging ? C_ACCENT : pct > 20 ? C_GREEN : C_RED;
		gfx_fill(LCD_W - 15, 3, 11 * pct / 100, 6, c);
		if (s_charging) {	/* a lightning bolt over the icon: charging */
			const int bx = LCD_W - 11, by = 3;
			gfx_vline(bx + 2, by, 3, C_BLACK), gfx_pixel(bx + 1, by + 2, C_BLACK);
			gfx_pixel(bx + 3, by + 2, C_YELLOW), gfx_pixel(bx + 2, by + 2, C_YELLOW);
			gfx_vline(bx + 1, by + 2, 3, C_YELLOW), gfx_pixel(bx, by + 3, C_YELLOW);
		}
	}
}

/* A grey footer with a control hint. */
static void footer(const char *hint)
{
	gfx_fill(0, FOOT_Y, LCD_W, LCD_H - FOOT_Y, C_DARK);
	gfx_center(FOOT_Y + 1, hint, C_GREY, false);
}

/* A list of ROW-tall rows with the selection highlighted, between the status bar and the footer. */
static void list(enum screen sc, const char *const *items, int n)
{
	int *sel = &s_sel[sc], *top = &s_top[sc];
	if (*sel >= n) *sel = n - 1;
	if (*sel < 0) *sel = 0;
	if (*sel < *top) *top = *sel;
	if (*sel >= *top + ROWS) *top = *sel - ROWS + 1;
	for (int i = *top; i < n && i < *top + ROWS; i++) {
		const int y = TOP + (i - *top) * ROW;
		if (i == *sel) gfx_fill(0, y, LCD_W, ROW, C_SEL);
		gfx_text(4, y + 1, items[i], i == *sel ? C_WHITE : C_GREY, i == *sel);
	}
	if (n > ROWS) { /* scroll bar */
		const int span = FOOT_Y - TOP;
		const int h = span * ROWS / n, y = TOP + (span - h) * *top / (n - ROWS);
		gfx_fill(LCD_W - 2, y, 2, h, C_GREY);
	}
}

static void nav(enum screen sc, enum ev e, int n)
{
	if (e == EV_NEXT) s_sel[sc] = (s_sel[sc] + 1) % n;
	if (e == EV_PREV) s_sel[sc] = (s_sel[sc] + n - 1) % n;
}

static void bar(int x, int y, int w, int h, float frac, uint16_t c)
{
	if (frac < 0) frac = 0;
	if (frac > 1) frac = 1;
	gfx_rect(x, y, w, h, C_GREY);
	gfx_fill(x + 1, y + 1, (int)((w - 2) * frac), h - 2, c);
}

static uint16_t snr_colour(float snr) { return snr >= 8 ? C_GREEN : snr >= 3 ? C_YELLOW : C_RED; }

static int band_of(const struct cell *c) { return c->sib1 && c->si.band < 64 ? c->si.band : c->band; }

static void notice(const char *m)
{
	snprintf(s_msg, sizeof(s_msg), "%s", m);
	s_msg_until = esp_timer_get_time() + 2500000;
}

/* ---- screens ---- */
static const char *const menu_items[] = {"Scan a band", "Full scan", "Site survey", "Results", "Live lock",
					 "Signal meter", "Self-test", "Settings", "Power off"};
#define MENU_N 9

/* Signal-meter presets. WiFi first: 2.4 GHz is in the radio's tuning range and always busy, so it is the clearest
 * proof the antenna/RF/ADC chain works. Then B41/n41 (2.5 GHz, T-Mobile midband) -- the most-deployed cellular
 * this radio can reach AND the closest to 2.4 GHz where the WiFi front-end hears best, so the best tower-presence
 * test. (B41 is TDD/5G: the FDD scanner won't *lock* it, but the meter still shows its carrier energy.) Then the
 * common high-band FDD downlink centres. Point the meter at a B41 preset by a window/outdoors and watch for a rise
 * above the quiet-band noise floor that is NOT WiFi -- that is a tower. */
static const struct { const char *name; int32_t khz; } meter_presets[] = {
	{"WiFi 2437", 2437000}, {"WiFi 2412", 2412000}, {"WiFi 2462", 2462000},
	{"B41 2535", 2535000}, {"B41 2593", 2593000}, {"B41 2680", 2680000},
	{"B1 DL 2140", 2140000}, {"B3 DL 1842", 1842500}, {"B7 DL 2650", 2650000},
	{"B66 DL 2130", 2130000}, {"B2 DL 1960", 1960000},
};
#define METER_N ((int)(sizeof(meter_presets) / sizeof(meter_presets[0])))
static int s_meter_sel;
static float s_meter_hold = -200.0f; /* UI peak-hold, slow decay */

static void start_scan(const int32_t (*r)[2], int n, const char *title)
{
	for (int i = 0; i < n; i++) g_app.ranges[i][0] = r[i][0], g_app.ranges[i][1] = r[i][1];
	g_app.nranges = n;
	snprintf(g_app.title, sizeof(g_app.title), "%s", title);
	if (app_job(JOB_SCAN)) s_scr = S_JOB;
	else notice(g_app.start_rc ? "Radio not ready" : "Busy");
}

static void start_lock(int32_t khz, int pci, enum screen back)
{
	g_app.lock_khz = khz, g_app.lock_pci = pci;
	snprintf(g_app.title, sizeof(g_app.title), "%ld.%ld MHz", (long)(khz / 1000), (long)(khz % 1000 / 100));
	s_lock_back = back;
	if (app_job(JOB_LOCK)) s_scr = S_LOCK;
	else notice(g_app.start_rc ? "Radio not ready" : "Busy");
}

/* The live signal meter runs a JOB_METER loop on the worker that keeps measuring g_app.meter_khz. */
static void meter_enter(void)
{
	g_app.meter_khz = meter_presets[s_meter_sel].khz;
	g_app.meter_run = true;
	g_app.meter_ok = 0;
	s_meter_hold = -200.0f;
	if (app_job(JOB_METER)) s_scr = S_METER;
	else g_app.meter_run = false, notice(g_app.start_rc ? "Radio not ready" : "Busy");
}

static void meter_cycle(int dir)
{
	s_meter_sel = (s_meter_sel + dir + METER_N) % METER_N;
	g_app.meter_khz = meter_presets[s_meter_sel].khz;
	g_app.meter_ok = 0;
	s_meter_hold = -200.0f;
}

static void meter_leave(void)
{
	g_app.meter_run = false; /* the worker's JOB_METER loop returns and clears busy */
	s_scr = S_MENU;
}

static void draw_power_off(void)
{
	gfx_clear(C_BLACK);
	gfx_center(48, "Powering off", C_WHITE, true);
	gfx_center(70, "release button", C_GREY, false);
}

static void power_off(void)
{
	g_stop = true;
	lcd_render(draw_power_off);
	for (int i = 0; i < 100 && g_app.busy != JOB_NONE; i++) vTaskDelay(pdMS_TO_TICKS(20));
	lcd_off();
	board_power_off();
}

static void menu_select(int i)
{
	switch (i) {
	case 0: s_scr = S_BANDS; break;
	case 1: start_scan(app_all_ranges, 5, "Full scan"); break;
	case 2: s_scr = S_SURVEY; break;
	case 3: s_scr = S_RESULTS; break;
	case 4: {
		if (s_v.nres <= 0) {
			notice("Scan first");
			break;
		}
		int b = 0;
		for (int k = 1; k < s_v.nres; k++)
			if (g_app.res[k].snr_db > g_app.res[b].snr_db) b = k;
		start_lock(g_app.res[b].khz, g_app.res[b].pci, S_MENU);
		break;
	}
	case 5: meter_enter(); break;
	case 6:
		if (app_job(JOB_SELFTEST)) {
			snprintf(g_app.title, sizeof(g_app.title), "Self-test");
			g_app.st_have = false;
			s_scr = S_JOB;
		} else notice("Busy");
		break;
	case 7: s_scr = S_SETTINGS; break;
	case 8: power_off(); break;
	}
}

static void draw_menu(void)
{
	list(S_MENU, menu_items, MENU_N);
	if (esp_timer_get_time() < s_msg_until) {
		gfx_fill(0, FOOT_Y, LCD_W, LCD_H - FOOT_Y, C_RED);
		gfx_center(FOOT_Y + 1, s_msg, C_WHITE, false);
	} else {
		footer("turn: move   press: select");
	}
}

static void draw_bands(void)
{
	static char txt[16][28];
	static const char *items[16];
	for (int i = 0; i < s_nbands; i++) {
		snprintf(txt[i], sizeof(txt[i]), "B%-2d %ld-%ld", s_bands[i].band, (long)(s_bands[i].lo / 1000),
			 (long)(s_bands[i].hi / 1000));
		items[i] = txt[i];
	}
	list(S_BANDS, items, s_nbands);
	footer("turn: move  press: scan  key: back");
}

static void draw_job(void)
{
	gfx_center(TOP, s_v.title, C_WHITE, true);
	if (s_v.busy == JOB_SELFTEST || (!s_v.busy && s_v.st_have && !strcmp(s_v.title, "Self-test"))) {
		if (!s_v.st_have) {
			gfx_center(54, "running...", C_GREY, true);
			gfx_center(74, "(about 30 s)", C_GREY, false);
			footer("please wait");
			return;
		}
		const bool ok = s_v.st_bad == 0 && s_v.st_phantoms == 0;
		gfx_center_scaled(31, ok ? "PASS" : "FAIL", ok ? C_GREEN : C_RED, true, 2);
		int y = 55;
		gfx_printf(6, y, C_WHITE, false, "cells   %d", s_v.st_cases), y += 11;
		gfx_printf(6, y, s_v.st_bad ? C_RED : C_WHITE, false, "wrong   %d", s_v.st_bad), y += 11;
		gfx_printf(6, y, s_v.st_phantoms ? C_RED : C_WHITE, false, "phantom %d/10", s_v.st_phantoms), y += 11;
		gfx_printf(6, y, C_WHITE, false, "search  %d ms", s_v.st_search_ms), y += 11;
		gfx_printf(6, y, C_WHITE, false, "ident   %d ms", s_v.st_ident_ms);
		footer("press or key: back");
		return;
	}
	/* a scan */
	const float f = s_v.total ? (float)s_v.done / (float)s_v.total : 0;
	gfx_printf(6, 32, C_ACCENT, true, "%ld.%ld MHz", (long)(s_v.khz / 1000), (long)(s_v.khz % 1000 / 100));
	bar(6, 50, LCD_W - 12, 10, f, C_ACCENT);
	const int el = (int)((esp_timer_get_time() - s_v.t_start_us) / 1000000);
	const int eta = f > 0.02f ? (int)(el / f) - el : -1;
	gfx_printf(6, 64, C_GREY, false, "%3d%%  %d:%02d", (int)(f * 100), el / 60, el % 60);
	if (eta >= 0) gfx_printf(80, 64, C_GREY, false, "-%d:%02d", eta / 60, eta % 60);
	gfx_printf(6, 80, C_WHITE, true, "cells: %d", s_v.cells);
	if (s_v.have_last)
		gfx_printf(6, 98, C_GREEN, false, "%ld.%ld PCI %d", (long)(s_v.last.khz / 1000),
			   (long)(s_v.last.khz % 1000 / 100), s_v.last.pci);
	footer("any key: stop");
}

static void draw_results(void)
{
	if (s_v.nres < 0) {
		gfx_center(52, "No scan yet", C_GREY, true);
		gfx_center(74, "Scan a band first", C_GREY, false);
		footer("press or key: menu");
		return;
	}
	if (s_v.nres == 0) {
		gfx_center(34, "No cells found", C_YELLOW, true);
		gfx_printf(6, 58, C_GREY, false, "%s in %d s", s_v.stopped ? "stopped" : "scan done", s_v.scan_s);
		gfx_text(6, 76, "Try: a window, other", C_GREY, false);
		gfx_text(6, 88, "bands, or Full scan", C_GREY, false);
		footer("press or key: menu");
		return;
	}
	gfx_printf(2, TOP, C_ACCENT, true, "%d cells  %s%d s", s_v.nres, s_v.stopped ? "stop " : "", s_v.scan_s);
	if (s_v.last_saved >= 0) gfx_printf(LCD_W - 2 - gfx_w("saved"), TOP, C_GREEN, false, "saved");
	const int top0 = TOP + 14, rows = (FOOT_Y - top0) / ROW;
	int *sel = &s_sel[S_RESULTS], *top = &s_top[S_RESULTS];
	if (*sel >= s_v.nres) *sel = s_v.nres - 1;
	if (*sel < *top) *top = *sel;
	if (*sel >= *top + rows) *top = *sel - rows + 1;
	for (int i = *top; i < s_v.nres && i < *top + rows; i++) {
		const struct cell *c = &g_app.res[i];
		const int y = top0 + (i - *top) * ROW;
		if (i == *sel) gfx_fill(0, y, LCD_W, ROW, C_SEL);
		gfx_printf(2, y + 1, i == *sel ? C_WHITE : C_GREY, false, "%ld.%ld B%-2d P%d", (long)(c->khz / 1000),
			   (long)(c->khz % 1000 / 100), band_of(c), c->pci);
		bar(LCD_W - 40, y + 3, 36, 7, (c->snr_db + 5) / 25, snr_colour(c->snr_db));  /* inline SNR bar */
	}
	if (s_v.nres > rows) {
		const int span = FOOT_Y - top0, h = span * rows / s_v.nres;
		gfx_fill(LCD_W - 2, top0 + (span - h) * *top / (s_v.nres - rows), 2, h, C_GREY);
	}
	footer("turn: move  press: open  key: back");
}

static void draw_detail(void)
{
	if (s_detail >= s_v.nres) return;
	const struct cell *c = &g_app.res[s_detail];
	gfx_printf(4, TOP, C_ACCENT, true, "%ld.%ld MHz", (long)(c->khz / 1000), (long)(c->khz % 1000 / 100));
	int y = TOP + 16;
#define LINE(...) (gfx_printf(4, y, C_WHITE, false, __VA_ARGS__), y += 10)
	LINE("band %d  PCI %d  %s", band_of(c), c->pci, c->layout >= CS_TDD_NORMAL ? "TDD" : "FDD");
	if (c->nprb) LINE("%g MHz, %d ports", c->nprb == 6 ? 1.4 : c->nprb / 5.0, c->ports);
	else LINE("no MIB (weak?)");
	LINE("signal %.1f dB", c->signal_db);
	LINE("SNR    %.1f dB", c->snr_db);
	if (c->nprb) LINE("offset %.0f Hz", c->cfo_hz);
	if (c->sib1) {
		for (int i = 0; i < c->si.nplmn && i < 2; i++)
			LINE("PLMN %03d/%0*d", c->si.plmn[i].mcc, c->si.plmn[i].mnc_digits, c->si.plmn[i].mnc);
		LINE("TAC %u", c->si.tac);
		LINE("cell %u%s", c->si.cell_id, c->si.barred ? " barred" : "");
	}
#undef LINE
	footer("press: open   key: back");
}

static void draw_lock(void)
{
	gfx_text(2, TOP, s_v.title, C_WHITE, false);
	if (s_v.lock_pci >= 0) gfx_printf(LCD_W - 2 - gfx_w("P999"), TOP, C_GREY, false, "P%d", s_v.lock_pci);
	if (!s_v.nhist) {
		gfx_center(50, "locking...", C_GREY, true);
	} else if (!s_v.lock_have || s_v.lock_image) {
		gfx_center_scaled(40, s_v.lock_image ? "image" : "no cell", C_RED, true, 2);
	} else {
		char b[12];
		snprintf(b, sizeof(b), "%.1f", s_v.lock.snr_db);
		gfx_center_scaled(TOP + 13, b, snr_colour(s_v.lock.snr_db), true, 2);
		gfx_center(TOP + 39, "dB SNR", C_GREY, false);
		gfx_printf(6, TOP + 51, C_GREY, false, "signal %.1f dB", s_v.lock.signal_db);
	}
	/* SNR history, -5..25 dB */
	const int gy = 76, gh = 38;
	gfx_rect(0, gy, LCD_W, gh, C_DARK);
	for (int db = 0; db <= 20; db += 10) gfx_hline(1, gy + gh - 1 - (db + 5) * (gh - 2) / 30, LCD_W - 2, C_DARK);
	const int x0 = LCD_W - 1 - s_v.nhist;
	for (int i = 0; i < s_v.nhist; i++) {
		const float v = s_v.hist[i];
		if (isnan(v)) continue;
		int h = (int)((v + 5) * (gh - 2) / 30);
		if (h < 1) h = 1;
		if (h > gh - 2) h = gh - 2;
		gfx_vline(x0 + i, gy + gh - 1 - h, h, snr_colour(v));
	}
	footer(s_v.busy ? "any key: stop" : "lock ended");
}

static const int bright_steps[] = {10, 25, 50, 80, 100};
static const int dim_steps[] = {0, 30, 60, 120, 240};

static void draw_settings(void)
{
	static char t[4][20];
	snprintf(t[0], sizeof(t[0]), "Bright  %d%%", g_set.bright);
	snprintf(t[1], sizeof(t[1]), "LED     %s", g_set.led ? "on" : "off");
	if (g_set.dim_s) snprintf(t[2], sizeof(t[2]), "Dim     %ds", g_set.dim_s);
	else snprintf(t[2], sizeof(t[2]), "Dim     never");
	snprintf(t[3], sizeof(t[3]), "Crystal %s", s_v.xtal_stored ? "clr" : "-");
	const char *items[] = {t[0], t[1], t[2], t[3], "Device info", "Back"};
	list(S_SETTINGS, items, 6);
	footer("turn: move   press: change");
}

static int next_step(const int *steps, int n, int cur)
{
	for (int i = 0; i < n; i++)
		if (steps[i] > cur) return steps[i];
	return steps[0];
}

static void settings_select(int i)
{
	switch (i) {
	case 0:
		g_set.bright = (uint8_t)next_step(bright_steps, 5, g_set.bright);
		lcd_backlight(g_set.bright);
		s_set_dirty = true;
		break;
	case 1: g_set.led ^= 1, s_set_dirty = true; break;
	case 2: g_set.dim_s = (uint8_t)(g_set.dim_s >= 240 ? 0 : next_step(dim_steps, 5, g_set.dim_s)), s_set_dirty = true; break;
	case 3:
		if (s_v.xtal_stored && !app_job(JOB_XTAL_CLEAR)) notice("Busy");
		break;
	case 4: s_scr = S_INFO; break;
	case 5: s_scr = S_MENU; break;
	}
}

static int s_i_mv, s_i_soc, s_i_chg;	/* read once per frame, before drawing */

static void info_read(void)
{
	s_i_mv = s_v.busy ? s_bat_mv : board_battery_mv(NULL);
	board_batt_debug(&s_i_chg, &s_i_soc, NULL);
}

static void draw_info(void)
{
	const int mv = s_i_mv, soc = s_i_soc, chg = s_i_chg;
	int y = TOP;
#define LINE(c, ...) (gfx_printf(2, y, c, false, __VA_ARGS__), y += 10)
	LINE(C_ACCENT, "tembed_scan RX only");
	LINE(C_GREY, "%.15s", ui_build_stamp());
	LINE(C_WHITE, "bat %d mV  soc %d%%", mv, soc);
	LINE(s_charging ? C_ACCENT : C_WHITE, "charging %s (stat %d)", s_charging ? "YES" : "no", chg);
	LINE(C_WHITE, "xtal %ld ppb %s", (long)s_v.xtal_ppb, s_v.xtal_stored ? "" : "(none)");
	LINE(C_WHITE, "radio %s", s_v.start_rc == 0 ? "ready" : s_v.start_rc == -1 ? "starting" : "FAILED");
	LINE(C_WHITE, "heap %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
	LINE(C_WHITE, "up %lld s", (long long)(esp_timer_get_time() / 1000000));
#undef LINE
	footer("press/key: back");
}

/* ---- site survey: scan at tagged "points" (GPS-free), auto-saving each to the flash log ---- */
static void survey_scan(void)
{
	for (int i = 0; i < 5; i++)
		g_app.ranges[i][0] = app_all_ranges[i][0], g_app.ranges[i][1] = app_all_ranges[i][1];
	g_app.nranges = 5;
	g_app.survey = true;
	snprintf(g_app.title, sizeof(g_app.title), "Point %d", g_app.point);
	if (app_job(JOB_SCAN)) s_scr = S_JOB;
	else g_app.survey = false, notice(g_app.start_rc ? "Radio not ready" : "Busy");
}

static void survey_select(int i)
{
	switch (i) {
	case 0: survey_scan(); break;		/* scan this point (full scan; stop early to taste), auto-saved */
	case 1: g_app.point++; break;		/* next point */
	case 2: s_scr = S_LOG; break;
	case 3: notice(app_job(JOB_LOG_CLEAR) ? "Log cleared" : "Busy"); break;
	case 4: s_scr = S_MENU; break;
	}
}

static void draw_survey(void)
{
	static char t[3][22];
	snprintf(t[0], sizeof(t[0]), "Scan point %d", s_v.point);
	snprintf(t[1], sizeof(t[1]), "Next point");
	snprintf(t[2], sizeof(t[2]), "View log (%d)", s_v.log_rows);
	const char *items[] = {t[0], t[1], t[2], "Clear log", "Back"};
	list(S_SURVEY, items, 5);
	footer(s_v.log_ok ? "turn: move   press: select" : "no log storage!");
}

static void draw_log(void)
{
	gfx_center(TOP, "Survey log", C_ACCENT, true);
	int y = TOP + 18;
	gfx_printf(6, y, s_v.log_ok ? C_GREEN : C_RED, false, "storage: %s", s_v.log_ok ? "ok" : "FAILED"), y += 12;
	gfx_printf(6, y, C_WHITE, false, "rows:  %d", s_v.log_rows), y += 12;
	gfx_printf(6, y, C_WHITE, false, "bytes: %d", s_v.log_bytes), y += 12;
	gfx_printf(6, y, C_WHITE, false, "point: %d", s_v.point), y += 16;
	gfx_text(6, y, "Export over USB:", C_GREY, false), y += 11;
	gfx_text(6, y, "type  log dump", C_ACCENT, false);
	footer("key: back");
}

/* Live RF power meter: proof the receive chain works. dBFS moves with real RF (point it at WiFi 2437). */
static void draw_meter(void)
{
	const int32_t khz = meter_presets[s_meter_sel].khz;
	gfx_printf(2, TOP, C_ACCENT, true, "%s", meter_presets[s_meter_sel].name);
	gfx_printf(LCD_W - 2 - gfx_w("8/8"), TOP, C_GREY, false, "%d/%d", s_meter_sel + 1, METER_N);
	gfx_printf(2, TOP + 13, C_GREY, false, "%ld.%03ld MHz", (long)(khz / 1000), (long)(khz % 1000));

	const bool ok = s_v.meter_ok != 0;
	const float db = ok ? s_v.meter_db : -99.0f, pk = ok ? s_v.meter_pk : -99.0f;
	if (pk > s_meter_hold) s_meter_hold = pk; /* peak-hold with slow decay */
	else s_meter_hold -= 0.6f;

	char num[16];
	snprintf(num, sizeof(num), "%.0f", db);
	gfx_text_scaled(2, TOP + 30, ok ? num : "--", ok ? C_GREEN : C_RED, true, 3);
	gfx_text(2 + gfx_w(num) * 3 + 5, TOP + 30 + 11, "dBFS", C_GREY, false);

	/* bar: -80..0 dBFS across the width, with a peak-hold tick */
	const int bx = 4, bw = LCD_W - 8, by = 80, bh = 15;
	gfx_rect(bx, by, bw, bh, C_GREY);
	int fill = (int)((db + 80.0f) * bw / 80.0f);
	fill = fill < 0 ? 0 : fill > bw ? bw : fill;
	if (fill > 2) gfx_fill(bx + 1, by + 1, fill - 2, bh - 2, C_ACCENT);
	int hx = bx + (int)((s_meter_hold + 80.0f) * bw / 80.0f);
	if (hx > bx && hx < bx + bw) gfx_vline(hx, by, bh, C_YELLOW);

	if (ok) gfx_printf(2, by + bh + 4, C_WHITE, false, "peak %.0f  hold %.0f", pk, s_meter_hold);
	else gfx_text(2, by + bh + 4, "no capture", C_RED, false);
	footer("turn: band   key: back");
}

static void draw_splash(void)
{
	gfx_clear(C_BLACK);
	gfx_center_scaled(20, "NoModem", C_ACCENT, true, 2);
	gfx_center(46, "LTE cell scanner", C_WHITE, false);
	gfx_center(58, "receive only", C_GREY, false);
	gfx_center(80, s_v.start_rc == -1 ? "radio starting..." : s_v.start_rc == 0 ? "ready" : "RADIO FAILED",
		   s_v.start_rc != 0 && s_v.start_rc != -1 ? C_RED : C_GREY, false);
	gfx_center(102, "turn: move   press: select", C_GREY, false);
	gfx_center(114, "key: back   hold: off", C_GREY, false);
}

/* ---- events ---- */
static void handle(enum ev e)
{
	if (e == EV_POWER) power_off();
	if (e == EV_NONE) return;
	switch (s_scr) {
	case S_SPLASH: s_scr = S_MENU; break;
	case S_MENU:
		if (e == EV_OK) menu_select(s_sel[S_MENU]);
		else if (e == EV_BACK) s_sel[S_MENU] = 0, s_top[S_MENU] = 0; /* hold left = jump to the top */
		else nav(S_MENU, e, MENU_N);
		break;
	case S_BANDS:
		if (e == EV_BACK) s_scr = S_MENU;
		else if (e == EV_OK) {
			const int i = s_sel[S_BANDS];
			const int32_t r[1][2] = {{s_bands[i].lo, s_bands[i].hi}};
			char t[16];
			snprintf(t, sizeof(t), "Band %d", s_bands[i].band);
			start_scan(r, 1, t);
		} else nav(S_BANDS, e, s_nbands);
		break;
	case S_JOB:
		if (s_v.busy) g_stop = true; /* any key stops */
		else s_scr = S_MENU;	   /* a finished self-test: any key back */
		break;
	case S_RESULTS:
		if (e == EV_BACK) s_scr = S_MENU;
		else if (s_v.nres <= 0) s_scr = S_MENU; /* nothing to scroll: any press leaves */
		else if (e == EV_OK) s_detail = s_sel[S_RESULTS], s_scr = S_DETAIL;
		else nav(S_RESULTS, e, s_v.nres);
		break;
	case S_DETAIL:
		if (e == EV_BACK) s_scr = S_RESULTS;
		else if (e == EV_OK) start_lock(g_app.res[s_detail].khz, g_app.res[s_detail].pci, S_DETAIL);
		else if (s_v.nres > 0) nav(S_RESULTS, e, s_v.nres), s_detail = s_sel[S_RESULTS];
		break;
	case S_LOCK:
		if (s_v.busy) g_stop = true;
		else s_scr = s_lock_back;
		break;
	case S_SETTINGS:
		if (e == EV_BACK) s_scr = S_MENU;
		else if (e == EV_OK) settings_select(s_sel[S_SETTINGS]);
		else nav(S_SETTINGS, e, 6);
		if (s_scr != S_SETTINGS && s_scr != S_INFO && s_set_dirty) {
			if (app_job(JOB_SAVE_SETTINGS)) s_set_dirty = false;
		}
		break;
	case S_INFO:
		if (e == EV_BACK || e == EV_OK) s_scr = S_SETTINGS;
		break;
	case S_SURVEY:
		if (e == EV_BACK) s_scr = S_MENU;
		else if (e == EV_OK) survey_select(s_sel[S_SURVEY]);
		else nav(S_SURVEY, e, 5);
		break;
	case S_LOG:
		if (e == EV_BACK || e == EV_OK) s_scr = S_SURVEY;
		break;
	case S_METER:
		if (e == EV_BACK) meter_leave();
		else if (e == EV_NEXT || e == EV_OK) meter_cycle(1);
		else if (e == EV_PREV) meter_cycle(-1);
		break;
	case S_COUNT: break;
	}
}

static void led_update(void)
{
	static uint32_t last = 0xFFFFFFFF;
	static int cells_seen;
	static int64_t flash_until;
	uint32_t want = 0;
	const int64_t now = esp_timer_get_time();
	if (g_set.led) {
		if (s_v.busy == JOB_SCAN) {
			if (s_v.cells > cells_seen) flash_until = now + 400000;
			want = now < flash_until ? 0x003000 : (now / 500000) % 2 ? 0x000008 : 0x000000;
		} else if (s_v.busy == JOB_LOCK && s_v.lock_have && !s_v.lock_image) {
			const float v = s_v.lock.snr_db;
			want = v >= 8 ? 0x002800 : v >= 3 ? 0x201400 : 0x280000;
		} else if (s_charging) {
			want = 0x000004;
		}
	}
	cells_seen = s_v.busy == JOB_SCAN ? s_v.cells : 0;
	if (want != last) {
		board_led((uint8_t)(want >> 16), (uint8_t)(want >> 8), (uint8_t)want);
		last = want;
	}
}

/* One frame (called once per strip by lcd_render: no state changes here). */
static void render(void)
{
	if (s_scr == S_SPLASH) {
		draw_splash();
		return;
	}
	gfx_clear(C_BLACK);
	status_bar();
	switch (s_scr) {
	case S_MENU: draw_menu(); break;
	case S_BANDS: draw_bands(); break;
	case S_JOB: draw_job(); break;
	case S_RESULTS: draw_results(); break;
	case S_DETAIL: draw_detail(); break;
	case S_LOCK: draw_lock(); break;
	case S_SETTINGS: draw_settings(); break;
	case S_INFO: draw_info(); break;
	case S_SURVEY: draw_survey(); break;
	case S_LOG: draw_log(); break;
	case S_METER: draw_meter(); break;
	default: break;
	}
}

static volatile int s_inject = 0;	/* a console-injected event, consumed once (debug screenshots) */
void ui_debug_event(int ev) { s_inject = ev; }

static void ui_task(void *arg)
{
	(void)arg;
	int64_t next_draw = 0, next_bat = 0, splash_until = esp_timer_get_time() + 1500000;
	enum job was_busy = JOB_NONE;
	s_last_input = esp_timer_get_time();
	lcd_backlight(g_set.bright);
	for (;;) {
		int det = board_encoder_delta();	/* rotary detents since last loop */
		enum ev esel = key_poll(&s_push, board_btn_select(), EV_OK);
		enum ev ekey = key_poll(&s_side, board_btn_key(), EV_BACK);
		if (det) {
			s_last_input = esp_timer_get_time();
			if (input_wake()) det = 0; /* the turn only woke the screen */
		}
		enum ev einj = EV_NONE;
		if (s_inject) {	/* from the console: 1 next, 2 prev, 3 select, 4 back */
			einj = s_inject == 1 ? EV_NEXT : s_inject == 2 ? EV_PREV : s_inject == 3 ? EV_OK
			     : s_inject == 4 ? EV_BACK : EV_NONE;
			s_inject = 0;
		}
		app_lock();
		memcpy(&s_v, &g_app, offsetof(struct app_status, res)); /* res[] is read in place */
		app_unlock();
		const int64_t now = esp_timer_get_time();
		bool dirty = det != 0 || esel != EV_NONE || ekey != EV_NONE || einj != EV_NONE;
		for (int i = 0; i < (det < 0 ? -det : det) && i < 8; i++) handle(det > 0 ? EV_NEXT : EV_PREV);
		handle(esel);
		handle(ekey);
		handle(einj);

		if (s_scr == S_SPLASH && now > splash_until && s_v.start_rc == 0) s_scr = S_MENU, dirty = true;
		/* a job ended: scans go to their results, a lock back where it came from */
		if (was_busy == JOB_SCAN && !s_v.busy && s_scr == S_JOB) s_scr = S_RESULTS, s_sel[S_RESULTS] = 0, dirty = true;
		/* a job started from the console: show it */
		if (!was_busy && s_v.busy && (s_scr == S_MENU || s_scr == S_RESULTS || s_scr == S_SPLASH)) {
			if (s_v.busy == JOB_SCAN || s_v.busy == JOB_SELFTEST) s_scr = S_JOB, dirty = true;
			if (s_v.busy == JOB_LOCK) s_lock_back = s_scr == S_SPLASH ? S_MENU : s_scr, s_scr = S_LOCK, dirty = true;
		}
		if (was_busy != s_v.busy) dirty = true;
		was_busy = s_v.busy;

		/* battery: every 3 s from the I2C fuel gauge (a real state-of-charge, no ADC smoothing needed). */
		if (now > next_bat) {
			const int soc = board_battery_soc();
			if (soc >= 0) s_bat_pct = soc;
			s_bat_mv = board_battery_mv(NULL);
			s_charging = board_charging();
			next_bat = now + 3000000;
			dirty = true;
		}
		/* dim when idle (never in a live lock) */
		if (!s_dimmed && g_set.dim_s && s_scr != S_LOCK && now - s_last_input > (int64_t)g_set.dim_s * 1000000) {
			s_dimmed = true;
			lcd_backlight(g_set.bright > 10 ? 5 : 2);
		}
		led_update();

		const int period = s_scr == S_METER ? 120 : s_v.busy ? 250 : s_scr == S_INFO ? 1000 : 2000;
		if (s_scr == S_DETAIL && s_detail >= s_v.nres) s_scr = S_RESULTS;
		if (dirty || now >= next_draw) {
			if (s_scr == S_INFO) info_read();
			const bool res = s_scr == S_RESULTS || s_scr == S_DETAIL;
			if (res) app_lock(); /* res[] in place: the worker writes it only at a scan's end */
			lcd_render(render);
			if (res) app_unlock();
			next_draw = now + period * 1000;
		}
		vTaskDelay(pdMS_TO_TICKS(20));
	}
}

void ui_start(void)
{
	bands_init();
	/* the stack in PSRAM: internal RAM is the radio's */
	xTaskCreatePinnedToCoreWithCaps(ui_task, "ui", 6144, NULL, 3, NULL, 0, MALLOC_CAP_SPIRAM);
}
