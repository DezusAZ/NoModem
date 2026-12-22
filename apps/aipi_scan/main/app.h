/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Between the UI (ui.c, core 0) and the radio worker (app_main.c, core 1): commands one way, status the other. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "scan.h"

enum job {
	JOB_NONE,
	JOB_SCAN,	/* ranges in app_status.ranges / nranges */
	JOB_LOCK,	/* lock_khz, lock_pci */
	JOB_SELFTEST,
	JOB_XTAL_CLEAR,
	JOB_SAVE_SETTINGS,
	JOB_LOG_CLEAR,	/* erase the survey log */
	JOB_METER,	/* live RF power meter: runs until meter_run goes false */
	JOB_CONSOLE,	/* a USB console command (app_main.c) */
};

struct settings {
	uint8_t bright;	/* backlight % */
	uint8_t led;	/* LED on */
	uint8_t dim_s;	/* seconds idle before dimming, 0 = never */
};

#define APP_RANGES_MAX 5
#define LOCK_HIST 100

struct app_status {
	/* set by the UI before app_job() */
	int32_t ranges[APP_RANGES_MAX][2];
	int nranges;
	int32_t lock_khz;
	int lock_pci;
	char title[24];
	bool survey;		/* this scan is a survey point: auto-save its cells to the log */
	int point;		/* the survey point number to tag */
	volatile bool meter_run; /* UI: keep the live signal meter running */
	int32_t meter_khz;	/* UI: the frequency the meter measures */

	/* written by the worker (read by the UI under app_lock) */
	volatile enum job busy;	/* the running job, JOB_NONE when idle */
	int start_rc;		/* radio start: 0 = up */
	bool xtal_stored;
	int32_t xtal_ppb;
	/* survey log (SPIFFS) */
	bool log_ok;
	int log_rows, log_bytes;
	int last_saved;		/* rows written by the most recent survey save (-1 = none/failed) */
	/* live signal meter (dBFS, full-scale 0): worker writes, UI reads */
	float meter_db, meter_pk;
	int meter_ok;		/* 1 when the last capture succeeded */
	/* scan */
	int32_t khz;
	int done, total, cells;
	int64_t t_start_us;
	struct cell last;	/* the latest cell found */
	bool have_last;
	/* results of the last finished scan (res[] is at the end of the struct) */
	int nres;		/* -1: no scan yet */
	bool stopped;
	int scan_s;
	/* lock */
	bool lock_have, lock_image;
	struct cell lock;
	float hist[LOCK_HIST];	/* SNR per round, NAN = no cell */
	int nhist;
	/* selftest */
	bool st_have;
	int st_cases, st_bad, st_phantoms, st_search_ms, st_ident_ms;
	/* last: the UI snapshots everything before it and reads res[] in place under app_lock() */
	struct cell res[SCAN_CELLS_MAX];
};

extern struct app_status g_app;
extern struct settings g_set;
extern volatile bool g_stop;	/* UI: stop the running job */

void app_lock(void);
void app_unlock(void);
/* Queue a job for the worker; false when it is busy. */
bool app_job(enum job j);

/* ui.c */
void ui_start(void);
const char *ui_build_stamp(void);
/* Inject a button event from the console (for screenshots over USB): 1 next, 2 prev, 3 select, 4 back. */
void ui_debug_event(int ev);

/* lcd.c: the full-frame PSRAM copy (RGB565, LCD_W*LCD_H), or NULL. For the `shot` console command. */
const uint16_t *lcd_shadow(void);
