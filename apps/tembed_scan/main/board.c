/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* LilyGo T-Embed CC1101 hardware layer. See board.h. Values marked "verify on device" are best-effort from the
 * schematic / vendor headers and may need a tweak once the board is in hand. */
#include "board.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/pulse_cnt.h"
#include "driver/rmt_tx.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static pcnt_unit_handle_t s_pcnt;
static i2c_master_bus_handle_t s_i2c;
static i2c_master_dev_handle_t s_gauge, s_charger;
static rmt_channel_handle_t s_led_ch;
static rmt_encoder_handle_t s_led_enc;

void board_power_hold(void)
{
	gpio_config_t c = {.pin_bit_mask = 1ULL << BOARD_PIN_PWR_EN, .mode = GPIO_MODE_OUTPUT};
	gpio_config(&c);
	gpio_set_level(BOARD_PIN_PWR_EN, 1);
}

static void key_init(int pin)
{
	gpio_config_t c = {.pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
	gpio_config(&c);
}

/* Quadrature encoder on PCNT: four counts per detent (typical EC11). */
static void encoder_init(void)
{
	pcnt_unit_config_t u = {.high_limit = 2000, .low_limit = -2000};
	if (pcnt_new_unit(&u, &s_pcnt) != ESP_OK) return;
	pcnt_glitch_filter_config_t f = {.max_glitch_ns = 1000};
	pcnt_unit_set_glitch_filter(s_pcnt, &f);
	pcnt_chan_config_t ca = {.edge_gpio_num = BOARD_ENC_A, .level_gpio_num = BOARD_ENC_B};
	pcnt_channel_handle_t cha;
	pcnt_new_channel(s_pcnt, &ca, &cha);
	pcnt_channel_set_edge_action(cha, PCNT_CHANNEL_EDGE_ACTION_DECREASE, PCNT_CHANNEL_EDGE_ACTION_INCREASE);
	pcnt_channel_set_level_action(cha, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
	pcnt_chan_config_t cb = {.edge_gpio_num = BOARD_ENC_B, .level_gpio_num = BOARD_ENC_A};
	pcnt_channel_handle_t chb;
	pcnt_new_channel(s_pcnt, &cb, &chb);
	pcnt_channel_set_edge_action(chb, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_DECREASE);
	pcnt_channel_set_level_action(chb, PCNT_CHANNEL_LEVEL_ACTION_KEEP, PCNT_CHANNEL_LEVEL_ACTION_INVERSE);
	pcnt_unit_enable(s_pcnt);
	pcnt_unit_clear_count(s_pcnt);
	pcnt_unit_start(s_pcnt);
}

static void i2c_init(void)
{
	i2c_master_bus_config_t b = {
		.i2c_port = -1,
		.sda_io_num = BOARD_I2C_SDA,
		.scl_io_num = BOARD_I2C_SCL,
		.clk_source = I2C_CLK_SRC_DEFAULT,
		.glitch_ignore_cnt = 7,
		.flags.enable_internal_pullup = true,
	};
	if (i2c_new_master_bus(&b, &s_i2c) != ESP_OK) return;
	i2c_device_config_t g = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = BOARD_BQ27220_ADDR,
				 .scl_speed_hz = 100000};
	i2c_master_bus_add_device(s_i2c, &g, &s_gauge);
	i2c_device_config_t c = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = BOARD_BQ25896_ADDR,
				 .scl_speed_hz = 100000};
	i2c_master_bus_add_device(s_i2c, &c, &s_charger);
}

static void led_init(void)
{
	rmt_tx_channel_config_t ch = {
		.gpio_num = BOARD_PIN_LED,
		.clk_src = RMT_CLK_SRC_DEFAULT,
		.resolution_hz = 10000000, /* 0.1 us ticks */
		.mem_block_symbols = 64,
		.trans_queue_depth = 2,
	};
	if (rmt_new_tx_channel(&ch, &s_led_ch) != ESP_OK) return;
	rmt_bytes_encoder_config_t e = {
		.bit0 = {.level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9},
		.bit1 = {.level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3},
		.flags.msb_first = 1,
	};
	if (rmt_new_bytes_encoder(&e, &s_led_enc) != ESP_OK) return;
	rmt_enable(s_led_ch);
	board_led(0, 0, 0);
}

void board_init(void)
{
	key_init(BOARD_ENC_KEY);
	key_init(BOARD_USER_KEY);
	encoder_init();
	i2c_init();
	led_init();
}

int board_encoder_delta(void)
{
	static int last;
	if (!s_pcnt) return 0;
	int c = 0;
	pcnt_unit_get_count(s_pcnt, &c);
	const int d = c - last;
	const int detents = d / 4; /* four counts per detent */
	if (detents) last += detents * 4;
	return detents;
}

bool board_btn_select(void) { return gpio_get_level(BOARD_ENC_KEY) == 0; }
bool board_btn_key(void) { return gpio_get_level(BOARD_USER_KEY) == 0; }

/* --- fuel gauge / charger over I2C --- */
static int gauge_word(uint8_t cmd)
{
	if (!s_gauge) return -1;
	uint8_t w = cmd, r[2];
	if (i2c_master_transmit_receive(s_gauge, &w, 1, r, 2, 100) != ESP_OK) return -1;
	return r[0] | (r[1] << 8); /* little-endian */
}

int board_battery_mv(int *raw)
{
	const int mv = gauge_word(0x08); /* BQ27220 Voltage() */
	if (raw) *raw = mv;
	return mv;
}

int board_battery_soc(void)
{
	const int soc = gauge_word(0x2c); /* BQ27220 StateOfCharge(), % */
	if (soc < 0) return -1;
	return soc > 100 ? 100 : soc;
}

bool board_charging(void)
{
	if (!s_charger) return false;
	uint8_t reg = 0x0b, v; /* BQ25896 REG0B: bits [4:3] CHRG_STAT (01 pre, 10 fast, 11 done, 00 none) */
	if (i2c_master_transmit_receive(s_charger, &reg, 1, &v, 1, 100) != ESP_OK) return false;
	const int stat = (v >> 3) & 0x3;
	return stat == 1 || stat == 2;
}

void board_batt_debug(int *chg_stat, int *soc, int *mv)
{
	if (mv) *mv = board_battery_mv(NULL);
	if (soc) *soc = board_battery_soc();
	if (chg_stat) {
		*chg_stat = -1;
		if (s_charger) {
			uint8_t reg = 0x0b, v;
			if (i2c_master_transmit_receive(s_charger, &reg, 1, &v, 1, 100) == ESP_OK)
				*chg_stat = (v >> 3) & 0x3;
		}
	}
}

void board_led(uint8_t r, uint8_t g, uint8_t b)
{
	if (!s_led_ch) return;
	static uint8_t grb[BOARD_LED_N * 3];
	for (int i = 0; i < BOARD_LED_N; i++) grb[i * 3] = g, grb[i * 3 + 1] = r, grb[i * 3 + 2] = b;
	rmt_transmit_config_t t = {.loop_count = 0};
	rmt_transmit(s_led_ch, s_led_enc, grb, sizeof(grb), &t);
	rmt_tx_wait_all_done(s_led_ch, 20);
}

void board_power_off(void)
{
	board_led(0, 0, 0);
	while (board_btn_select() || board_btn_key()) vTaskDelay(pdMS_TO_TICKS(20));
	vTaskDelay(pdMS_TO_TICKS(100));
	gpio_set_level(BOARD_PIN_PWR_EN, 0); /* on battery: power is cut here */
	vTaskDelay(pdMS_TO_TICKS(300));
	/* Still running: USB powers it. Deep sleep; the encoder key or the user key wakes it (a reset into the menu). */
	esp_sleep_enable_ext1_wakeup_io((1ULL << BOARD_ENC_KEY) | (1ULL << BOARD_USER_KEY), ESP_EXT1_WAKEUP_ANY_LOW);
	esp_deep_sleep_start();
}
