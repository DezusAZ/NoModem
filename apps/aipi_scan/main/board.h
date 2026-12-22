/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* AIPI Lite board (docs/aipi-lite-hardware.md): power latch, buttons, battery, charge pin, WS2812 LED. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define BOARD_PIN_POWER_HOLD 10
#define BOARD_PIN_BTN_LEFT 1	/* "power" button, active low */
#define BOARD_PIN_BTN_RIGHT 42	/* "talk" button, active low */
#define BOARD_PIN_BAT_ADC 2	/* ADC1 channel 1, divider ~x2.5 */
#define BOARD_PIN_CHARGE 8
#define BOARD_PIN_LED 46	/* one WS2812, GRB */

/* Latch the power on (GPIO10 high). First thing in app_main: on battery the board turns off without it. */
void board_power_hold(void);
/* Buttons, battery ADC, charge pin, LED. */
void board_init(void);

bool board_btn_left(void);	/* true = pressed */
bool board_btn_right(void);

/* Battery ADC: averaged raw count 0..4095 (extremes dropped), -1 on error. The gauge should use this. */
int board_battery_raw(void);
/* Battery at the cell in mV (pin x divider), averaged; -1 on error. raw: the pin's raw count (or NULL). Display only. */
int board_battery_mv(int *raw);
/* 0..100 from the raw ADC count (board-specific table). Pass board_battery_raw(). */
int board_battery_pct_raw(int raw);
/* The charge pin's level with no pull, pull-up and pull-down (for checking its polarity: `hw` on the console). */
void board_charge_levels(int *none, int *up, int *down);
/* Charging, by the polarity XiaoZhi's board file uses (GPIO8 high = charging, no pull). */
bool board_charging(void);

/* The LED, 0..255 per colour (0,0,0 = off). */
void board_led(uint8_t r, uint8_t g, uint8_t b);

/* Off: on battery the latch drops and the power is cut; on USB the chip deep-sleeps until the left button. */
void board_power_off(void) __attribute__((noreturn));
