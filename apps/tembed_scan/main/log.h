/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Survey log: cells appended to a CSV file on a SPIFFS partition ("storage"). GPS-free site survey: each saved
 * row carries a point number (the operator tags locations by hand) and the board's uptime. */
#pragma once
#include "scan.h"

/* Mount SPIFFS (formats on first boot). 0 on success, negative on error. */
int log_init(void);
/* true once mounted. */
int log_ready(void);
/* Append a scan's cells under point. Returns rows written, or -1. Nothing written while the radio captures;
 * call only between scans (the worker does). */
int log_append_scan(int point, const struct cell *cells, int n);
/* rows (data lines) and bytes of the log file; either pointer may be NULL. 0 on success. */
int log_stat(int *rows, int *bytes);
/* Delete the log. 0 on success. */
int log_clear(void);
/* Print the whole CSV to the console (for export over USB). */
void log_dump(void);
