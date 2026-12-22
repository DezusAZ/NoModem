# AIPI Lite (Xorigin) hardware map

Researched 2026-12-21. Primary source: XiaoZhi's official board definition
https://github.com/78/xiaozhi-esp32/tree/main/main/boards/xorigin/aipi-lite (config.h, aipi-lite.cc, power_manager.h),
cross-checked with sticks918/AIPI-Lite-ESPHome, DaveMath/AIPI-Screen (native ESP-IDF), slsah30/WalkieClaw,
noise754/AIPI-Lite-Voice-Bridge. "?" = sources disagree / verify on our unit.

Module: ESP32-S3-WROOM-1 N16R8 (16MB quad flash, 8MB octal PSRAM). PCB trace antenna, no u.FL.

| Function | GPIO | Notes |
|---|---|---|
| **Power hold latch** | **10** | Drive HIGH first thing in app_main (XiaoZhi uses rtc_gpio). LOW = power off on battery. |
| Battery ADC | 2 (ADC1_CH1) | 12 dB atten; divider ~x2.5 (unmeasured). XiaoZhi raw thresholds 1480=0% .. 1980=100% |
| Charge status | 8 | ? polarity: XiaoZhi active-HIGH no pull; others active-LOW w/ pull-up. Measure. |
| LCD SCLK / MOSI | 16 / 17 | SPI mode 0, write-only, 20 MHz validated (XiaoZhi 40 MHz) |
| LCD CS / DC / RST | 15 / 7 / 18 | RST active-low |
| LCD backlight | 3 | active-high, LEDC PWM OK |
| LCD panel | — | 128x128 ST7735-class (XiaoZhi drives with esp_lcd st7789). BGR, invert OFF, swap_xy + mirror_x, offsets 0/0, RGB565 byte-swapped |
| Button right ("talk") | 42 | active-low, internal pull-up |
| Button left ("power") | 1 | active-low, pull-up; long press = power off (convention); EXT1 wake source. ? one source says unreliable |
| BOOT strap | 0 | tactile switch inside case (4 screws) |
| WS2812 LED | 46 | GRB, RMT. Strapping pin. |
| ES8311 I2C SDA/SCL | 5 / 4 | addr 0x18 |
| I2S MCLK/BCLK/WS/DOUT/DIN | 6 / 14 / 12 / 11 / 13 | |
| Speaker amp enable | 9 | active-high |
| Possibly free | 21, 38-41, 47, 48 | unverified |

Power-off (XiaoZhi): panel off -> GPIO10 low -> rtc_gpio_hold_dis(10) -> esp_deep_sleep_start()
(on USB the chip just deep-sleeps; arm EXT1 wake on GPIO1).

Battery: separate magnetic snap-on pack, single-cell Li-ion, reseller-listed 600 mAh (unofficial).
Calls `gpio_reset_pin()` on GPIO1/42 before configuring (leftover pad config can make buttons look dead).

## Measured on our unit (2026-12-21)
- On USB, battery ~4.17 V (ADC raw ~1958, x2.5 divider): matches XiaoZhi's raw 1980 = 100%.
- Charge pin GPIO8 reads 1 with no pull, pull-up and pull-down: actively driven high on USB. Still to check on
  battery alone (is it 0 then, i.e. XiaoZhi's active-high?) -> `hw` on the console or Settings > Device info.
