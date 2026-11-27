#include "settings.h"
#include <Preferences.h>

static Preferences prefs;
static Settings saved;

static const uint8_t LAYOUT = 1;   // bump when the stored fields change meaning

void settingsLoad() {
  prefs.begin("bbb", true);
  if (prefs.getUChar("layout", 0) == LAYOUT) {
    Settings s;
    s.brightness = prefs.getUChar("bright", s.brightness);
    s.rot = prefs.getUChar("rot", s.rot) & 3;
    s.dim = prefs.getUShort("dim", s.dim);
    s.off = prefs.getUShort("off", s.off);
    uint8_t led = prefs.getUChar("led", (uint8_t)s.led);
    s.led = led < LED_MODES ? (LedMode)led : LedMode::Status;
    s.ledLevel = prefs.getUChar("ledlvl", s.ledLevel);
    g_settings = s;
  }
  prefs.end();
  saved = g_settings;
}

void settingsSave() {
  if (g_settings == saved) return;
  const Settings &s = g_settings;
  prefs.begin("bbb", false);
  prefs.putUChar("layout", LAYOUT);
  prefs.putUChar("bright", s.brightness);
  prefs.putUChar("rot", s.rot);
  prefs.putUShort("dim", s.dim);
  prefs.putUShort("off", s.off);
  prefs.putUChar("led", (uint8_t)s.led);
  prefs.putUChar("ledlvl", s.ledLevel);
  prefs.end();
  saved = s;
}
