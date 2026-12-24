// Runs the shipped boards/attaky-core/interface.cpp against modelled hardware.
// Each scenario is its own process, because the board code keeps static state.
#include "fake.h"
#include <cstdio>
#include <cstdlib>
#include <string>

Pin pins[49];
std::set<int> pulledUp;
uint32_t nowMs = 1000;
std::map<uint8_t, Chip> chips;
FakeWire Wire;
keyStroke KeyStroke;
LTouchPoint touchPoint;
volatile bool LongPress, NextPress, PrevPress, UpPress, DownPress, SelPress, EscPress, AnyKeyPress;
int8_t _cs = 8;
int bright = 100;

#define CHECK(x) \
    do { \
        if (!(x)) printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x), exit(1); \
    } while (0)

// A released pad keeps its charge unless a resistor pulls it up.
static void settle(int pin) {
    if (pins[pin].output) pins[pin].line = pins[pin].latch;
    else if (pulledUp.count(pin)) pins[pin].line = 1;
}
void gpio_set_level(int pin, uint32_t level) { pins[pin].latch = level, settle(pin); }
int gpio_get_level(int pin) { return pins[pin].line; }
void pinMode(int pin, int mode) {
    pins[pin].output = mode == OUTPUT;
    pins[pin].everOutput |= pins[pin].output;
    settle(pin);
}
esp_err_t gpio_config(const gpio_config_t *cfg) {
    for (int i = 0; i < 49; i++)
        if (cfg->pin_bit_mask >> i & 1) pinMode(i, OUTPUT);
    return 0;
}

// Datasheet defaults: all pins are outputs, P1[7:4] follow AD1 and P1[3:0] AD0.
static void powerOnReset(uint8_t addr) {
    auto &r = chips[addr].reg;
    memset(r, 0, 256);
    r[0x02] = r[0x03] = (addr & 2 ? 0xF0 : 0) | (addr & 1 ? 0x0F : 0);
    r[0x12] = r[0x13] = 0xFF;
    if (addr == 0x59) r[0x00] = 0xFF; // no host key held
}

static int probesOfLeftHalf, leftHalfNack; // fail the n-th bare probe of 0x5A
static int motorPulses, motorWrites; // counted from the first I2C write to 0x59
static bool motorDrivenLow() {
    const auto &r = chips[0x59].reg;
    return !(r[0x05] & 0x10) && (r[0x13] & 0x10) && !(r[0x03] & 0x10);
}
static std::set<std::pair<int, int>> held; // keyboard keys: (chip, row * 5 + col)

int FakeWire::endTransmission(bool) {
    if (!chips.count(addr)) return 2;
    if (addr == 0x5A && tx.empty() && ++probesOfLeftHalf == leftHalfNack) return 2;
    auto &r = chips[addr].reg;
    if (tx.size() == 2) {
        const bool aw9523 = addr >= 0x58 && addr <= 0x5B;
        if (aw9523 && tx[0] == 0x7F) {
            powerOnReset(addr);
        } else r[tx[0]] = tx[1];
        if (addr == 0x59) {
            motorWrites++;
            if (!(r[0x05] & 0x10) && !motorDrivenLow()) motorPulses++;
        }
    }
    return 0;
}
size_t FakeWire::requestFrom(uint8_t a, size_t len) {
    rx.clear();
    if (!chips.count(a) || tx.empty()) return 0;
    auto &r = chips[a].reg;
    for (size_t i = 0; i < len; i++) rx.push_back(r[(uint8_t)(tx[0] + i)]);
    if ((a == 0x5A || a == 0x5B) && tx[0] == 0x00) {
        // Matrix: a key pulls its P0 input low while its P1 output drives low.
        const uint8_t drivenLow = r[0x13] & ~r[0x05] & ~r[0x03];
        rx[0] = 0xFF;
        for (auto &k : held)
            if (k.first == a && (drivenLow >> (k.second / 5) & 1)) rx[0] &= ~(1u << (k.second % 5));
        CHECK((r[0x04] & 0x1F) == 0x1F);
    }
    return len;
}

static void release() {
    held.clear();
    InputHandler();
    KeyStroke = keyStroke();
    SelPress = EscPress = AnyKeyPress = false;
}
static void press(int chip, std::initializer_list<int> keys) {
    release();
    for (int k : keys) held.insert({chip, k});
    InputHandler();
}
static std::string typed() { return std::string(KeyStroke.word.begin(), KeyStroke.word.end()); }
// T9 keys by chip pin, as in the module's key table: (B column, A row), 1-based.
static int t9(int b, int a) { return (b - 1) * 5 + (a - 1); }

static void boot() {
    powerOnReset(0x58), powerOnReset(0x59);
    _setup_gpio();
}

static void checkExpanders() {
    CHECK(motorWrites && !motorPulses && motorDrivenLow());
    const auto &keys = chips[0x59].reg, &agg = chips[0x58].reg;
    CHECK(keys[0x05] == 0xE0 && keys[0x04] == 0xFF);
    CHECK((keys[0x03] & 0x0F) == 0x0F && keys[0x13] == 0xF8 && keys[0x12] == 0xFF);
    for (auto *r : {keys, agg}) CHECK(!r[0x11] && !r[0x20] && !r[0x21] && !r[0x22]);
    CHECK(agg[0x04] == 0xFF && agg[0x05] == 0xFF && agg[0x12] == 0xFF && agg[0x13] == 0xFF);
}

static void checkPager() {
    CHECK(_cs == 39);
    CHECK(pins[8].output && pins[8].line == 1);
    CHECK(pins[39].output && pins[39].line == 1);
    CHECK(pins[40].output && pins[40].line == 0);
    CHECK(!pins[17].everOutput && !pins[18].everOutput && !pins[21].everOutput);
    checkExpanders();
    powerOff();
    CHECK(!motorPulses && motorDrivenLow());
}

static void pager() {
    pulledUp = {39};
    boot();
    checkPager();
}

// Restarted from an app: motor running, both expanders all in LED mode.
static void pagerWarm() {
    pulledUp = {39};
    for (uint8_t a : {0x58, 0x59}) {
        auto &r = chips[a].reg;
        memset(r, 0, 256);
        r[0x00] = r[0x03] = 0xFF, r[0x11] = 0x03;
        memset(r + 0x20, 0xFF, 16);
    }
    _setup_gpio();
    checkPager();
}

static void mediaIo() {
    boot();
    CHECK(_cs == 8);
    for (int p : {17, 18, 21}) CHECK(pins[p].output && pins[p].line == 0);
    CHECK(!pins[8].everOutput && !pins[40].everOutput);
    CHECK(!pins[39].output);
    checkExpanders();
}

static void t9Keyboard() {
    chips[0x5B];
    boot();
    const struct {
        int b, a;
        char c;
    } chars[] = {{2, 4, '1'}, {3, 4, '2'}, {4, 4, '3'}, {2, 3, '4'}, {3, 3, '5'}, {4, 3, '6'}, {2, 2, '7'},
                 {3, 2, '8'}, {4, 2, '9'}, {3, 1, '0'}, {1, 1, ' '}, {2, 1, ','}, {4, 1, '.'}, {5, 2, '?'},
                 {5, 3, '#'}};
    for (auto &k : chars) {
        press(0x5B, {t9(k.b, k.a)});
        CHECK(KeyStroke.pressed && typed() == std::string(1, k.c));
        CHECK(!SelPress && !EscPress);
    }
    press(0x5B, {t9(5, 1)}); // Enter
    CHECK(KeyStroke.enter && SelPress);
    press(0x5B, {t9(5, 4)}); // Delete: not Fn, and not a cancel
    CHECK(KeyStroke.del && EscPress && !KeyStroke.exit_key && !KeyStroke.fn);
    press(0x5B, {t9(2, 5)}); // Back
    CHECK(KeyStroke.pressed && KeyStroke.exit_key && EscPress && !KeyStroke.del);
    press(0x5B, {t9(4, 5)}); // Confirm: a plain SELECT
    CHECK(SelPress && AnyKeyPress && !KeyStroke.pressed);
    for (int k : {t9(1, 2), t9(1, 3), t9(1, 4), t9(1, 5), t9(3, 5), t9(5, 5)}) { // Lang Alt Shift Tab Mic Fn
        press(0x5B, {k});
        CHECK(!KeyStroke.pressed && !SelPress && !EscPress);
    }
    press(0x5B, {t9(1, 4), t9(2, 4)}); // Shift + 1
    CHECK(typed() == "!");
    press(0x5B, {t9(5, 5), t9(3, 4)}); // Fn + 2
    CHECK(typed() == "@");
}

static void bottomKeyboard() {
    chips[0x5A], chips[0x5B];
    boot();
    press(0x5B, {0});
    CHECK(typed() == "6");
    press(0x5B, {5});
    CHECK(typed() == "y");
    press(0x5B, {3 * 5 + 4});
    CHECK(KeyStroke.enter && SelPress);
    press(0x5B, {2 * 5 + 4});
    CHECK(KeyStroke.del && !KeyStroke.exit_key);
    press(0x5B, {2 * 5 + 4, 4 * 5 + 3}); // '#' aliases Fn: Fn + Del cancels
    CHECK(KeyStroke.exit_key && !KeyStroke.del);
    press(0x5A, {3 * 5 + 0, 1 * 5 + 0}); // Shift + q
    CHECK(typed() == "Q");
}

static void bottomProbeGlitch() {
    leftHalfNack = 2; // the first probe belongs to the left half's own init
    bottomKeyboard();
}

int main(int, char **argv) {
    const std::map<std::string, void (*)()> tests = {
        {"pager",           pager         },
        {"pager-warm",      pagerWarm     },
        {"media-io",        mediaIo       },
        {"t9-keyboard",     t9Keyboard    },
        {"bottom-keyboard", bottomKeyboard},
        {"bottom-glitch",   bottomProbeGlitch},
    };
    tests.at(argv[1])();
    printf("ok %s\n", argv[1]);
}
