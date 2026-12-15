/**************************************************************************
  WEATHER BUTLER
  HC-SR04: VCC -> 5V, TRIG -> 25, ECHO -> divider -> 26, GND -> GND
  MS18 servo: signal -> 27, power -> 5V, ground -> common GND
  LILYGO T-Display (240 x 135), Open-Meteo NYC forecast
  FAR = sleeping; NEAR = greeting; CLOSE = forecast + umbrella
  Left button (GPIO 0) refreshes live weather.
  Serial commands: 1/2/3 = demo NO/MAYBE/YES; 4=snow, 5=clear night,
  6=fog, 7=storm; L = return to live data.
**************************************************************************/

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <TFT_eSPI.h>
#include <ESP32Servo.h>
// Keep Arduino_JSON last: avoids its typeof macro affecting ESP32 headers.
#include <Arduino_JSON.h>

// ------------------------- Configuration -------------------------
const char* ssid = "Columbia University";
const char* password = "";

const char* WEATHER_URL =
  "https://api.open-meteo.com/v1/forecast"
  "?latitude=40.7128&longitude=-74.0060"
  "&current=temperature_2m,weather_code,is_day"
  "&daily=precipitation_probability_max"
  "&temperature_unit=fahrenheit&timezone=America%2FNew_York"
  "&forecast_days=1";

const int TRIG_PIN = 25, ECHO_PIN = 26, SERVO_PIN = 27;
const int REFRESH_BUTTON = 0;
const int ANGLE_NO = 0, ANGLE_MAYBE = 90, ANGLE_YES = 180;
const int MAYBE_THRESHOLD = 30, YES_THRESHOLD = 60;
const float FAR_THRESHOLD = 50.0, CLOSE_THRESHOLD = 20.0;
const float HYSTERESIS = 3.0, SMOOTHING_FACTOR = 0.35;
const int REQUIRED_READINGS = 3;
const unsigned long SENSOR_INTERVAL = 100, FRAME_INTERVAL = 50;
const unsigned long REFRESH_INTERVAL = 10UL * 60UL * 1000UL;
const unsigned long RETRY_INTERVAL = 30000;
const unsigned long MAX_CACHE_AGE = 60UL * 60UL * 1000UL;

TFT_eSPI tft = TFT_eSPI();
TFT_eSprite canvas = TFT_eSprite(&tft);
Servo umbrellaServo;

enum ProximityState { FAR, NEAR, CLOSE };
ProximityState currentState = FAR, candidateState = FAR;
int candidateCount = 0, invalidReadings = 0;
float rawDistance = 150.0, smoothedDistance = 150.0;
bool firstReading = true;

// Weather cache: only changed after a valid API response.
struct WeatherData {
  float temperature;
  int probability;
  int code;
  bool isDay;
};
WeatherData liveWeather = {0, 0, 0, true};
WeatherData demoWeather = {0, 0, 0, true};
bool hasWeather = false, lastFetchFailed = false, demoMode = false;
bool refreshRequested = true, attemptedFetch = false;
unsigned long lastSuccess = 0, lastAttempt = 0, lastReconnect = 0;
unsigned long lastSensorRead = 0, lastFrame = 0, lastServoStep = 0;
int servoAngle = ANGLE_MAYBE;
bool lastButtonState = HIGH;
unsigned long lastButtonPress = 0;

// Explicit declarations keep Arduino's generated prototypes predictable.
float measureDistance();
void updateDistance();
ProximityState determineState();
void updateProximityState();
const char* stateName();
bool usableWeather();
WeatherData selectedWeather();
bool fetchWeather();
void serviceWeather();
void handleControls();
void setDemo(int probability, float temp, int code, bool isDay = true);
void updateServo();
void drawScreen();
void drawFarScreen();
void drawNearScreen();
void drawCloseScreen();
void drawWeatherIcon(int code, bool isDay, uint16_t panel);
void drawCloud(int x, int y, uint16_t color);
void drawSun(int x, int y);
const char* conditionName(int code, bool isDay);
void uiLabel(const String &s, int x, int y, uint16_t color, int font, int maxWidth = 230);

// ------------------------- Setup -------------------------
void setup() {
  Serial.begin(115200);
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  digitalWrite(TRIG_PIN, LOW);
  pinMode(REFRESH_BUTTON, INPUT_PULLUP);

  tft.init();
  tft.setRotation(1);
  tft.fillScreen(TFT_BLACK);
  canvas.setColorDepth(16);
  if (!canvas.createSprite(tft.width(), tft.height())) {
    Serial.println("Display buffer allocation failed");
    tft.setTextColor(TFT_RED, TFT_BLACK);
    tft.drawString("Display memory error", 5, 50, 2);
    while (true) delay(1000);
  }
  canvas.setTextDatum(MC_DATUM);

  umbrellaServo.attach(SERVO_PIN);
  umbrellaServo.write(ANGLE_MAYBE);

  // Start Wi-Fi without waiting in a blocking connection loop.
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid, password);
  lastReconnect = millis();
  Serial.println("Connecting to Wi-Fi...");
  Serial.println("Serial: 1=NO, 2=MAYBE, 3=YES, 4=snow, 5=night, 6=fog, 7=storm; L=live");
  drawScreen();
}

// ------------------------- Proximity -------------------------
float measureDistance() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);
  unsigned long duration = pulseIn(ECHO_PIN, HIGH, 30000);
  if (duration == 0) return -1;
  float distance = duration * 0.0343f / 2.0f;
  return (distance >= 2 && distance <= 400) ? distance : -1;
}

void updateDistance() {
  rawDistance = measureDistance();
  if (rawDistance < 0) {
    // A few missing echoes are normal. After three, assume nobody is near.
    if (invalidReadings < 3) invalidReadings++;
    if (invalidReadings >= 3) {
      smoothedDistance = 150.0;
      firstReading = true;
    }
    return;
  }
  invalidReadings = 0;
  if (firstReading) {
    smoothedDistance = rawDistance;
    firstReading = false;
  } else {
    smoothedDistance = smoothedDistance * (1.0f - SMOOTHING_FACTOR)
                     + rawDistance * SMOOTHING_FACTOR;
  }
}

ProximityState determineState() {
  switch (currentState) {
    case FAR:
      if (smoothedDistance < CLOSE_THRESHOLD - HYSTERESIS) return CLOSE;
      if (smoothedDistance < FAR_THRESHOLD - HYSTERESIS) return NEAR;
      return FAR;
    case NEAR:
      if (smoothedDistance > FAR_THRESHOLD + HYSTERESIS) return FAR;
      if (smoothedDistance < CLOSE_THRESHOLD - HYSTERESIS) return CLOSE;
      return NEAR;
    case CLOSE:
      if (smoothedDistance > FAR_THRESHOLD + HYSTERESIS) return FAR;
      if (smoothedDistance > CLOSE_THRESHOLD + HYSTERESIS) return NEAR;
      return CLOSE;
  }
  return FAR;
}

void updateProximityState() {
  // Ignore isolated invalid samples instead of counting them as confirmation.
  if (rawDistance < 0 && invalidReadings < 3) {
    candidateCount = 0;
    candidateState = currentState;
    return;
  }
  ProximityState next = determineState();
  if (next != candidateState) {
    candidateState = next;
    candidateCount = 1;
  } else if (candidateCount < REQUIRED_READINGS) {
    candidateCount++;
  }
  if (candidateCount >= REQUIRED_READINGS && currentState != candidateState) {
    currentState = candidateState;
    Serial.print("STATE CHANGED TO: ");
    Serial.println(stateName());
  }
}

const char* stateName() {
  switch (currentState) {
    case FAR: return "FAR";
    case NEAR: return "NEAR";
    case CLOSE: return "CLOSE";
  }
  return "UNKNOWN";
}

// ------------------------- Weather -------------------------
bool usableWeather() {
  return demoMode || (hasWeather && millis() - lastSuccess < MAX_CACHE_AGE);
}

WeatherData selectedWeather() {
  return demoMode ? demoWeather : liveWeather;
}

bool fetchWeather() {
  WiFiClientSecure client;
  // Classroom prototype only: HTTPS without certificate verification.
  // For a deployed device, configure a trusted root CA instead.
  client.setInsecure();
  HTTPClient http;
  http.setConnectTimeout(5000);
  http.setTimeout(5000);
  if (!http.begin(client, WEATHER_URL)) {
    Serial.println("HTTP initialization failed");
    return false;
  }
  int status = http.GET();
  Serial.printf("HTTP response: %d\n", status);
  if (status != HTTP_CODE_OK) {
    http.end();
    return false;
  }
  String response = http.getString();
  http.end();
  Serial.println(response);

  JSONVar json = JSON.parse(response);
  if (JSON.typeof(json) != "object") return false;
  JSONVar current = json["current"];
  JSONVar daily = json["daily"];
  if (JSON.typeof(current) != "object" || JSON.typeof(daily) != "object")
    return false;
  JSONVar temp = current["temperature_2m"];
  JSONVar code = current["weather_code"];
  JSONVar day = current["is_day"];
  JSONVar probabilities = daily["precipitation_probability_max"];
  if (JSON.typeof(temp) != "number" || JSON.typeof(code) != "number" ||
      JSON.typeof(day) != "number" || JSON.typeof(probabilities) != "array" ||
      probabilities.length() < 1) return false;
  JSONVar probability = probabilities[0];
  if (JSON.typeof(probability) != "number") return false;
  double p = (double)probability;
  double t = (double)temp;
  int weatherCode = (int)(double)code;
  if (!(p >= 0 && p <= 100 && t >= -150 && t <= 160)) return false;

  // Commit all values together. A failed request never replaces valid data.
  liveWeather = {(float)t, (int)p, weatherCode, ((int)(double)day != 0)};
  hasWeather = true;
  lastSuccess = millis();
  Serial.printf("Weather: %.1f F | max precip: %d%% | code: %d\n",
                liveWeather.temperature, liveWeather.probability, liveWeather.code);
  return true;
}

void serviceWeather() {
  if (demoMode) return;
  unsigned long now = millis();
  if (WiFi.status() != WL_CONNECTED) {
    if (now - lastReconnect >= RETRY_INTERVAL) {
      lastReconnect = now;
      WiFi.reconnect();
    }
    return;
  }

  // Fetch once after connecting; refresh periodically or on request.
  // A failed fetch retries after 30 seconds, not on every loop iteration.
  bool due = !attemptedFetch || refreshRequested ||
    (lastFetchFailed ? now - lastAttempt >= RETRY_INTERVAL
                     : now - lastSuccess >= REFRESH_INTERVAL);
  if (!due) return;
  refreshRequested = false;
  attemptedFetch = true;
  Serial.print("Wi-Fi connected. IP: ");
  Serial.println(WiFi.localIP());
  Serial.println("Requesting Open-Meteo...");
  lastFetchFailed = !fetchWeather();
  lastAttempt = millis();
  if (lastFetchFailed) Serial.println("Weather request failed; retry in 30 seconds.");
}

void setDemo(int probability, float temp, int code, bool isDay) {
  demoMode = true;
  demoWeather = {temp, probability, code, isDay};
  Serial.printf("DEMO: %d%% precipitation\n", probability);
}

void handleControls() {
  bool pressed = digitalRead(REFRESH_BUTTON);
  if (lastButtonState == HIGH && pressed == LOW && millis() - lastButtonPress >= 250) {
    lastButtonPress = millis();
    demoMode = false;
    refreshRequested = true;
    Serial.println("Manual live refresh requested");
  }
  lastButtonState = pressed;

  // Test all umbrella states without waiting for actual weather to change.
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '1') setDemo(10, 58, 0);
    else if (c == '2') setDemo(45, 51, 2);
    else if (c == '3') setDemo(85, 47, 63);
    else if (c == '4') setDemo(75, 28, 73);
    else if (c == '5') setDemo(10, 39, 0, false);
    else if (c == '6') setDemo(45, 44, 45);
    else if (c == '7') setDemo(95, 62, 95);
    else if (c == 'L' || c == 'l') {
      demoMode = false;
      refreshRequested = true;
      Serial.println("Returning to live weather");
    }
  }
}

// ------------------------- Servo -------------------------
void updateServo() {
  // Rest sideways unless a close viewer has valid weather data.
  int target = ANGLE_MAYBE;
  if (currentState == CLOSE && usableWeather()) {
    int p = selectedWeather().probability;
    if (p >= YES_THRESHOLD) target = ANGLE_YES;
    else if (p < MAYBE_THRESHOLD) target = ANGLE_NO;
  }
  // Non-blocking movement: sensor and animation continue during the sweep.
  if (servoAngle != target && millis() - lastServoStep >= 15) {
    lastServoStep = millis();
    int delta = target - servoAngle;
    servoAngle += constrain(delta, -2, 2);
    umbrellaServo.write(servoAngle);
    if (servoAngle == target) Serial.printf("Umbrella: %d degrees\n", target);
  }
}

// ------------------------- Visual design -------------------------
// All artwork is drawn into the same 240x135 sprite used in Step 4.
// No image assets, new libraries, or extra hardware are required.
uint16_t uiRgb(int r, int g, int b) {
  return tft.color565(r, g, b);
}

// Blend two RGB565 colors for gradients and soft animation.
uint16_t mixColor(uint16_t a, uint16_t b, float t) {
  t = constrain(t, 0.0f, 1.0f);
  int r = ((a >> 11) & 31) * (1-t) + ((b >> 11) & 31) * t + 0.5f;
  int g = ((a >> 5) & 63) * (1-t) + ((b >> 5) & 63) * t + 0.5f;
  int bl = (a & 31) * (1-t) + (b & 31) * t + 0.5f;
  return (r << 11) | (g << 5) | bl;
}

void uiGradient(uint16_t top, uint16_t bottom) {
  for (int y = 0; y < 135; y++) {
    canvas.drawFastHLine(0, y, 240, mixColor(top, bottom, y / 134.0f));
  }
}

// Center labels and fall back to smaller fonts if the text is too wide.
void uiLabel(const String &s, int x, int y, uint16_t color, int font, int maxWidth) {
  canvas.setTextDatum(MC_DATUM);
  canvas.setTextColor(color);
  while (font > 1 && canvas.textWidth(s, font) > maxWidth) font = (font == 4 ? 2 : 1);
  canvas.drawString(s, x, y, font);
}

// Small graphic used on the sleeping and greeting screens.
void faceHeader(uint16_t color) {
  uiLabel("WEATHER BUTLER", 120, 13, color, 2);
}

// Draw a smile/closed eye using a sampled parabola with rounded edges.
void curvedLine(int x, int y, int halfWidth, int dip, int thickness, uint16_t color) {
  for (int dx = -halfWidth; dx <= halfWidth; dx++) {
    float f = dx / (float)halfWidth;
    canvas.fillCircle(x + dx, y + (int)(dip * (1.0f-f*f)), thickness, color);
  }
}

void drawFarScreen() {
  float breath = 0.5f + 0.5f * sin(millis() / 850.0f);
  uint16_t top = uiRgb(10, 23, 42), bottom = uiRgb(3, 10, 23);
  uiGradient(top, bottom);
  uint16_t eye = mixColor(uiRgb(75, 125, 162), uiRgb(155, 218, 240), breath);
  faceHeader(uiRgb(147, 180, 207));

  int bob = (int)(2.0f * sin(millis()/850.0f));
  curvedLine(73, 53+bob, 20, 8, 2, eye);
  curvedLine(167, 53+bob, 20, 8, 2, eye);
  canvas.drawCircle(120, 78+bob, 5, eye);
  canvas.drawCircle(120, 78+bob, 4, eye);
  canvas.fillCircle(49, 77+bob, 2, uiRgb(65, 97, 125));
  canvas.fillCircle(191, 77+bob, 2, uiRgb(65, 97, 125));

  // Floating Zs fade as they drift upward, creating a continuous sleep animation.
  for (int i = 0; i < 3; i++) {
    float f = ((millis()/40 + i*12) % 36) / 36.0f;
    int x = 182 + i*14, y = 49 - (int)(f*23);
    uiLabel(i == 2 ? "Z" : "z", x, y,
          mixColor(eye, top, f*0.85f), i == 2 ? 2 : 1);
  }
  uiLabel("Come a little closer...", 120, 108, uiRgb(215, 231, 244), 2);
  canvas.fillRoundRect(90, 121, 60, 3, 1, uiRgb(44, 72, 95));
  int pulse = 10 + (int)(20*breath);
  canvas.fillRoundRect(120-pulse/2, 121, pulse, 3, 1, eye);
}

void drawNearScreen() {
  uint16_t top = uiRgb(25, 79, 99), bottom = uiRgb(10, 37, 58);
  uiGradient(top, bottom);
  faceHeader(uiRgb(186, 235, 240));
  uint16_t eyeWhite = uiRgb(238, 253, 255), pupil = uiRgb(16, 43, 62);
  bool blink = (millis() % 3700) < 150;
  int gaze = (int)(4 * sin(millis()/1100.0f));
  int bob = (int)(2 * sin(millis()/650.0f));
  for (int x = 76; x <= 164; x += 88) {
    if (blink) {
      canvas.fillRoundRect(x-17, 46+bob, 34, 5, 2, eyeWhite);
    } else {
      canvas.fillRoundRect(x-17, 28+bob, 34, 39, 17, eyeWhite);
      canvas.fillCircle(x+gaze, 48+bob, 8, pupil);
      canvas.fillCircle(x+gaze+2, 45+bob, 3, TFT_WHITE);
    }
    int cheekX = x + (x < 120 ? -22 : 22);
    canvas.fillRoundRect(cheekX-8, 70+bob, 16, 6, 3, uiRgb(229, 143, 161));
  }
  curvedLine(120, 71+bob, 13, 8, 2, uiRgb(165, 243, 252));
  uiLabel("Hello there!", 120, 94, TFT_WHITE, 4);
  uiLabel("Come closer for your forecast", 120, 115, uiRgb(205, 244, 247), 2);
  // Visual feedback for distance, not a change to the tested state machine.
  float progress = constrain((FAR_THRESHOLD-smoothedDistance) /
                              (FAR_THRESHOLD-CLOSE_THRESHOLD), 0.0f, 1.0f);
  canvas.fillRoundRect(85, 124, 70, 4, 2, uiRgb(49, 94, 113));
  int filled = (int)(70*progress);
  if (filled > 0) canvas.fillRect(85, 124, filled, 4, uiRgb(103, 232, 249));
}

// Weather code helpers: use current conditions for the icon, not rain probability.
bool snowCode(int c) { return (c >= 71 && c <= 77) || c == 85 || c == 86; }
bool stormCode(int c) { return c >= 95 && c <= 99; }
bool wetCode(int c) { return (c >= 51 && c <= 67) || (c >= 80 && c <= 82) || stormCode(c); }
bool fogCode(int c) { return c == 45 || c == 48; }

const char* conditionName(int code, bool isDay) {
  if (code == 0) return isDay ? "Clear sky" : "Clear night";
  if (code == 1) return "Mostly clear";
  if (code == 2) return "Partly cloudy";
  if (code == 3) return "Overcast";
  if (fogCode(code)) return "Fog";
  if (code == 56 || code == 57) return "Freezing drizzle";
  if (code == 66 || code == 67) return "Freezing rain";
  if (code >= 51 && code <= 55) return "Drizzle";
  if (stormCode(code)) return "Thunderstorm";
  if (snowCode(code)) return "Snow";
  if (wetCode(code)) return "Rain";
  return "Unknown";
}

// The dashboard has a condition-dependent palette. The recommendation
// color is kept separate so its meaning stays consistent in every palette.
void weatherPalette(int code, bool day, uint16_t &top, uint16_t &bottom,
                    uint16_t &panel, uint16_t &accent) {
  if (stormCode(code)) {
    top=uiRgb(54,42,82); bottom=uiRgb(16,19,43); panel=uiRgb(63,56,95); accent=uiRgb(211,184,255);
  } else if (snowCode(code)) {
    top=uiRgb(57,91,117); bottom=uiRgb(22,43,70); panel=uiRgb(66,103,130); accent=uiRgb(210,241,255);
  } else if (wetCode(code)) {
    top=uiRgb(27,63,94); bottom=uiRgb(11,28,53); panel=uiRgb(35,70,99); accent=uiRgb(105,222,251);
  } else if (fogCode(code) || code == 3) {
    top=uiRgb(58,76,88); bottom=uiRgb(22,38,54); panel=uiRgb(67,88,103); accent=uiRgb(209,235,240);
  } else if (!day) {
    top=uiRgb(28,38,78); bottom=uiRgb(8,15,39); panel=uiRgb(38,50,91); accent=uiRgb(199,218,255);
  } else {
    top=uiRgb(33,105,136); bottom=uiRgb(14,47,73); panel=uiRgb(40,118,145); accent=uiRgb(255,224,137);
  }
}

void drawCloud(int x, int y, uint16_t color) {
  // Soft two-tone cloud made from overlapping rounded primitives.
  uint16_t shadow = mixColor(color, uiRgb(68, 100, 138), 0.35f);
  canvas.fillRoundRect(x-27, y-2, 55, 20, 10, shadow);
  canvas.fillCircle(x-15, y, 12, color);
  canvas.fillCircle(x+1, y-7, 16, color);
  canvas.fillCircle(x+18, y+1, 11, color);
  canvas.fillRoundRect(x-27, y, 55, 13, 6, color);
}

void drawSun(int x, int y) {
  float phase = (millis()%10000) * (2.0f*PI/10000.0f);
  uint16_t yellow = uiRgb(255, 215, 100);
  canvas.fillCircle(x, y, 18, uiRgb(234, 164, 72));
  for (int i=0; i<8; i++) {
    float a=phase+i*PI/4;
    int x1=x+cos(a)*21, y1=y+sin(a)*21;
    int x2=x+cos(a)*25, y2=y+sin(a)*25;
    canvas.drawLine(x1,y1,x2,y2,yellow);
    canvas.fillCircle(x2,y2,1,yellow);
  }
  canvas.fillCircle(x,y,14,yellow);
  canvas.fillCircle(x-4,y-4,5,uiRgb(255,235,157));
}

// Draw animated current-weather artwork inside the left card.
// Card is x=8..100, y=23..100; leave room for the caption at y=92.
void drawWeatherIcon(int code, bool isDay, uint16_t panel) {
  int drift = (int)(3*sin(millis()/900.0f));
  uint16_t cloud = uiRgb(226, 237, 247);
  bool wet=wetCode(code), snow=snowCode(code), storm=stormCode(code);
  if (code >= 0 && code <= 2) {
    int x = code == 0 ? 54 : 40, y = code == 0 ? 55 : 49;
    if (isDay) drawSun(x,y);
    else {
      // Twinkling stars and a crescent moon.
      for (int i=0;i<6;i++) {
        int sx=18+(i*31)%71, sy=29+(i*17)%49;
        float glow=0.5f+0.5f*sin(millis()/400.0f+i*2);
        uint16_t star=mixColor(panel,TFT_WHITE,glow);
        canvas.drawPixel(sx,sy,star);
        if (i%2==0 && glow>0.6f) {
          canvas.drawFastHLine(sx-1,sy,3,star);
          canvas.drawFastVLine(sx,sy-1,3,star);
        }
      }
      canvas.fillCircle(x,y,17,uiRgb(241,237,199));
      canvas.fillCircle(x+8,y-5,15,panel);
    }
    if (code != 0) drawCloud(62+drift,64,cloud);
  } else if (fogCode(code)) {
    // Drifting fog bands.
    drawCloud(54+drift,46,uiRgb(190,211,224));
    for (int i=0;i<4;i++) {
      int x=20+(int)(5*sin(millis()/650.0f+i));
      canvas.fillRoundRect(x,61+i*6,57+(i%2)*6,2,1,uiRgb(195,222,232));
    }
  } else if (code == 3 || wet || snow) {
    // Moving rain/snow behind the cloud keeps the edge of the cloud crisp.
    if (wet || snow) {
      for (int i=0;i<5;i++) {
        int x=25+i*13;
        int y=59+(millis()/(snow?120:55)+i*5)%20;
        if (snow) {
          x+=(int)(3*sin(millis()/500.0f+i));
          canvas.drawFastHLine(x-2,y,5,TFT_WHITE);
          canvas.drawFastVLine(x,y-2,5,TFT_WHITE);
        } else {
          uint16_t drop=uiRgb(90,205,255);
          canvas.drawLine(x,y,x-3,y+5,drop);
          canvas.drawLine(x+1,y,x-2,y+5,drop);
        }
      }
    }
    drawCloud(54+drift,48,storm?uiRgb(180,187,214):cloud);
    // Short, gentle lightning flash inside the weather illustration only.
    if (storm && millis()%2400 < 400) {
      canvas.fillTriangle(57,54,69,54,57,68,TFT_YELLOW);
      canvas.fillTriangle(57,65,66,65,51,82,TFT_YELLOW);
    }
  } else {
    uiLabel("?",54,55,TFT_WHITE,4);
  }
}

void drawCloseScreen() {
  uint16_t top,bottom,panel,accent;
  bool valid=usableWeather();
  WeatherData w=selectedWeather();
  weatherPalette(valid?w.code:3, valid?w.isDay:true,top,bottom,panel,accent);
  uiGradient(top,bottom);

  // Header clearly distinguishes live, cached and simulated data.
  canvas.setTextDatum(TL_DATUM);
  canvas.setTextColor(uiRgb(214,238,248));
  canvas.drawString("NYC / TODAY",9,4,2);
  const char* source = demoMode ? "DEMO" : !valid ? "WAIT" :
    (lastFetchFailed || WiFi.status()!=WL_CONNECTED) ? "CACHED" : "LIVE";
  uint16_t sourceColor = demoMode ? uiRgb(255,217,128) : !valid ? TFT_LIGHTGREY :
    (lastFetchFailed || WiFi.status()!=WL_CONNECTED) ? uiRgb(255,217,128) : uiRgb(143,245,193);
  int sourceWidth=canvas.textWidth(source,1);
  canvas.fillCircle(229-sourceWidth-8,11,3,sourceColor);
  canvas.setTextDatum(TR_DATUM);
  canvas.setTextColor(sourceColor);
  canvas.drawString(source,231,7,1);

  if (!valid) {
    // Never present missing data as a 0% forecast.
    canvas.fillRoundRect(8,24,224,77,9,panel);
    int dot=(millis()/220)%3;
    for (int i=0;i<3;i++) canvas.fillCircle(106+i*14,43,3,i==dot?TFT_WHITE:accent);
    uiLabel("Weather unavailable",120,64,TFT_WHITE,2);
    uiLabel(WiFi.status()==WL_CONNECTED?"Waiting for forecast":"Connecting to Wi-Fi",120,84,accent,2);
    uiLabel("Left button: retry",120,119,TFT_WHITE,2);
    return;
  }

  // Left card: animated current conditions, isolated from the numbers.
  canvas.fillRoundRect(8,23,93,78,9,panel);
  drawWeatherIcon(w.code,w.isDay,panel);
  uiLabel(conditionName(w.code,w.isDay),54,92,TFT_WHITE,1,89);

  // Right card: current temperature and maximum probability for today.
  // Use a separate small degree circle rather than relying on a Unicode font.
  String number=String(w.temperature,0);
  int font=4;
  if (canvas.textWidth(number,4)>85) font=2;
  int nWidth=canvas.textWidth(number,font);
  int x=110+(122-nWidth-22)/2;
  canvas.setTextDatum(TL_DATUM);
  canvas.setTextColor(TFT_WHITE);
  canvas.drawString(number,x,25,font);
  canvas.drawCircle(x+nWidth+4,31,2,TFT_WHITE);
  canvas.drawString("F",x+nWidth+9,29,2);
  uiLabel("TODAY'S MAX PRECIP.",171,65,uiRgb(218,239,248),1,122);
  uiLabel(String(w.probability)+"%",171,80,TFT_WHITE,2,122);

  // A thin gauge includes markers at the actual recommendation boundaries.
  canvas.fillRoundRect(110,94,120,5,2,mixColor(panel,TFT_WHITE,0.20f));
  int fillWidth=constrain(w.probability,0,100)*120/100;
  if (fillWidth>0) canvas.fillRect(110,94,fillWidth,5,accent);
  canvas.drawFastVLine(110+120*MAYBE_THRESHOLD/100,93,7,TFT_WHITE);
  canvas.drawFastVLine(110+120*YES_THRESHOLD/100,93,7,TFT_WHITE);

  // The recommendation is deliberately the largest full-width UI element.
  uint16_t banner;
  const char* recommendation;
  if (w.probability>=YES_THRESHOLD) {
    banner=uiRgb(32,87,170); recommendation="BRING AN UMBRELLA";
  } else if (w.probability>=MAYBE_THRESHOLD) {
    banner=uiRgb(141,87,24); recommendation="MAYBE BRING ONE";
  } else {
    banner=uiRgb(24,110,77); recommendation="NO UMBRELLA";
  }
  canvas.fillRoundRect(8,107,224,24,6,banner);
  // Simple umbrella silhouette, white for contrast on every banner.
  canvas.fillCircle(23,117,7,TFT_WHITE);
  canvas.fillRect(15,118,17,8,banner);
  canvas.drawFastVLine(23,117,10,TFT_WHITE);
  canvas.drawFastHLine(23,126,4,TFT_WHITE);
  canvas.drawFastVLine(26,124,3,TFT_WHITE);
  uiLabel(recommendation,132,119,TFT_WHITE,2,192);
}

void drawScreen() {
  switch (currentState) {
    case FAR: drawFarScreen(); break;
    case NEAR: drawNearScreen(); break;
    case CLOSE: drawCloseScreen(); break;
  }
  canvas.pushSprite(0,0);
}

// ------------------------- Main loop -------------------------
void loop() {
  handleControls();
  unsigned long now = millis();
  if (now - lastSensorRead >= SENSOR_INTERVAL) {
    lastSensorRead = now;
    updateDistance();
    updateProximityState();
    Serial.printf("Raw: %.1f | Smoothed: %.1f | State: %s\n",
                  rawDistance, smoothedDistance, stateName());
  }
  updateServo();
  if (now - lastFrame >= FRAME_INTERVAL) {
    lastFrame = now;
    drawScreen();
  }
  // A synchronous HTTP transaction can briefly pause the other updates.
  // It is not triggered by every proximity change.
  serviceWeather();
  delay(1);
}
