// Attaky Core_ESP32_1.0 board interface (upstream 3.0.0 re-port).
//
// The board-specific code lives in this file plus
// boards/attaky-core/platformio.ini (pins) and connections.md.
//
// What lives behind the shared I2C bus (SCL=IO1, SDA=IO2):
//   AW9523 @ 0x59 -- the 7 navigation keys (P00..P06), the RGB LED
//                    (P10..P12, unused here) and CTP_RESET (P13)
//   AW9523 @ 0x58 -- interrupt aggregator only
//   FT6636  @ 0x38 -- capacitive touch
//   One battery gauge from the Power-module family (optional, first
//                    winner of a MAX17048 -> INA226 -> INA219 probe
//                    chain): MAX17048 @ 0x36 (Standard Cell 1.0),
//                    INA226 @ 0x40 (18650 Cell 1.0), INA219 @ 0x44
//                    (Standard Cell 1.1)
//
// The display (SPI) needs no code here; the pin macros describe it. The SD
// card shares its bus pins across the Expand modules, but the chip select
// depends on the fitted module and is picked at boot (setupExpandModule).

#include "idf/launcher_platform.h"
#include "powerSave.h"
#include <Wire.h>
#include <esp_sleep.h>
#include <interface.h>

// ---- I2C bus and addresses -----------------------------------------
// The shared bus pins are hardware ground truth (Core module facts); they
// are defined here because this port rides the generic esp32s3 board JSON,
// whose variant header carries no Attaky pinout.
#define ATTAKY_SDA 2
#define ATTAKY_SCL 1
#define AW9523_KEYS_ADDR 0x59   // keys + RGB LED + CTP_RESET
#define AW9523_INTAGG_ADDR 0x58 // interrupt aggregator
#define FT6636_ADDR 0x38

// ---- AW9523 register map (subset) ----------------------------------
#define AW9523_REG_INPUT_P0 0x00
#define AW9523_REG_INPUT_P1 0x01
#define AW9523_REG_OUTPUT_P0 0x02
#define AW9523_REG_OUTPUT_P1 0x03
#define AW9523_REG_DIRECTION_P0 0x04
#define AW9523_REG_DIRECTION_P1 0x05
#define AW9523_REG_INT_P0 0x06
#define AW9523_REG_INT_P1 0x07
#define AW9523_REG_LEDMODE_P0 0x12
#define AW9523_REG_LEDMODE_P1 0x13
#define AW9523_REG_SOFT_RESET 0x7F

// Port 0 of the 0x59 expander: all eight bits are keys, externally pulled
// up, LOW = pressed. Bit order is hardware ground truth.
#define KEY_BIT_DOWN 0
#define KEY_BIT_LEFT 1
#define KEY_BIT_SELECT 2
#define KEY_BIT_RIGHT 3
#define KEY_BIT_UP 4
#define KEY_BIT_L1 5
#define KEY_BIT_R1 6
// Bit 7 is POWER. It is owned by the PMIC (a long press cuts power and
// firmware never sees the release), so it is deliberately not polled.
#define KEY_MASK 0x7F

// Port 1 of the 0x59 expander.
//   P10/P11/P12 = RGB LED cathodes (active low) -- outputs, kept off
//   P13         = CTP_RESET (active low)        -- output
//   P14         = LoRa Pager vibration motor    -- output, kept off (an input
//                 leaves the motor driver floating; no other module uses it)
//   P15..P17    = routed off-module             -- left as inputs
#define AW9523_KEYS_DIR_P0 0xFF           // all keys are inputs
#define AW9523_KEYS_DIR_P1 0xE0           // P10..P14 outputs, P15..P17 inputs
#define AW9523_KEYS_OUT_P1_RUN 0x0F       // LEDs off, CTP out of reset, motor off
#define AW9523_KEYS_OUT_P1_CTP_RESET 0x07 // same, but CTP_RESET asserted low
#define AW9523_P1_BIT_CTP_RESET (1u << 3)

// RGB LED key-press feedback. The three cathodes on P10/P11/P12 are
//   P10 = R, P11 = G, P12 = B
// and are driven in the AW9523 LED constant-current dimming mode: clearing
// the LEDMODE_P1 bit puts a pin in LED
// mode; the DIM registers 0x20/0x21/0x22 then set the P10/P11/P12 current
// (0x00 = off .. 0xFF = max); GCR (0x11) stays at the reset default 0x00 =
// full range (a reduced ISEL range did not work on this hardware, so it is
// never touched here).
#define AW9523_REG_DIM_BASE 0x20 // DIM0=P10(R) DIM1=P11(G) DIM2=P12(B)
#define AW9523_REG_DIM_GREEN (AW9523_REG_DIM_BASE + 1)
#define AW9523_P1_RGB_MASK 0x07       // P1_0/1/2 = the RGB cathodes
#define AW9523_P1_BIT_GREEN (1u << 1) // P11, used by the GPIO fallback
#define ATTAKY_RGB_BRIGHT 0x50        // proven "visible, not blinding" level

// ---- FT6636 --------------------------------------------------------
#define FT6636_REG_DEVICE_MODE 0x00
#define FT6636_REG_TOUCH_COUNT 0x02
#define FT6636_REG_CTRL 0x86
#define FT6636_REG_PERIODACTIVE 0x88
#define FT6636_EVENT_LIFT_UP 0x01

// ---- Battery gauge (three optional Power-family modules) ----------
//
// The Power module family ships three different monitor chips. Probe in
// the fleet-standard order MAX17048 -> INA226 -> INA219 and use the
// first one that identifies itself (register maths per the FactoryTest
// battery drivers).
#define MAX17048_ADDR 0x36
#define MAX17048_REG_SOC 0x04
#define MAX17048_REG_VERSION 0x08
#define MAX17048_REG_CRATE 0x16 // signed, 0.208 %/hr per LSB, + = charging

// INA226 (18650 Cell 1.0, 10 mOhm shunt): identified via its Die ID
// register, which must read 0x2260 (TI). A0/A1 strap to GND = 0x40
// first; the fallbacks cover other strappings seen on sibling modules.
#define INA226_ADDRS {0x40, 0x44, 0x45}
#define INA226_REG_DIE_ID 0xFF
#define INA226_DIE_ID 0x2260
#define INA226_REG_BUS_VOLTAGE 0x02

// INA219 (Standard Cell 1.1, 100 mOhm shunt): no Die ID register.
// Identity = write CONFIG 0x019F and read it back: bit 14 always reads
// 0 on an INA219, so the compare must use 0x019F (not Adafruit's 0x419F
// default) -- a different device sharing the address fails the
// readback. The value also leaves the chip in continuous shunt+bus
// mode, so the bus-voltage register keeps converting with no further
// setup. Only reached when the chain found no MAX17048 and no INA226,
// so an INA219 is what acks here.
#define INA219_ADDRS {0x44, 0x40, 0x45}
#define INA219_REG_CONFIG 0x00
#define INA219_REG_BUS_VOLTAGE 0x02
#define INA219_IDENTITY_CONFIG 0x019F

// ---- NS4168 amplifier idle park ------------------------------------
//
// The Media-IO NS4168 speaker amp has no host-side shutdown/EN pin (only
// BCLK/SDATA/LRCK are broken out and the on-chip /SD is tied active), so it
// is always powered. Launcher never touches I2S, so these three pins float
// at boot and the amp amplifies the picked-up noise -> an audible hiss as
// long as the Launcher is running. Driving them to a defined LOW holds BCLK
// static (no clock), which puts the amp into its quiet idle state.
//
// Pin numbers cross-checked against the Core + Media-IO module hardware notes:
//   NS4168 BCLK  -> M-BTB31 -> F-BTB45 -> IO17
//   NS4168 SDATA -> M-BTB32 -> F-BTB44 -> IO18
//   NS4168 LRCLK -> M-BTB39 -> F-BTB37 -> IO21
#define NS4168_PIN_BCLK GPIO_NUM_17
#define NS4168_PIN_LRCK GPIO_NUM_18
#define NS4168_PIN_DOUT GPIO_NUM_21

static void ns4168ParkIdleLow() {
    uint64_t mask = (1ULL << NS4168_PIN_BCLK) | (1ULL << NS4168_PIN_LRCK) | (1ULL << NS4168_PIN_DOUT);
    gpio_config_t io = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t r = gpio_config(&io);
    gpio_set_level(NS4168_PIN_BCLK, 0);
    gpio_set_level(NS4168_PIN_LRCK, 0);
    gpio_set_level(NS4168_PIN_DOUT, 0);
    (void)r;
}

// ---- Expand module: LoRa Pager family or Media-IO ------------------
//
// Expand_LoRa-Pager_1.0 and Expand_LoRa-Pager-1W_1.0 carry a microSD slot on
// the same SCK/MOSI/MISO as Media-IO, but IO8 is the LoRa chip select there
// and the card sits on IO39. The two Pagers are pin-identical.
#define PAGER_SD_CS GPIO_NUM_39
#define PAGER_LORA_NSS GPIO_NUM_8
#define PAGER_BUZZER GPIO_NUM_40

// Level first, direction second, so the pin never glitches to the other level.
static void driveGpio(gpio_num_t pin, uint32_t level) {
    gpio_set_level(pin, level);
    pinMode(pin, OUTPUT);
}

// The Pagers pull the SD chip select up with 10k; on Media-IO the same pin is
// the microphone clock input with no pull-up. Discharge the pin, release it
// and look again: only a pull-up brings it back within microseconds. All
// three samples must agree.
static bool pagerModuleFitted() {
    for (uint8_t i = 0; i < 3; i++) {
        driveGpio(PAGER_SD_CS, 0);
        delayMicroseconds(200);
        pinMode(PAGER_SD_CS, INPUT);
        delayMicroseconds(20);
        if (gpio_get_level(PAGER_SD_CS) == 0) return false;
    }
    return true;
}

// Runs before anything drives an Expand module pin: the amp park below would
// fight the GPS output on IO17 of a Pager.
static void setupExpandModule() {
    if (!pagerModuleFitted()) {
        ns4168ParkIdleLow();
        return;
    }
    launcherConsolePrintf("attaky-core: LoRa Pager module, SD on IO39\n");
    _cs = PAGER_SD_CS;
    driveGpio(PAGER_SD_CS, 1);
    driveGpio(PAGER_LORA_NSS, 1); // keeps the radio off the shared bus
    driveGpio(PAGER_BUZZER, 0);
}

// ---- Control_Keyboard_(Bottom)_1.0 module -------------------------
//
// The optional QWERTY keyboard module stacks under the Core on the same
// I2C bus. Two AW9523BTQR expanders scan the 48-key matrix (5x5 left @ 0x5A,
// 5x5 right @ 0x5B, two positions unpopulated on the right half). Each chip
// drives 5 row outputs on P1[0..4] and reads 5 column inputs on P0[0..4];
// P1[5..7] are the RGB status LEDs (kept HIGH = off during scans so the
// raster does not flicker them). Cross-checked against the Control_Keyboard
// (Bottom) 1.0 module hardware notes.

// Forward declarations for the I2C helpers defined further down -- the
// keyboard/gamepad init+scan routines below are grouped with their own
// constants but call the shared bus helpers.
static bool i2cWriteReg(uint8_t addr, uint8_t reg, uint8_t value);
static bool i2cReadReg(uint8_t addr, uint8_t reg, uint8_t *value);
static bool i2cReadRegs(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len);
static bool i2cProbe(uint8_t addr);

// Timing constants used by the keyboard/gamepad polls below (the host
// 7-key cluster reuses KEY_REPEAT_MS too -- defined once here).
#define KEY_REPEAT_MS 180   // auto-repeat interval while a key is held
#define KB_DEBOUNCE_US 3000 // mechanical-bounce re-sample wait

#define KB_LEFT_ADDR 0x5A
#define KB_RIGHT_ADDR 0x5B
#define KB_ROWS 5
#define KB_COLS 5
#define KB_LED_OFF_MASK 0xE0 // P1[7:5] = 1 keeps the RGB LEDs off; P1[4:0] = rows
static const uint8_t kb_row_drive[KB_ROWS] = {0xFE, 0xFD, 0xFB, 0xF7, 0xEF};

// AW9523 register names already defined above for the 0x58/0x59 expanders;
// the keyboard chips use the same protocol. AW9523_REG_INPUT_P0 (0x00),
// AW9523_REG_OUTPUT_P1 (0x03), AW9523_REG_DIRECTION_P0/P1 (0x04/0x05),
// AW9523_REG_LEDMODE_P0/P1 (0x12/0x13), AW9523_REG_SOFT_RESET (0x7F).

// Keymap sentinel values. Printable ASCII (0x20..0x7E) is emitted directly.
// 0x00 = unpopulated position. Values >= 0xF0 are control / modifier keys
// handled by kbTranslateChar() rather than emitted as a character.
#define KB_NONE 0x00
#define KB_SHIFT 0xF1
#define KB_FN 0xF2
#define KB_ALT 0xF3     // recognised but currently has no layer
#define KB_TAB 0xF4     // recognised but currently has no layer
#define KB_LANG 0xF5    // recognised but currently has no layer
#define KB_MIC 0xF6     // recognised but currently has no layer
#define KB_SYM 0xF7     // '#' physical key, treated as Fn alias
#define KB_DEL 0xF8     // maps to KeyStroke.del
#define KB_ENTER 0xF9   // maps to KeyStroke.enter (+ SelPress for menus)
#define KB_BACK 0xFA    // T9: menu BACK, cancels text entry
#define KB_CONFIRM 0xFB // T9: same as the host SELECT key

// Left half (0x5A) base layer (no modifier).
static const uint8_t kb_map_left[KB_ROWS][KB_COLS] = {
    // COL0      COL1   COL2         COL3   COL4
    {'1',      '2',    '3',    '4', '5'}, // ROW0
    {'q',      'w',    'e',    'r', 't'}, // ROW1
    {'a',      's',    'd',    'f', 'g'}, // ROW2
    {KB_SHIFT, 'z',    'x',    'c', 'v'}, // ROW3
    {KB_LANG,  KB_TAB, KB_ALT, ',', ' '}, // ROW4
};

// Right half (0x5B) base layer. ROW3xCOL3 and ROW4xCOL0 are unpopulated on
// the PCB (routed but not fitted), per the module hardware notes.
static const uint8_t kb_map_right[KB_ROWS][KB_COLS] = {
    // COL0     COL1   COL2         COL3          COL4
    {'6',     '7', '8',    '9',     '0'     }, // ROW0
    {'y',     'u', 'i',    'o',     'p'     }, // ROW1
    {'h',     'j', 'k',    'l',     KB_DEL  }, // ROW2
    {'b',     'n', 'm',    KB_NONE, KB_ENTER}, // ROW3
    {KB_NONE, '.', KB_MIC, KB_SYM,  KB_FN   }, // ROW4
};

// Control_Keyboard_(T9)_1.0: a single AW9523 @ 0x5B wired like a Bottom half
// (P1[0..4] driven, P0[0..4] read, LED on P1[5..7]) with its own 25 keys. The
// PCB is mounted turned by 90 degrees, so each ROW here is a physical column,
// read from the bottom key up. Letters still come from the touch keyboard.
static const uint8_t kb_map_t9[KB_ROWS][KB_COLS] = {
    // COL0    COL1     COL2    COL3      COL4
    {' ',      KB_LANG, KB_ALT, KB_SHIFT, KB_TAB    }, // ROW0
    {',',      '7',     '4',    '1',      KB_BACK   }, // ROW1
    {'0',      '8',     '5',    '2',      KB_MIC    }, // ROW2
    {'.',      '9',     '6',    '3',      KB_CONFIRM}, // ROW3
    {KB_ENTER, '?',     '#',    KB_DEL,   KB_FN     }, // ROW4
};

// Translate a base key under the current Shift/Fn state. Returns the
// printable char to emit, or 0 if `base` is a modifier / control / reserved
// key that should not produce a character this scan.
static char kbTranslateChar(uint8_t base, bool shift, bool fn) {
    if (base == KB_NONE) return 0;
    if (base >= 0xF0) return 0; // modifier / control key, no direct emit

    // Fn layer mirrors the Attaky-controller sym_layer.c table so the same
    // physical key produces the same symbol on Launcher and Controller.
    if (fn) {
        switch (base) {
            // digit row
            case '1': return '!';
            case '2': return '@';
            case '3': return '#';
            case '4': return '$';
            case '5': return '%';
            case '6': return '^';
            case '7': return '&';
            case '8': return '*';
            case '9': return '(';
            case '0': return ')';
            // Q-row
            case 'q': return '`';
            case 'w': return '~';
            case 'e': return '_';
            case 'r': return '-';
            case 't': return '=';
            case 'y': return '+';
            case 'u': return '[';
            case 'i': return ']';
            // A-row
            case 'a': return ';';
            case 's': return ':';
            case 'd': return '\'';
            case 'f': return '"';
            case 'g': return '|';
            case 'h': return '{';
            case 'j': return '}';
            // Z-row
            case 'z': return '<';
            case 'x': return '>';
            case 'c': return '?';
            case 'v': return '/';
            case 'b': return '\\';
            // Punctuation
            case ',': return '<';
            case '.': return '>';
            default: break;
        }
    }
    if (shift) {
        if (base >= 'a' && base <= 'z') return (char)(base - 'a' + 'A');
        switch (base) {
            case '1': return '!';
            case '2': return '@';
            case '3': return '#';
            case '4': return '$';
            case '5': return '%';
            case '6': return '^';
            case '7': return '&';
            case '8': return '*';
            case '9': return '(';
            case '0': return ')';
            case ',': return '<';
            case '.': return '>';
            default: break;
        }
    }
    return (char)base;
}

// Per-half state. Stable[] holds the debounced pressed-column bitmaps (bit c
// = COLc pressed) from the last successful scan; the delta against the raw
// reading drives both edge events and the confirm-on-change debounce.
static bool kbLeftReady = false;
static bool kbRightReady = false;
static bool kbIsT9 = false; // the chip @ 0x5B is a T9 keyboard, not a right half
static uint8_t kbLeftStable[KB_ROWS] = {0};
static uint8_t kbRightStable[KB_ROWS] = {0};

static bool kbInitHalf(uint8_t addr) {
    if (!i2cProbe(addr)) return false;
    // Sequence matches the verified Attaky-controller kb_matrix.c init_half:
    // soft reset, force GPIO mode (P1 first, then P0), set directions, then
    // park both output ports. OUT_P0=0x00 matters even though P0 is an input
    // here -- the AW9523 latches the last driven value and a stale 0xFF on
    // a column line that shares LED-mode plumbing can keep the internal
    // input buffer pinned high. Module summary also pins out_p0=0x00.
    if (!i2cWriteReg(addr, AW9523_REG_SOFT_RESET, 0x00)) return false;
    launcherDelayMs(2);
    if (!i2cWriteReg(addr, AW9523_REG_LEDMODE_P1, 0xFF)) return false;
    if (!i2cWriteReg(addr, AW9523_REG_LEDMODE_P0, 0xFF)) return false;
    if (!i2cWriteReg(addr, AW9523_REG_DIRECTION_P0, 0xFF)) return false; // P0 = cols INPUT
    if (!i2cWriteReg(addr, AW9523_REG_DIRECTION_P1, 0x00)) return false; // P1 = rows + LED OUTPUT
    if (!i2cWriteReg(addr, AW9523_REG_OUTPUT_P0, 0x00)) return false;
    if (!i2cWriteReg(addr, AW9523_REG_OUTPUT_P1, KB_LED_OFF_MASK)) return false;
    return true;
}

// One 5-row scan of a half into cols_out[5] (bit c set = COLc pressed).
// Returns true on a clean scan; always restores the idle row state.
static bool kbScanHalf(uint8_t addr, uint8_t cols_out[KB_ROWS]) {
    for (uint8_t row = 0; row < KB_ROWS; row++) {
        if (!i2cWriteReg(addr, AW9523_REG_OUTPUT_P1, (uint8_t)(kb_row_drive[row] | KB_LED_OFF_MASK))) {
            return false;
        }
        // RC settle ~0.25us; 50us is 200x margin (per the module hardware notes).
        // No FreeRTOS yield here -- a task switch mid-scan would let another
        // task touch the I2C bus and corrupt the column read.
        delayMicroseconds(50);
        uint8_t cols = 0xFF;
        if (!i2cReadReg(addr, AW9523_REG_INPUT_P0, &cols)) return false;
        cols_out[row] = (uint8_t)((~cols) & 0x1F);
    }
    i2cWriteReg(addr, AW9523_REG_OUTPUT_P1, KB_LED_OFF_MASK); // restore idle
    return true;
}

// ---- Control_Gamepad_(Bottom)_1.0 module --------------------------
//
// The optional gamepad module stacks under the Core on the same I2C bus.
// Two TCA9555RTWR expanders read 20 keys directly (no matrix -- 8 inputs
// per chip). RGB status LEDs on P1[5..7] are not driven by Launcher.
// Cross-checked against the Control_Gamepad (Bottom) 1.0 module hardware notes.
#define GP_LEFT_ADDR 0x22
#define GP_RIGHT_ADDR 0x26

// TCA9555 registers (PCA9555-compatible; NOT the same layout as AW9523).
#define TCA9555_REG_INPUT_P0 0x00
#define TCA9555_REG_INPUT_P1 0x01
#define TCA9555_REG_CONFIG_P0 0x06 // 1 = input, 0 = output
#define TCA9555_REG_CONFIG_P1 0x07
#define TCA9555_REG_POLARITY_P0 0x04
#define TCA9555_REG_POLARITY_P1 0x05

// Pin-to-action map. 0 = unused (FN_*, X/Y/L2/etc -- minimal mapping per
// the design decision: only D-pad + A + B are routed for now). Sentinel
// values 0xF0..0xF3 = D-pad direction. Anything else would be a button id.
#define GP_HAT_UP 0xF0
#define GP_HAT_DOWN 0xF1
#define GP_HAT_LEFT 0xF2
#define GP_HAT_RIGHT 0xF3
#define GP_ACT_SELECT 0x01 // A button -> SelPress
#define GP_ACT_BACK 0x02   // B button -> EscPress

// 0x22 (left): P00 FN_L1, P01 FN_L2, P02 DOWN, P03 RIGHT, P04 LEFT, P05 UP,
//              P06 L1, P07 L2.
static const uint8_t gp_map_left[8] = {
    0,
    0,
    GP_HAT_DOWN,
    GP_HAT_RIGHT,
    GP_HAT_LEFT,
    GP_HAT_UP,
    0,
    0,
};
// 0x26 (right): P00 R2, P01 R1, P02 X, P03 A, P04 B, P05 Y, P06 FN_R2, P07 FN_R1.
static const uint8_t gp_map_right[8] = {
    0,
    0,
    0,
    GP_ACT_SELECT,
    GP_ACT_BACK,
    0,
    0,
    0,
};

static bool gpLeftReady = false;
static bool gpRightReady = false;
static uint8_t gpLeftStable = 0;
static uint8_t gpRightStable = 0;

// TCA9555 has no soft-reset and a warm restart does not re-assert POR, so
// every relevant register is written rather than trusted to defaults.
static bool gpInitHalf(uint8_t addr) {
    if (!i2cProbe(addr)) return false;
    if (!i2cWriteReg(addr, TCA9555_REG_POLARITY_P0, 0x00)) return false; // no inversion
    if (!i2cWriteReg(addr, TCA9555_REG_POLARITY_P1, 0x00)) return false;
    if (!i2cWriteReg(addr, TCA9555_REG_CONFIG_P0, 0xFF)) return false; // P0 all inputs
    if (!i2cWriteReg(addr, TCA9555_REG_CONFIG_P1, 0xFF)) return false; // P1 all inputs (LEDs undriven)
    return true;
}

static bool gpScanHalf(uint8_t addr, uint8_t *pressed_out) {
    uint8_t p0 = 0xFF;
    if (!i2cReadReg(addr, TCA9555_REG_INPUT_P0, &p0)) return false;
    *pressed_out = (uint8_t)(~p0); // active-low
    return true;
}

// Debounced current state for edge-detect. `Cur` is updated by every
// successful scan; `Prev` lags one scan behind and is what newly-pressed
// is computed against.
static uint8_t kbLeftCur[KB_ROWS] = {0};
static uint8_t kbRightCur[KB_ROWS] = {0};
static uint8_t kbLeftPrev[KB_ROWS] = {0};
static uint8_t kbRightPrev[KB_ROWS] = {0};

// Scan both keyboard halves, debounce, then emit edge-triggered character /
// enter / del events into KeyStroke. Characters are translated through the
// Shift/Fn layers (modifiers are read live from the held-key state, so
// Shift works as a hold modifier even when pressed slightly before the
// character key).
static void keyboardPoll() {
    if (!kbLeftReady && !kbRightReady) return;

    uint8_t left[KB_ROWS] = {0};
    uint8_t right[KB_ROWS] = {0};

    bool lOk = kbLeftReady ? kbScanHalf(KB_LEFT_ADDR, left) : false;
    bool rOk = kbRightReady ? kbScanHalf(KB_RIGHT_ADDR, right) : false;

    // Confirm-on-change debounce: a shifted reading is re-sampled past
    // mechanical bounce (~3 ms) and the second sample is adopted. A tap that
    // only one poll catches still emits; a bounce blip reads back settled.
    if (lOk && memcmp(left, kbLeftCur, sizeof(left)) != 0) {
        delayMicroseconds(KB_DEBOUNCE_US);
        lOk = kbScanHalf(KB_LEFT_ADDR, left);
    }
    if (rOk && memcmp(right, kbRightCur, sizeof(right)) != 0) {
        delayMicroseconds(KB_DEBOUNCE_US);
        rOk = kbScanHalf(KB_RIGHT_ADDR, right);
    }

    // Bounded retain-last-state: on I2C error keep the previous frame's
    // reading so a held key is not stranded up by a transient glitch.
    if (lOk) memcpy(kbLeftCur, left, sizeof(kbLeftCur));
    if (rOk) memcpy(kbRightCur, right, sizeof(kbRightCur));

    // Modifier state is computed from whatever is currently held down.
    const uint8_t (*rightMap)[KB_COLS] = kbIsT9 ? kb_map_t9 : kb_map_right;
    bool shift = (kbLeftCur[3] & (1u << 0)) != 0;         // SFT at ROW3xCOL0
    bool fn = (kbRightCur[4] & (1u << 4)) != 0;           // Fn at ROW4xCOL4 on both
    if (kbIsT9) shift = (kbRightCur[0] & (1u << 3)) != 0; // Shift at ROW0xCOL3
    else fn = fn || (kbRightCur[4] & (1u << 3)) != 0;     // SYM ('#') aliases Fn

    // A keypress while the screen is asleep only wakes it -- do not emit
    // ENTER/DEL/char events this frame (matches gamepadPoll). This MUST run
    // before emitCell, otherwise SelPress/EscPress/KeyStroke.word are already
    // set and the wake-up swallow fails (M-22 bug).
    {
        uint8_t anyLeft = 0, anyRight = 0;
        for (uint8_t i = 0; i < KB_ROWS; i++) {
            anyLeft |= kbLeftCur[i];
            anyRight |= kbRightCur[i];
        }
        if ((anyLeft | anyRight) != 0 && wakeUpScreen()) {
            // Sync Prev to Cur so a key held down to wake the screen does NOT
            // fire as a fresh edge on the next poll (which would defeat the
            // swallow). Only keys pressed *after* waking produce edges.
            AnyKeyPress = true;
            memcpy(kbLeftPrev, kbLeftCur, sizeof(kbLeftPrev));
            memcpy(kbRightPrev, kbRightCur, sizeof(kbRightPrev));
            return;
        }
    }

    bool emitted = false;

    // Edge-trigger: emit only newly-pressed keys. Multiple keys pressed in
    // the same frame all get queued into KeyStroke.word -- mykeyboard.cpp's
    // HAS_KEYBOARD path concatenates them, which is acceptable for fast typing.
    auto emitCell = [&](uint8_t base) {
        if (base == KB_NONE) return;
        // ENTER / DEL are sentinel values >= 0xF0 but MUST be handled before
        // the generic modifier guard below -- otherwise they get swallowed
        // alongside SHIFT/FN/ALT and never emit anything.
        if (base == KB_ENTER) {
            KeyStroke.enter = true;
            SelPress = true; // also works as menu SELECT outside keyboard UI
            emitted = true;
            return;
        }
        if (base == KB_CONFIRM) {
            // No KeyStroke: the text entry screen would swallow SelPress.
            SelPress = true;
            AnyKeyPress = true;
            return;
        }
        if (base == KB_DEL || base == KB_BACK) {
            if (fn || base == KB_BACK) {
                // Fn+DEL = ESC: set the full ESC set (exit_key + fn for the
                // on-screen-keyboard check in mykeyboard.cpp, plus EscPress
                // so the Launcher menu / sub-menus also treat it as BACK).
                KeyStroke.fn = true;
                KeyStroke.exit_key = true;
                EscPress = true;
            } else {
                KeyStroke.del = true;
                EscPress = true; // also works as menu BACK outside keyboard UI
            }
            emitted = true;
            return;
        }
        if (base >= 0xF0) {
            // Modifier / control key (SHIFT, FN, ALT, ...) -- already
            // accounted for in shift/fn above; no character to emit.
            return;
        }
        char c = kbTranslateChar(base, shift, fn);
        if (c) {
            KeyStroke.word.push_back(c);
            emitted = true;
        }
    };

    for (uint8_t row = 0; row < KB_ROWS; row++) {
        uint8_t newlyL = (uint8_t)(kbLeftCur[row] & ~kbLeftPrev[row]);
        uint8_t newlyR = (uint8_t)(kbRightCur[row] & ~kbRightPrev[row]);
        for (uint8_t col = 0; col < KB_COLS; col++) {
            if (newlyL & (1u << col)) emitCell(kb_map_left[row][col]);
            if (newlyR & (1u << col)) emitCell(rightMap[row][col]);
        }
    }

    memcpy(kbLeftPrev, kbLeftCur, sizeof(kbLeftPrev));
    memcpy(kbRightPrev, kbRightCur, sizeof(kbRightPrev));

    if (emitted) {
        KeyStroke.pressed = true;
        if (fn) KeyStroke.fn = true; // so Fn+anything stays consistent upstream
        AnyKeyPress = true;
    }
}

// True while any key of an attached Control_Keyboard / Control_Gamepad
// module is physically held (debounced state from the last poll). Feeds the
// green key-press LED together with the host 7-key cluster.
static bool moduleKeysHeld() {
    uint8_t any = (uint8_t)(gpLeftStable | gpRightStable);
    for (uint8_t i = 0; i < KB_ROWS; i++) any |= (uint8_t)(kbLeftCur[i] | kbRightCur[i]);
    return any != 0;
}

// Scan both gamepad halves, debounce, then emit D-pad / A / B into the
// navigation variables. D-pad repeats at KEY_REPEAT_MS (same cadence as the
// host 7-key cluster) so menu navigation feels uniform across input devices.
static uint32_t gpLastEmit = 0;
static void gamepadPoll() {
    if (!gpLeftReady && !gpRightReady) return;

    uint8_t left = 0, right = 0;
    bool lOk = gpLeftReady ? gpScanHalf(GP_LEFT_ADDR, &left) : false;
    bool rOk = gpRightReady ? gpScanHalf(GP_RIGHT_ADDR, &right) : false;

    if (lOk && left != gpLeftStable) {
        delayMicroseconds(KB_DEBOUNCE_US);
        lOk = gpScanHalf(GP_LEFT_ADDR, &left);
    }
    if (rOk && right != gpRightStable) {
        delayMicroseconds(KB_DEBOUNCE_US);
        rOk = gpScanHalf(GP_RIGHT_ADDR, &right);
    }
    if (lOk) gpLeftStable = left;
    if (rOk) gpRightStable = right;

    uint8_t mergedLeft = gpLeftStable;
    uint8_t mergedRight = gpRightStable;
    uint8_t allPressed = (uint8_t)(mergedLeft | mergedRight);
    if (allPressed == 0) return;

    // Prev tracking for edge-detect. Declared up here so the wake-up early
    // return below can sync them (otherwise a button held to wake the screen
    // would fire as a fresh edge on the next poll).
    static uint8_t gpRightPrev = 0;
    static uint8_t gpLeftPrev = 0;

    // A press while the screen is sleeping only wakes it.
    if (!wakeUpScreen()) {
        // no-op (already awake)
    } else {
        AnyKeyPress = true;
        // Sync Prev so a button held to wake does NOT fire as a fresh edge
        // next poll (same reasoning as keyboardPoll wake-up swallow).
        gpRightPrev = mergedRight;
        gpLeftPrev = mergedLeft;
        return;
    }

    // Action buttons are edge-triggered (one SELECT/BACK per physical press).
    uint8_t newlyRightEdge = (uint8_t)(mergedRight & ~gpRightPrev);
    uint8_t newlyLeftEdge = (uint8_t)(mergedLeft & ~gpLeftPrev);

    bool selectPressed = false, backPressed = false;
    for (uint8_t pin = 0; pin < 8; pin++) {
        if (newlyRightEdge & (1u << pin)) {
            if (gp_map_right[pin] == GP_ACT_SELECT) selectPressed = true;
            else if (gp_map_right[pin] == GP_ACT_BACK) backPressed = true;
        }
    }
    if (selectPressed) {
        SelPress = true;
        AnyKeyPress = true;
    }
    if (backPressed) {
        EscPress = true;
        AnyKeyPress = true;
    }

    // D-pad is newly + auto-repeat: respond immediately to a fresh press,
    // then re-emit at KEY_REPEAT_MS while held. This matches the host 7-key
    // cluster's behaviour and keeps menu navigation predictable.
    uint32_t now = launcherMillis();
    bool anyHat = false;
    bool hatUp = false, hatDown = false, hatLeft = false, hatRight = false;
    for (uint8_t pin = 0; pin < 8; pin++) {
        if (!(mergedLeft & (1u << pin))) continue;
        switch (gp_map_left[pin]) {
            case GP_HAT_UP: hatUp = true; break;
            case GP_HAT_DOWN: hatDown = true; break;
            case GP_HAT_LEFT: hatLeft = true; break;
            case GP_HAT_RIGHT: hatRight = true; break;
            default: break;
        }
    }
    bool hatNewly = false;
    for (uint8_t pin = 0; pin < 8; pin++) {
        if (newlyLeftEdge & (1u << pin)) {
            uint8_t a = gp_map_left[pin];
            if (a == GP_HAT_UP || a == GP_HAT_DOWN || a == GP_HAT_LEFT || a == GP_HAT_RIGHT) {
                hatNewly = true;
                break;
            }
        }
    }
    if (hatUp || hatDown || hatLeft || hatRight) anyHat = true;

    if (anyHat && (hatNewly || (now - gpLastEmit) >= KEY_REPEAT_MS)) {
        gpLastEmit = now;
        if (hatUp) UpPress = true;
        if (hatDown) DownPress = true;
        if (hatLeft) PrevPress = true;
        if (hatRight) NextPress = true;
        AnyKeyPress = true;
    }

    gpRightPrev = mergedRight;
    gpLeftPrev = mergedLeft;
}

// ---- Timing --------------------------------------------------------
#define TOUCH_REPEAT_MS 150
#define BATTERY_POLL_MS 10000

static bool keysReady = false;
static bool touchReady = false;
static uint8_t outP1Shadow = AW9523_KEYS_OUT_P1_RUN;

// ---- Small I2C helpers ---------------------------------------------

static bool i2cWriteReg(uint8_t addr, uint8_t reg, uint8_t value) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}

static bool i2cReadRegs(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    // endTransmission(false) issues a repeated start and deliberately KEEPS
    // the bus mutex; requestFrom() is what releases it again. Returning
    // between the two would strand the lock and deadlock every other task
    // that touches I2C, so requestFrom() must always run.
    Wire.endTransmission(false);
    if (Wire.requestFrom(addr, len) != len) return false;
    for (size_t i = 0; i < len; i++) buf[i] = Wire.read();
    return true;
}

static bool i2cReadReg(uint8_t addr, uint8_t reg, uint8_t *value) { return i2cReadRegs(addr, reg, value, 1); }

static bool i2cProbe(uint8_t addr) {
    Wire.beginTransmission(addr);
    return Wire.endTransmission() == 0;
}

static bool i2cReadReg16(uint8_t addr, uint8_t reg, uint16_t *value) {
    uint8_t buf[2] = {0};
    if (!i2cReadRegs(addr, reg, buf, sizeof(buf))) return false;
    *value = (uint16_t)((buf[0] << 8) | buf[1]);
    return true;
}

static bool i2cWriteReg16(uint8_t addr, uint8_t reg, uint16_t value) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    Wire.write((uint8_t)(value >> 8));
    Wire.write((uint8_t)(value & 0xFF));
    return Wire.endTransmission() == 0;
}

// ---- Battery gauge --------------------------------------------------

// Which monitor answered the probe chain. GAUGE_NONE until one does;
// while absent the chain re-runs at GAUGE_REPROBE_MS cadence because
// the Power module may be stacked after boot.
enum BatteryGaugeKind { GAUGE_NONE, GAUGE_MAX17048, GAUGE_INA226, GAUGE_INA219 };
#define GAUGE_REPROBE_MS 30000

static BatteryGaugeKind gaugeKind = GAUGE_NONE;
static uint8_t gaugeAddr = 0;
static bool gaugeProbed = false;
static uint32_t gaugeLastProbeMs = 0;

static const uint8_t ina226Addrs[] = INA226_ADDRS;
static const uint8_t ina219Addrs[] = INA219_ADDRS;

static bool gaugeProbeMax17048(void) {
    // Bare-address probes can false-positive; VERSION only reads back a
    // live silicon revision, never 0x0000/0xFFFF on real silicon.
    uint16_t version = 0;
    if (!i2cReadReg16(MAX17048_ADDR, MAX17048_REG_VERSION, &version)) return false;
    if (version == 0x0000 || version == 0xFFFF) return false;
    gaugeAddr = MAX17048_ADDR;
    return true;
}

static bool gaugeProbeIna226(uint8_t addr) {
    uint16_t die = 0;
    if (!i2cReadReg16(addr, INA226_REG_DIE_ID, &die) || die != INA226_DIE_ID) return false;
    gaugeAddr = addr;
    return true;
}

static bool gaugeProbeIna219(uint8_t addr) {
    if (!i2cWriteReg16(addr, INA219_REG_CONFIG, INA219_IDENTITY_CONFIG)) return false;
    uint16_t back = 0;
    if (!i2cReadReg16(addr, INA219_REG_CONFIG, &back) || back != INA219_IDENTITY_CONFIG) return false;
    gaugeAddr = addr;
    return true;
}

// Fleet-proven chain order MAX17048 -> INA226 -> INA219; do not reorder.
// A successful find is announced once (the chain never runs again after
// it locks onto a chip); the "none" line only prints on the boot probe
// so absent-gauge retries stay silent.
static void batteryGaugeProbe(bool bootAnnounce) {
    uint32_t now = launcherMillis();
    if (gaugeProbed) {
        if (gaugeKind != GAUGE_NONE) return;
        if ((now - gaugeLastProbeMs) < GAUGE_REPROBE_MS) return;
    }
    gaugeProbed = true;
    gaugeLastProbeMs = now;
    gaugeKind = GAUGE_NONE;
    gaugeAddr = 0;

    if (gaugeProbeMax17048()) {
        gaugeKind = GAUGE_MAX17048;
    } else {
        for (size_t i = 0; i < sizeof(ina226Addrs) && gaugeKind == GAUGE_NONE; i++) {
            if (gaugeProbeIna226(ina226Addrs[i])) gaugeKind = GAUGE_INA226;
        }
        for (size_t i = 0; i < sizeof(ina219Addrs) && gaugeKind == GAUGE_NONE; i++) {
            if (gaugeProbeIna219(ina219Addrs[i])) gaugeKind = GAUGE_INA219;
        }
    }

    if (gaugeKind != GAUGE_NONE) {
        launcherConsolePrintf(
            "attaky-core: battery gauge %s @ 0x%02X\n",
            gaugeKind == GAUGE_MAX17048 ? "MAX17048"
            : gaugeKind == GAUGE_INA226 ? "INA226"
                                        : "INA219",
            gaugeAddr
        );
    } else if (bootAnnounce) {
        launcherConsolePrintf("attaky-core: no battery gauge -- battery reported as 0\n");
    }
}

// Voltage-only state-of-charge estimate for the INA monitors (they are
// not fuel gauges). Piecewise Li-ion OCV fit shared with the FactoryTest
// battery paths: 4.20V=100% 3.90=70 3.70=40 3.50=15 3.30=3 3.00=0.
static float liionPercent(float v) {
    if (v >= 4.20f) return 100.0f;
    if (v <= 3.00f) return 0.0f;
    if (v >= 3.90f) return 70.0f + (v - 3.90f) / 0.30f * 30.0f;
    if (v >= 3.70f) return 40.0f + (v - 3.70f) / 0.20f * 30.0f;
    if (v >= 3.50f) return 15.0f + (v - 3.50f) / 0.20f * 25.0f;
    if (v >= 3.30f) return 3.0f + (v - 3.30f) / 0.20f * 12.0f;
    return (v - 3.00f) / 0.30f * 3.0f;
}

// ---- AW9523 --------------------------------------------------------

// The AW9523 powers up with its direction registers at 0x00, i.e. every
// pin an OUTPUT. Both expanders must therefore be reset and configured
// explicitly before anything is read: leaving 0x58 at its power-on
// defaults would have it drive the interrupt lines it is supposed to
// listen to, and leaving 0x59 that way would have it drive the key lines.
static bool aw9523Configure(uint8_t addr, uint8_t dirP0, uint8_t dirP1, uint8_t outP1) {
    if (!i2cProbe(addr)) return false;
    if (!i2cWriteReg(addr, AW9523_REG_SOFT_RESET, 0x00)) return false;
    launcherDelayMs(2);
    // Force both ports into GPIO mode before touching direction. Whole-byte
    // writes to the LED-mode registers are safe here and only here: at run
    // time port 1 carries CTP_RESET, so it is only ever read-modify-written.
    if (!i2cWriteReg(addr, AW9523_REG_LEDMODE_P0, 0xFF)) return false;
    if (!i2cWriteReg(addr, AW9523_REG_LEDMODE_P1, 0xFF)) return false;
    if (!i2cWriteReg(addr, AW9523_REG_DIRECTION_P0, dirP0)) return false;
    if (!i2cWriteReg(addr, AW9523_REG_DIRECTION_P1, dirP1)) return false;
    if (!i2cWriteReg(addr, AW9523_REG_OUTPUT_P1, outP1)) return false;
    // Interrupts stay masked: the Launcher polls.
    if (!i2cWriteReg(addr, AW9523_REG_INT_P0, 0xFF)) return false;
    if (!i2cWriteReg(addr, AW9523_REG_INT_P1, 0xFF)) return false;
    return true;
}

static bool aw9523SetCtpReset(bool asserted) {
    uint8_t value = asserted ? (uint8_t)(outP1Shadow & ~AW9523_P1_BIT_CTP_RESET)
                             : (uint8_t)(outP1Shadow | AW9523_P1_BIT_CTP_RESET);
    if (!i2cWriteReg(AW9523_KEYS_ADDR, AW9523_REG_OUTPUT_P1, value)) return false;
    outP1Shadow = value;
    return true;
}

// ---- RGB key-press feedback -----------------------------------------

static bool rgbDimMode = false; // LED dimming mode engaged (else GPIO fallback)
static bool rgbGreenOn = false; // last green state actually written

// Engage the LED constant-current dimming mode for the RGB cathodes. RMW on
// LEDMODE_P1 so CTP_RESET (P1_3) and the spare pins keep their GPIO role;
// the DIM registers start at 0 (LED off). Best-effort: on any I2C failure
// the caller falls back to plain GPIO output blinking.
static bool rgbLedModeInit(void) {
    uint8_t ledmode = 0xFF;
    bool ok = i2cReadReg(AW9523_KEYS_ADDR, AW9523_REG_LEDMODE_P1, &ledmode);
    ok = ok && i2cWriteReg(AW9523_KEYS_ADDR, AW9523_REG_LEDMODE_P1, (uint8_t)(ledmode & ~AW9523_P1_RGB_MASK));
    for (uint8_t ch = 0; ok && ch < 3; ch++) {
        ok = i2cWriteReg(AW9523_KEYS_ADDR, (uint8_t)(AW9523_REG_DIM_BASE + ch), 0x00);
    }
    return ok;
}

// Green feedback: lit while any of the 7 navigation keys is held, off on
// release. Write-on-change keeps the shared I2C bus quiet between key
// events; a failed write leaves the tracked state alone so the next
// transition retries it.
static void rgbGreenSet(bool on) {
    if (on == rgbGreenOn) return;
    bool ok;
    if (rgbDimMode) {
        ok = i2cWriteReg(AW9523_KEYS_ADDR, AW9523_REG_DIM_GREEN, on ? ATTAKY_RGB_BRIGHT : 0x00);
    } else {
        // GPIO fallback: sink the green cathode directly (active low).
        uint8_t port1 =
            on ? (uint8_t)(outP1Shadow & ~AW9523_P1_BIT_GREEN) : (uint8_t)(outP1Shadow | AW9523_P1_BIT_GREEN);
        ok = i2cWriteReg(AW9523_KEYS_ADDR, AW9523_REG_OUTPUT_P1, port1);
        if (ok) outP1Shadow = port1;
    }
    if (ok) rgbGreenOn = on;
}

// ---- FT6636 --------------------------------------------------------

static void touchSetup() {
    // CTP_RESET is active low and hangs off the 0x59 expander.
    if (keysReady) {
        aw9523SetCtpReset(true);
        launcherDelayMs(10);
        aw9523SetCtpReset(false);
        launcherDelayMs(300); // the controller needs this long to boot
    }
    if (!i2cProbe(FT6636_ADDR)) {
        launcherConsolePrintf("attaky-core: FT6636 not responding at 0x38\n");
        return;
    }
    i2cWriteReg(FT6636_ADDR, FT6636_REG_DEVICE_MODE, 0x00);
    // Power-on defaults of this controller make the first sample after a
    // finger lands unusable and the report rate lower than the poll rate.
    // Disabling the auto-monitor switch and pinning the active report
    // period is the tuning every Attaky firmware applies.
    i2cWriteReg(FT6636_ADDR, FT6636_REG_CTRL, 0x00);
    i2cWriteReg(FT6636_ADDR, FT6636_REG_PERIODACTIVE, 0x06);
    touchReady = true;
}

// The panel is 240 (x) by 320 (y) and is driven at rotation 3, so a report
// in panel coordinates maps to screen coordinates as:
//   screen_x = (panel_height - 1) - panel_y
//   screen_y = panel_x
static void touchMapToScreen(uint16_t panelX, uint16_t panelY, uint16_t *sx, uint16_t *sy) {
    uint16_t mappedX = (panelY < TFT_HEIGHT) ? (uint16_t)(TFT_HEIGHT - 1 - panelY) : 0;
    uint16_t mappedY = (panelX < TFT_WIDTH) ? panelX : (uint16_t)(TFT_WIDTH - 1);
    *sx = mappedX;
    *sy = mappedY;
}

/***************************************************************************************
** Function name: _setup_gpio()
** Location: main.cpp
** Description:   initial setup for the device
***************************************************************************************/
void _setup_gpio() {
    Wire.begin(ATTAKY_SDA, ATTAKY_SCL, 400000);

    // First, because it also stops a Pager's motor: P14 resets to low @ 0x59.
    keysReady =
        aw9523Configure(AW9523_KEYS_ADDR, AW9523_KEYS_DIR_P0, AW9523_KEYS_DIR_P1, AW9523_KEYS_OUT_P1_RUN);

    setupExpandModule();

    // 0x58 is a pure interrupt aggregator on this hardware: every pin an input.
    aw9523Configure(AW9523_INTAGG_ADDR, 0xFF, 0xFF, 0x00);

    if (!keysReady) launcherConsolePrintf("attaky-core: AW9523 not responding at 0x59\n");

    // Key-press feedback LED: constant-current dimming when the chip allows
    // it, plain GPIO blinking otherwise. Either way the LED starts off.
    rgbDimMode = keysReady && rgbLedModeInit();
    rgbGreenOn = false;

    touchSetup();

    batteryGaugeProbe(true);

    // Optional Control_Keyboard / Control_Gamepad modules (Bottom Control
    // stack). Each chip is probed independently so a missing module or a
    // half-init failure does not affect the other side; both halves default
    // to "absent" until a successful init flips them ready.
    kbLeftReady = kbInitHalf(KB_LEFT_ADDR);
    kbRightReady = kbInitHalf(KB_RIGHT_ADDR);
    // The Bottom keyboard always has both chips, the T9 keyboard only 0x5B. A
    // left half that answers but failed its init still means Bottom.
    kbIsT9 = kbRightReady && !kbLeftReady && !i2cProbe(KB_LEFT_ADDR);
    if (kbLeftReady || kbRightReady)
        launcherConsolePrintf("attaky-core: keyboard L=%d R=%d T9=%d\n", kbLeftReady, kbRightReady, kbIsT9);
    gpLeftReady = gpInitHalf(GP_LEFT_ADDR);
    gpRightReady = gpInitHalf(GP_RIGHT_ADDR);
    if (gpLeftReady || gpRightReady)
        launcherConsolePrintf("attaky-core: gamepad L=%d R=%d\n", gpLeftReady, gpRightReady);

    // TFT_BL (IO14) is a direct ESP32-S3 GPIO, so LEDC gives real PWM dimming.
    pinMode(TFT_BL, OUTPUT);
    ledcAttach(TFT_BL, TFT_BRIGHT_FREQ, TFT_BRIGHT_Bits);
    _setBrightness(bright);
}

/***************************************************************************************
** Function name: _post_setup_gpio()
** Location: main.cpp
** Description:   second stage gpio setup to make a few functions work
***************************************************************************************/
void _post_setup_gpio() {}

/***************************************************************************************
** Function name: getBattery()
** location: display.cpp
** Description:   Delivers the battery value from 1-100
***************************************************************************************/
int getBattery() {
    static int cached = 0;
    static uint32_t lastRead = 0;

    batteryGaugeProbe(false);
    if (gaugeKind == GAUGE_NONE) return 0;

    uint32_t now = launcherMillis();
    if (cached != 0 && (now - lastRead) < BATTERY_POLL_MS) return cached;

    int percent = 0;
    if (gaugeKind == GAUGE_MAX17048) {
        // ModelGauge fuel gauge: SOC register is 1/256 % per LSB.
        uint8_t buf[2] = {0};
        if (!i2cReadRegs(gaugeAddr, MAX17048_REG_SOC, buf, sizeof(buf))) return cached;
        percent = (int)((((uint16_t)buf[0] << 8) | buf[1]) / 256);
    } else {
        // INA226 / INA219 share the bus-voltage register address but not
        // its layout: the INA226 is a full 16-bit word at 1.25 mV/LSB
        // while the INA219 packs a 13-bit field into [15:3] at 4 mV/LSB
        // (masking without the shift inflates the reading 8x).
        uint16_t raw = 0;
        uint8_t reg = (gaugeKind == GAUGE_INA226) ? INA226_REG_BUS_VOLTAGE : INA219_REG_BUS_VOLTAGE;
        if (!i2cReadReg16(gaugeAddr, reg, &raw)) return cached;
        int mv =
            (gaugeKind == GAUGE_INA226) ? (int)(((uint32_t)raw * 5) / 4) : (int)(((raw & 0xFFF8) >> 3) * 4);
        percent = (int)(liionPercent((float)mv / 1000.0f) + 0.5f);
    }
    lastRead = now;

    // A present gauge always reports 1..100: Launcher treats 0 as "no
    // battery installed" and hides the status-bar icon.
    if (percent < 1) percent = 1;
    if (percent > 100) percent = 100;
    cached = percent;
    return cached;
}

/*********************************************************************
** Function: setBrightness
** location: settings.cpp
** set brightness value
**********************************************************************/
void _setBrightness(uint8_t brightval) {
    // brightval is 0..100 (%). Map to the 8-bit LEDC duty so each menu step
    // (100/75/50/25) is actually visible instead of a plain on/off.
    if (brightval > 100) brightval = 100;
    uint32_t duty = ((uint32_t)brightval * 255u) / 100u;
    if (!ledcWrite(TFT_BL, duty)) {
        ledcDetach(TFT_BL);
        ledcAttach(TFT_BL, TFT_BRIGHT_FREQ, TFT_BRIGHT_Bits);
        ledcWrite(TFT_BL, duty);
    }
}

/*********************************************************************
** Function: isCharging
** location: mykeyboard.cpp (weak default: false)
** Status-bar charging bolt. The Power module exposes no charger STAT /
** VBUS pin, so on the MAX17048 the state is inferred from CRATE, the
** gauge's net charge rate: EMA-smoothed, then latched with hysteresis
** and a consecutive-sample debounce so the bolt does not flicker
** (recipe HW-verified on the VoiceMemo Power-module build). CRATE is
** net flow, not plug detection: the bolt shows a few tens of seconds
** after plugging in and is absent on a full cell even while plugged.
** The INA219/INA226 monitors have no charge-direction signal wired up
** here, so they keep the stock "not charging".
**********************************************************************/
bool isCharging() {
    static bool charging = false;
    static bool emaValid = false;
    static float ema = 0.0f;
    static uint8_t upCount = 0, downCount = 0;
    static uint32_t lastRead = 0;

    if (gaugeKind != GAUGE_MAX17048) return false;
    uint32_t now = launcherMillis();
    if (emaValid && (now - lastRead) < 2000) return charging; // CRATE updates slowly
    lastRead = now;

    uint16_t raw = 0;
    if (!i2cReadReg16(gaugeAddr, MAX17048_REG_CRATE, &raw)) return charging;
    const float rate = (float)(int16_t)raw * 0.208f; // %/hr
    ema = emaValid ? ema + 0.3f * (rate - ema) : rate;
    emaValid = true;

    if (ema >= 0.5f) {
        downCount = 0;
        if (!charging && ++upCount >= 2) charging = true;
    } else if (ema <= 0.1f) {
        upCount = 0;
        if (charging && ++downCount >= 3) charging = false;
    } else {
        upCount = downCount = 0; // dead band: hold the current state
    }
    return charging;
}

/*********************************************************************
** Function: InputHandler
** Handles the variables PrevPress, NextPress, SelPress, AnyKeyPress and EscPress
**********************************************************************/
void InputHandler(void) {
    static uint8_t lastPressed = 0;
    static uint32_t lastKeyEmit = 0;
    static uint32_t lastTouchEmit = 0;

    checkPowerSaveTime();

    // Optional Control_Keyboard / Control_Gamepad modules. Polled every tick
    // alongside the host 7-key cluster; absent modules short-circuit on the
    // ready flags (one branch + return per poll).
    keyboardPoll();
    gamepadPoll();

    if (keysReady) {
        uint8_t port = 0;
        if (i2cReadReg(AW9523_KEYS_ADDR, AW9523_REG_INPUT_P0, &port)) {
            uint8_t pressed = (uint8_t)(~port) & KEY_MASK; // externally pulled up, LOW = pressed
            uint8_t newly = (uint8_t)(pressed & ~lastPressed);
            lastPressed = pressed;

            // Key-press feedback: green while any key is held -- the host
            // cluster or an attached keyboard / gamepad module. Tracks the
            // physical state on every poll, before the wake/repeat gating
            // below, so a press that only wakes the screen still lights up.
            rgbGreenSet(pressed != 0 || moduleKeysHeld());

            uint32_t now = launcherMillis();
            if (pressed && (newly || (now - lastKeyEmit) >= KEY_REPEAT_MS)) {
                lastKeyEmit = now;

                if (!wakeUpScreen()) AnyKeyPress = true;
                else return; // the press only woke the screen up

                if (pressed & (1u << KEY_BIT_LEFT)) PrevPress = true;
                if (pressed & (1u << KEY_BIT_RIGHT)) NextPress = true;
                if (pressed & (1u << KEY_BIT_UP)) UpPress = true;
                if (pressed & (1u << KEY_BIT_DOWN)) DownPress = true;
                if (pressed & (1u << KEY_BIT_SELECT)) SelPress = true;
                // Both shoulder keys act as back, so either hand can reach it.
                if (pressed & ((1u << KEY_BIT_L1) | (1u << KEY_BIT_R1))) EscPress = true;
                return;
            }
        }
    }

    if (!touchReady) return;

    // buf[0] = number of fingers down, buf[1..4] = first contact:
    //   [1] = (event << 6) | x_hi, [2] = x_lo, [3] = id | y_hi, [4] = y_lo
    uint8_t buf[5] = {0};
    if (!i2cReadRegs(FT6636_ADDR, FT6636_REG_TOUCH_COUNT, buf, sizeof(buf))) return;
    if (buf[0] == 0) return;
    if (((buf[1] >> 6) & 0x03) == FT6636_EVENT_LIFT_UP) return;

    uint32_t now = launcherMillis();
    if ((now - lastTouchEmit) < TOUCH_REPEAT_MS && !LongPress) return;
    lastTouchEmit = now;

    if (!wakeUpScreen()) AnyKeyPress = true;
    else return;

    uint16_t panelX = (uint16_t)((buf[1] & 0x0F) << 8 | buf[2]);
    uint16_t panelY = (uint16_t)((buf[3] & 0x0F) << 8 | buf[4]);
    touchMapToScreen(panelX, panelY, &touchPoint.x, &touchPoint.y);
    touchPoint.pressed = true;
    touchHeatMap(touchPoint);
}

/*********************************************************************
** Function: powerOff
** location: mykeyboard.cpp
** Turns off the device (or try to)
**********************************************************************/
void powerOff() {
    ledcWrite(TFT_BL, 0); // BL is on the LEDC channel now; duty 0 = backlight off
    // Deep-sleep "off": wake when a key on 0x59 pulls the aggregated INTN
    // (IO4) low. 0x59's INTN chains into 0x58 P17, and 0x58 sums every
    // key/touch/sensor interrupt onto IO4 -- the only RTC-capable wake path
    // on this hardware. Sequence follows the Core module's verified
    // AW9523 interrupt-chain deep-sleep wakeup recipe.
    if (keysReady) {
        uint8_t tmp = 0;
        // (1) Wait for the key that selected "Turn off" to be released, so its
        //     release edge does not immediately re-wake us.
        for (int i = 0; i < 300; i++) { // up to ~3 s, best effort
            if (i2cReadReg(AW9523_KEYS_ADDR, AW9523_REG_INPUT_P0, &tmp) && tmp == 0xFF) break;
            launcherDelayMs(10);
        }
        // (2) Enable interrupts only for the keys (P00-P07); the floating
        //     spares on P1 stay masked or the idle INTN would hold IO4 low.
        i2cWriteReg(AW9523_KEYS_ADDR, AW9523_REG_INT_P0, 0x00);
        i2cWriteReg(AW9523_KEYS_ADDR, AW9523_REG_INT_P1, 0xFF);
        // (2b) The aggregator (0x58) is masked during run (Launcher polls).
        //      Re-enable only its P17, which carries 0x59's chained INTN, so a
        //      keypress forwards through 0x58 to IO4. Its touch/sensor/spare
        //      INTs stay masked so only a key -- not the touch panel -- wakes.
        i2cWriteReg(AW9523_INTAGG_ADDR, AW9523_REG_INT_P0, 0xFF);
        i2cWriteReg(AW9523_INTAGG_ADDR, AW9523_REG_INT_P1, 0x7F); // P17 enabled
        // (3) Clear pending interrupts so IO4 idles high before we arm: read
        //     0x59 (drops its INTN -> releases 0x58 P17), then read both 0x58
        //     input ports (P17 is on P1).
        i2cReadReg(AW9523_KEYS_ADDR, AW9523_REG_INPUT_P0, &tmp);
        i2cReadReg(AW9523_INTAGG_ADDR, AW9523_REG_INPUT_P0, &tmp);
        i2cReadReg(AW9523_INTAGG_ADDR, AW9523_REG_INPUT_P1, &tmp);
    }
    // (4) Drop any wake source the power-management layer parked -- a leftover
    //     PM/tickless TIMER source otherwise self-wakes the chip a few seconds
    //     later with no input -- then arm ext1 on IO4 only. ext1 (not ext0)
    //     is what survives S3 power management.
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_sleep_enable_ext1_wakeup((1ULL << GPIO_NUM_4), ESP_EXT1_WAKEUP_ANY_LOW);
    // The expander keeps its registers while the SoC sleeps: force the green
    // feedback LED off unconditionally (a key held through the release wait
    // above may have relit it), or it would stay lit for the whole deep
    // sleep.
    if (rgbDimMode) {
        i2cWriteReg(AW9523_KEYS_ADDR, AW9523_REG_DIM_GREEN, 0x00);
    } else {
        i2cWriteReg(AW9523_KEYS_ADDR, AW9523_REG_OUTPUT_P1, (uint8_t)(outP1Shadow | AW9523_P1_BIT_GREEN));
    }
    rgbGreenOn = false;
    launcherDelayMs(200);
    esp_deep_sleep_start();
}
