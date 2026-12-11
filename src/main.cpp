#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <JPEGDEC.h>
#include <LittleFS.h>
#include <Wire.h>
#include <vector>
#include <algorithm>

// =====================================================================
//  CONFIGURAZIONE — modifica qui
// =====================================================================

// Testo iniziale. Usa "\n" per andare a capo.
const char *INTRO_TEXT = "Hello\nWorld!";

// Dimensione del testo iniziale (1 = piccolo ... 4 = come "Hello World")
const uint8_t INTRO_TEXT_SIZE = 4;

// Per quanto resta il testo iniziale prima del carosello (ms).
// Un colpo sulla scheda lo salta subito. 0 = resta finché non dai un colpo.
const uint32_t INTRO_DURATION_MS = 0;

// Dopo quanto tempo fermi su una foto si torna al testo iniziale (ms). 0 = mai.
const uint32_t IDLE_RETURN_MS = 15000;

// Mostra l'indicatore della batteria sotto il testo iniziale
const bool SHOW_BATTERY_ON_INTRO = true;

// Sensibilità del colpo: quanti "g" di scossone servono. Più basso = più sensibile.
const float TAP_THRESHOLD_G = 0.8f;

// Pausa minima tra due colpi (ms), evita doppi scatti
const uint32_t TAP_COOLDOWN_MS = 400;

// Stampa sul monitor seriale l'intensità dei colpi (utile per tarare la sensibilità)
const bool DEBUG_TAP = true;

// =====================================================================

// Pin del display GC9A01
#define LCD_DC   8
#define LCD_CS   9
#define LCD_SCK  10
#define LCD_MOSI 11
#define LCD_RST  12
#define LCD_BL   40

// Batteria: partitore 1:3 su GPIO1
#define BAT_ADC_PIN  1
#define BAT_DIVIDER  3.0f

// Sensore di movimento QMI8658 (I2C)
#define IMU_SDA  6
#define IMU_SCL  7
#define IMU_ADDR 0x6B

Arduino_DataBus *bus = new Arduino_ESP32SPI(LCD_DC, LCD_CS, LCD_SCK, LCD_MOSI, GFX_NOT_DEFINED);
Arduino_GFX *gfx = new Arduino_GC9A01(bus, LCD_RST, 0 /* rotazione */, true /* IPS */);

JPEGDEC jpeg;
std::vector<String> images;
int currentImage = 0;

enum class Screen { Intro, Carousel };
Screen screen = Screen::Intro;
uint32_t introStart = 0;
uint32_t lastImageChange = 0;

// ---------------------------------------------------------------------
//  Testo
// ---------------------------------------------------------------------

void drawCentered(const char *text, int16_t y, uint8_t size, uint16_t color) {
  int16_t x1, y1;
  uint16_t w, h;
  gfx->setTextSize(size);
  gfx->getTextBounds(text, 0, 0, &x1, &y1, &w, &h);
  gfx->setTextColor(color);
  gfx->setCursor((gfx->width() - w) / 2, y);
  gfx->print(text);
}

// Disegna un testo su più righe, centrato orizzontalmente e verticalmente
// attorno a centerY. Restituisce la y sotto l'ultima riga.
int16_t drawMultiline(const char *text, int16_t centerY, uint8_t size, uint16_t color) {
  std::vector<String> lines;
  String s(text);
  int start = 0;
  while (true) {
    int nl = s.indexOf('\n', start);
    lines.push_back(nl < 0 ? s.substring(start) : s.substring(start, nl));
    if (nl < 0) break;
    start = nl + 1;
  }
  const int16_t lineH = 8 * size + 8;  // font base alto 8 px + interlinea
  int16_t y = centerY - (lines.size() * lineH) / 2;
  for (auto &line : lines) {
    drawCentered(line.c_str(), y, size, color);
    y += lineH;
  }
  return y;
}

// ---------------------------------------------------------------------
//  Batteria
// ---------------------------------------------------------------------

float readBatteryVoltage() {
  uint32_t sum = 0;
  const int samples = 32;
  for (int i = 0; i < samples; i++) {
    sum += analogReadMilliVolts(BAT_ADC_PIN);
    delayMicroseconds(500);
  }
  return (sum / (float)samples) * BAT_DIVIDER / 1000.0f;
}

int voltageToPercent(float v) {
  static const float volts[]   = {3.30, 3.50, 3.60, 3.70, 3.75, 3.80, 3.85, 3.95, 4.05, 4.15, 4.20};
  static const int   percent[] = {   0,    5,   10,   20,   30,   40,   50,   65,   80,   95,  100};
  const int n = sizeof(volts) / sizeof(volts[0]);
  if (v <= volts[0]) return 0;
  if (v >= volts[n - 1]) return 100;
  for (int i = 1; i < n; i++) {
    if (v < volts[i]) {
      float t = (v - volts[i - 1]) / (volts[i] - volts[i - 1]);
      return percent[i - 1] + t * (percent[i] - percent[i - 1]);
    }
  }
  return 100;
}

void drawBattery(int pct, int16_t y) {
  const int16_t iconW = 32, iconH = 16, nubW = 3, gap = 8;

  char label[8];
  snprintf(label, sizeof(label), "%d%%", pct);

  int16_t x1, y1;
  uint16_t tw, th;
  gfx->setTextSize(2);
  gfx->getTextBounds("100%", 0, 0, &x1, &y1, &tw, &th);

  int16_t totalW = iconW + nubW + gap + tw;
  int16_t x = (gfx->width() - totalW) / 2;

  gfx->fillRect(x - 2, y - 2, totalW + 4, iconH + 4, RGB565_BLACK);

  uint16_t color = pct > 50 ? RGB565_GREEN : (pct > 20 ? RGB565_YELLOW : RGB565_RED);
  gfx->drawRect(x, y, iconW, iconH, RGB565_WHITE);
  gfx->fillRect(x + iconW, y + iconH / 4, nubW, iconH / 2, RGB565_WHITE);
  int16_t fillW = (iconW - 4) * pct / 100;
  if (fillW > 0) gfx->fillRect(x + 2, y + 2, fillW, iconH - 4, color);

  gfx->setTextColor(RGB565_WHITE);
  gfx->setCursor(x + iconW + nubW + gap, y + 1);
  gfx->print(label);
}

// ---------------------------------------------------------------------
//  Sensore di movimento (QMI8658) e rilevamento del colpo
// ---------------------------------------------------------------------

bool imuWrite(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(IMU_ADDR);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool imuRead(uint8_t reg, uint8_t *buf, size_t len) {
  Wire.beginTransmission(IMU_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)IMU_ADDR, (uint8_t)len) != len) return false;
  for (size_t i = 0; i < len; i++) buf[i] = Wire.read();
  return true;
}

bool imuBegin() {
  Wire.begin(IMU_SDA, IMU_SCL, 400000);
  uint8_t who = 0;
  if (!imuRead(0x00, &who, 1) || who != 0x05) return false;
  imuWrite(0x60, 0xB0);  // reset software
  delay(20);
  imuWrite(0x02, 0x40);  // CTRL1: auto-incremento indirizzi, little endian
  imuWrite(0x03, 0x24);  // CTRL2: accelerometro ±8g, ~500 Hz
  imuWrite(0x08, 0x01);  // CTRL7: abilita solo l'accelerometro
  delay(20);
  return true;
}

// Accelerazione in g
bool imuReadAccel(float &x, float &y, float &z) {
  uint8_t b[6];
  if (!imuRead(0x35, b, 6)) return false;
  const float scale = 1.0f / 4096.0f;  // ±8g -> 4096 LSB/g
  x = (int16_t)(b[0] | (b[1] << 8)) * scale;
  y = (int16_t)(b[2] | (b[3] << 8)) * scale;
  z = (int16_t)(b[4] | (b[5] << 8)) * scale;
  return true;
}

bool imuOk = false;

// Un colpo è uno scossone breve e brusco: confronto l'accelerazione attuale
// con la sua media lenta (che segue la gravità e i movimenti lenti).
bool detectTap() {
  static float bx = 0, by = 0, bz = 1;
  static bool init = false;
  static uint32_t lastTap = 0;
  static float peak = 0;
  static uint32_t peakTime = 0;

  if (!imuOk) return false;
  float x, y, z;
  if (!imuReadAccel(x, y, z)) return false;

  if (!init) { bx = x; by = y; bz = z; init = true; }

  float dx = x - bx, dy = y - by, dz = z - bz;
  float dev = sqrtf(dx * dx + dy * dy + dz * dz);

  const float alpha = 0.05f;
  bx += alpha * dx; by += alpha * dy; bz += alpha * dz;

  uint32_t now = millis();

  if (DEBUG_TAP) {
    if (dev > peak) { peak = dev; peakTime = now; }
    if (peak > 0.25f && now - peakTime > 150) {
      Serial.printf("scossone: %.2f g%s\n", peak, peak >= TAP_THRESHOLD_G ? "  -> COLPO" : "");
      peak = 0;
    }
  }

  if (dev >= TAP_THRESHOLD_G && now - lastTap > TAP_COOLDOWN_MS) {
    lastTap = now;
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------
//  Immagini (JPEG nel filesystem LittleFS)
// ---------------------------------------------------------------------

File jpegFile;

void *jpegOpen(const char *name, int32_t *size) {
  jpegFile = LittleFS.open(name, "r");
  if (!jpegFile) return nullptr;
  *size = jpegFile.size();
  return &jpegFile;
}
void jpegClose(void *handle) {
  if (jpegFile) jpegFile.close();
}
int32_t jpegRead(JPEGFILE *f, uint8_t *buf, int32_t len) {
  return ((File *)f->fHandle)->read(buf, len);
}
int32_t jpegSeek(JPEGFILE *f, int32_t pos) {
  return ((File *)f->fHandle)->seek(pos);
}

int16_t imgOffX = 0, imgOffY = 0;

int jpegDraw(JPEGDRAW *d) {
  gfx->draw16bitRGBBitmap(d->x + imgOffX, d->y + imgOffY, d->pPixels, d->iWidth, d->iHeight);
  return 1;
}

void loadImageList() {
  images.clear();
  File root = LittleFS.open("/");
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    String name = f.name();
    String lower = name;
    lower.toLowerCase();
    if (!f.isDirectory() && (lower.endsWith(".jpg") || lower.endsWith(".jpeg"))) {
      images.push_back("/" + name);
    }
  }
  std::sort(images.begin(), images.end());
  Serial.printf("Trovate %d immagini\n", (int)images.size());
}

void showImage(int index) {
  gfx->fillScreen(RGB565_BLACK);
  if (images.empty()) {
    drawMultiline("Nessuna\nimmagine", 120, 2, RGB565_WHITE);
    return;
  }
  const char *path = images[index].c_str();
  if (!jpeg.open(path, jpegOpen, jpegClose, jpegRead, jpegSeek, jpegDraw)) {
    Serial.printf("Impossibile aprire %s\n", path);
    drawMultiline("Errore\nimmagine", 120, 2, RGB565_RED);
    return;
  }
  // Centra le immagini più piccole dello schermo
  imgOffX = (gfx->width() - jpeg.getWidth()) / 2;
  imgOffY = (gfx->height() - jpeg.getHeight()) / 2;
  if (imgOffX < 0) imgOffX = 0;
  if (imgOffY < 0) imgOffY = 0;
  jpeg.setPixelType(RGB565_LITTLE_ENDIAN);
  jpeg.decode(0, 0, 0);
  jpeg.close();
  Serial.printf("Immagine %d/%d: %s\n", index + 1, (int)images.size(), path);
}

// ---------------------------------------------------------------------
//  Schermate
// ---------------------------------------------------------------------

void showIntro() {
  gfx->fillScreen(RGB565_BLACK);
  gfx->drawCircle(120, 120, 118, RGB565_CYAN);
  gfx->drawCircle(120, 120, 116, RGB565_CYAN);
  int16_t bottom = drawMultiline(INTRO_TEXT, SHOW_BATTERY_ON_INTRO ? 105 : 120, INTRO_TEXT_SIZE, RGB565_WHITE);
  if (SHOW_BATTERY_ON_INTRO) {
    drawBattery(voltageToPercent(readBatteryVoltage()), bottom + 12);
  }
}

void setup() {
  Serial.begin(115200);

  pinMode(LCD_BL, OUTPUT);
  digitalWrite(LCD_BL, HIGH);

  analogReadResolution(12);
  analogSetPinAttenuation(BAT_ADC_PIN, ADC_11db);

  if (!gfx->begin()) Serial.println("Errore inizializzazione display");

  imuOk = imuBegin();
  Serial.println(imuOk ? "Sensore di movimento OK" : "Sensore di movimento NON trovato");

  if (!LittleFS.begin(true)) Serial.println("Errore filesystem");
  loadImageList();

  showIntro();
  introStart = millis();
}

void loop() {
  bool tap = detectTap();

  if (screen == Screen::Intro) {
    bool timeUp = INTRO_DURATION_MS > 0 && millis() - introStart >= INTRO_DURATION_MS;
    if (tap || timeUp) {
      screen = Screen::Carousel;
      currentImage = 0;
      showImage(currentImage);
      lastImageChange = millis();
    }
  } else if (tap && !images.empty()) {
    currentImage = (currentImage + 1) % images.size();
    showImage(currentImage);
    lastImageChange = millis();
  } else if (IDLE_RETURN_MS > 0 && millis() - lastImageChange >= IDLE_RETURN_MS) {
    // Nessun colpo per un po': torna al testo iniziale
    screen = Screen::Intro;
    showIntro();
    introStart = millis();
  }

  delay(2);  // ~500 letture al secondo
}
