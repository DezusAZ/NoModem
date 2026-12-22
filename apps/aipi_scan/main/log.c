/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "log.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_spiffs.h"
#include "esp_timer.h"

#include "sdr_os.h"

#define P sdr_console_printf
#define PATH "/spiffs/survey.csv"
static const char HEADER[] = "point,uptime_s,mhz,band,pci,duplex,prb,ports,snr_db,signal_db,offset_hz,plmn,tac,cellid\n";
static bool s_ready;

int log_ready(void) { return s_ready; }

int log_init(void)
{
	esp_vfs_spiffs_conf_t c = {
		.base_path = "/spiffs",
		.partition_label = "storage",
		.max_files = 2,
		.format_if_mount_failed = true,
	};
	const esp_err_t err = esp_vfs_spiffs_register(&c);
	s_ready = err == ESP_OK;
	if (!s_ready) P("log: SPIFFS mount failed (%s)\n", esp_err_to_name(err));
	return s_ready ? 0 : -1;
}

static int band_of(const struct cell *c) { return c->sib1 && c->si.band < 64 ? c->si.band : c->band; }

int log_append_scan(int point, const struct cell *cells, int n)
{
	if (!s_ready) return -1;
	struct stat st;
	const bool fresh = stat(PATH, &st) != 0 || st.st_size == 0;
	FILE *f = fopen(PATH, "a");
	if (!f) return -1;
	if (fresh) fputs(HEADER, f);
	const long up = (long)(esp_timer_get_time() / 1000000);
	int rows = 0;
	for (int i = 0; i < n; i++) {
		const struct cell *c = &cells[i];
		char plmn[12] = "";
		if (c->sib1 && c->si.nplmn)
			snprintf(plmn, sizeof(plmn), "%03d-%0*d", c->si.plmn[0].mcc, c->si.plmn[0].mnc_digits,
				 c->si.plmn[0].mnc);
		fprintf(f, "%d,%ld,%ld.%ld,%d,%d,%s,%d,%d,%.1f,%.1f,%.0f,%s,%u,%u\n", point, up,
			(long)(c->khz / 1000), (long)(c->khz % 1000 / 100), band_of(c), c->pci,
			c->layout >= CS_TDD_NORMAL ? "TDD" : "FDD", c->nprb, c->ports, c->snr_db, c->signal_db,
			c->cfo_hz, plmn, c->sib1 ? c->si.tac : 0, c->sib1 ? c->si.cell_id : 0);
		rows++;
	}
	fclose(f);
	return rows;
}

int log_stat(int *rows, int *bytes)
{
	if (!s_ready) return -1;
	struct stat st;
	if (stat(PATH, &st) != 0) {
		if (rows) *rows = 0;
		if (bytes) *bytes = 0;
		return 0;
	}
	if (bytes) *bytes = (int)st.st_size;
	if (rows) {
		*rows = 0;
		FILE *f = fopen(PATH, "r");
		if (f) {
			char buf[256];
			int lines = 0;
			size_t got;
			while ((got = fread(buf, 1, sizeof(buf), f)) > 0)
				for (size_t i = 0; i < got; i++) lines += buf[i] == '\n';
			fclose(f);
			*rows = lines > 0 ? lines - 1 : 0; /* minus the header */
		}
	}
	return 0;
}

int log_clear(void)
{
	if (!s_ready) return -1;
	return remove(PATH) == 0 || stat(PATH, (struct stat[1]){0}) != 0 ? 0 : -1;
}

void log_dump(void)
{
	if (!s_ready) {
		P("log: not mounted\n");
		return;
	}
	FILE *f = fopen(PATH, "r");
	if (!f) {
		P("log: empty\n");
		return;
	}
	char line[256];
	P("---BEGIN survey.csv---\n");
	while (fgets(line, sizeof(line), f)) P("%s", line);
	fclose(f);
	P("---END survey.csv---\n");
}
