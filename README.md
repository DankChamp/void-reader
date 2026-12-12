# VOID READER v3 — Desk Robot Edition

**A pocket-sized ESP32 speed reader, music player, wireless SD card manager, and desk companion robot.**

VOID READER v3 turns an ESP32, a 128×64 OLED, and a microSD module into a self-contained reading device with a personality. When idle, it wakes up as an animated desk robot face with 17 distinct expressions and behaviors — it looks around, blinks, breathes, sleeps, laughs, and reacts.

---

## What's New in v3 (Desk Robot Edition)

| Feature | v2.1 | v3 |
|---------|------|-----|
| **Idle Face** | ❌ | ✅ 17 animated expressions |
| **Eye Tracking** | ❌ | ✅ Random drift, gaze shifts |
| **Breathing Animation** | ❌ | ✅ Continuous subtle motion |
| **Blinking** | ❌ | ✅ Natural + double blinks |
| **Mood Expressions** | ❌ | Happy, Sad, Angry, Sleepy, Love, Surprise, Curious, Suspicious, Dizzy, Nervous, Laughing, Winking, Singing, Sneezing, Rolling, Scanning, Looking |
| **Effects Layer** | ❌ | Hearts, ZZZ, Sweat, Tears, Sparks, Music Notes, Anger marks, Exclamation, Question marks |
| **Body Motion** | ❌ | Bounce, Sway, Wobble, Nod, Shake |

---

## Features

### 📖 RSVP Speed Reader
- One word at a time, centered on the OLED
- 6 preset speeds (50–300 WPM)
- Long words scroll horizontally
- Pause/resume with SELECT, skip with NEXT

### 🎵 Bluetooth Music Player
- MP3s from `/music` on SD card
- Streams via A2DP to headphones/speakers
- Auto-advance, pause/resume, next track
- Ring buffer for smooth playback

### 🌐 Wi-Fi SD Card Manager
- Soft AP: `VOID-READER` / `voidreader`
- Web UI at `http://192.168.4.1`
- Upload books (`.txt`) and music (`.mp3`)
- Delete files, view sizes

### 🤖 Desk Robot Face (Idle Mode)
After 10 seconds of inactivity, the face appears with:
- **Procedural animation** — no bitmaps, all primitives (saves RAM)
- **11-parameter pose system** — gaze, eye size, lids, tilt, cheeks, mouth curve/width/open
- **3 always-on layers**: breathing, random eye drift, random blinks
- **17 scripted animations** chained randomly (never repeats last two)
- **10 effect types** rendered in margins (hearts, ZZZ, sparks, etc.)
- **6 body motion types**: shake, bounce, sway, wobble, nod, none
- **3 eye styles**: normal, heart, spiral
- Wakes instantly on any button press (press is swallowed)

---

## Hardware

| Component | Pins |
|-----------|------|
| **ESP32-WROOM-32** | — |
| **SSD1306 OLED** 128×64 I²C | SDA=21, SCL=22, Addr=0x3C |
| **microSD (SPI)** | CS=13, SCK=18, MISO=19, MOSI=23 |
| **Button: NEXT** | GPIO 32 → GND |
| **Button: SELECT** | GPIO 33 → GND |

Buttons use `INPUT_PULLUP` (active LOW), debounced 30 ms.

---

## SD Card Layout

```
/                 books (*.txt) — Wi-Fi uploads land here
/books/           books (*.txt)
/music/           tracks (*.mp3)
```

Created automatically on first boot. Limit: 40 books, 30 tracks.

---

## Build & Flash

### Arduino IDE 2.x

1. **Board Manager**: Install *ESP32 Arduino* (Espressif)
2. **Library Manager** → Install:
   - `Adafruit GFX Library`
   - `Adafruit SSD1306`
   - `ESP32-A2DP` (Phil Schatzmann)
   - `ESP8266Audio` (Earle Philhower)
3. Open `sketch_dec01a.ino`
4. **Tools → Board → ESP32 Dev Module**
5. **Tools → Partition Scheme → Huge APP (3MB No OTA/1MB SPIFFS)**
6. Upload at 921600 baud

---

## Controls

| Mode | NEXT | SELECT | Both (1s) |
|------|------|--------|-----------|
| **Home** | Cycle menu | Open item | — |
| **Book List** | Next book | Open book | — |
| **Reading** | Skip word | Pause/resume | — |
| **Paused Reading** | Back to home | Resume | — |
| **WiFi Manager** | — | Exit | — |
| **Music** | Next track | Pause/resume | Exit music |
| **Idle Face** | Wake (swallowed) | Wake (swallowed) | Wake (swallowed) |

---

## Idle Face Animations

| Animation | Mood | Effects | Body Motion |
|-----------|------|---------|-------------|
| `A_LOOK` | Alert | — | — |
| `A_SCAN` | Scanning | — | — |
| `A_HAPPY` | Joy | Sparks | Bounce |
| `A_LAUGH` | Laughter | — | Bounce |
| `A_WINK` | Playful | Spark | — |
| `A_SURPRISE` | Shock | Exclamation | — |
| `A_SAD` | Sadness | Tears | — |
| `A_ANGRY` | Anger | Anger marks | Shake |
| `A_SLEEPY` | Tired | ZZZ | Nod |
| `A_LOVE` | Affection | Hearts | Sway/Bounce |
| `A_DIZZY` | Confusion | — | Wobble |
| `A_CURIOUS` | Interest | Question | — |
| `A_SUSPECT` | Suspicion | — | — |
| `A_ROLL` | Eye roll | — | — |
| `A_SING` | Singing | Music notes | Sway |
| `A_SNEEZE` | Sneeze | — | Shake |
| `A_NERVOUS` | Anxiety | Sweat | Shake |

---

## Architecture Notes

- **Single sketch** — no external dependencies beyond libraries
- **No `String` objects** — static buffers, manual memory management
- **Ring buffer audio** — 4096 stereo frames (16 KB), allocated only in MUSIC mode
- **Face state** — ~100 bytes RAM, all animation data in flash (PROGMEM via `const`)
- **Partition scheme** — requires Huge APP (3 MB) for Bluetooth + MP3 + WiFi + Face
- **WiFi/BT mutual exclusion** — WiFi off during music, BT off during WiFi

---

## Troubleshooting

| Symptom | Fix |
|---------|-----|
| `SD CARD ERROR` | Check FAT32, CS=13, try `4000000` Hz SPI |
| OLED blank | Try `OLED_ADDR 0x3D`, verify SDA/SCL |
| Sketch too big | Use **Huge APP** partition scheme |
| No audio on earbuds | Put earbuds in pairing mode *before* entering Music mode |
| Audio stutters | Lower MP3 bitrate, ensure WiFi is off (auto) |
| Book not listed | Must be `.txt` in `/` or `/books`, non-zero size |
| Web page unreachable | Connect to `VOID-READER` AP first, then `192.168.4.1` |

---

## License

No license file yet — add MIT or GPL-3.0 before redistributing.

Third-party libraries retain their own licenses (see links above).

---

## Credits

- **ESP32 Arduino Core** — Espressif
- **Adafruit GFX & SSD1306** — Adafruit
- **ESP32-A2DP** — Phil Schatzmann
- **ESP8266Audio** — Earle Philhower

Desk robot face animation system: original procedural implementation, no external assets.