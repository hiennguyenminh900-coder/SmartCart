#pragma once
// Keep Wi-Fi settings from the working project in this local configuration.
#define WIFI_SSID "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"
#define BACKEND_URL "http://YOUR_PC_IPV4:3000"
#define CART_ID "CART01"
#define CART_API_KEY "YOUR_CART_API_KEY"
#define BANK_BIN "YOUR_BANK_BIN"
#define BANK_ACCOUNT "YOUR_BANK_ACCOUNT"
// Set measured raw counts per gram (negative is allowed), then type TARE
// on Serial with the EMPTY basket. Never auto-tare with goods on the scale.
constexpr float COUNTS_PER_GRAM = 976.5f;
// Temporary demo mode: set true after installing and calibrating HX711.
constexpr bool ENABLE_WEIGHT_CHECK = true;
constexpr int HX_DOUT = 32, HX_SCK = 33;
// External normally-open payment button: GPIO27 to GND; buzzer remains GPIO21.
constexpr int PAYMENT_BUTTON_PIN = 0;
constexpr uint32_t BUTTON_DEBOUNCE_MS = 40;
constexpr float MIN_TOLERANCE_G = 3.0f, REL_TOLERANCE = 0.0f;
constexpr float PRODUCT_WEIGHTS_G[5] = {100.0f, 100.0f, 100.0f, 100.0f, 2.0f};

