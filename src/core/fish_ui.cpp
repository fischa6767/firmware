#ifdef FISH_UI
#include "fish_ui.h"
#include "core/display.h"
#include "core/led_control.h"
#include "core/mykeyboard.h"
#include "core/settings.h"
#include "fish_assets.h"
#include "fish_attack67.h"
#include <LittleFS.h>
#include "modules/others/audio.h"
#include <PNGdec.h>
#include <esp_heap_caps.h>

bool fishScreenHeld = true;

namespace {
constexpr uint16_t FISH_ACCENT = 0x7D9F; // light blue
constexpr int LOGO_W = 320, LOGO_H = 170;

struct Job {
    int16_t x, y;
    uint16_t pal[16]; // byte-swapped, ready for the panel
    uint16_t inside;  // battery fill color (byte-swapped)
    int16_t fillTo;   // battery: columns left of this are filled
    int16_t rows;     // 0 = whole picture, otherwise only this many rows from the top
};

inline uint16_t swap16(uint16_t c) { return (c >> 8) | (c << 8); }

// k = 0 gives a, k = 256 gives b
uint16_t mix(uint16_t a, uint16_t b, int k) {
    int r = (a >> 11) + ((((b >> 11) - (a >> 11)) * k) >> 8);
    int g = ((a >> 5) & 63) + (((((b >> 5) & 63) - ((a >> 5) & 63)) * k) >> 8);
    int l = (a & 31) + ((((b & 31) - (a & 31)) * k) >> 8);
    return (r << 11) | (g << 5) | l;
}

// Palette index: 0 background, 1-5 primary, 6-10 secondary, 11-14 accent, 15 inside of the battery
void makePalette(Job &j, uint16_t pri, uint16_t sec, uint16_t acc, uint16_t bg) {
    j.pal[0] = j.pal[15] = swap16(bg);
    for (int i = 1; i <= 5; i++) {
        j.pal[i] = swap16(mix(bg, pri, i * 256 / 5));
        j.pal[5 + i] = swap16(mix(bg, sec, i * 256 / 5));
    }
    for (int i = 1; i <= 4; i++) j.pal[10 + i] = swap16(mix(bg, acc, i * 64));
}

// One row of 4-bit pixels to the screen
void drawRow(const Job &j, const uint8_t *px, int row, int w) {
    if (j.rows && row >= j.rows) return;
    if (w > LOGO_W) w = LOGO_W;
    uint16_t line[LOGO_W];
    for (int x = 0; x < w; x++) {
        uint8_t p = (x & 1) ? px[x >> 1] & 15 : px[x >> 1] >> 4;
        line[x] = (p == 15 && x < j.fillTo) ? j.inside : j.pal[p];
    }
    tft.pushImage(j.x, j.y + row, w, 1, line);
}

int onLine(PNGDRAW *d) {
    drawRow(*static_cast<Job *>(d->pUser), d->pPixels, d->y, d->iWidth);
    return 1;
}

// Small sprites are stored unpacked: no decoder and no extra memory needed
void drawRaw(const uint8_t *px, int w, int h, const Job &j) {
    tft.drawPixel(0, 0, bruceConfig.bgColor); // Forces back communication with TFT
    for (int row = 0; row < h; row++) drawRow(j, px + row * w / 2, row, w);
}

bool decode(const uint8_t *data, size_t len, Job &j) {
    void *mem = heap_caps_malloc(sizeof(PNG), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mem) mem = malloc(sizeof(PNG));
    if (!mem) return false;
    PNG *png = new (mem) PNG();
    bool ok = png->openRAM(const_cast<uint8_t *>(data), len, onLine) == PNG_SUCCESS;
    if (ok) {
        tft.drawPixel(0, 0, bruceConfig.bgColor); // Forces back communication with TFT
        ok = png->decode(&j, 0) == PNG_SUCCESS;
        png->close();
    }
    png->~PNG();
    heap_caps_free(mem);
    return ok;
}

Job job(int x, int y, uint16_t bg) {
    Job j = {};
    j.x = x;
    j.y = y;
    makePalette(j, bruceConfig.priColor, bruceConfig.secColor, FISH_ACCENT, bg);
    return j;
}

float shaky(float p, float seed) { return 0.8f * sinf(p * 0.11f + seed) + 0.5f * sinf(p * 0.29f + seed * 2); }

// Hand-drawn line, 5 px wide band around (x, y) with a 2 px stroke in it
void shakyLine(int x, int y, int len, bool vertical, uint16_t color, uint16_t bg) {
    uint16_t c = swap16(color), b = swap16(bg);
    uint16_t buf[LOGO_W];
    if (len > LOGO_W) len = LOGO_W;
    if (len < 1) return;
    float seed = x * 0.7f + y * 0.3f;
    if (!vertical) {
        for (int r = 0; r < 5; r++) {
            for (int i = 0; i < len; i++) {
                int o = lroundf(1.5f + shaky(i, seed));
                buf[i] = (r == o || r == o + 1) ? c : b;
            }
            tft.pushImage(x, y - 2 + r, len, 1, buf);
        }
        return;
    }
    for (int i = 0; i < len; i += LOGO_W / 5) {
        int n = min(LOGO_W / 5, len - i);
        for (int r = 0; r < n; r++) {
            int o = lroundf(1.5f + shaky(i + r, seed));
            for (int k = 0; k < 5; k++) buf[r * 5 + k] = (k == o || k == o + 1) ? c : b;
        }
        tft.pushImage(x - 2, y + i, 5, n, buf);
    }
}

// Boot melody, made at boot so it needs no space in flash
#if defined(HAS_SPEAKER)
uint8_t *makePing(size_t &bytes) {
    constexpr int RATE = 22050;
    constexpr int N = RATE * 145 / 100;
    bytes = 44 + N * 2;
    uint8_t *wav = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wav) return nullptr;
    auto put = [&](int at, uint32_t v, int n) {
        for (int i = 0; i < n; i++) wav[at + i] = v >> (8 * i);
    };
    memcpy(wav, "RIFF", 4);
    put(4, bytes - 8, 4);
    memcpy(wav + 8, "WAVEfmt ", 8);
    put(16, 16, 4);
    put(20, 1, 2);
    put(22, 1, 2);
    put(24, RATE, 4);
    put(28, RATE * 2, 4);
    put(32, 2, 2);
    put(34, 16, 2);
    memcpy(wav + 36, "data", 4);
    put(40, N * 2, 4);

    int16_t *s = (int16_t *)(wav + 44);
    memset(s, 0, N * 2);
    // The ping, then two softer notes answer: start in ms, Hz, loudness, how fast it fades
    const float notes[][4] = {{0, 640, 17000, 6}, {450, 960, 11900, 8}, {600, 1280, 12750, 5}};
    for (const auto &n : notes) {
        float phase = 0, env = n[2], decay = expf(-n[3] / RATE);
        for (int i = n[0] * RATE / 1000, k = 0; i < N; i++, k++) {
            float t = (float)k / RATE;
            phase += 2 * PI * n[1] * (1 - 0.02f * min(t / 0.6f, 1.0f)) / RATE;
            if (phase > 4 * PI) phase -= 4 * PI;
            float a = sinf(phase) + 0.35f * sinf(phase / 2) + 0.22f * sinf(2 * phase);
            s[i] = constrain((int)(s[i] + a * env * min(t / 0.006f, 1.0f)), -32000, 32000);
            env *= decay;
        }
    }
    // Echoes: walk backwards so every tap still reads the dry signal
    const int tap[] = {684, 1257, 2051, 9261};
    const float gain[] = {0.28f, 0.24f, 0.2f, 0.3f};
    for (int i = N - 1; i >= 0; i--) {
        float v = s[i];
        for (int k = 0; k < 4; k++)
            if (i >= tap[k]) v += gain[k] * s[i - tap[k]];
        if (i > N - RATE / 4) v *= (float)(N - i) / (RATE / 4);
        s[i] = constrain((int)v, -32000, 32000);
    }
    return wav;
}
#endif

// Waits until `until` ms after `start`. Meanwhile the LED ring follows the loudness of the ping:
// it flashes with every note. wav may be null, then this is only a delay.
void waitWithPing(uint32_t start, uint32_t until, const uint8_t *wav, size_t bytes) {
#if defined(HAS_RGB_LED) && defined(HAS_SPEAKER)
    const int16_t *s = wav ? (const int16_t *)(wav + 44) : nullptr;
    const int count = wav ? (bytes - 44) / 2 : 0;
    while (s && millis() - start < until) {
        int at = (millis() - start) * 22050 / 1000, peak = 0;
        for (int i = at; i < at + 882 && i < count; i++) peak = max(peak, abs((int)s[i])); // next 40 ms
        int level = min(255, peak * 255 / 20000);
        level = level * level / 255; // eyes notice dim light more, so square it
        setLedColor(CRGB(level * 100 / 255, level * 20 / 255, level));
        vTaskDelay(pdMS_TO_TICKS(40));
    }
#endif
    uint32_t passed = millis() - start;
    if (passed < until) vTaskDelay(pdMS_TO_TICKS(until - passed));
}

struct Icon {
    const char *name;
    const uint8_t *data;
    size_t len;
};
#define FISH_ICON(label, id) {label, fish_##id##_png, sizeof(fish_##id##_png)}
const Icon ICONS[] = {
    FISH_ICON("WiFi", wifi),
    FISH_ICON("BLE", ble),
    FISH_ICON("RF", rf),
    FISH_ICON("NRF24", nrf),
    FISH_ICON("LoRa", lora),
    FISH_ICON("FM", fm),
    FISH_ICON("IR", ir),
    FISH_ICON("Ethernet", ethernet),
    FISH_ICON("GPS", gps),
    FISH_ICON("RFID", rfid),
    FISH_ICON("Files", files),
    FISH_ICON("JS Interpreter", interpreter),
    FISH_ICON("Clock", clock),
    FISH_ICON("Others", others),
    FISH_ICON("Wire Tools", wire),
    FISH_ICON("Config", config),
    FISH_ICON("Connect", connect),
};

bool batteryCharging = false;
int batteryX = 0, batteryY = 0;

bool logoFits() { return tftWidth >= LOGO_W && tftHeight >= LOGO_H; }
} // namespace

void fishBegin() {
    // The installer page's theme uses the same art, so the built-in version replaces it.
    bool installed = bruceConfig.themePath.endsWith("/fish/fish.json");
    bool firstTheme = bruceConfig.themePath == "/theme.json" && bruceConfig.secColor == 0x7BEF;
    // Bruce's own default purple on black, so the user never picked colors.
    bool stock = bruceConfig.themePath == "" && bruceConfig.priColor == 0xA80F && bruceConfig.bgColor == 0;
    if (!installed && !firstTheme && !stock) return;
    bruceConfig.themePath = "";
    bruceConfig.theme.fs = 0;
    bruceConfig.priColor = DEFAULT_PRICOLOR;
    bruceConfig.secColor = DEFAULT_SECCOLOR;
    bruceConfig.bgColor = DEFAULT_BGCOLOR;
    bruceConfig.saveFile();
}

void fishScreenOn(bool clear) {
    if (!fishScreenHeld) return;
    if (clear) tft.fillScreen(bruceConfig.bgColor);
    fishScreenHeld = false;
    setBrightness(bruceConfig.bright, false);
}

void fishBoot() {
    size_t pingSize = 0;
    uint8_t *ping = nullptr;
#if defined(HAS_SPEAKER)
    if (bruceConfig.soundEnabled) ping = makePing(pingSize);
#endif
    const uint8_t *light = ping;
#if defined(HAS_RGB_LED)
    if (light) { // the ring belongs to the melody now, even if it is off or dimmed in the settings
        ledEffects(false);
        setLedBrightness(70);
    }
#endif
    // Two frames, so starting up stays quick: the line halfway down with the upper half of
    // the logo above it, then the finished logo. The first one is drawn in the dark, so
    // light, line and ping all start together.
    tft.fillScreen(bruceConfig.bgColor);
    Job j = job(0, 0, bruceConfig.bgColor);
    j.rows = LOGO_H / 2;
    if (logoFits()) {
        decode(fish_logo_png, sizeof(fish_logo_png), j);
        tft.fillRect(0, LOGO_H / 2, LOGO_W, 2, bruceConfig.priColor);
    }
#if defined(HAS_SPEAKER)
    if (ping) playAudioBuffer(ping, pingSize);
#endif
    fishScreenOn(false);
    const uint32_t start = millis();
    if (logoFits()) {
        waitWithPing(start, 150, light, pingSize);
        j.rows = 0;
        decode(fish_logo_png, sizeof(fish_logo_png), j);
    }
    waitWithPing(start, 1550, light, pingSize); // the ping plays to its end; buttons don't skip this
#if defined(HAS_SPEAKER)
    if (ping) {
        if (isAudioPlaying()) stopAudioPlayback();
        for (int i = 0; i < 100 && isAudioPlaying(); i++) vTaskDelay(pdMS_TO_TICKS(10));
        if (!isAudioPlaying()) heap_caps_free(ping); // otherwise the sound task still reads it
    }
#endif
#if defined(HAS_RGB_LED)
    if (light) setLedBrightness(bruceConfig.ledBright); // setup() brings the color back afterwards
#endif
    // Forget buttons pressed meanwhile, otherwise they would open a menu
    for (volatile bool *b : {&AnyKeyPress, &SelPress, &EscPress, &PrevPress, &NextPress}) *b = false;
    tft.fillScreen(bruceConfig.bgColor);
}

bool fishDrawIcon(const char *name) {
    constexpr int W = 200, H = 142;
    if (tftWidth < W || tftHeight < LOGO_H) return false;
    for (const Icon &i : ICONS) {
        if (strcmp(i.name, name) != 0) continue;
        int x = (tftWidth - W) / 2, y = tftHeight - H - 1;
        tft.fillRect(0, y, x, H + 1, bruceConfig.bgColor);
        tft.fillRect(x + W, y, tftWidth - x - W, H + 1, bruceConfig.bgColor);
        Job j = job(x, y, bruceConfig.bgColor);
        return decode(i.data, i.len, j);
    }
    return false;
}

void fishFrame(int x, int y, int w, int h, uint16_t color, uint16_t bg) {
    shakyLine(x, y, w, false, color, bg);
    shakyLine(x, y + h - 1, w, false, color, bg);
    shakyLine(x, y, h, true, color, bg);
    shakyLine(x + w - 1, y, h, true, color, bg);
}

void fishCursor(int x, int y, uint16_t color, uint16_t bg) {
    Job j = {};
    j.x = x;
    j.y = y;
    makePalette(j, color, color, color, bg);
    drawRaw(fish_mini_raw, 24, 14, j);
}

void fishBadge(int x, int y, uint16_t bg) { drawRaw(fish_cursor_raw, 34, 20, job(x, y, bg)); }

void fishDrawSubmenu(int index, std::vector<Option> &options, const char *title) {
    const uint16_t bg = bruceConfig.bgColor, pri = bruceConfig.priColor, sec = bruceConfig.secColor;
    const int count = options.size();
    const int top = STATUS_BAR_HEIGHT + LH * FP + 4, bottom = tftHeight - 6;
    const int mid = top + (bottom - top) / 2, pitch = 34;
    const int right = tftWidth - 12; // keeps the scroll bar column free

    drawStatusBar();
    tft.drawPixel(0, 0, bg);
    tft.setTextSize(FP);
    tft.setTextColor(FISH_ACCENT, bg);
    tft.fillRect(0, STATUS_BAR_HEIGHT, right, LH * FP, bg);
    tft.drawString(title, BORDER_PAD_X, STATUS_BAR_HEIGHT, 1);
    tft.fillRect(0, top, right, tftHeight - top, bg);

    auto clip = [](const String &s, int chars) { return s.substring(0, max(chars, 1)); };
    int near = min((mid - top - FM * LH / 2) / pitch, (count - 1) / 2);
    // With exactly two entries the other one still has to be visible, below the selected one
    int below = (count == 2) ? 1 : near;
    tft.setTextSize(FM);
    for (int k = -near; k <= below; k++) {
        if (k == 0) continue;
        const Option &o = options[((index + k) % count + count) % count];
        tft.setTextColor(o.enabled ? mix(bg, FISH_ACCENT, 170) : TFT_DARKGREY, bg);
        tft.drawCentreString(
            clip(o.label, (right - 20) / (FM * LW)), right / 2, mid + k * pitch - FM * LH / 2, 1
        );
    }

    const Option &o = options[index];
    const int fishW = 34, gap = 8;
    int size = (int)o.label.length() * FG * LW + fishW + gap <= right - 12 ? FG : FM;
    String text = clip(o.label, (right - 12 - fishW - gap) / (size * LW));
    int textW = text.length() * size * LW;
    int x = (right - textW - fishW - gap) / 2;
    if (x < 4) x = 4;
    fishBadge(x, mid - 10, bg);
    x += fishW + gap;
    tft.setTextSize(size);
    tft.setTextColor(o.enabled ? pri : TFT_DARKGREY, bg);
    tft.drawString(text, x, mid - size * LH / 2, 1);
    shakyLine(x, mid + size * LH / 2 + 4, textW - size, false, sec, bg);

    int thumb = max(14, tftHeight / count);
    int pos = count > 1 ? (tftHeight - thumb) * index / (count - 1) : 0;
    tft.fillRect(right, STATUS_BAR_HEIGHT, tftWidth - right, tftHeight - STATUS_BAR_HEIGHT, bg);
    thumb = thumb * (tftHeight - STATUS_BAR_HEIGHT) / tftHeight;
    pos = STATUS_BAR_HEIGHT + pos * (tftHeight - STATUS_BAR_HEIGHT) / tftHeight;
    tft.fillRoundRect(tftWidth - 7, pos + 1, 4, max(8, thumb - 3), 2, sec);
}

void fishBattery(int bat, bool charging) {
    constexpr int W = 40, H = 20;
    const uint16_t bg = bruceConfig.bgColor;
    bool low = bat < 16 && !charging;
    batteryCharging = charging;
    batteryX = tftWidth - W - 6;
    batteryY = 5;

    Job j = {};
    j.x = batteryX;
    j.y = batteryY;
    uint16_t edge = low ? TFT_RED : bruceConfig.priColor;
    makePalette(j, edge, edge, edge, bg);
    j.inside = swap16(low ? TFT_RED : bruceConfig.secColor);
    j.fillTo = 2 + (W - 4) * constrain(bat, 0, 100) / 100;
    drawRaw(fish_battery_raw, W, H, j);

    // Percentage, then a 12 px column in front of the mouth for the bubbles
    const int textRight = batteryX - 13, textW = 4 * LW * FP;
    tft.fillRect(textRight - textW, BORDER_PAD_X, textW, LH * FP, bg);
    tft.setTextSize(FP);
    tft.setTextColor(bruceConfig.priColor, bg);
    tft.drawRightString(String(bat) + "%", textRight, BORDER_PAD_X, 1);
    if (!charging) tft.fillRect(batteryX - 12, batteryY, 12, H, bg);
}

void fishTick() {
    static uint32_t last = 0;
    static int phase = 0;
    if (!batteryCharging || millis() - last < 260) return;
    last = millis();
    phase = (phase + 1) % 6;
    tft.fillRect(batteryX - 12, batteryY, 12, 20, bruceConfig.bgColor);
    for (int b = 0; b < 2; b++) {
        int p = (phase + b * 3) % 6;
        tft.drawCircle(batteryX - 5 - (p & 1) - b * 3, batteryY + 16 - p * 3, p > 2 ? 2 : 1, FISH_ACCENT);
    }
}

// ---- Loading screens: a fish swimming along a line ----
namespace {
int swimX = -100; // where the fish was drawn last, -100 = nowhere

// permille: how far along the line the fish is. The line behind it turns purple.
void swimTo(int permille) {
    const int lane = 30, laneW = tftWidth - 60, y = tftHeight / 2 + 6;
    int done = laneW * constrain(permille, 0, 1000) / 1000;
    int x = lane + constrain(done - 17, 0, laneW - 34);
    if (swimX >= 0 && abs(x - swimX) < 3 && permille < 1000) return;
    if (swimX >= 0) tft.fillRect(swimX, y, 34, 20, bruceConfig.bgColor);
    swimX = x;
    if (done > 0) shakyLine(lane, y + 26, done, false, bruceConfig.secColor, bruceConfig.bgColor);
    bool wag = (x / 6) & 1;
    drawRaw(wag ? fish_swim_raw : fish_cursor_raw, 34, 20, job(x, y, bruceConfig.bgColor));
}

void swimStart(const String &text) {
    const int mid = tftHeight / 2;
    int size = (int)text.length() * FM * LW <= tftWidth - 20 ? FM : FP;
    tft.fillRect(6, mid - 44, tftWidth - 12, 84, bruceConfig.bgColor);
    tft.setTextSize(size);
    tft.setTextColor(bruceConfig.priColor, bruceConfig.bgColor);
    tft.drawCentreString(text.substring(0, (tftWidth - 20) / (size * LW)), tftWidth / 2, mid - 28, 1);
    shakyLine(30, mid + 32, tftWidth - 60, false, mix(bruceConfig.bgColor, FISH_ACCENT, 90), bruceConfig.bgColor);
    swimX = -100;
}
} // namespace

void fishProgress(int progress, int total, const String &text) {
    static int lastProgress = -1, lastTotal = -1;
    if (total < 1) total = 1;
    if (progress == lastProgress && total == lastTotal && progress != 0) return;
    bool start = progress <= 0 || progress < lastProgress || total != lastTotal || lastProgress >= lastTotal;
    lastProgress = progress;
    lastTotal = total;
    if (start) {
        tft.fillRect(6, STATUS_BAR_HEIGHT - 3, tftWidth - 12, tftHeight - STATUS_BAR_HEIGHT - 5, bruceConfig.bgColor);
        swimStart(text);
    }
    swimTo((int64_t)progress * 1000 / total);
}

#define FISH_ATTACK_PATH "/fish/attack67.gif"

// Write the user's attack fish to LittleFS once, or again if the firmware carries a new one.
void fishInstallAssets() {
    File f = LittleFS.open(FISH_ATTACK_PATH, FILE_READ);
    size_t have = f ? f.size() : 0;
    if (f) f.close();
    if (have == sizeof(fish67_gif)) return;
    if (!LittleFS.exists("/fish")) LittleFS.mkdir("/fish");
    f = LittleFS.open(FISH_ATTACK_PATH, FILE_WRITE, true);
    if (f) {
        f.write(fish67_gif, sizeof(fish67_gif));
        f.close();
    }
}

bool fishIsAttackText(const String &text) {
    String t = text;
    t.toLowerCase();
    static const char *verbs[] = {"spam",   "deauth",  "jam",    "transmit", "sending", "send ",
                                  "flood",  "attack",  "inject", "beacon",   "karma",   "pwn",
                                  "replay", "brute",   "nuke",   "disassoc", "evil"};
    for (auto v : verbs)
        if (t.indexOf(v) >= 0) return true;
    return false;
}

void fishAttack(const String &text, int ms) {
    // Looped attacks call their banner every pass; only replay the clip now and then, so the
    // attack is not paused for over a second on every iteration.
    static String last;
    static uint32_t lastTs = 0;
    uint32_t now = millis();
    if (text == last && now - lastTs < 5000) return;
    last = text;
    lastTs = now;
#if !defined(LITE_VERSION)
    if (LittleFS.exists(FISH_ATTACK_PATH)) {
        tft.fillScreen(bruceConfig.bgColor);
        showGif(&LittleFS, FISH_ATTACK_PATH, 0, 0, true, ms, true); // loops, then the grin stays
        return;
    }
#endif
    fishBusy(text); // fallback if the file is missing (never re-enters displayRedStripe)
}

void fishBusy(const String &text) {
    // Nothing reports how far this is, so every new message moves the fish on a bit
    static int place = 0;
    place = place >= 900 ? 150 : place + 150;
    swimStart(text);
    swimTo(place);
}
#endif
