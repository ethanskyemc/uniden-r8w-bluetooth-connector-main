// Standalone 6x10 matrix demo — no BLE, no project code.
//
// Establishes the panel's pixel mapping, which Seeed does not document: is it
// progressive (every row left-to-right) or serpentine (alternate rows
// reversed)? Every layout decision downstream depends on the answer.
//
// Deliberately lights at most MAX_LIT pixels at once — see the current budget
// below. A full panel is beyond what a USB port or a header pin can supply,
// and a sagging rail makes WS2812s misbehave in ways that look like a wiring
// fault, which is exactly the confusion this sketch exists to avoid.
//
// Wire VCC/GND to their OWN supply. Ground must be common with the MCU or the
// data line has no reference. DIN to MATRIX_PIN.

#include <Adafruit_NeoPixel.h>

// ---------------------------------------------------------------- settings

#define MATRIX_PIN D0
// Chain geometry, not viewing geometry. Bench evidence (where the status
// monitor's link pixel actually lit under two candidate 10-wide mappings)
// shows the chain advances in 6-pixel native rows: the panel is mounted
// with those rows vertical, so the 10-wide display you see is this matrix
// rotated 90 degrees, pixel 0 at the mounted top-right, each native row a
// column running downward, columns advancing right to left.
#define MATRIX_WIDTH 6
#define MATRIX_HEIGHT 10

// Native 6-pixel rows are progressive. With MATRIX_WIDTH wrongly set to 10,
// stage 2 lands mid-panel and drifts, which is easy to misread as serpentine.
#define SERPENTINE 0

// ~20 mA per lit pixel at this level. With MAX_LIT of 8 that is ~160 mA worst
// case, on top of whatever the MCU draws. Every stage below stays inside it.
#define LEVEL 48
#define MAX_LIT 8

// Set to 0 to compile out every Serial call, including Serial.begin().
//
// Native USB CDC can block once its transmit buffer fills with nothing
// attached to drain it, so a sketch that logs will run on USB and then stop
// dead the moment the cable comes out. That is indistinguishable from the
// board failing to power from the battery. Building with 0 removes the
// question: if it runs on battery like this but not with logging, the power
// is fine and USB CDC was the blocker.
#define USE_SERIAL 1

#if USE_SERIAL
#define LOG(...) Serial.printf(__VA_ARGS__)
#define LOGLN(x) Serial.println(x)
#else
#define LOG(...) ((void)0)
#define LOGLN(x) ((void)0)
#endif

// -------------------------------------------------------------------------

#define PIXEL_COUNT (MATRIX_WIDTH * MATRIX_HEIGHT)

Adafruit_NeoPixel strip(PIXEL_COUNT, MATRIX_PIN, NEO_GRB + NEO_KHZ800);

uint16_t pixel_index(uint16_t row, uint16_t col) {
#if SERPENTINE
    const uint16_t c = (row & 1) ? (MATRIX_WIDTH - 1 - col) : col;
    return row * MATRIX_WIDTH + c;
#else
    return row * MATRIX_WIDTH + col;
#endif
}

void set_xy(uint16_t row, uint16_t col, uint8_t r, uint8_t g, uint8_t b) {
    if (row >= MATRIX_HEIGHT || col >= MATRIX_WIDTH) return;
    strip.setPixelColor(pixel_index(row, col),
                        Adafruit_NeoPixel::Color(r, g, b));
}

void hold(const char* what, uint32_t ms) {
    (void)what;  // unused when USE_SERIAL is 0
    LOGLN(what);
    strip.show();
    delay(ms);
    strip.clear();
    strip.show();
}

// Stage 1 — 3 pixels. Where does the chain start, and which way does it run?
// Bright red is index 0, dim red is index 1 (so you can see the direction),
// green is the last pixel of the first row.
void stage_start_and_direction() {
    strip.clear();
    strip.setPixelColor(0, Adafruit_NeoPixel::Color(LEVEL, 0, 0));
    strip.setPixelColor(1, Adafruit_NeoPixel::Color(LEVEL / 6, 0, 0));
    strip.setPixelColor(MATRIX_WIDTH - 1,
                        Adafruit_NeoPixel::Color(0, LEVEL, 0));
    hold("stage 1: BRIGHT RED=index 0, dim red=index 1, GREEN=index width-1",
         5000);
}

// Stage 2 — 6 pixels, and the one that answers the question. Lights the raw
// index at the start of each row: 0, W, 2W, ... Deliberately NOT using
// set_xy, because the point is to observe the panel's real wiring rather than
// to confirm an assumption.
//
//   all six on the SAME vertical edge  -> progressive
//   alternating left and right edges   -> serpentine
//   not on an edge / drifting sideways -> MATRIX_WIDTH is wrong
void stage_row_starts() {
    static const uint8_t colors[6][3] = {
        {LEVEL, 0, 0},     {0, LEVEL, 0},     {0, 0, LEVEL},
        {LEVEL, LEVEL, 0}, {0, LEVEL, LEVEL}, {LEVEL, 0, LEVEL},
    };
    strip.clear();
    for (uint16_t row = 0; row < MATRIX_HEIGHT; ++row) {
        const uint16_t index = row * MATRIX_WIDTH;
        if (index >= PIXEL_COUNT) break;
        strip.setPixelColor(index, Adafruit_NeoPixel::Color(
                                       colors[row % 6][0], colors[row % 6][1],
                                       colors[row % 6][2]));
    }
    hold("stage 2: raw row starts - same edge = progressive, "
         "alternating edges = serpentine",
         6000);
}

// Stage 3 — 1 pixel. Walks the whole chain so you can trace the physical
// path. The serial index lets you call out where it is at any moment.
void stage_walk() {
    LOGLN("stage 3: single pixel walking the chain");
    for (uint16_t i = 0; i < PIXEL_COUNT; ++i) {
        strip.clear();
        strip.setPixelColor(i, Adafruit_NeoPixel::Color(LEVEL, LEVEL, LEVEL));
        strip.show();
        if (i % MATRIX_WIDTH == 0) LOG("  index %u\n", i);
        delay(150);
    }
    strip.clear();
    strip.show();
}

// Stage 4 — MATRIX_HEIGHT pixels (6). Confirmation, not discovery: once
// SERPENTINE is set correctly this bar stays vertical and sweeps sideways.
// A tilted or wrapping bar means the mapping is still wrong.
void stage_column_sweep() {
    LOGLN("stage 4: vertical bar sweeping left to right");
    for (uint16_t col = 0; col < MATRIX_WIDTH; ++col) {
        strip.clear();
        for (uint16_t row = 0; row < MATRIX_HEIGHT; ++row) {
            set_xy(row, col, LEVEL, LEVEL, LEVEL);
        }
        strip.show();
        delay(300);
    }
    strip.clear();
    strip.show();
}

void setup() {
#if USE_SERIAL
    Serial.begin(115200);
    const uint32_t started = millis();
    while (!Serial && (millis() - started) < 2000) delay(10);

    LOGLN("");
    LOGLN("=== 6x10 matrix demo ===");
    LOG("build:    %s %s\n", __DATE__, __TIME__);
    LOG("pin:      GPIO %d\n", (int)MATRIX_PIN);
    LOG("geometry: %d x %d = %d pixels\n", (int)MATRIX_WIDTH,
        (int)MATRIX_HEIGHT, (int)PIXEL_COUNT);
    LOG("mapping:  %s\n", SERPENTINE ? "serpentine" : "progressive");
    LOG("budget:   %d lit max, ~%d mA\n", (int)MAX_LIT,
        (int)(MAX_LIT * 20 * LEVEL / 255));
#endif

    strip.begin();
    strip.clear();
    strip.show();
    LOGLN("strip.begin() returned");
}

void loop() {
    stage_start_and_direction();
    stage_row_starts();
    stage_walk();
    stage_column_sweep();
    LOGLN("--- cycle complete ---");
    delay(1500);
}
