#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <JPEGDEC.h>
#include <LittleFS.h>
#include <Wire.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include <vector>
#include <algorithm>

// =====================================================================
//  CONFIGURAZIONE — modifica qui
// =====================================================================

// Testo iniziale. Usa "\n" per andare a capo.
const char *INTRO_TEXT = "3 anni di\nTI AMO";

// Colore di ogni riga del testo iniziale, in formato 0xRRGGBB (come nei colori web).
// Se le righe sono più dei colori, le ultime usano l'ultimo colore.
const uint32_t INTRO_LINE_COLORS[] = {
  0xFFFFFF,  // riga 1: bianco
  0xB873FF,  // riga 2: viola chiaro, leggibile sul nero
};

// Dimensione del testo iniziale (1 = piccolo ... 4 = come "Hello World")
const uint8_t INTRO_TEXT_SIZE = 3;

// Per quanto resta il testo iniziale prima del carosello (ms).
// Un colpo sulla scheda lo salta subito. 0 = resta finché non dai un colpo.
const uint32_t INTRO_DURATION_MS = 0;

// Dopo quanto tempo fermi su una foto si torna al testo iniziale (ms). 0 = mai.
const uint32_t IDLE_RETURN_MS = 15000;

// Mostra l'indicatore della batteria sotto il testo iniziale
const bool SHOW_BATTERY_ON_INTRO = true;

// Forza del colpo per cambiare foto: quanti "g" di scossone servono.
// Più alto = serve un colpo più deciso. (Prendere in mano la scheda arriva a ~1 g.)
const float TAP_THRESHOLD_G = 1.8f;

// Forza del colpo per riaccendere la scheda quando dorme (in "g").
// Vale solo se il colpo è isolato, cioè se subito prima la scheda era tranquilla.
// (Prenderla in mano arriva a ~1.9 g, un colpo voluto sta di solito tra 2.5 e 8 g.)
const float WAKE_TAP_THRESHOLD_G = 2.5f;

// Un colpo forte almeno così la riaccende sempre, anche se si stava muovendo.
const float WAKE_STRONG_TAP_G = 4.0f;

// Dopo quanto tempo senza colpi la scheda si spegne (ms). 0 = mai.
const uint32_t SLEEP_AFTER_MS = 30000;

// Sotto questa tensione la batteria è quasi scarica: la scheda dorme
// e non si riaccende finché non la ricarichi.
const float BATTERY_EMPTY_V = 3.35f;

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
uint16_t hexTo565(uint32_t c) {
  return ((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c & 0xFF) >> 3);
}

// colors: un colore per riga (opzionale); se nullo usa `color` per tutte
int16_t drawMultiline(const char *text, int16_t centerY, uint8_t size, uint16_t color,
                      const uint32_t *colors = nullptr, int nColors = 0) {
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
  for (size_t i = 0; i < lines.size(); i++) {
    auto &line = lines[i];
    uint16_t c = colors && nColors ? hexTo565(colors[min((int)i, nColors - 1)]) : color;
    drawCentered(line.c_str(), y, size, c);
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
  const int16_t iconW = 20, iconH = 10, nubW = 2, gap = 5;

  char label[8];
  snprintf(label, sizeof(label), "%d%%", pct);

  int16_t x1, y1;
  uint16_t tw, th;
  gfx->setTextSize(1);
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
  gfx->setCursor(x + iconW + nubW + gap, y + 1);  // testo piccolo (8 px) allineato all'icona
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
  if (Wire.requestFrom((uint16_t)IMU_ADDR, len) != len) return false;
  for (size_t i = 0; i < len; i++) buf[i] = Wire.read();
  return true;
}

// Comando al sensore tramite il registro CTRL9 (protocollo del QMI8658)
bool imuCommand(uint8_t cmd) {
  uint8_t st = 0;
  imuWrite(0x0A, cmd);
  uint32_t t = millis();
  do { imuRead(0x2D, &st, 1); } while (!(st & 0x80) && millis() - t < 200);
  imuWrite(0x0A, 0x00);  // conferma
  t = millis();
  do { imuRead(0x2D, &st, 1); } while ((st & 0x80) && millis() - t < 200);
  return true;
}

// --- Memoria FIFO del sensore: registra i movimenti mentre il chip dorme ---

const uint8_t FIFO_CTRL_STREAM_128 = 0x0E;  // modalità stream, 128 campioni

void imuFifoStart() {
  imuWrite(0x08, 0x00);               // accelerometro spento durante la configurazione
  imuCommand(0x04);                   // svuota la FIFO
  imuWrite(0x14, FIFO_CTRL_STREAM_128);
  imuWrite(0x13, 32);                 // soglia (non usata, leggiamo a intervalli)
  imuWrite(0x08, 0x21);               // accelerometro acceso
}

void imuFifoStop() {
  imuWrite(0x08, 0x00);
  imuWrite(0x14, 0x00);               // FIFO disattivata
  imuCommand(0x04);
  imuWrite(0x08, 0x21);
}

// Legge i campioni accumulati (in g) e restituisce quanti sono
int imuFifoRead(float (*out)[3], int maxSamples) {
  uint8_t cnt[2];
  if (!imuRead(0x15, cnt, 2)) return 0;
  int bytes = 2 * (((cnt[1] & 0x03) << 8) | cnt[0]);
  int samples = min(bytes / 6, maxSamples);
  if (samples == 0) return 0;
  imuCommand(0x05);                   // modalità lettura FIFO
  static uint8_t buf[128 * 6];
  imuRead(0x17, buf, samples * 6);
  imuWrite(0x14, FIFO_CTRL_STREAM_128);  // esce dalla modalità lettura
  const float scale = 1.0f / 4096.0f;
  for (int i = 0; i < samples; i++) {
    for (int a = 0; a < 3; a++) {
      out[i][a] = (int16_t)(buf[i * 6 + a * 2] | (buf[i * 6 + a * 2 + 1] << 8)) * scale;
    }
  }
  return samples;
}

bool imuBegin() {
  Wire.setBufferSize(1024);  // per leggere la FIFO in un colpo solo
  Wire.begin(IMU_SDA, IMU_SCL, 400000);
  uint8_t who = 0;
  if (!imuRead(0x00, &who, 1) || who != 0x05) return false;
  imuWrite(0x60, 0xB0);  // reset software
  delay(20);
  imuWrite(0x02, 0x40);  // CTRL1: auto-incremento indirizzi, little endian
  imuWrite(0x03, 0x24);  // CTRL2: accelerometro ±8g, ~500 Hz
  imuWrite(0x08, 0x21);  // CTRL7: accelerometro acceso, segnale "dato pronto" spento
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
bool tapBaselineReady = false;  // false = riparti dalla posizione attuale

// Un colpo è uno scossone breve e brusco: confronto l'accelerazione attuale
// con la sua media lenta (che segue la gravità e i movimenti lenti).
bool detectTap() {
  static float bx = 0, by = 0, bz = 1;
  static uint32_t lastTap = 0;
  static float peak = 0;
  static uint32_t peakTime = 0;

  if (!imuOk) return false;
  float x, y, z;
  if (!imuReadAccel(x, y, z)) return false;

  if (!tapBaselineReady) { bx = x; by = y; bz = z; tapBaselineReady = true; }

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
//  Sfondo a fiorellini
// ---------------------------------------------------------------------

uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

// Generatore pseudo-casuale con seme fisso: i fiori sono sempre nella stessa posizione
uint32_t rngState;
uint32_t rnd(uint32_t n) {
  rngState = rngState * 1664525u + 1013904223u;
  return (rngState >> 8) % n;
}

struct Box { int16_t x0, y0, x1, y1; };

bool overlaps(int16_t cx, int16_t cy, int16_t r, const Box &b) {
  return cx + r > b.x0 && cx - r < b.x1 && cy + r > b.y0 && cy - r < b.y1;
}

void drawFlower(int16_t cx, int16_t cy, int16_t r, uint16_t petal, uint16_t center) {
  const int petals = 5;
  float a0 = rnd(628) / 100.0f;  // rotazione casuale
  int16_t pr = max(2, r * 45 / 100);
  for (int i = 0; i < petals; i++) {
    float a = a0 + i * 2 * PI / petals;
    gfx->fillCircle(cx + cosf(a) * r * 0.6f, cy + sinf(a) * r * 0.6f, pr, petal);
  }
  gfx->fillCircle(cx, cy, max(1, r * 30 / 100), center);
}

// Riempie lo schermo rotondo di fiorellini, lasciando libere le zone in `keep`
void drawFlowerBackground(const Box *keep, int nKeep) {
  const uint16_t petals[] = {
    rgb(255, 182, 193),  // rosa
    rgb(255, 255, 255),  // bianco
    rgb(200, 162, 255),  // lilla
    rgb(255, 120, 160),  // rosa acceso
    rgb(170, 210, 255),  // azzurro
  };
  const uint16_t centers[] = { rgb(255, 214, 0), rgb(255, 160, 60) };
  const int16_t cell = 24;

  rngState = 20231211;
  for (int16_t gy = 0; gy < 240; gy += cell) {
    for (int16_t gx = 0; gx < 240; gx += cell) {
      int16_t r = 5 + rnd(6);
      int16_t cx = gx + r + rnd(cell - r);
      int16_t cy = gy + r + rnd(cell - r);
      uint16_t petal = petals[rnd(5)];
      uint16_t center = centers[rnd(2)];
      if (rnd(100) < 10) continue;  // qualche buco, per non sembrare una griglia

      int16_t dx = cx - 120, dy = cy - 120;
      if (sqrtf(dx * dx + dy * dy) > 120) continue;  // centro fuori dallo schermo rotondo
      bool blocked = false;
      for (int i = 0; i < nKeep; i++) blocked |= overlaps(cx, cy, r + 3, keep[i]);
      if (blocked) continue;
      drawFlower(cx, cy, r, petal, center);
    }
  }
}

// Rettangolo occupato da un testo su più righe centrato su centerY
Box textBlockBox(const char *text, int16_t centerY, uint8_t size) {
  int lines = 1, len = 0, maxLen = 0;
  for (const char *c = text; *c; c++) {
    if (*c == '\n') { lines++; len = 0; } else if (++len > maxLen) maxLen = len;
  }
  const int16_t lineH = 8 * size + 8;
  int16_t w = maxLen * 6 * size, h = lines * lineH;
  int16_t top = centerY - h / 2;
  return { (int16_t)(120 - w / 2), top, (int16_t)(120 + w / 2), (int16_t)(top + h - 8) };
}

// ---------------------------------------------------------------------
//  Schermate
// ---------------------------------------------------------------------

const int16_t BATTERY_Y = 210;  // batteria in fondo allo schermo

void showIntro() {
  gfx->fillScreen(RGB565_BLACK);

  const int16_t textCenterY = 115;
  const int16_t margin = 8;
  Box text = textBlockBox(INTRO_TEXT, textCenterY, INTRO_TEXT_SIZE);
  Box keep[2] = {
    { (int16_t)(text.x0 - margin), (int16_t)(text.y0 - margin), (int16_t)(text.x1 + margin), (int16_t)(text.y1 + margin) },
    { 85, (int16_t)(BATTERY_Y - 6), 155, 240 },  // zona della batteria
  };
  drawFlowerBackground(keep, SHOW_BATTERY_ON_INTRO ? 2 : 1);

  drawMultiline(INTRO_TEXT, textCenterY, INTRO_TEXT_SIZE, RGB565_WHITE,
                INTRO_LINE_COLORS, sizeof(INTRO_LINE_COLORS) / sizeof(INTRO_LINE_COLORS[0]));
  if (SHOW_BATTERY_ON_INTRO) {
    drawBattery(voltageToPercent(readBatteryVoltage()), BATTERY_Y);
  }
}

// ---------------------------------------------------------------------
//  Spegnimento automatico (sonno leggero, risveglio con un colpo)
// ---------------------------------------------------------------------

uint32_t lastActivity = 0;

void displayPower(bool on) {
  if (on) {
    gfx->displayOn();
    delay(20);
    digitalWrite(LCD_BL, HIGH);
  } else {
    digitalWrite(LCD_BL, LOW);
    gfx->displayOff();
  }
}

// Distingue un colpo voluto dai movimenti accidentali (borsa, tasca, presa in mano).
// Riceve un campione ogni 2 ms: quanto si discosta dalla quiete, in g.
struct WakeFilter {
  static constexpr float BUSY_G = 0.8f;       // sopra questo valore la scheda "si muove"
  static constexpr int CALM_SAMPLES = 150;    // 300 ms di calma richiesti prima del colpo
  static constexpr int BURST_SAMPLES = 15;    // il picco deve arrivare entro 30 ms
  bool inBurst = false;
  int quiet = CALM_SAMPLES, calmBefore = 0, burstLen = 0;

  bool update(float dev) {
    if (dev >= BUSY_G) {
      if (!inBurst) { inBurst = true; calmBefore = quiet; burstLen = 0; }
      quiet = 0;
    } else {
      if (quiet < CALM_SAMPLES) quiet++;
      if (inBurst && quiet >= BURST_SAMPLES) inBurst = false;
    }
    if (inBurst) burstLen++;
    if (dev >= WAKE_STRONG_TAP_G) return true;
    return dev >= WAKE_TAP_THRESHOLD_G && calmBefore >= CALM_SAMPLES && burstLen <= BURST_SAMPLES;
  }
};

// Dorme finché non arriva un colpo deciso. Il sensore registra i movimenti nella
// sua memoria FIFO; il chip si sveglia 10 volte al secondo per pochi millisecondi,
// controlla i movimenti registrati e torna a dormire. Display spento.
void goToSleep() {
  Serial.println("Vado a dormire");
  Serial.flush();
  displayPower(false);
  gpio_hold_en((gpio_num_t)LCD_BL);  // tiene spenta la retroilluminazione durante il sonno

  imuFifoStart();
  static float samples[128][3];
  float bx = 0, by = 0, bz = 1;
  bool baseInit = false;
  int settle = 3;
  WakeFilter filter;
  uint32_t checks = 0;
  bool batteryEmpty = false;

  while (true) {
    // Batteria: controllo una volta al minuto
    if (checks++ % 600 == 0) batteryEmpty = readBatteryVoltage() < BATTERY_EMPTY_V;

    esp_sleep_enable_timer_wakeup(batteryEmpty ? 5ULL * 60 * 1000000 : 100000);
    esp_light_sleep_start();
    if (batteryEmpty) { checks = 0; continue; }

    int n = imuFifoRead(samples, 128);
    // I primi campioni dopo l'accensione del sensore non sono validi: li scarto
    if (settle > 0) { settle--; continue; }
    bool woke = false;
    float best = 0;
    for (int i = 0; i < n; i++) {
      float x = samples[i][0], y = samples[i][1], z = samples[i][2];
      if (!baseInit) { bx = x; by = y; bz = z; baseInit = true; }
      float dx = x - bx, dy = y - by, dz = z - bz;
      float dev = sqrtf(dx * dx + dy * dy + dz * dz);
      bx += 0.05f * dx; by += 0.05f * dy; bz += 0.05f * dz;
      if (dev > best) best = dev;
      if (filter.update(dev)) woke = true;
    }
    if (DEBUG_TAP && best > 0.25f) {
      Serial.printf("[sonno] %d campioni, scossone: %.2f g%s\n", n, best, woke ? "  -> SVEGLIA" : "");
      Serial.flush();
    }
    if (woke) break;
  }

  imuFifoStop();
  gpio_hold_dis((gpio_num_t)LCD_BL);
  Serial.println("Sveglia!");
  screen = Screen::Intro;
  showIntro();
  displayPower(true);
  tapBaselineReady = false;  // la scheda può aver cambiato posizione
  introStart = lastActivity = millis();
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
  introStart = lastActivity = millis();
}

void loop() {
  bool tap = detectTap();
  if (tap) lastActivity = millis();

  if (SLEEP_AFTER_MS > 0 && millis() - lastActivity >= SLEEP_AFTER_MS) {
    goToSleep();
    return;
  }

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
