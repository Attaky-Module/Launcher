// Host stand-ins for everything boards/attaky-core/interface.cpp touches.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <vector>

// ---- GPIO ----------------------------------------------------------
enum gpio_num_t { GPIO_NUM_4 = 4, GPIO_NUM_8 = 8, GPIO_NUM_17 = 17, GPIO_NUM_18, GPIO_NUM_21 = 21, GPIO_NUM_39 = 39, GPIO_NUM_40 };
enum { GPIO_MODE_OUTPUT, GPIO_PULLUP_DISABLE, GPIO_PULLDOWN_DISABLE, GPIO_INTR_DISABLE };
struct gpio_config_t {
    uint64_t pin_bit_mask;
    int mode, pull_up_en, pull_down_en, intr_type;
};
typedef int esp_err_t;
enum { INPUT, OUTPUT };
struct Pin {
    bool output = false, everOutput = false;
    int latch = 0, line = 0; // latch = output register, line = what the pad carries
};
extern Pin pins[49];
extern std::set<int> pulledUp;
void gpio_set_level(int pin, uint32_t level);
int gpio_get_level(int pin);
void pinMode(int pin, int mode);
esp_err_t gpio_config(const gpio_config_t *cfg);
inline void delayMicroseconds(uint32_t) {}
inline bool ledcAttach(int, int, int) { return true; }
inline bool ledcDetach(int) { return true; }
inline bool ledcWrite(int, uint32_t) { return true; }

// ---- Clock, console, sleep -----------------------------------------
extern uint32_t nowMs;
inline uint32_t launcherMillis() { return nowMs; }
inline void launcherDelayMs(uint32_t ms) { nowMs += ms; }
inline void launcherConsolePrintf(const char *, ...) {}
enum { ESP_SLEEP_WAKEUP_ALL, ESP_EXT1_WAKEUP_ANY_LOW };
inline void esp_sleep_disable_wakeup_source(int) {}
inline void esp_sleep_enable_ext1_wakeup(uint64_t, int) {}
inline void esp_deep_sleep_start() {}

// ---- I2C -----------------------------------------------------------
struct Chip {
    uint8_t reg[256] = {};
};
extern std::map<uint8_t, Chip> chips; // fitted chips by address
struct FakeWire {
    uint8_t addr = 0;
    std::vector<uint8_t> tx, rx;
    void begin(int, int, int) {}
    void beginTransmission(uint8_t a) { addr = a, tx.clear(); }
    void write(uint8_t b) { tx.push_back(b); }
    int endTransmission(bool stop = true);
    size_t requestFrom(uint8_t a, size_t len);
    uint8_t read() {
        uint8_t b = rx.front();
        rx.erase(rx.begin());
        return b;
    }
};
extern FakeWire Wire;

// ---- Launcher globals ----------------------------------------------
struct keyStroke {
    bool pressed = false, exit_key = false, fn = false, del = false, enter = false;
    std::vector<char> word;
};
struct LTouchPoint {
    bool pressed = false;
    uint16_t x = 0, y = 0;
};
extern keyStroke KeyStroke;
extern LTouchPoint touchPoint;
extern volatile bool LongPress, NextPress, PrevPress, UpPress, DownPress, SelPress, EscPress, AnyKeyPress;
extern int8_t _cs;
extern int bright;
inline void checkPowerSaveTime() {}
inline bool wakeUpScreen() { return false; }
inline void touchHeatMap(LTouchPoint) {}
void _setup_gpio();
void _setBrightness(uint8_t brightval);
void InputHandler();
void powerOff();
