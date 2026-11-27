#include "led.h"
#include "model.h"

// Common anode: a pin driven low lights its colour, so PWM duty is inverted.
static const uint8_t PIN_R = 22, PIN_G = 16, PIN_B = 17;
static const uint32_t PWM_HZ = 5000;

static uint32_t blinkStart = 0, blinkLen = 0;   // the current ledBlink pattern
static uint16_t blinkOn = 0, blinkPeriod = 1;
static uint8_t blinkRgb[3] = {0, 0, 0};

#if ESP_ARDUINO_VERSION_MAJOR >= 3
static void pwmAttach(uint8_t pin, uint8_t) { ledcAttach(pin, PWM_HZ, 8); }
static void pwmWrite(uint8_t pin, uint8_t, uint8_t duty) { ledcWrite(pin, duty); }
#else
// Channel 0 is the backlight (ui.cpp); the LED uses 1-3.
static void pwmAttach(uint8_t pin, uint8_t ch) { ledcSetup(ch, PWM_HZ, 8); ledcAttachPin(pin, ch); }
static void pwmWrite(uint8_t, uint8_t ch, uint8_t duty) { ledcWrite(ch, duty); }
#endif

// The eye sees PWM brightness far from linearly; squaring evens the steps out.
static uint8_t gamma8(uint16_t v) { return (uint8_t)((v * v) / 255); }

static void output(uint8_t r, uint8_t g, uint8_t b) {
  static int last = -1;
  const int key = (r << 16) | (g << 8) | b;
  if (key == last) return;
  last = key;
  pwmWrite(PIN_R, 1, 255 - gamma8(r));
  pwmWrite(PIN_G, 2, 255 - gamma8(g));
  pwmWrite(PIN_B, 3, 255 - gamma8(b));
}

void ledBegin() {
  // Off before PWM takes over, so it doesn't flash at boot.
  for (uint8_t p : {PIN_R, PIN_G, PIN_B}) { pinMode(p, OUTPUT); digitalWrite(p, HIGH); }
  pwmAttach(PIN_R, 1);
  pwmAttach(PIN_G, 2);
  pwmAttach(PIN_B, 3);
  output(0, 0, 0);
}

void ledBlink(uint8_t r, uint8_t g, uint8_t b, uint8_t times, uint16_t onMs, uint16_t offMs) {
  blinkRgb[0] = r; blinkRgb[1] = g; blinkRgb[2] = b;
  blinkOn = onMs;
  blinkPeriod = max<uint16_t>(onMs + offMs, 1);
  blinkLen = (uint32_t)times * blinkPeriod;
  blinkStart = millis();
}

// 0.15 .. 1 and back over period ms: a slow "breathing" pulse.
static float breathe(uint32_t period) {
  const float ph = (millis() % period) / (float)period;
  return 0.15f + 0.85f * (0.5f - 0.5f * cosf(ph * TWO_PI));
}

// Amber blinks, one per waiting printer (at most 5), then a pause.
static bool awaitingLit(uint8_t n) {
  n = min<uint8_t>(n, 5);
  const uint32_t BLINK = 400, ON = 180, PAUSE = 1400;
  const uint32_t t = millis() % (n * BLINK + PAUSE);
  return t < n * BLINK && t % BLINK < ON;
}

static uint32_t testUntil = 0;
static uint8_t testAwaiting = 0, testHms = 0;
static bool testOffline = false;

void ledTest(uint8_t awaiting, bool offline, uint32_t ms, uint8_t hms) {
  testAwaiting = awaiting;
  testHms = hms;
  testOffline = offline;
  testUntil = millis() + ms;
}

void ledTick(const LedInput &real) {
  LedInput in = real;
  if ((int32_t)(testUntil - millis()) > 0) {
    in.awaiting = max(in.awaiting, testAwaiting);
    in.hms = max(in.hms, testHms);
    in.offline = in.offline || testOffline;
  }
  const Settings &s = g_settings;
  if (s.led == LedMode::Off) { output(0, 0, 0); return; }

  const uint32_t since = millis() - blinkStart;
  if (since < blinkLen) {   // a burst or a clear's result, over everything else
    const bool lit = since % blinkPeriod < blinkOn;
    output(lit ? blinkRgb[0] : 0, lit ? blinkRgb[1] : 0, lit ? blinkRgb[2] : 0);
    return;
  }
  if (in.hms) {             // a printer needs looking at: before a plate to clear
    if (awaitingLit(in.hms)) output(255, 0, 0);
    else output(0, 0, 0);
    return;
  }
  if (in.awaiting) {        // full brightness, dimmed screen or not
    if (awaitingLit(in.awaiting)) output(255, 110, 0);
    else output(0, 0, 0);
    return;
  }
  if (in.offline && s.ledLevel) {   // can't reach Bambuddy: dim blue pulse at the level setting
    float level = s.ledLevel / 255.0f * 0.35f * breathe(4000);
    if (in.dimmed) level /= 3;
    output(0, 40 * level, 255 * level);
    return;
  }
  output(0, 0, 0);
}
