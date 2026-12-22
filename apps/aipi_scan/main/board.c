/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "board.h"

#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "driver/rtc_io.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static rmt_channel_handle_t s_led_ch;
static rmt_encoder_handle_t s_led_enc;

void board_power_hold(void)
{
	/* As XiaoZhi's board file: through the RTC IO mux, so the level survives into deep sleep set-up. */
	rtc_gpio_init(BOARD_PIN_POWER_HOLD);
	rtc_gpio_set_direction(BOARD_PIN_POWER_HOLD, RTC_GPIO_MODE_OUTPUT_ONLY);
	rtc_gpio_set_level(BOARD_PIN_POWER_HOLD, 1);
}

static void button_init(int pin)
{
	gpio_reset_pin(pin); /* the stock firmware's pad set-up can leave the button looking dead */
	gpio_config_t c = {.pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
	gpio_config(&c);
}

static void led_init(void)
{
	rmt_tx_channel_config_t ch = {
		.gpio_num = BOARD_PIN_LED,
		.clk_src = RMT_CLK_SRC_DEFAULT,
		.resolution_hz = 10000000, /* 0.1 us ticks */
		.mem_block_symbols = 48,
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
	button_init(BOARD_PIN_BTN_LEFT);
	button_init(BOARD_PIN_BTN_RIGHT);

	gpio_reset_pin(BOARD_PIN_CHARGE);
	gpio_set_direction(BOARD_PIN_CHARGE, GPIO_MODE_INPUT);
	gpio_set_pull_mode(BOARD_PIN_CHARGE, GPIO_FLOATING);

	adc_oneshot_unit_init_cfg_t u = {.unit_id = ADC_UNIT_1};
	if (adc_oneshot_new_unit(&u, &s_adc) == ESP_OK) {
		adc_oneshot_chan_cfg_t c = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
		adc_oneshot_config_channel(s_adc, ADC_CHANNEL_1, &c);
		adc_cali_curve_fitting_config_t k = {.unit_id = ADC_UNIT_1, .chan = ADC_CHANNEL_1,
						     .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
		if (adc_cali_create_scheme_curve_fitting(&k, &s_cali) != ESP_OK) s_cali = NULL;
	}
	led_init();
}

bool board_btn_left(void) { return gpio_get_level(BOARD_PIN_BTN_LEFT) == 0; }
bool board_btn_right(void) { return gpio_get_level(BOARD_PIN_BTN_RIGHT) == 0; }

int board_battery_raw(void)
{
	if (!s_adc) return -1;
	int v[16], n = 0;
	for (int i = 0; i < 16; i++)
		if (adc_oneshot_read(s_adc, ADC_CHANNEL_1, &v[n]) == ESP_OK) n++;
	if (n < 4) return n ? v[0] : -1;
	for (int i = 1; i < n; i++) /* sort, then average the middle (drop the extremes: ADC noise) */
		for (int j = i; j > 0 && v[j] < v[j - 1]; j--) {
			const int s = v[j];
			v[j] = v[j - 1], v[j - 1] = s;
		}
	const int drop = n / 4;
	int sum = 0;
	for (int i = drop; i < n - drop; i++) sum += v[i];
	return sum / (n - 2 * drop);
}

/* Battery at the cell in mV: for display only (divider ~2.5, so the calibrated pin voltage lands near 4.2 V at the
 * top of the raw table). board_battery_pct_raw uses the raw table directly, which is far more reliable than this. */
int board_battery_mv(int *raw)
{
	const int r = board_battery_raw();
	if (raw) *raw = r;
	if (r < 0) return -1;
	int mv = r * 3100 / 4095; /* uncalibrated fallback */
	if (s_cali) adc_cali_raw_to_voltage(s_cali, r, &mv);
	return mv * 25 / 10;
}

/* 0..100 from the raw ADC count, using XiaoZhi's board-specific table (12-bit, 12 dB) for the AIPI Lite.
 * This avoids the unknown divider entirely. While on the charger the pack voltage is raised, so this reads
 * high: the UI shows a charging icon then. */
int board_battery_pct_raw(int raw)
{
	static const int16_t t[][2] = {{1980, 100}, {1840, 80}, {1750, 60}, {1663, 40}, {1581, 20}, {1480, 0}};
	if (raw >= t[0][0]) return 100;
	for (int i = 1; i < (int)(sizeof(t) / sizeof(t[0])); i++)
		if (raw >= t[i][0])
			return t[i][1] + (raw - t[i][0]) * (t[i - 1][1] - t[i][1]) / (t[i - 1][0] - t[i][0]);
	return 0;
}

void board_charge_levels(int *none, int *up, int *down)
{
	gpio_set_pull_mode(BOARD_PIN_CHARGE, GPIO_PULLUP_ONLY);
	esp_rom_delay_us(200);
	*up = gpio_get_level(BOARD_PIN_CHARGE);
	gpio_set_pull_mode(BOARD_PIN_CHARGE, GPIO_PULLDOWN_ONLY);
	esp_rom_delay_us(200);
	*down = gpio_get_level(BOARD_PIN_CHARGE);
	gpio_set_pull_mode(BOARD_PIN_CHARGE, GPIO_FLOATING);
	esp_rom_delay_us(200);
	*none = gpio_get_level(BOARD_PIN_CHARGE);
}

bool board_charging(void) { return gpio_get_level(BOARD_PIN_CHARGE) == 1; }

void board_led(uint8_t r, uint8_t g, uint8_t b)
{
	if (!s_led_ch) return;
	static uint8_t grb[3];
	grb[0] = g, grb[1] = r, grb[2] = b;
	rmt_transmit_config_t t = {.loop_count = 0};
	rmt_transmit(s_led_ch, s_led_enc, grb, sizeof(grb), &t);
	rmt_tx_wait_all_done(s_led_ch, 10);
}

void board_power_off(void)
{
	board_led(0, 0, 0);
	while (board_btn_left() || board_btn_right()) vTaskDelay(pdMS_TO_TICKS(20)); /* else USB wakes at once */
	vTaskDelay(pdMS_TO_TICKS(100));
	rtc_gpio_set_level(BOARD_PIN_POWER_HOLD, 0); /* on battery: the power goes here */
	vTaskDelay(pdMS_TO_TICKS(300));
	/* Still here: USB powers the board. Deep sleep, the left button wakes it (a reset into the menu). */
	rtc_gpio_hold_dis(BOARD_PIN_POWER_HOLD);
	rtc_gpio_pullup_en(BOARD_PIN_BTN_LEFT);
	rtc_gpio_pulldown_dis(BOARD_PIN_BTN_LEFT);
	esp_sleep_enable_ext1_wakeup_io(1ULL << BOARD_PIN_BTN_LEFT, ESP_EXT1_WAKEUP_ANY_LOW);
	esp_deep_sleep_start();
}
