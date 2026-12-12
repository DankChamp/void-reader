// ==========================================
//     VOID READER v3  -  desk-robot edition
// ==========================================
//  * Idle for IDLE_MS  -> full-screen animated face
//  * Any button press  -> face goes away (press is swallowed)
//  * No String objects, no big static buffers: lists and the
//    audio ring buffer only exist while they are needed.

#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>
#include <string.h>
#include <strings.h>

#include "BluetoothA2DPSource.h"
#include "AudioFileSourceSD.h"
#include "AudioGeneratorMP3.h"
#include "AudioOutput.h"

// ------------------------------------------
//  Hardware
// ------------------------------------------
#define OLED_ADDR 0x3C
Adafruit_SSD1306 oled(128, 64, &Wire, -1, 400000UL, 400000UL);

#define SD_CS   13
#define SD_SCK  18
#define SD_MISO 19
#define SD_MOSI 23

#define BTN_NEXT   32
#define BTN_SELECT 33

// ------------------------------------------
//  Settings
// ------------------------------------------
#define IDLE_MS   10000UL   // idle time before the face appears
#define MAX_ITEMS 40        // max books / tracks listed
#define POOL_SIZE 2048      // bytes for all listed file paths
#define PATH_LEN  64        // max path length (incl. NUL)
#define MAX_WORD  100

static const char AP_NAME[] = "VOID-READER";
static const char AP_PASS[] = "voidreader";

static const uint16_t speeds[] = {200, 350, 500, 700, 900, 1200};
#define N_SPEEDS (sizeof(speeds) / sizeof(speeds[0]))

// ------------------------------------------
//  Globals
// ------------------------------------------
enum Mode : uint8_t { HOME, READER, WIFI_MANAGER, MUSIC };

static Mode mode = HOME;
static uint8_t selected = 0;
static uint8_t speedIndex = 2;
static uint8_t musicIndex = 0;

static bool paused = false;
static bool musicPaused = false;
static bool finished = false;
static bool dirty = true;    // screen needs redraw
static bool faceOn = false;  // idle face is showing

static uint32_t wordTimer = 0;
static uint32_t lastInput = 0;

static File book;
static char curWord[MAX_WORD + 1];
static uint8_t wordLen = 0;

// Types are declared before any function: the Arduino IDE inserts
// auto-generated prototypes above the first function.
struct Key {
  bool raw = HIGH;
  bool stable = HIGH;
  uint32_t changed = 0;
};

typedef const char *(*ItemFn)(uint8_t);

static inline void go(Mode m) {
  mode = m;
  dirty = true;
}

// ------------------------------------------
//  Button debounce
// ------------------------------------------
static Key nextKey, selectKey;

static bool pressed(int pin, Key &k) {
  bool r = digitalRead(pin);

  if (r != k.raw) {
    k.raw = r;
    k.changed = millis();
  }

  if (millis() - k.changed > 35 && r != k.stable) {
    k.stable = r;
    return r == LOW;
  }

  return false;
}

// ------------------------------------------
//  File list (one shared pool, allocated on demand)
// ------------------------------------------
static char *pool = nullptr;
static uint16_t offs[MAX_ITEMS];
static uint16_t poolUsed = 0;
static uint8_t itemCount = 0;

static bool listBegin() {
  if (!pool) pool = (char *)malloc(POOL_SIZE);
  itemCount = 0;
  poolUsed = 0;
  return pool != nullptr;
}

static void listFree() {
  free(pool);
  pool = nullptr;
  itemCount = 0;
  poolUsed = 0;
}

static const char *itemPath(uint8_t i) {
  return pool + offs[i];
}

static const char *itemLabel(uint8_t i) {
  const char *p = itemPath(i);
  const char *s = strrchr(p, '/');
  return s ? s + 1 : p;
}

static void scanDir(const char *dir, const char *ext) {
  if (!pool) return;

  File root = SD.open(dir);
  if (!root) return;
  if (!root.isDirectory()) {
    root.close();
    return;
  }

  const size_t extLen = strlen(ext);
  const char *prefix = dir[1] ? dir : "";

  File f = root.openNextFile();

  while (f && itemCount < MAX_ITEMS) {
    const char *n = f.name();
    size_t len = strlen(n);

    if (!f.isDirectory() && f.size() > 0 && len > extLen &&
        strcasecmp(n + len - extLen, ext) == 0) {

      int room = POOL_SIZE - poolUsed;
      int need = (n[0] == '/')
                   ? snprintf(pool + poolUsed, room, "%s", n)
                   : snprintf(pool + poolUsed, room, "%s/%s", prefix, n);

      if (need >= room) break;  // pool full

      if (need < PATH_LEN) {
        offs[itemCount++] = poolUsed;
        poolUsed += need + 1;
      }
    }

    f.close();
    f = root.openNextFile();
  }

  if (f) f.close();
  root.close();
}

// ------------------------------------------
//  OLED UI
// ------------------------------------------
static void header(const char *title) {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  oled.print(title);
  oled.drawLine(0, 11, 127, 11, SSD1306_WHITE);
}

static void footer(const char *s) {
  oled.drawLine(0, 54, 127, 54, SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setCursor(0, 56);
  oled.print(s);
}

static void printClip(const char *s, uint8_t maxChars) {
  for (uint8_t i = 0; i < maxChars && s[i]; i++) oled.write(s[i]);
}

static void drawMenu(ItemFn item, uint8_t count, const char *title) {
  header(title);

  if (count) {
    if (selected >= count) selected = count - 1;

    uint8_t start = selected > 3 ? selected - 3 : 0;

    for (uint8_t i = start; i < count && i < start + 4; i++) {
      oled.setCursor(0, 15 + (i - start) * 10);
      oled.print(i == selected ? "> " : "  ");
      printClip(item(i), 19);
    }
  }

  footer("NEXT: MOVE  SELECT: OPEN");
  oled.display();
}

static const char *const HOME_ITEMS[] = {
  "Read Books", "WiFi Manager", "Bluetooth Music", "Reading Speed"
};
static char speedLabel[16];

static const char *homeItem(uint8_t i) {
  if (i == 3) {
    snprintf(speedLabel, sizeof(speedLabel), "Speed: %u ms", speeds[speedIndex]);
    return speedLabel;
  }
  return HOME_ITEMS[i];
}

// ------------------------------------------
//  Reader
// ------------------------------------------
static bool nextWord() {
  wordLen = 0;

  while (book && book.available()) {
    int c = book.read();
    if (c < 0) break;

    if (c <= ' ') {
      if (wordLen) break;
    } else if (wordLen < MAX_WORD) {
      curWord[wordLen++] = (char)c;
    }
  }

  curWord[wordLen] = 0;
  return wordLen > 0;
}

static void openBook(uint8_t index) {
  if (index >= itemCount) return;

  if (book) book.close();

  book = SD.open(itemPath(index), FILE_READ);

  if (!book || book.size() == 0) {
    if (book) book.close();
    return;
  }

  listFree();  // names no longer needed while reading

  paused = false;
  finished = false;

  if (nextWord()) wordTimer = millis();
  else finished = true;

  go(READER);
}

static void drawReader() {
  header("VOID READER");

  if (finished) {
    oled.setCursor(25, 27);
    oled.print("END OF BOOK");
  } else if (paused) {
    oled.setCursor(30, 27);
    oled.print("PAUSED");
    oled.setCursor(10, 41);
    oled.print("NEXT: BACK");
  } else {
    // one fixed font size for every word, 10 chars fit at size 2
    oled.setTextSize(2);

    uint8_t vis = wordLen > 10 ? 10 : wordLen;
    uint8_t off = 0;

    if (wordLen > 10) off = (millis() / 250) % (wordLen - 9);

    oled.setCursor((128 - vis * 12) / 2, 25);
    for (uint8_t i = 0; i < vis; i++) oled.write(curWord[off + i]);
  }

  footer("NEXT: SKIP  SELECT: PAUSE");
  oled.display();
}

// ------------------------------------------
//  WiFi file manager (streamed, no big Strings)
// ------------------------------------------
static WebServer *server = nullptr;
static File uploadFile;
static char uploadPath[PATH_LEN];

// returns the bare file name, or nullptr if it is unsafe
static const char *safeName(const char *n) {
  const char *b = n;
  for (const char *p = n; *p; p++)
    if (*p == '/' || *p == '\\') b = p + 1;

  if (!*b || strstr(b, "..")) return nullptr;
  return b;
}

// send text HTML-escaped (url=false) or percent-encoded (url=true)
static void sendText(const char *s, bool url) {
  char buf[48];
  uint8_t n = 0;

  for (; *s; s++) {
    if (n > sizeof(buf) - 8) {
      buf[n] = 0;
      server->sendContent(buf);
      n = 0;
    }

    uint8_t c = (uint8_t)*s;

    if (url) {
      if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') buf[n++] = c;
      else n += sprintf(buf + n, "%%%02X", c);
    } else {
      switch (c) {
        case '&':  n += sprintf(buf + n, "&amp;");  break;
        case '<':  n += sprintf(buf + n, "&lt;");   break;
        case '>':  n += sprintf(buf + n, "&gt;");   break;
        case '"':  n += sprintf(buf + n, "&quot;"); break;
        case '\'': n += sprintf(buf + n, "&#39;");  break;
        default:   buf[n++] = c;
      }
    }
  }

  if (n) {
    buf[n] = 0;
    server->sendContent(buf);
  }
}

static void sendFileList(const char *dir, const char *label, const char *key) {
  server->sendContent("<h3>");
  server->sendContent(label);
  server->sendContent("</h3><ul>");

  File root = SD.open(dir);

  if (root && root.isDirectory()) {
    File f = root.openNextFile();

    while (f) {
      if (!f.isDirectory()) {
        char num[24];
        snprintf(num, sizeof(num), " (%u bytes) ", (unsigned)f.size());

        server->sendContent("<li>");
        sendText(f.name(), false);
        server->sendContent(num);
        server->sendContent("<a href='/delete?dir=");
        server->sendContent(key);
        server->sendContent("&name=");
        sendText(f.name(), true);
        server->sendContent("'>Delete</a></li>");
      }

      f.close();
      f = root.openNextFile();
    }
  }

  if (root) root.close();
  server->sendContent("</ul>");
}

static const char PAGE_HEAD[] =
  "<!DOCTYPE html><html><head>"
  "<meta name='viewport' content='width=device-width,initial-scale=1'>"
  "<title>VOID READER</title>"
  "<style>body{background:#111;color:#eee;font-family:Arial;padding:20px}"
  "a{color:#8cf}input,button{margin:8px;padding:8px}</style></head><body>"
  "<h1>VOID READER</h1><p>SD CARD MANAGER</p>"
  "<h3>Upload book</h3>"
  "<form action='/upload?dir=root' method='POST' enctype='multipart/form-data'>"
  "<input type='file' name='file' required><button>Upload book</button></form>"
  "<h3>Upload music</h3>"
  "<form action='/upload?dir=music' method='POST' enctype='multipart/form-data'>"
  "<input type='file' name='file' required><button>Upload MP3</button></form>";

static void handleRoot() {
  server->setContentLength(CONTENT_LENGTH_UNKNOWN);
  server->send(200, "text/html", "");
  server->sendContent(PAGE_HEAD);
  sendFileList("/", "ROOT FILES", "root");
  sendFileList("/music", "MUSIC FILES", "music");
  server->sendContent("<p>VOID READER | Local SD Manager</p></body></html>");
  server->sendContent("");  // end of chunked reply
}

static void handleUpload() {
  HTTPUpload &u = server->upload();

  if (u.status == UPLOAD_FILE_START) {
    uploadPath[0] = 0;

    const char *name = safeName(u.filename.c_str());
    if (!name) return;

    const char *dir = (server->arg("dir") == "music") ? "/music" : "";

    if (snprintf(uploadPath, sizeof(uploadPath), "%s/%s", dir, name) >=
        (int)sizeof(uploadPath)) {
      uploadPath[0] = 0;
      return;
    }

    if (SD.exists(uploadPath)) SD.remove(uploadPath);
    uploadFile = SD.open(uploadPath, FILE_WRITE);
  }

  else if (u.status == UPLOAD_FILE_WRITE) {
    if (uploadFile) uploadFile.write(u.buf, u.currentSize);
  }

  else if (u.status == UPLOAD_FILE_END) {
    if (uploadFile) uploadFile.close();
    Serial.printf("Upload completed: %s\n", uploadPath);
  }

  else if (u.status == UPLOAD_FILE_ABORTED) {
    if (uploadFile) uploadFile.close();
  }
}

static void handleDelete() {
  String arg = server->arg("name");
  const char *name = safeName(arg.c_str());

  char path[PATH_LEN];
  const char *dir = (server->arg("dir") == "music") ? "/music" : "";

  if (name &&
      snprintf(path, sizeof(path), "%s/%s", dir, name) < (int)sizeof(path) &&
      SD.exists(path)) {
    SD.remove(path);
    server->send(200, "text/plain", "Deleted");
  } else {
    server->send(404, "text/plain", "File not found");
  }
}

static void startWiFi() {
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_NAME, AP_PASS);

  server = new WebServer(80);
  server->on("/", HTTP_GET, handleRoot);
  server->on("/upload", HTTP_POST,
             []() { server->send(200, "text/plain", "Upload finished"); },
             handleUpload);
  server->on("/delete", HTTP_GET, handleDelete);
  server->begin();

  go(WIFI_MANAGER);

  Serial.println("VOID WIFI MANAGER");
  Serial.printf("SSID: %s  PASSWORD: %s\n", AP_NAME, AP_PASS);
  Serial.println("ADDRESS: http://192.168.4.1");
}

static void stopWiFi() {
  if (server) {
    server->stop();
    delete server;
    server = nullptr;
  }
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
}

static void drawWifi() {
  header("WIFI MANAGER");

  oled.setCursor(0, 19);
  oled.print("SSID: ");
  oled.print(AP_NAME);

  oled.setCursor(0, 30);
  oled.print("IP: 192.168.4.1");

  oled.setCursor(0, 41);
  oled.print("SELECT: EXIT");

  oled.display();
}

// ------------------------------------------
//  Bluetooth MP3 audio engine
// ------------------------------------------
#define RB_SIZE 4096  // stereo frames (16 KB, allocated only in MUSIC mode)
#define RB_MASK (RB_SIZE - 1)

static int16_t *audioRing = nullptr;

static volatile uint32_t rbWrite = 0;
static volatile uint32_t rbRead = 0;

static uint32_t resamplePhase = 0;
static uint32_t inputRate = 44100;

static inline uint32_t ringFree() {
  return RB_SIZE - (rbWrite - rbRead);
}

class BluetoothOutput : public AudioOutput {
public:
  bool begin() override {
    inputRate = 44100;
    resamplePhase = 0;
    return true;
  }

  bool SetRate(int hz) override {
    if (hz > 0) {
      inputRate = hz;
      resamplePhase = 0;
    }
    return true;
  }

  bool ConsumeSample(int16_t sample[2]) override {
    int16_t *ring = audioRing;
    if (!ring) return false;

    MakeSampleStereo16(sample);

    uint32_t phase = resamplePhase + 44100;
    uint32_t count = phase / inputRate;
    uint32_t newPhase = phase % inputRate;

    uint32_t w = __atomic_load_n(&rbWrite, __ATOMIC_RELAXED);
    uint32_t r = __atomic_load_n(&rbRead, __ATOMIC_ACQUIRE);

    uint32_t freeFrames = RB_SIZE - (w - r);

    if (freeFrames < count) return false;

    int16_t left = Amplify(sample[0]);
    int16_t right = Amplify(sample[1]);

    for (uint32_t i = 0; i < count; i++) {
      uint32_t pos = ((w + i) & RB_MASK) * 2;

      ring[pos] = left;
      ring[pos + 1] = right;
    }

    resamplePhase = newPhase;

    __atomic_store_n(&rbWrite, w + count, __ATOMIC_RELEASE);

    return true;
  }

  bool stop() override {
    return true;
  }
};

static BluetoothOutput btOutput;
static BluetoothA2DPSource a2dpSource;

static AudioFileSourceSD *musicFile = nullptr;
static AudioGeneratorMP3 *mp3 = nullptr;

static bool bluetoothStarted = false;

static int32_t bluetoothData(uint8_t *data, int32_t len) {
  int16_t *ring = audioRing;
  int32_t sent = 0;

  while (ring && sent + 4 <= len) {
    uint32_t r = __atomic_load_n(&rbRead, __ATOMIC_RELAXED);
    uint32_t w = __atomic_load_n(&rbWrite, __ATOMIC_ACQUIRE);

    if (r == w) break;

    uint32_t pos = (r & RB_MASK) * 2;

    memcpy(data + sent, &ring[pos], 4);

    sent += 4;

    __atomic_store_n(&rbRead, r + 1, __ATOMIC_RELEASE);
  }

  memset(data + sent, 0, len - sent);

  return len;
}

static void resetAudioBuffer() {
  __atomic_store_n(&rbRead, 0, __ATOMIC_RELEASE);
  __atomic_store_n(&rbWrite, 0, __ATOMIC_RELEASE);
  resamplePhase = 0;
}

static void stopTrack() {
  if (mp3) {
    mp3->stop();
    delete mp3;
    mp3 = nullptr;
  }

  if (musicFile) {
    delete musicFile;
    musicFile = nullptr;
  }
}

static bool playTrack(uint8_t index) {
  if (index >= itemCount) return false;

  stopTrack();
  resetAudioBuffer();

  musicFile = new AudioFileSourceSD(itemPath(index));
  mp3 = new AudioGeneratorMP3();

  if (!musicFile->isOpen() || !mp3->begin(musicFile, &btOutput)) {
    stopTrack();
    return false;
  }

  musicIndex = index;
  musicPaused = false;

  Serial.printf("Playing: %s\n", itemPath(index));

  return true;
}

static void startMusic() {
  WiFi.mode(WIFI_OFF);

  if (!listBegin()) return;
  scanDir("/music", ".mp3");

  if (itemCount == 0) {
    Serial.println("No MP3 files found");
    listFree();
    return;
  }

  a2dpSource.set_data_callback(bluetoothData);
  a2dpSource.start("VOID READER");  // NOTE: name of the speaker/headphones to connect to
  bluetoothStarted = true;

  audioRing = (int16_t *)malloc(RB_SIZE * 2 * sizeof(int16_t));

  if (!audioRing) {
    a2dpSource.end(true);
    bluetoothStarted = false;
    listFree();
    return;
  }

  resetAudioBuffer();
  playTrack(0);
  go(MUSIC);
}

static void stopMusic() {
  stopTrack();

  if (bluetoothStarted) {
    a2dpSource.end(true);
    bluetoothStarted = false;
  }

  int16_t *ring = audioRing;
  audioRing = nullptr;
  free(ring);

  resetAudioBuffer();
  listFree();
}

// Decode until the ring is (nearly) full. Called every loop so audio keeps
// flowing even while the face animation is busy pushing frames to the OLED.
static void pumpAudio() {
  if (musicPaused || !mp3 || !mp3->isRunning()) return;

  for (uint8_t i = 0; i < 3; i++) {
    if (!mp3->loop()) {
      playTrack((musicIndex + 1) % itemCount);
      dirty = true;
      return;
    }
    if (ringFree() < 1152) break;  // not enough room for another MP3 frame
  }
}

static void drawMusic() {
  header("VOID MUSIC");

  oled.setCursor(0, 18);
  if (itemCount) printClip(itemLabel(musicIndex), 20);
  else oled.print("NO MUSIC");

  oled.setCursor(0, 32);
  oled.print(musicPaused ? "PAUSED" : "PLAYING");

  oled.setCursor(0, 44);
  oled.print("NEXT: SKIP SELECT: PAUSE");

  oled.display();
}

// ==========================================
//          IDLE FACE (desk robot)
// ==========================================
// Everything is drawn with primitives (no bitmaps) and the animations are
// const tables, so they live in flash. RAM use is roughly 100 bytes.
//
// A face "pose" is 11 numbers. Each animation is a list of steps:
//   pose + eye style + effect + body motion + easing speed + hold time.
// The current pose eases toward the step's pose every frame. On top of that
// run three always-on layers so the face never sits perfectly still:
// breathing, random eye drift and random blinks.
//
// ===FACE_BEGIN===
enum : uint8_t { K_NORM, K_HEART, K_SPIRAL };
enum : uint8_t { FX_NONE, FX_HEARTS, FX_ZZZ, FX_SWEAT, FX_TEAR,
                 FX_EXCL, FX_QUEST, FX_ANGER, FX_NOTES, FX_SPARK };
enum : uint8_t { MV_NONE, MV_SHAKE, MV_BOUNCE, MV_SWAY, MV_WOBBLE, MV_NOD };

#define NP 11
enum { P_GX, P_GY, P_EW, P_LH, P_RH, P_TILT, P_LID, P_CHEEK, P_MC, P_MW, P_MO };

struct Step {
  int8_t p[NP];
  uint8_t kind, fx, mv;
  uint8_t rate;  // easing 1..16 (16 = snap)
  uint8_t hold;  // in 20 ms units
};

struct Anim {
  const Step *s;
  uint8_t n;
};

//        gaze   eye size   tilt lid cheek  mouth
//        x  y   w  L  R                    curve width open
#define PO(a, b, c, d, e, f, g, h, i, j, k) {a, b, c, d, e, f, g, h, i, j, k}
#define S(po, kind, fx, mv, rate, ms) {po, kind, fx, mv, rate, (ms) / 20}
#define NEU PO(0, 0, 30, 34, 34, 0, 0, 0, 3, 16, 0)

static const Step A_LOOK[] = {
  S(PO(-12,  0, 30, 34, 34, 0, 0, 0, 2, 14, 0), K_NORM, FX_NONE, MV_NONE, 6, 550),
  S(PO( 12, -3, 30, 34, 34, 0, 0, 0, 2, 14, 0), K_NORM, FX_NONE, MV_NONE, 6, 550),
  S(PO(  0, -9, 30, 36, 36, 0, 0, 0, 3, 14, 0), K_NORM, FX_NONE, MV_NONE, 6, 450),
  S(PO(-10,  8, 30, 32, 32, 0, 0, 0, 1, 12, 0), K_NORM, FX_NONE, MV_NONE, 6, 450),
  S(NEU, K_NORM, FX_NONE, MV_NONE, 5, 350),
};

static const Step A_SCAN[] = {
  S(PO(-14, 0, 30, 34, 34, 0, 0, 0, 0, 10, 0), K_NORM, FX_NONE, MV_NONE, 12, 260),
  S(PO( 14, 0, 30, 34, 34, 0, 0, 0, 0, 10, 0), K_NORM, FX_NONE, MV_NONE, 12, 260),
  S(PO(-14, 0, 30, 34, 34, 0, 0, 0, 0, 10, 0), K_NORM, FX_NONE, MV_NONE, 12, 260),
  S(PO( 14, 0, 30, 34, 34, 0, 0, 0, 0, 10, 0), K_NORM, FX_NONE, MV_NONE, 12, 260),
  S(NEU, K_NORM, FX_NONE, MV_NONE, 8, 250),
};

static const Step A_HAPPY[] = {
  S(PO(0, -2, 30, 34, 34, 0, 0, 14, 6, 24, 0), K_NORM, FX_SPARK, MV_BOUNCE, 8, 900),
  S(PO(0, -1, 30, 34, 34, 0, 0, 18, 7, 28, 0), K_NORM, FX_SPARK, MV_BOUNCE, 8, 800),
  S(PO(0,  0, 30, 34, 34, 0, 0,  6, 4, 18, 0), K_NORM, FX_NONE,  MV_NONE,   5, 300),
};

static const Step A_LAUGH[] = {
  S(PO(0, 0, 32, 26, 26, 0, 0, 16, 4, 30, 14), K_NORM, FX_NONE, MV_BOUNCE, 12, 220),
  S(PO(0, 0, 32, 24, 24, 0, 0, 18, 4, 28,  6), K_NORM, FX_NONE, MV_BOUNCE, 12, 220),
  S(PO(0, 0, 32, 26, 26, 0, 0, 16, 4, 30, 14), K_NORM, FX_NONE, MV_BOUNCE, 12, 220),
  S(PO(0, 0, 32, 24, 24, 0, 0, 18, 4, 28,  6), K_NORM, FX_NONE, MV_BOUNCE, 12, 220),
  S(PO(0, 0, 32, 26, 26, 0, 0, 16, 4, 30, 14), K_NORM, FX_NONE, MV_BOUNCE, 12, 220),
  S(PO(0, 0, 32, 24, 24, 0, 0, 18, 4, 28,  6), K_NORM, FX_NONE, MV_BOUNCE, 12, 220),
  S(PO(0, 0, 30, 32, 32, 0, 0,  6, 4, 20,  0), K_NORM, FX_NONE, MV_NONE,    5, 300),
};

static const Step A_WINK[] = {
  S(PO(4, -2, 30, 34, 34, 0, 0, 0, 4, 18, 0), K_NORM, FX_NONE,  MV_NONE, 6, 350),
  S(PO(4, -2, 30, 36,  3, 0, 0, 0, 6, 22, 0), K_NORM, FX_SPARK, MV_NONE, 12, 700),
  S(NEU, K_NORM, FX_NONE, MV_NONE, 6, 250),
};

static const Step A_SURPRISE[] = {
  S(PO(0, -2, 34, 44, 44, 0, 0, 0, 0, 10, 12), K_NORM, FX_EXCL, MV_NONE, 16, 900),
  S(PO(0, -1, 32, 40, 40, 0, 0, 0, 0, 10,  8), K_NORM, FX_EXCL, MV_NONE,  5, 500),
  S(PO(0,  0, 30, 34, 34, 0, 0, 0, 2, 14,  0), K_NORM, FX_NONE, MV_NONE,  5, 300),
};

static const Step A_SAD[] = {
  S(PO( 0, 6, 28, 32, 32, -10, 0, 0, -5, 16, 0), K_NORM, FX_TEAR, MV_NONE, 4, 1300),
  S(PO(-7, 8, 28, 30, 30, -12, 0, 0, -6, 14, 0), K_NORM, FX_TEAR, MV_NONE, 4, 900),
  S(PO( 0, 2, 30, 34, 34,  -4, 0, 0, -2, 14, 0), K_NORM, FX_NONE, MV_NONE, 4, 400),
};

static const Step A_ANGRY[] = {
  S(PO(0, 2, 30, 30, 30, 12, 0, 0, -4, 22, 0), K_NORM, FX_ANGER, MV_SHAKE, 8, 900),
  S(PO(0, 3, 30, 26, 26, 14, 4, 0, -5, 24, 3), K_NORM, FX_ANGER, MV_SHAKE, 8, 700),
  S(PO(0, 0, 30, 32, 32,  4, 0, 0,  0, 14, 0), K_NORM, FX_NONE,  MV_NONE,  5, 350),
};

static const Step A_SLEEPY[] = {
  S(PO(0, 2, 30, 34, 34, 0, 10, 0, 0, 12,  0), K_NORM, FX_NONE, MV_NONE, 3, 800),
  S(PO(0, 3, 30, 34, 34, 0, 22, 6, 0, 14, 18), K_NORM, FX_NONE, MV_NONE, 4, 1300),
  S(PO(0, 4, 30,  5,  5, 0,  0, 0, 1, 10,  0), K_NORM, FX_ZZZ,  MV_NOD,  4, 1100),
  S(PO(0, 5, 30,  4,  4, 0,  0, 0, 1, 10,  0), K_NORM, FX_ZZZ,  MV_NOD,  2, 1100),
  S(PO(0, -2, 34, 42, 42, 0, 0, 0, 0, 10, 10), K_NORM, FX_EXCL, MV_NONE, 16, 600),
  S(NEU, K_NORM, FX_NONE, MV_NONE, 5, 300),
};

static const Step A_LOVE[] = {
  S(PO(0,  0, 30,  3,  3, 0, 0, 0, 4, 16, 0), K_NORM,  FX_NONE,   MV_NONE,   12, 140),
  S(PO(0,  0, 30, 30, 30, 0, 0, 0, 5, 22, 0), K_HEART, FX_HEARTS, MV_SWAY,    8, 1300),
  S(PO(0, -1, 30, 32, 32, 0, 0, 0, 7, 26, 0), K_HEART, FX_HEARTS, MV_BOUNCE,  8, 1200),
  S(PO(0,  0, 30,  3,  3, 0, 0, 0, 5, 18, 0), K_NORM,  FX_NONE,   MV_NONE,   12, 140),
  S(PO(0,  0, 30, 34, 34, 0, 0, 6, 5, 18, 0), K_NORM,  FX_NONE,   MV_NONE,    5, 300),
};

static const Step A_DIZZY[] = {
  S(PO(0, 0, 28, 28, 28, 0, 0, 0, 0, 10, 4), K_SPIRAL, FX_NONE, MV_WOBBLE, 8, 2000),
  S(PO(0, 0, 30,  3,  3, 0, 0, 0, 0, 10, 0), K_NORM,   FX_NONE, MV_NONE,  12,  160),
  S(PO(0, 0, 30, 34, 34, 0, 0, 0, 2, 14, 0), K_NORM,   FX_NONE, MV_NONE,   5,  300),
};

static const Step A_CURIOUS[] = {
  S(PO( 10, -4, 30, 40, 30, 0, 0, 0, 0, 10, 0), K_NORM, FX_QUEST, MV_NONE, 7, 1100),
  S(PO(-10, -4, 30, 30, 40, 0, 0, 0, 0, 10, 0), K_NORM, FX_QUEST, MV_NONE, 7, 1100),
  S(PO(  0, -2, 30, 34, 34, 0, 0, 0, 2, 14, 0), K_NORM, FX_NONE,  MV_NONE, 5,  300),
};

static const Step A_SUSPECT[] = {
  S(PO( -8, 0, 30, 22, 22, 6, 8, 0, -1, 14, 0), K_NORM, FX_NONE, MV_NONE, 5, 1000),
  S(PO( 10, 0, 30, 22, 22, 6, 8, 0, -1, 14, 0), K_NORM, FX_NONE, MV_NONE, 5, 1000),
  S(PO(  0, 0, 30, 34, 34, 0, 0, 0,  2, 14, 0), K_NORM, FX_NONE, MV_NONE, 5,  300),
};

static const Step A_ROLL[] = {
  S(PO(  0, -9, 30, 30, 30, 0, 4, 0, -1, 12, 0), K_NORM, FX_NONE, MV_NONE, 9, 130),
  S(PO(  8, -6, 30, 30, 30, 0, 4, 0, -1, 12, 0), K_NORM, FX_NONE, MV_NONE, 9, 130),
  S(PO( 12,  0, 30, 30, 30, 0, 4, 0, -1, 12, 0), K_NORM, FX_NONE, MV_NONE, 9, 130),
  S(PO(  8,  6, 30, 30, 30, 0, 4, 0, -1, 12, 0), K_NORM, FX_NONE, MV_NONE, 9, 130),
  S(PO(  0,  9, 30, 30, 30, 0, 4, 0, -1, 12, 0), K_NORM, FX_NONE, MV_NONE, 9, 130),
  S(PO( -8,  6, 30, 30, 30, 0, 4, 0, -1, 12, 0), K_NORM, FX_NONE, MV_NONE, 9, 130),
  S(PO(-12,  0, 30, 30, 30, 0, 4, 0, -1, 12, 0), K_NORM, FX_NONE, MV_NONE, 9, 130),
  S(PO( -8, -6, 30, 30, 30, 0, 4, 0, -1, 12, 0), K_NORM, FX_NONE, MV_NONE, 9, 130),
  S(PO(  0, -9, 30, 30, 30, 0, 4, 0, -1, 12, 0), K_NORM, FX_NONE, MV_NONE, 9, 130),
  S(PO(  0,  2, 30, 28, 28, 0, 6, 0, -2, 12, 0), K_NORM, FX_NONE, MV_NONE, 4, 500),
};

static const Step A_SING[] = {
  S(PO(0, -2, 30, 30, 30, 0, 0, 16, 3, 14, 10), K_NORM, FX_NOTES, MV_SWAY, 8, 380),
  S(PO(0, -2, 30, 30, 30, 0, 0, 16, 3, 20,  4), K_NORM, FX_NOTES, MV_SWAY, 8, 300),
  S(PO(0, -2, 30, 30, 30, 0, 0, 16, 3, 12, 12), K_NORM, FX_NOTES, MV_SWAY, 8, 380),
  S(PO(0, -2, 30, 30, 30, 0, 0, 16, 3, 18,  5), K_NORM, FX_NOTES, MV_SWAY, 8, 300),
  S(PO(0, -2, 30, 30, 30, 0, 0, 16, 3, 14, 10), K_NORM, FX_NOTES, MV_SWAY, 8, 380),
  S(PO(0, -2, 30, 30, 30, 0, 0, 16, 3, 20,  4), K_NORM, FX_NOTES, MV_SWAY, 8, 300),
  S(NEU, K_NORM, FX_NONE, MV_NONE, 5, 300),
};

static const Step A_SNEEZE[] = {
  S(PO(0, -3, 30, 32, 32, 0, 0, 0, 0, 10,  0), K_NORM, FX_NONE, MV_NONE,  5, 500),
  S(PO(0, -5, 28, 22, 22, 0, 8, 6, 0, 12,  6), K_NORM, FX_NONE, MV_NONE,  5, 600),
  S(PO(0,  4, 28,  4,  4, 0, 0, 0, 0, 24, 16), K_NORM, FX_NONE, MV_SHAKE, 16, 350),
  S(PO(0,  0, 30, 34, 34, 0, 0, 0, 0, 10,  0), K_NORM, FX_NONE, MV_NONE,  5, 500),
};

static const Step A_NERVOUS[] = {
  S(PO(-8, 2, 28, 30, 30, -6, 0, 0, -1, 12, 0), K_NORM, FX_SWEAT, MV_SHAKE, 12, 240),
  S(PO( 8, 2, 28, 30, 30, -6, 0, 0, -1, 12, 0), K_NORM, FX_SWEAT, MV_SHAKE, 12, 240),
  S(PO(-8, 2, 28, 30, 30, -6, 0, 0, -1, 12, 0), K_NORM, FX_SWEAT, MV_SHAKE, 12, 240),
  S(PO( 8, 2, 28, 30, 30, -6, 0, 0, -1, 12, 0), K_NORM, FX_SWEAT, MV_SHAKE, 12, 240),
  S(PO( 0, 2, 28, 32, 32, -4, 0, 0,  0, 12, 0), K_NORM, FX_SWEAT, MV_SHAKE,  5, 400),
};

#define AN(a) {a, sizeof(a) / sizeof(a[0])}
static const Anim ANIMS[] = {
  AN(A_LOOK), AN(A_SCAN), AN(A_HAPPY), AN(A_LAUGH), AN(A_WINK),
  AN(A_SURPRISE), AN(A_SAD), AN(A_ANGRY), AN(A_SLEEPY), AN(A_LOVE),
  AN(A_DIZZY), AN(A_CURIOUS), AN(A_SUSPECT), AN(A_ROLL), AN(A_SING),
  AN(A_SNEEZE), AN(A_NERVOUS),
};
#define N_ANIMS (sizeof(ANIMS) / sizeof(ANIMS[0]))

// ---- face state (~100 bytes) ----
static int16_t fc[NP];  // current pose, 1/16 px units
static const Step *fcur;  // current step
static uint8_t fAnim, fStep, fLast1, fLast2, fBS = 16;
static int16_t fDX, fDY, fDTX, fDTY;  // eye drift (current / target)
static int16_t fOX, fOY;              // body motion offset
static uint32_t fStepEnd, fAnimT0, fFrameT, fBlinkAt, fBlinkT0, fDriftAt;

static inline int16_t mn(int16_t a, int16_t b) { return a < b ? a : b; }

static void setStep(uint32_t now) {
  fcur = &ANIMS[fAnim].s[fStep];
  fStepEnd = now + (uint32_t)fcur->hold * 20;
}

static void pickAnim(uint32_t now) {
  uint8_t a;
  do {
    a = random(N_ANIMS);
  } while (a == fLast1 || a == fLast2);  // never repeat the last two

  fLast2 = fLast1;
  fLast1 = a;
  fAnim = a;
  fStep = 0;
  fAnimT0 = now;
  setStep(now);
}

static void faceBegin(uint32_t now) {
  static const int8_t closed[NP] = {0, 0, 30, 3, 3, 0, 0, 0, 3, 16, 0};

  for (uint8_t i = 0; i < NP; i++) fc[i] = closed[i] * 16;  // starts with eyes shut

  fDX = fDY = fDTX = fDTY = fOX = fOY = 0;
  fLast1 = fLast2 = 255;
  fFrameT = 0;
  fBlinkT0 = 0;
  fBlinkAt = now + 2500;
  fDriftAt = now;
  fBS = 16;

  pickAnim(now);  // so it "wakes up" into the first animation
}

static void faceUpdate(uint32_t now) {
  // --- script: advance step / animation
  if (now >= fStepEnd) {
    if (++fStep >= ANIMS[fAnim].n) pickAnim(now);
    else setStep(now);
  }

  // --- ease the pose toward the step target
  for (uint8_t i = 0; i < NP; i++)
    fc[i] += ((((int16_t)fcur->p[i] * 16) - fc[i]) * fcur->rate) >> 4;

  // --- layer 1: random eye drift (never staring perfectly still)
  if (now >= fDriftAt) {
    fDriftAt = now + random(300, 1400);
    fDTX = random(-3, 4) * 16;
    fDTY = random(-2, 3) * 16;
  }
  fDX += (fDTX - fDX) >> 2;
  fDY += (fDTY - fDY) >> 2;

  // --- layer 2: body motion + breathing
  uint32_t t = now - fAnimT0;
  int16_t tx = 0, ty = 0;

  switch (fcur->mv) {
    case MV_SHAKE:  tx = random(-32, 33); ty = random(-16, 17); break;
    case MV_BOUNCE: ty = -(int16_t)(fabsf(sinf(t * 0.011f)) * 80); break;
    case MV_SWAY:   tx = (int16_t)(sinf(t * 0.006f) * 96); break;
    case MV_WOBBLE: tx = (int16_t)(cosf(t * 0.008f) * 80);
                    ty = (int16_t)(sinf(t * 0.008f) * 48); break;
    case MV_NOD:    ty = (int16_t)(sinf(t * 0.004f) * 40); break;
  }

  ty += (int16_t)(sinf((now % 1400) * (6.2832f / 1400)) * 20);  // breathing

  fOX += (tx - fOX) / 2;
  fOY += (ty - fOY) / 2;

  // --- layer 3: random blinks (sometimes a double blink)
  fBS = 16;

  if (fBlinkT0) {
    uint32_t dt = now - fBlinkT0;

    if (dt >= 150) {
      fBlinkT0 = 0;
      fBlinkAt = now + (random(5) == 0 ? 200 : random(1800, 5200));
    } else {
      fBS = dt < 60 ? 16 - dt * 14 / 60 : 2 + (dt - 60) * 14 / 90;
    }
  } else if (now >= fBlinkAt) {
    fBlinkT0 = now;
  }
}

// ---- drawing helpers ----
static void heart(int16_t cx, int16_t cy, int16_t r) {
  oled.fillCircle(cx - r, cy, r, SSD1306_WHITE);
  oled.fillCircle(cx + r, cy, r, SSD1306_WHITE);
  oled.fillTriangle(cx - 2 * r, cy + 1, cx + 2 * r, cy + 1, cx, cy + 3 * r, SSD1306_WHITE);
}

static void spiral(int16_t cx, int16_t cy, int16_t R, uint32_t now) {
  float rot = (now % 1200) * (6.2832f / 1200);
  int16_t px = cx, py = cy;

  for (uint8_t i = 1; i <= 28; i++) {
    float a = i * 0.45f + rot;
    float rr = R * i / 28.0f;
    int16_t x = cx + (int16_t)(cosf(a) * rr);
    int16_t y = cy + (int16_t)(sinf(a) * rr);

    oled.drawLine(px, py, x, y, SSD1306_WHITE);
    oled.drawLine(px + 1, py, x + 1, y, SSD1306_WHITE);
    px = x;
    py = y;
  }
}

static void drawEye(int16_t cx, int16_t cy, int16_t w, int16_t h, bool right, uint32_t now) {
  if (w < 2) w = 2;
  if (h < 2) h = 2;

  const int16_t x0 = cx - w / 2, y0 = cy - h / 2, y1 = y0 + h;
  const int16_t s = mn(w, h);

  if (fcur->kind == K_HEART) {
    int16_t r = s / 4;
    if (r > 0) heart(cx, cy - r, r);
    return;
  }

  if (fcur->kind == K_SPIRAL) {
    spiral(cx, cy, s / 2, now);
    return;
  }

  oled.fillRoundRect(x0, y0, w, h, s / 3, SSD1306_WHITE);

  const int16_t tilt = fc[P_TILT] >> 4;
  const int16_t lid = fc[P_LID] >> 4;
  const int16_t chk = fc[P_CHEEK] >> 4;

  if (lid > 0)  // sleepy upper lid
    oled.fillRect(x0 - 1, y0 - 1, w + 2, lid + 1, SSD1306_BLACK);

  if (tilt) {  // >0 angry (inner corner down), <0 sad (outer corner down)
    bool lowRight = (tilt > 0) != right;
    int16_t a = tilt > 0 ? tilt : -tilt;
    oled.fillTriangle(x0 - 1, y0 - 1, x0 + w, y0 - 1,
                      lowRight ? x0 + w : x0 - 1, y0 + a, SSD1306_BLACK);
  }

  if (chk > 0) {  // cheeks pushing up -> happy squint
    int16_t R = w / 2 + 4;
    oled.fillCircle(cx, y1 + R - chk, R, SSD1306_BLACK);
  }
}

static void drawMouth(int16_t cx, int16_t cy) {
  const int16_t mc = fc[P_MC] >> 4;
  int16_t mw = fc[P_MW] >> 4;
  const int16_t mo = fc[P_MO] >> 4;

  if (mw < 4) mw = 4;

  if (mo > 2) {  // open mouth
    oled.fillRoundRect(cx - mw / 2, cy, mw, mo, mn(mo, mw) / 2, SSD1306_WHITE);
    return;
  }

  const int16_t hw = mw / 2;
  int16_t px = cx - hw, py = cy;

  for (int16_t x = -hw + 2; x <= hw; x += 2) {
    int16_t y = cy + mc * (hw * hw - x * x) / (hw * hw);
    oled.drawLine(px, py, cx + x, y, SSD1306_WHITE);
    oled.drawLine(px, py + 1, cx + x, y + 1, SSD1306_WHITE);
    px = cx + x;
    py = y;
  }
}

static void drop(int16_t x, int16_t y) {
  oled.fillCircle(x, y + 3, 2, SSD1306_WHITE);
  oled.fillTriangle(x, y - 2, x - 2, y + 2, x + 2, y + 2, SSD1306_WHITE);
}

static void note(int16_t x, int16_t y) {
  oled.fillCircle(x, y + 6, 2, SSD1306_WHITE);
  oled.drawLine(x + 2, y + 6, x + 2, y, SSD1306_WHITE);
  oled.drawLine(x + 2, y, x + 5, y + 2, SSD1306_WHITE);
}

static void spark(int16_t x, int16_t y, int16_t r) {
  oled.drawLine(x - r, y, x + r, y, SSD1306_WHITE);
  oled.drawLine(x, y - r, x, y + r, SSD1306_WHITE);
}

static void anger(int16_t x, int16_t y, int16_t r) {
  for (int8_t sx = -1; sx <= 1; sx += 2)
    for (int8_t sy = -1; sy <= 1; sy += 2) {
      oled.drawLine(x + sx * (r + 2), y + sy, x + sx, y + sy, SSD1306_WHITE);
      oled.drawLine(x + sx, y + sy, x + sx, y + sy * (r + 2), SSD1306_WHITE);
    }
}

// Effects live in the left/right margins so they never fight with the eyes.
static void drawFx(uint32_t t) {
  switch (fcur->fx) {
    case FX_HEARTS:
      for (uint8_t i = 0; i < 4; i++) {
        uint16_t ph = (t + i * 375) % 1500;
        int16_t y = 58 - (int16_t)(ph * 56UL / 1500);
        int16_t x = ((i & 1) ? 119 - (i >> 1) * 8 : 8 + (i >> 1) * 8) +
                    (int16_t)(sinf(ph * 0.008f + i) * 3);
        oled.fillCircle(x, y + 1, 5, SSD1306_BLACK);  // gap so hearts never merge with the eyes
        heart(x, y, 2);
      }
      break;

    case FX_ZZZ:
      for (uint8_t i = 0; i < 3; i++) {
        uint16_t ph = (t + i * 700) % 2100;
        int16_t y = 34 - (int16_t)(ph * 30UL / 2100);
        oled.drawChar(108 + i * 6 + ph / 350, y, i == 1 ? 'Z' : 'z',
                      SSD1306_WHITE, SSD1306_BLACK, i == 1 ? 2 : 1);
      }
      break;

    case FX_SWEAT:
      drop(118, 6 + (int16_t)((t % 1000) * 24UL / 1000));
      break;

    case FX_TEAR:
      drop(12, 36 + (int16_t)((t % 1400) * 24UL / 1400));
      break;

    case FX_EXCL:
      oled.drawChar(116, 4, '!', SSD1306_WHITE, SSD1306_BLACK, 2);
      break;

    case FX_QUEST:
      oled.drawChar(116, 4, '?', SSD1306_WHITE, SSD1306_BLACK, 2);
      break;

    case FX_ANGER:
      anger(117, 12, 3 + (t / 120) % 2);
      break;

    case FX_NOTES:
      for (uint8_t i = 0; i < 2; i++) {
        uint16_t ph = (t + i * 800) % 1600;
        note((i ? 116 : 6) + (int16_t)(sinf(ph * 0.006f) * 3),
             56 - (int16_t)(ph * 50UL / 1600));
      }
      break;

    case FX_SPARK: {
      int16_t r1 = 1 + abs((int16_t)((t / 120) % 6) - 3);
      int16_t r2 = 1 + abs((int16_t)(((t + 300) / 120) % 6) - 3);
      spark(9, 14, r1);
      spark(119, 46, r2);
      break;
    }
  }
}

static void faceDraw(uint32_t now) {
  const int16_t gx = (fc[P_GX] + fDX) >> 4;
  const int16_t gy = (fc[P_GY] + fDY) >> 4;
  const int16_t ox = fOX >> 4, oy = fOY >> 4;
  const int16_t w = fc[P_EW] >> 4;
  const int16_t lh = (int16_t)((fc[P_LH] * fBS) >> 8);
  const int16_t rh = (int16_t)((fc[P_RH] * fBS) >> 8);
  const int16_t mo = fc[P_MO] >> 4;

  const int16_t cy = 24 + gy + oy;

  oled.clearDisplay();

  drawEye(38 + gx + ox, cy, w, lh, false, now);
  drawEye(90 + gx + ox, cy, w, rh, true, now);

  // mouth follows the gaze a little -> looks like the head is turning
  drawMouth(64 + ox + gx / 2, 53 + oy + gy / 3 - mo / 2);

  drawFx(now - fAnimT0);

  oled.display();
}

// returns true when a frame was actually pushed to the display
static bool faceFrame(uint32_t now) {
  if (now - fFrameT < 33) return false;
  fFrameT = now;

  faceUpdate(now);
  faceDraw(now);
  return true;
}
// ===FACE_END===

// ==========================================
//                 SETUP
// ==========================================
void setup() {
  Serial.begin(115200);

  pinMode(BTN_NEXT, INPUT_PULLUP);
  pinMode(BTN_SELECT, INPUT_PULLUP);

  Wire.begin(21, 22);

  if (!oled.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    while (true) delay(1000);
  }

  header("VOID READER");
  oled.setCursor(15, 28);
  oled.print("INITIALIZING...");
  oled.display();

  SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);

  if (!SD.begin(SD_CS, SPI, 10000000)) {
    header("SD CARD ERROR");
    oled.setCursor(10, 28);
    oled.print("CHECK SD CARD");
    oled.display();

    while (true) delay(1000);
  }

  if (!SD.exists("/books")) SD.mkdir("/books");
  if (!SD.exists("/music")) SD.mkdir("/music");

  WiFi.mode(WIFI_OFF);

  lastInput = millis();

  Serial.println("VOID READER V3 READY");
}

// ==========================================
//                 MAIN LOOP
// ==========================================

// the face may only take over when nothing is "running" on screen
static bool idleAllowed() {
  switch (mode) {
    case HOME:
    case MUSIC:  return true;                  // music keeps playing behind the face
    case READER: return paused || finished;    // not while words are flowing
    default:     return false;                 // WiFi manager needs its info screen
  }
}

static void toHome() {
  listFree();
  selected = 0;
  go(HOME);
}

static void openBookList() {
  if (listBegin()) {
    scanDir("/", ".txt");
    scanDir("/books", ".txt");
  }

  selected = 0;
  paused = true;  // no book open -> shows the picker
  go(READER);
}

static void drawScreen() {
  switch (mode) {
    case HOME:
      drawMenu(homeItem, 4, "VOID READER");
      break;

    case READER:
      if (paused && !book) drawMenu(itemLabel, itemCount, "SELECT BOOK");
      else drawReader();
      break;

    case WIFI_MANAGER:
      drawWifi();
      break;

    case MUSIC:
      drawMusic();
      break;
  }
}

void loop() {
  const uint32_t now = millis();

  bool next = pressed(BTN_NEXT, nextKey);
  bool enter = pressed(BTN_SELECT, selectKey);

  // ---------- idle / wake handling ----------
  if (next || enter || !digitalRead(BTN_NEXT) || !digitalRead(BTN_SELECT) ||
      !idleAllowed()) {
    lastInput = now;
  }

  if (faceOn) {
    if (next || enter || !idleAllowed()) {
      faceOn = false;  // wake up: the press only wakes, it does nothing else
      dirty = true;
    }
    next = enter = false;
  } else if (now - lastInput >= IDLE_MS) {
    faceOn = true;
    faceBegin(now);
  }

  // ---------- mode logic ----------
  switch (mode) {

    case HOME:
      if (next) {
        selected = (selected + 1) % 4;
        dirty = true;
      }

      if (enter) {
        dirty = true;

        switch (selected) {
          case 0: openBookList(); break;
          case 1: startWiFi();    break;
          case 2: startMusic();   break;
          default: speedIndex = (speedIndex + 1) % N_SPEEDS; break;
        }
      }
      break;

    case READER:
      if (paused && !book) {  // book picker
        if (itemCount) {
          if (next) {
            selected = (selected + 1) % itemCount;
            dirty = true;
          }
          if (enter) openBook(selected);
        } else if (next) {
          toHome();
        }
      }

      else if (finished) {
        if (enter) {
          if (book) book.close();
          toHome();
        }
      }

      else if (paused) {
        if (next) {
          if (book) book.close();
          toHome();
        } else if (enter) {
          paused = false;
          wordTimer = now;
          dirty = true;
        }
      }

      else {  // reading
        static uint32_t lastScroll = 0;

        if (enter) {
          paused = true;
          dirty = true;
        } else if (next || now - wordTimer >= speeds[speedIndex]) {
          if (nextWord()) wordTimer = now;
          else finished = true;
          dirty = true;
        } else if (wordLen > 10 && now / 250 != lastScroll) {
          lastScroll = now / 250;  // scroll long words
          dirty = true;
        }
      }
      break;

    case WIFI_MANAGER:
      if (server) server->handleClient();

      if (enter) {
        stopWiFi();
        toHome();
      }
      break;

    case MUSIC: {
      pumpAudio();

      if (next && itemCount) {
        playTrack((musicIndex + 1) % itemCount);
        dirty = true;
      }

      if (enter) {
        musicPaused = !musicPaused;
        dirty = true;
      }

      // hold both buttons for 1 s to leave
      static uint32_t bothSince = 0;

      if (!digitalRead(BTN_NEXT) && !digitalRead(BTN_SELECT)) {
        if (!bothSince) bothSince = now;

        if (now - bothSince > 1000) {
          stopMusic();
          toHome();
          bothSince = 0;
        }
      } else {
        bothSince = 0;
      }
      break;
    }
  }

  // ---------- drawing ----------
  bool busy = false;

  if (faceOn) {
    busy = faceFrame(now);
  } else if (dirty) {
    dirty = false;
    drawScreen();
    busy = true;
  }

  if (!busy) delay(2);
}
