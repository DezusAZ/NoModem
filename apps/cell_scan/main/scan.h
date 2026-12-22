/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* cell_scan: the scan (scan.c) and SIB1's fields (sib1.c). */
#ifndef SCAN_H_
#define SCAN_H_

#include <stdbool.h>
#include <stdint.h>

#include "cell_search.h"

struct sib1_info {
	int nplmn, band;
	struct {
		int mcc, mnc, mnc_digits;
	} plmn[6];
	unsigned tac, cell_id;
	bool barred, tdd;
};
int sib1_cell(const uint8_t *b, int size, struct sib1_info *out);

struct cell {
	int32_t khz;		/* the raster point */
	int pci, sf, band;
	enum cs_layout layout;
	float signal_db, snr_db, cfo_hz, sss;
	uint64_t t_pss;		/* cycle count at the PSS's useful part (subframe sf) */
	int nprb, ports, sfn;	/* nprb 0: no MIB */
	int32_t ppb;		/* the crystal value this cell gives (with a MIB) */
	bool xtal_ok;		/* ppb from the CRS sync (precise), not only the PSS */
	bool weak;		/* a weak SSS: kept only with a MIB */
	bool sib1;
	struct sib1_info si;
};

#define SCAN_CELLS_MAX 32
#define SCAN_XTAL_MAX_PPB 25000 /* boards are about 10 ppm off; beyond 25 the raster point may be the wrong one */
/* Scan [lo, hi] kHz ranges on the 100 kHz raster; the cells (by frequency) into out, their count. The PSS search
 * spans +-shifts x 4.9 kHz (CS_SHIFTS_WIDE: an unknown crystal) and narrows once a MIB gives the crystal. */
int scan_run(const int32_t (*ranges)[2], int nranges, int shifts, struct cell *out, int max);
/* Signal meter: a line per PSS round (about a second) for cell pci (-1: the strongest) at khz until a key comes. */
void scan_lock(int32_t khz, int pci, int shifts);
/* Synthetic cells through the search on the chip: wrong ones, time per burst. */
void scan_selftest(void);
/* Non-zero: the scan prints each burst (power, PSS per root), each SSS verdict and each MIB try (`diag`). */
extern int scan_diag;
int scan_init(void);
/* The band of a downlink frequency (the common one when bands overlap), 0 if none. */
int scan_band(int32_t khz);

/* Received power at khz: tune, then average/peak the wideband power (DC removed) of n 16 MS/s captures, in dBFS
 * (0 = full scale). Proof the RF/ADC path works, independent of any cell. Returns captures that succeeded (0 =
 * untunable or no capture); *avg_out and *peak_out set when the return is > 0. Runs on the scan task. */
int scan_power(int32_t khz, int n, float *avg_out, float *peak_out);

/* The crystal: the strongest cell's offset measured again (4 subframes); 0 and *ppb, or -1 (no cell with a MIB). */
int scan_xtal_measure(const struct cell *cells, int n, int32_t *ppb, int *which);
void scan_print(const struct cell *c, int n);

/* Front-end hooks (weak no-ops in scan.c; a UI such as apps/aipi_scan overrides them). All run on the scan's task.
 * stop: true asks a running scan or lock to stop (as a console key does). progress: before each raster point,
 * done of total points, cells so far. cell: a cell just found or refined. lock: once per lock round; c NULL = no
 * cell, image = an image of a cell 16-48 MHz away. selftest: the result line's numbers. */
bool scan_hook_stop(void);
void scan_hook_progress(int32_t khz, int done, int total, int cells);
void scan_hook_cell(const struct cell *c);
void scan_hook_lock(int32_t khz, const struct cell *c, bool image);
void scan_hook_selftest(int cases, int bad, int phantoms, int search_ms, int ident_ms);
#endif
