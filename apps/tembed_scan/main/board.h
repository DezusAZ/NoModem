/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* LilyGo T-Embed CC1101 board (ESP32-S3-WROOM-1U-N16R8). Pins from the board schematic and the repo's
 * examples/utilities.h (github.com/Xinyuan-LilyGO/T-Embed-CC1101). The ESP32-S3 radio is on the WROOM-1U's
 * external (U.FL) antenna connector -- the one NoModem uses.
 *
 * Controls: a rotary encoder (A=4, B=5) with a push switch (=0, the BOOT pin), plus a side "user" key (=6).
 * Battery: an I2C fuel gauge (BQ27220 @0x55) and charger (BQ25896 @0x6B) on SDA=8 / SCL=18 -- a real
 * state-of-charge, not an ADC guess. Power latch PWR_EN=15. WS2812 x8 on GPIO14. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define BOARD_PIN_PWR_EN 15	/* drive HIGH to keep the LDOs (and the board) powered */
#define BOARD_ENC_A 4
#define BOARD_ENC_B 5
#define BOARD_ENC_KEY 0		/* encoder push switch (BOOT), active low */
#define BOARD_USER_KEY 6	/* side button, active low */
#define BOARD_I2C_SDA 8
#define BOARD_I2C_SCL 18
#define BOARD_PIN_LED 14	/* WS2812 chain */
#define BOARD_LED_N 8
#define BOARD_BQ27220_ADDR 0x55	/* fuel gauge */
#define BOARD_BQ25896_ADDR 0x6b	/* charger */

/* Latch the power on (PWR_EN high). First thing in app_main. */
void board_power_hold(void);
/* Encoder (PCNT), buttons, I2C battery, LED. */
void board_init(void);

/* Rotary encoder: signed detents since the last call (cleared each call). + = clockwise. */
int board_encoder_delta(void);
bool board_btn_select(void);	/* encoder push, true = pressed */
bool board_btn_key(void);	/* side user key, true = pressed */

/* Battery state of charge, 0..100 from the fuel gauge, or -1 if it is not answering. */
int board_battery_soc(void);
/* Battery voltage in mV from the fuel gauge; -1 on error. raw (or NULL) gets the same mV (kept for the UI's API). */
int board_battery_mv(int *raw);
/* True while the charger reports charging (BQ25896 status). */
bool board_charging(void);
/* Raw charger (0x0B) and gauge flags for the `hw` console line; any may be NULL. */
void board_batt_debug(int *chg_stat, int *soc, int *mv);

/* The whole LED chain, 0..255 per colour (0,0,0 = off). */
void board_led(uint8_t r, uint8_t g, uint8_t b);

/* Off: drop PWR_EN (cuts power on battery); on USB, deep-sleep with wake on the encoder key or user key. */
void board_power_off(void) __attribute__((noreturn));
