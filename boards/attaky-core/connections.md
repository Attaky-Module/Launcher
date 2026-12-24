# Attaky Core_ESP32_1.0

ESP32-S3-WROOM-1U-N16R8 (16 MB flash, 8 MB OPI PSRAM). Every pin below is
taken from the Attaky Core_ESP32_1.0 and Expand module hardware documentation; a mismatch here is a hardware question, not a code question.

## Modules sharing SPI bus 0 (display)

| Device | SCLK | MISO | MOSI | CS  | DC  | RST | BL  |
| ---    | :--: | :--: | :--: | :-: | :-: | :-: | :-: |
| ST7789 240x320 IPS (write-only) | 11 | -  | 13 | 45 | 12 | 10 | 14 (LEDC PWM) |

## Modules sharing SPI bus 2 (SD, on the Expand module)

| Device | SCK | MISO | MOSI | CS |
| ---    | :-: | :--: | :--: | :-: |
| SD card, Expand_Media-IO_1.0 | 5 | 7 | 6 | 8 |
| SD card, Expand_LoRa-Pager_1.0 / LoRa-Pager-1W_1.0 | 5 | 7 | 6 | 39 |
| LoRa radio on the Pagers (never selected here) | 5 | 7 | 6 | 8 |

The Expand module is identified once at boot by the pull-up the Pagers have on
IO39. The two Pagers are pin-identical and are not told apart.

## Modules sharing I2C bus (SDA=2, SCL=1, 400 kHz)

- AW9523 @ 0x59 -- 7 navigation keys (P00..P06: DOWN/LEFT/SELECT/RIGHT/UP/L1/R1,
  externally pulled up, LOW=pressed), RGB LED cathodes (P10..P12), CTP_RESET
  (P13) and the LoRa Pager vibration motor (P14, held low)
- AW9523 @ 0x58 -- interrupt aggregator only (0x59 INTN chains into its P17,
  whose INTN sums onto IO4, the only RTC-capable wake path)
- FT6636 @ 0x38 -- capacitive touch controller (reset via 0x59 P13)
- One battery gauge from the Power-module family (optional, first winner of a
  MAX17048 -> INA226 -> INA219 probe chain):
  - MAX17048 @ 0x36 (Standard Cell 1.0)
  - INA226 @ 0x40 (18650 Cell 1.0, 10 mOhm shunt, Die ID 0x2260)
  - INA219 @ 0x44 (Standard Cell 1.1, 100 mOhm shunt)

## Optional Control modules (Control_Keyboard / Control_Gamepad 1.0)

- AW9523 @ 0x5A / 0x5B -- 48-key QWERTY matrix halves (Bottom keyboard)
- AW9523 @ 0x5B alone -- 25-key T9 keyboard. Digits and punctuation type,
  Back / Confirm / Delete / Enter navigate; letters use the touch keyboard
- TCA9555 @ 0x22 / 0x26 -- 20-key direct-read gamepad halves

## Other pins

- BOOT button: IO38 (direct GPIO)
- Media-IO: NS4168 amp I2S pins parked low at boot (amp has no EN pin):
  BCLK=17, SDATA=18, LRCK=21. Not on a Pager, where IO17 is the GPS output.
- LoRa Pagers: buzzer on IO40, held low
- USB-C is a CH340X UART bridge on UART0 (TX=43, RX=44); native USB (IO19/20)
  leaves through the BTB connector only -- no USB device classes on the port.
- POWER key (expander P07) is owned by the PMIC; firmware never polls it.
