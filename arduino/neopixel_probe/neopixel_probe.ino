// Standalone NeoPixel probe — no BLE, no enrollment, no project code.
//
// Point it at a known-good strip (e.g. the 4x8 FeatherWing, 32 LEDs) to prove
// the board, the library, and the wiring can drive WS2812s at all. If this
// lights the FeatherWing but not the 6x10 matrix, the matrix or its wiring is
// the fault. If it lights neither, the fault is on the board/library/level
// side and the panels are exonerated.
//
// Arduino IDE: board "XIAO_ESP32C3", USB CDC On Boot = Enabled,
// Library Manager: "Adafruit NeoPixel".

#include <Adafruit_NeoPixel.h>

// ---------------------------------------------------------------- settings

// D1 (GPIO 3) by default rather than D0: GPIO 2 is an ESP32-C3 strapping pin,
// and starting on a non-strapping pin removes that variable from the test.
// Once this works on D1, try D0 — if it works there too, strapping is not the
// problem; if it does not, it is.
#define PROBE_PIN D1

// 32 for the 4x8 FeatherWing, 60 for the Seeed 6x10 matrix.
#define PROBE_COUNT 32

// Single channel at this level: ~20 mA per lit LED, so 32 LEDs draw ~160 mA
// and 60 draw ~300 mA. Both are fine on USB. Do not raise this to full white
// unless you want to find out what a brownout looks like.
#define PROBE_LEVEL 64

// -------------------------------------------------------------------------

Adafruit_NeoPixel strip(PROBE_COUNT, PROBE_PIN, NEO_GRB + NEO_KHZ800);

void fill(uint8_t r, uint8_t g, uint8_t b) {
    for (uint16_t i = 0; i < PROBE_COUNT; ++i) {
        strip.setPixelColor(i, Adafruit_NeoPixel::Color(r, g, b));
    }
    strip.show();
}

void setup() {
    Serial.begin(115200);
    // Native USB enumerates after begin(); without this the banner is printed
    // into a port the host has not opened yet. Bounded so it cannot stall.
    const uint32_t started = millis();
    while (!Serial && (millis() - started) < 2000) delay(10);

    Serial.println();
    Serial.println("=== neopixel probe ===");
    Serial.printf("build: %s %s\n", __DATE__, __TIME__);
    Serial.printf("pin:   GPIO %d\n", (int)PROBE_PIN);
    Serial.printf("count: %d\n", (int)PROBE_COUNT);
    Serial.printf("level: %d/255 single channel\n", (int)PROBE_LEVEL);

    strip.begin();
    strip.clear();
    strip.show();
    Serial.println("strip.begin() returned; starting cycle");
}

void loop() {
    Serial.println("all RED");
    fill(PROBE_LEVEL, 0, 0);
    delay(2000);

    Serial.println("all GREEN");
    fill(0, PROBE_LEVEL, 0);
    delay(2000);

    Serial.println("all BLUE");
    fill(0, 0, PROBE_LEVEL);
    delay(2000);

    Serial.println("all OFF");
    fill(0, 0, 0);
    delay(2000);

    // Walk a single pixel down the chain. This is the useful one when the
    // panel half-works: the highest index that lights tells you exactly where
    // the chain stops, and nothing lighting at all separates "no data" from
    // "data arrives but the first LED is damaged".
    Serial.println("walking single pixel");
    for (uint16_t i = 0; i < PROBE_COUNT; ++i) {
        strip.clear();
        strip.setPixelColor(
            i, Adafruit_NeoPixel::Color(PROBE_LEVEL, PROBE_LEVEL, PROBE_LEVEL));
        strip.show();
        delay(120);
    }
    strip.clear();
    strip.show();
    Serial.println("cycle complete");
}
