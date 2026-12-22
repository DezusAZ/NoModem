/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* tembed_scan: cell_scan's receive-only scanner as a handheld. The radio worker (core 1, as cell_scan's scan task)
 * runs jobs from the screen's menus (ui.c) and from the USB console (same commands as cell_scan). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include <esp_sdr/esp_sdr.h>

#include "app.h"
#include "board.h"
#include "board_xtal.h"
#include "lab_shell.h"
#include "lcd.h"
#include "log.h"
#include "lte_phy_internal.h"
#include "scan.h"
#include "sdr_os.h"

#define RADIO_CORE 1
#define P sdr_console_printf

static const char build_stamp[] = LTE_BUILD_STAMP;
const char *ui_build_stamp(void) { return build_stamp; }

EXT_RAM_BSS_ATTR struct app_status g_app;	/* PSRAM; nres and start_rc set in app_main */
struct settings g_set = {.bright = 80, .led = 1, .dim_s = 60};
volatile bool g_stop;

static SemaphoreHandle_t s_mux;
static QueueHandle_t s_q;

struct msg {
	enum job j;
	char **w;		/* console: the words, valid until done is given */
	int n;
	SemaphoreHandle_t done;
};

void app_lock(void) { xSemaphoreTake(s_mux, portMAX_DELAY); }
void app_unlock(void) { xSemaphoreGive(s_mux); }

bool app_job(enum job j)
{
	if (g_app.busy != JOB_NONE || g_app.start_rc != 0) return false;
	struct msg m = {.j = j};
	g_app.busy = j; /* at once, so the UI shows it before the worker picks it up */
	if (xQueueSend(s_q, &m, 0) != pdTRUE) {
		g_app.busy = JOB_NONE;
		return false;
	}
	return true;
}

/* Settings: NVS "aipi"/"set", written only by the worker (the radio idle: no flash write while it runs). */
static void settings_load(void)
{
	nvs_handle_t h;
	if (nvs_open("aipi", NVS_READONLY, &h) != ESP_OK) return;
	struct settings s;
	size_t len = sizeof(s);
	if (nvs_get_blob(h, "set", &s, &len) == ESP_OK && len == sizeof(s)) g_set = s;
	nvs_close(h);
	if (g_set.bright < 5) g_set.bright = 5;
}

static void settings_save(void)
{
	nvs_handle_t h;
	if (nvs_open("aipi", NVS_READWRITE, &h) != ESP_OK) return;
	nvs_set_blob(h, "set", &g_set, sizeof(g_set));
	nvs_commit(h);
	nvs_close(h);
}

/* ---- scan hooks (cell_scan/main/scan.h), on the worker ---- */

bool scan_hook_stop(void) { return g_stop; }

void scan_hook_progress(int32_t khz, int done, int total, int cells)
{
	app_lock();
	if (khz) g_app.khz = khz;
	g_app.done = done, g_app.total = total, g_app.cells = cells;
	app_unlock();
}

void scan_hook_cell(const struct cell *c)
{
	app_lock();
	g_app.last = *c;
	g_app.have_last = true;
	app_unlock();
}

void scan_hook_lock(int32_t khz, const struct cell *c, bool image)
{
	(void)khz;
	app_lock();
	g_app.lock_have = c != NULL;
	g_app.lock_image = image;
	if (c) g_app.lock = *c;
	if (g_app.nhist == LOCK_HIST) memmove(g_app.hist, g_app.hist + 1, sizeof(float) * (LOCK_HIST - 1)), g_app.nhist--;
	g_app.hist[g_app.nhist++] = c && !image ? c->snr_db : NAN;
	app_unlock();
}

void scan_hook_selftest(int cases, int bad, int phantoms, int search_ms, int ident_ms)
{
	app_lock();
	g_app.st_have = true;
	g_app.st_cases = cases, g_app.st_bad = bad, g_app.st_phantoms = phantoms;
	g_app.st_search_ms = search_ms, g_app.st_ident_ms = ident_ms;
	app_unlock();
}

/* ---- jobs (cell_scan's commands) ---- */

/* The scan writes straight into g_app.res (no second 5 KB table): the UI reads it only when no scan runs. */
#define s_cells g_app.res

/* Bands the radio reaches, as kHz ranges. Last entry is B41/n41 (2.5 GHz midband) widened down to 2496 -- the
 * most-deployed, best-heard cellular in range. It is TDD/5G so the FDD scanner rarely locks it, but sweeping it
 * is where this radio has the best shot at seeing any tower energy at all. */
const int32_t app_all_ranges[5][2] = {
	{1840000, 1880000}, {1930000, 2020000}, {2110000, 2200000}, {2350000, 2360000}, {2496000, 2690000},
};

static void calibrate(int n)
{
	enum { tolerance_ppb = 1000 };
	int32_t ppb, stored;
	int which;
	if (scan_xtal_measure(s_cells, n, &ppb, &which) != 0) return;
	if (labs(ppb) > SCAN_XTAL_MAX_PPB) {
		P("crystal: %ld ppb is beyond +-%d ppm: not used\n", (long)ppb, SCAN_XTAL_MAX_PPB / 1000);
		return;
	}
	const bool have = board_xtal_load(&stored) == 0;
	const bool store = !have || labs(stored - ppb) > tolerance_ppb;
	P("crystal: %ld ppb (cell at %ld.%ld MHz, PCI %d)", (long)ppb, (long)(s_cells[which].khz / 1000),
	  (long)(s_cells[which].khz % 1000 / 100), s_cells[which].pci);
	if (!store) {
		P(", stored %ld ppb is within %d ppb: kept\n", (long)stored, tolerance_ppb);
		ppb = stored;
	} else {
		g_app.xtal_stored = board_xtal_store(ppb) == 0;
		P("%s\n", g_app.xtal_stored ? ", stored" : ", NOT stored (NVS error)");
	}
	g_app.xtal_ppb = ppb;
	(void)esp_sdr_set_freq_corr_ppb(ppb);
}

static void do_scan(const int32_t (*ranges)[2], int count)
{
	app_lock();
	g_app.done = 0, g_app.total = 1, g_app.cells = 0, g_app.have_last = false;
	g_app.t_start_us = esp_timer_get_time();
	app_unlock();
	const int n = scan_run(ranges, count, g_app.xtal_stored ? 3 : CS_SHIFTS_WIDE, s_cells, SCAN_CELLS_MAX);
	scan_print(s_cells, n);
	const bool stopped = g_stop;
	if (n > 0 && !stopped) calibrate(n);
	int saved = -1;
	if (g_app.survey) { /* site survey: save this point's cells (radio idle now) */
		saved = log_append_scan(g_app.point, s_cells, n);
		log_stat(&g_app.log_rows, &g_app.log_bytes);
		P("survey: point %d, %d cells saved (%d rows total)\n", g_app.point, saved < 0 ? 0 : saved, g_app.log_rows);
	}
	app_lock();
	g_app.nres = n;
	g_app.stopped = stopped || g_app.done < g_app.total;
	g_app.scan_s = (int)((esp_timer_get_time() - g_app.t_start_us) / 1000000);
	g_app.last_saved = saved;
	g_app.survey = false; /* one scan only; a plain scan next time does not auto-save */
	app_unlock();
}

static void do_lock(int32_t khz, int pci)
{
	app_lock();
	g_app.nhist = 0, g_app.lock_have = false;
	app_unlock();
	scan_lock(khz, pci, g_app.xtal_stored ? 3 : CS_SHIFTS_WIDE);
}

static int32_t mhz_to_khz(const char *s) { return (int32_t)lroundf(strtof(s, NULL) * 10.0f) * 100; }

static void console_scan(char **w, int n)
{
	int32_t r[1][2];
	const int32_t (*ranges)[2] = app_all_ranges;
	int count = 5;
	if (n == 3) {
		r[0][0] = mhz_to_khz(w[1]), r[0][1] = mhz_to_khz(w[2]);
		ranges = (const int32_t (*)[2])r, count = 1;
	} else if (n == 2) {
		const int band = atoi(w[1]);
		r[0][0] = r[0][1] = 0;
		for (int32_t k = 1840000; k <= 2780000; k += 100)
			if (scan_band(k) == band) {
				if (!r[0][0]) r[0][0] = k;
				r[0][1] = k;
			}
		if (!r[0][0]) {
			P("scan: band %d is not an FDD band this radio reaches\n", band);
			return;
		}
		ranges = (const int32_t (*)[2])r, count = 1;
	}
	snprintf(g_app.title, sizeof(g_app.title), n == 2 ? "Band %s" : n == 3 ? "Range" : "Full scan", n == 2 ? w[1] : "");
	do_scan(ranges, count);
}

/* A console command on the worker. */
static void console_run(char **w, int n)
{
	if (!strcmp(w[0], "scan") && n <= 3) {
		g_app.busy = JOB_SCAN;
		console_scan(w, n);
	} else if (!strcmp(w[0], "lock") && (n == 2 || n == 3)) {
		g_app.busy = JOB_LOCK;
		g_app.lock_khz = mhz_to_khz(w[1]), g_app.lock_pci = n == 3 ? atoi(w[2]) : -1;
		do_lock(g_app.lock_khz, g_app.lock_pci);
	} else if (!strcmp(w[0], "selftest")) {
		g_app.busy = JOB_SELFTEST;
		scan_selftest();
	} else if (!strcmp(w[0], "xtal")) {
		int32_t ppb;
		if (n == 2 && !strcmp(w[1], "clear")) {
			g_app.xtal_stored = false;
			P("xtal: %s\n", board_xtal_clear() == 0 ? "cleared; the next scan measures it again" : "clear failed");
		} else if (board_xtal_load(&ppb) == 0) {
			P("xtal: %ld ppb (stored)\n", (long)ppb);
		} else {
			P("xtal: nothing stored yet; a scan that finds a cell measures it\n");
		}
	} else if (!strcmp(w[0], "log")) { /* flash access: must run here, on the worker's internal-RAM stack */
		if (n >= 2 && !strcmp(w[1], "dump")) {
			log_dump();
		} else if (n >= 2 && !strcmp(w[1], "save")) {
			if (g_app.nres <= 0) P("log: no scan results to save\n");
			else {
				const int pt = n >= 3 ? atoi(w[2]) : g_app.point;
				const int r = log_append_scan(pt, g_app.res, g_app.nres);
				log_stat(&g_app.log_rows, &g_app.log_bytes);
				P("log: point %d, %d rows saved, %d total\n", pt, r < 0 ? 0 : r, g_app.log_rows);
			}
		} else if (n >= 2 && !strcmp(w[1], "clear")) {
			log_clear();
			log_stat(&g_app.log_rows, &g_app.log_bytes);
			P("log: cleared\n");
		} else {
			log_stat(&g_app.log_rows, &g_app.log_bytes);
			P("log: %s, %d rows, %d bytes (log dump | log save [point] | log clear)\n",
			  log_ready() ? "mounted" : "NOT mounted", g_app.log_rows, g_app.log_bytes);
		}
	} else if (!strcmp(w[0], "gain") && n == 2) {
		P("gain %s: %d\n", w[1], esp_sdr_rx_set_gain(atoi(w[1])));
	} else if (!strcmp(w[0], "ppb") && n == 2) {
		P("ppb %s: %d\n", w[1], esp_sdr_set_freq_corr_ppb(atoi(w[1])));
	} else if (!strcmp(w[0], "diag") && n == 2) { /* one raster point, every PSS/SSS step printed */
		const int32_t k = mhz_to_khz(w[1]), r[1][2] = {{k, k}};
		scan_diag = 1;
		P("diag: ppb %ld\n", (long)esp_sdr_get_freq_corr_ppb());
		const int dn = scan_run(r, 1, CS_SHIFTS_WIDE, g_app.res, SCAN_CELLS_MAX); /* reuse res[]: RAM is tight */
		scan_diag = 0;
		scan_print(g_app.res, dn);
		app_lock(); g_app.nres = dn; app_unlock();
	} else if (!strcmp(w[0], "rf") && n >= 2) { /* live RF power meter: rf <MHz> [count] */
		const int32_t khz = mhz_to_khz(w[1]);
		const int cnt = n >= 3 ? atoi(w[2]) : 20;
		P("rf %ld.%ld MHz: received power (fixed gain); move the antenna / a 2.4G source to see it change\n",
		  (long)(khz / 1000), (long)(khz % 1000 / 100));
		for (int i = 0; i < cnt && !g_stop; i++) {
			float avg, pk;
			if (scan_power(khz, 4, &avg, &pk) == 0) { P("  untunable or no capture here\n"); break; }
			char bar[33];
			int fill = (int)((avg + 80.0f) * 32.0f / 80.0f);
			fill = fill < 0 ? 0 : fill > 32 ? 32 : fill;
			for (int j = 0; j < 32; j++) bar[j] = j < fill ? '#' : '.';
			bar[32] = 0;
			P("  %6.1f dBFS  peak %6.1f  [%s]\n", avg, pk, bar);
			sdr_sleep_ms(150);
		}
	} else if (!strcmp(w[0], "sweep")) { /* sweep <fromMHz> <toMHz> [stepkHz] | sweep wifi | sweep all */
		int32_t lo = 0, hi = 0, step = 2000;
		if (n >= 2 && !strcmp(w[1], "wifi")) lo = 2400000, hi = 2480000, step = 5000;
		else if (n >= 2 && !strcmp(w[1], "all")) lo = 1840000, hi = 2690000, step = 10000;
		else if (n >= 3) lo = mhz_to_khz(w[1]), hi = mhz_to_khz(w[2]), step = n >= 4 ? atoi(w[3]) : 2000;
		if (hi <= lo) {
			P("usage: sweep <fromMHz> <toMHz> [stepkHz] | sweep wifi | sweep all\n");
		} else {
			if (step < 100) step = 100;
			P("sweep %ld..%ld kHz step %ld (peak dBFS per step):\n", (long)lo, (long)hi, (long)step);
			for (int32_t f = lo; f <= hi && !g_stop; f += step) {
				float avg, pk;
				if (scan_power(f, 3, &avg, &pk) == 0) { P(" %7ld kHz   untunable\n", (long)f); continue; }
				int fill = (int)((pk + 80.0f) * 40.0f / 80.0f);
				fill = fill < 0 ? 0 : fill > 40 ? 40 : fill;
				char bar[41];
				for (int j = 0; j < 40; j++) bar[j] = j < fill ? '#' : ' ';
				bar[40] = 0;
				P(" %7ld kHz  %6.1f dBFS |%s|\n", (long)f, pk, bar);
			}
			P("sweep done\n");
		}
	}
}

static void worker(void *arg)
{
	(void)arg;
	P("tembed_scan %s idf %s reset=%d (receive only)\n", build_stamp, IDF_VER, (int)esp_reset_reason());
	P("heap before radio    free %6u largest %6u\n",
	  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
	  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
	/* The SIB1 decoder's 27 KB work arena, now, while internal RAM is still in one piece (cell_scan takes it on
	 * the first SIB1, which with a UI's allocations in between may no longer find 27 KB in one block). */
	if (pusch_arena_init() != 0) P("tembed_scan: no 27 KB for the SIB1 decoder: cells will show without SIB1\n");
	int32_t ppb = 0;
	g_app.xtal_stored = board_xtal_load(&ppb) == 0;
	g_app.xtal_ppb = ppb;
	int rc = esp_sdr_set_freq_corr_ppb(ppb);
	if (rc == 0) rc = esp_sdr_init();
	if (rc == 0) rc = esp_sdr_rx_set_lpf(0);
	if (rc == 0) rc = esp_sdr_rx_set_gain(40);
	if (rc == 0) rc = scan_init();
	g_app.start_rc = rc == -1 ? -2 : rc;
	if (rc != 0) P("tembed_scan: radio start failed (%d); internal free %u, largest block %u\n", rc,
		       (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
		       (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
	else P("tembed_scan: ready; crystal %ld ppb (%s). Commands: scan [band | from to], lock <MHz> [PCI], "
	       "rf <MHz>, sweep [wifi|all|<from> <to>], gain <i>, xtal [clear], selftest, log, hw, heap\n",
	       (long)ppb, g_app.xtal_stored ? "stored" : "not measured yet");
	for (;;) {
		struct msg m;
		xQueueReceive(s_q, &m, portMAX_DELAY);
		g_stop = false;
		switch (m.j) {
		case JOB_SCAN: do_scan((const int32_t (*)[2])g_app.ranges, g_app.nranges); break;
		case JOB_LOCK: do_lock(g_app.lock_khz, g_app.lock_pci); break;
		case JOB_SELFTEST: scan_selftest(); break;
		case JOB_XTAL_CLEAR:
			g_app.xtal_stored = false;
			g_app.xtal_ppb = 0;
			board_xtal_clear();
			(void)esp_sdr_set_freq_corr_ppb(0);
			break;
		case JOB_METER: /* live signal meter: measure the UI's frequency until it clears meter_run */
			while (g_app.meter_run && !g_stop) {
				float avg, pk;
				const int ok = scan_power(g_app.meter_khz, 3, &avg, &pk);
				app_lock();
				g_app.meter_ok = ok;
				if (ok) g_app.meter_db = avg, g_app.meter_pk = pk;
				app_unlock();
				sdr_sleep_ms(60);
			}
			break;
		case JOB_SAVE_SETTINGS: settings_save(); break;
		case JOB_LOG_CLEAR:
			log_clear();
			log_stat(&g_app.log_rows, &g_app.log_bytes);
			break;
		case JOB_CONSOLE: console_run(m.w, m.n); break;
		default: break;
		}
		g_app.busy = JOB_NONE;
		if (m.done) xSemaphoreGive(m.done);
	}
}

/* ---- the USB console (lab_shell, on core 0) ---- */

static bool needs_worker(const char *c)
{
	return !strcmp(c, "scan") || !strcmp(c, "lock") || !strcmp(c, "selftest") || !strcmp(c, "xtal") ||
	       !strcmp(c, "gain") || !strcmp(c, "ppb") || !strcmp(c, "rf") || !strcmp(c, "sweep") ||
	       !strcmp(c, "diag") || !strcmp(c, "log"); /* log: flash, needs the worker's stack */
}

static bool run(char **w, int n)
{
	if (!strcmp(w[0], "heap")) {
		P("heap int_free=%u int_min=%u dma_free=%u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
		  (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
		  (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA));
		return true;
	}
	if (!strcmp(w[0], "hw")) {
		int chg, soc, mv;
		board_batt_debug(&chg, &soc, &mv);
		P("hw: battery %d mV, SoC %d%% (gauge BQ27220) | charger stat %d (%s) | encoder det=%d sel=%d key=%d\n",
		  mv, soc, chg, board_charging() ? "charging" : "idle", board_encoder_delta(), board_btn_select(),
		  board_btn_key());
		return true;
	}
	if (!strcmp(w[0], "reboot")) {
		P("rebooting\n");
		sdr_console_sync();
		esp_restart();
	}
	if (!strcmp(w[0], "press") && n == 2) { /* inject a UI button: n(ext) p(rev) o(k) b(ack) */
		const char c = w[1][0];
		ui_debug_event(c == 'n' ? 1 : c == 'p' ? 2 : c == 'o' ? 3 : c == 'b' ? 4 : 0);
		P("press %c\n", c);
		return true;
	}
	if (!strcmp(w[0], "shot")) { /* dump the LCD frame as base64 RGB565 (little-endian), for a host screenshot */
		const uint16_t *fb = lcd_shadow();
		if (!fb) {
			P("shot: no shadow buffer\n");
			return true;
		}
		static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
		const uint8_t *p = (const uint8_t *)fb;
		const size_t len = (size_t)LCD_W * LCD_H * 2;
		P("SHOT %d %d rgb565le\n", LCD_W, LCD_H);
		char line[85];
		int col = 0;
		for (size_t i = 0; i < len; i += 3) {
			const uint32_t v = (uint32_t)p[i] << 16 | (uint32_t)(i + 1 < len ? p[i + 1] : 0) << 8 |
					   (i + 2 < len ? p[i + 2] : 0);
			line[col++] = b64[(v >> 18) & 63];
			line[col++] = b64[(v >> 12) & 63];
			line[col++] = i + 1 < len ? b64[(v >> 6) & 63] : '=';
			line[col++] = i + 2 < len ? b64[v & 63] : '=';
			if (col >= 80) {
				line[col] = 0, col = 0;
				P("%s\n", line);
			}
		}
		if (col) line[col] = 0, P("%s\n", line);
		P("SHOTEND\n");
		return true;
	}
	if (!needs_worker(w[0])) return false;
	if (g_app.start_rc != 0 && strcmp(w[0], "xtal")) {
		P("%s: not available, the radio start failed (%d)\n", w[0], g_app.start_rc);
		return true;
	}
	if (g_app.busy != JOB_NONE) {
		P("%s: busy (a job from the screen is running; stop it on the device)\n", w[0]);
		return true;
	}
	static SemaphoreHandle_t done;
	if (!done) done = xSemaphoreCreateBinary();
	struct msg m = {.j = JOB_CONSOLE, .w = w, .n = n, .done = done};
	g_app.busy = !strcmp(w[0], "scan") ? JOB_SCAN : !strcmp(w[0], "lock") ? JOB_LOCK
		   : !strcmp(w[0], "selftest") ? JOB_SELFTEST : JOB_XTAL_CLEAR;
	if (!strcmp(w[0], "selftest") || !strcmp(w[0], "lock") || !strcmp(w[0], "scan")) {
		if (!strcmp(w[0], "lock")) snprintf(g_app.title, sizeof(g_app.title), "Lock %s", w[1]);
	}
	xQueueSend(s_q, &m, portMAX_DELAY);
	xSemaphoreTake(done, portMAX_DELAY);
	return true;
}

static int no_sim(const char *hex, size_t len) { (void)hex, (void)len; return -1; }
static bool sim_none(void) { return false; }
static const char *sim_clear(void) { return "no SIM in this firmware"; }

static void shell_task(void *arg)
{
	(void)arg;
	static const struct lab_shell shell = {build_stamp, no_sim, sim_none, sim_clear, run};
	lab_shell_run(&shell);
}

void app_main(void)
{
	board_power_hold(); /* first: on battery the board turns off without it */
	sdr_os_init();
	esp_log_set_vprintf(sdr_console_vprintf);
	g_app.nres = -1, g_app.start_rc = -1, g_app.last_saved = -1, g_app.point = 1;
	s_mux = xSemaphoreCreateMutex();
	s_q = xQueueCreate(2, sizeof(struct msg));
	board_init();
	int32_t ppb;
	(void)board_xtal_load(&ppb); /* brings NVS up */
	settings_load();
	g_app.log_ok = log_init() == 0; /* SPIFFS survey log */
	if (g_app.log_ok) log_stat(&g_app.log_rows, &g_app.log_bytes);
	/* The radio first: the scan needs two 24 KB and one 16 KB block of internal RAM in one piece each; the LCD's
	 * strip buffer and the other tasks take what is left after. */
	if (xTaskCreatePinnedToCore(worker, "scan", 16384, NULL, 5, NULL, RADIO_CORE) != pdPASS)
		P("tembed_scan: no memory for the radio task\n");
	for (int i = 0; i < 300 && g_app.start_rc == -1; i++) vTaskDelay(pdMS_TO_TICKS(10));
#define HEAP(what) P("heap %-14s free %6u largest %6u\n", what, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), \
			  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL))
	HEAP("radio up");
	const int lrc = lcd_init();
	if (lrc != 0) P("tembed_scan: LCD init failed (%d)\n", lrc);
	HEAP("lcd");
	ui_start();
	HEAP("ui task");
	if (xTaskCreatePinnedToCoreWithCaps(shell_task, "shell", 6144, NULL, 2, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS)
		P("tembed_scan: no memory for the console task\n");
	HEAP("shell task");
	P("psram free %u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}
