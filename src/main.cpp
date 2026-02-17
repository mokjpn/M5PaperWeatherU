/*
 * 天気予報常時表示アプリケーション
 *
 * 本プログラムは M5Paper / M5Paper S3 向けに設計されています。M5Unified
 * ライブラリと ArduinoJson ライブラリを用いて OpenWeatherMap の One
 * Call API から 7 日間の天気予報を取得し、電子ペーパー画面に描画し
 * ます。画面には最高気温・最低気温・降水確率・降水量のグラフと天気
 * アイコンを表示し、情報取得日時も併記します。更新間隔は secrets.h の
 * UPDATE_INTERVAL_SECONDS で設定し、それ以外の時間は低消費電力モード
 * で待機します。
 *
 * 機密情報（Wi‑Fi SSID、パスワード、API キーなど）は include/
 * secrets.h 内にまとめてあり、このファイルを編集してご自身の環境に
 * 合わせてください。
 */

#if __has_include(<LittleFS.h>)
#include <LittleFS.h>
#define WEATHER_FS LittleFS
#elif __has_include(<SPIFFS.h>)
#include <SPIFFS.h>
#define WEATHER_FS SPIFFS
#else
#error "Neither LittleFS nor SPIFFS is available on this platform."
#endif
#include <M5Unified.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include <sys/time.h>
#include <stdlib.h>
#ifdef ARDUINO_ARCH_ESP32
#include <esp_sntp.h>
#include <esp_sleep.h>
#endif

#include "secrets.h"

// ===== Compile-time switch =====
// Define PAPER_FORCE_LIGHTSLEEP in platformio.ini (build_flags = -D PAPER_FORCE_LIGHTSLEEP)
// to force Light Sleep (internal RTC) on units where Deep Sleep cannot wake on battery.
#ifdef PAPER_FORCE_LIGHTSLEEP
  #define PAPER_USE_LIGHTSLEEP 1
#else
  #define PAPER_USE_LIGHTSLEEP 0
#endif

// NTP サーバ。日本の NICT サーバを優先的に利用し、他にもバックアップを指定します。
static const char *ntpServers[] = {
    "ntp.nict.jp",
    "time.google.com",
    "pool.ntp.org"
};

// 天気予報データを 7 日分保持する構造体
struct ForecastDay {
    time_t dt;       // Unix タイムスタンプ
    float temp_max;  // 予想最高気温 (℃)
    float temp_min;  // 予想最低気温 (℃)
    float pop;       // 降水確率 (0.0〜1.0)
    float rain;      // 予想降水量 (mm)。降雪量も含む
    uint16_t weatherId; // OpenWeatherMap の天気 ID
};

// 7 日分の予報配列
static ForecastDay forecast[7];
static struct tm lastFetchLocalTime = {};     // ローカルタイムで保持した取得時刻
static bool lastFetchLocalTimeValid = false;  // lastFetchLocalTime が有効かどうか

// NTP 同期の状態を保持して画面に表示するための簡易フラグ
enum class NtpState { NotAttempted, InProgress, Ok, Timeout, NoWifi };
static NtpState g_ntpState = NtpState::NotAttempted;

// WiFi起動前にバッテリー情報をキャッシュ（WiFi起動後はADCが使えなくなるため）
static int g_cachedBatteryLevel = -1;
static float g_cachedBatteryVoltage = 0.0f;
static bool g_batteryEstimatedFromVoltage = false;
static String g_lastFetchError = "";

static uint16_t colorFromGray(uint8_t level);

// Wi‑Fi 接続失敗時の画面表示
static void showWifiErrorScreen() {
    auto &d = M5.Display;
    d.setEpdMode(epd_mode_t::epd_quality);
    d.clear();
    d.setTextColor(colorFromGray(0));
    d.setFont(&fonts::lgfxJapanGothicP_28);
    d.setCursor(10, 40);
    d.println("WiFi に接続できません");
    d.setFont(&fonts::lgfxJapanGothicP_16);
    d.setCursor(10, 90);
    d.printf("SSID: %s", WIFI_SSID);
    d.setCursor(10, 120);
    d.println("電波状況やパスワードを確認してください。");
    d.setCursor(10, 150);
    d.println("しばらくして自動的に再試行します。");
}

// Wi‑Fi 接続処理
static bool connectWiFi() {
    if (WiFi.status() == WL_CONNECTED) {
        return true;
    }
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    // 接続待ち (最大 15 秒程度)
    int retries = 0;
    while (WiFi.status() != WL_CONNECTED && retries < 30) {
        delay(500);
        retries++;
    }
    return WiFi.status() == WL_CONNECTED;
}

// タイマでスリープに入る。通常は Deep Sleep、
// PAPER_FORCE_LIGHTSLEEP 定義時は Light Sleep を使用する。
static void enterSleepFor(uint32_t seconds) {
    Serial.printf("Entering %s for %lu seconds.\n",
                  PAPER_USE_LIGHTSLEEP ? "light sleep" : "deep sleep",
                  static_cast<unsigned long>(seconds));

#if PAPER_USE_LIGHTSLEEP
    // ---- Light Sleep path (internal RTC). Display is put to sleep, Wi‑Fi is already OFF above. ----
    M5.Display.sleep();
    delay(50);
    esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(seconds) * 1000000ULL);
    esp_light_sleep_start();
    // Light sleep 復帰後はコードが続行するため、アプリ構造を合わせるために再起動して setup() からやり直す。
    ESP.restart();
#else
    // ---- Deep Sleep path (default). Prefer board power API; fallback to esp_deep_sleep_start. ----
    M5.Display.sleep();
    // Ensure ESP32 internal timer wakeup is armed even if PMIC timer setup fails.
    esp_err_t wakeErr = esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(seconds) * 1000000ULL);
    if (wakeErr != ESP_OK) {
        Serial.printf("Failed to enable timer wakeup (err=%d). Continuing with PMIC timer.\n", static_cast<int>(wakeErr));
    }
    M5.Power.timerSleep(seconds);
    // ここに到達する場合はスリープ移行が失敗している。
    Serial.println("M5.Power.timerSleep returned unexpectedly. Falling back to esp_deep_sleep_start.");
    M5.Display.wakeup();
    M5.Display.setEpdMode(epd_mode_t::epd_quality);
    M5.Display.clear();
    M5.Display.setFont(&fonts::lgfxJapanGothicP_24);
    M5.Display.setTextColor(colorFromGray(0));
    M5.Display.setCursor(10, 60);
    M5.Display.println("スリープ移行に失敗しました\nWi‑Fi 電波状況を確認してください");
    M5.Display.setFont(&fonts::lgfxJapanGothicP_16);
    M5.Display.setCursor(10, 130);
    M5.Display.println("電源ボタン長押しで再起動できます");
    M5.Display.display();
    delay(2000);
    esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(seconds) * 1000000ULL);
    esp_deep_sleep_start();
#endif
}

// OpenWeatherMap API からデータを取得して forecast 配列を更新する
static bool fetchWeather() {
    if (!connectWiFi()) {
        Serial.println("Wi-Fi 接続に失敗しました。");
        g_lastFetchError = "Wi-Fi connection failed.";
        // 明示的に失敗内容を表示
        showWifiErrorScreen();
        M5.Display.display();
        return false;
    }
    // One Call API 3.0 で 7 日間の予報を取得します。minutely, hourly は除外
    String url = String("http://api.openweathermap.org/data/3.0/onecall?lat=") + String(OPENWEATHER_LATITUDE, 4) +
                 "&lon=" + String(OPENWEATHER_LONGITUDE, 4) +
                 "&units=metric&lang=ja&exclude=minutely,hourly,alerts,current" +
                 "&appid=" + OPENWEATHER_API_KEY;

    HTTPClient http;
    if (!http.begin(url)) {
        Serial.println("HTTP begin に失敗しました。");
        g_lastFetchError = "HTTP begin failed.";
        return false;
    }
    int httpCode = http.GET();
    if (httpCode != HTTP_CODE_OK) {
        String errStr = http.errorToString(httpCode);
        Serial.printf("HTTP リクエストに失敗しました。コード: %d (%s)\n", httpCode, errStr.c_str());
        String body = http.getString();
        if (body.length() > 0) {
            Serial.println("HTTP エラーレスポンス:");
            Serial.println(body);
        }
        g_lastFetchError = "HTTP " + String(httpCode) + " (" + errStr + ")";
        if (body.length() > 0) {
            const size_t kMaxBodyLen = 180;
            if (body.length() > kMaxBodyLen) {
                body = body.substring(0, kMaxBodyLen) + "...";
            }
            g_lastFetchError += "\n" + body;
        }
        http.end();
        return false;
    }
    // 応答ボディをパース
    WiFiClient *stream = http.getStreamPtr();
    // ArduinoJson の DynamicJsonDocument を利用。PSRAM を使って動的に確保する。
    const size_t capacity = 64 * 1024; // 十分な容量を確保
    DynamicJsonDocument doc(capacity);
    DeserializationError error = deserializeJson(doc, *stream);
    http.end();
    if (error) {
        Serial.print(F("JSON の解析に失敗しました: "));
        Serial.println(error.c_str());
        g_lastFetchError = String("JSON parse failed: ") + error.c_str();
        return false;
    }
    // daily 配列をパース。最初の要素は当日(0日後)のため、7つ分読み込む
    JsonArray daily = doc["daily"].as<JsonArray>();
    int index = 0;
    for (JsonObject day : daily) {
        if (index >= 7) break;
        forecast[index].dt = day["dt"].as<time_t>();
        forecast[index].temp_max = day["temp"]["max"].as<float>();
        forecast[index].temp_min = day["temp"]["min"].as<float>();
        // 降水確率 pop は 0〜1 範囲
        forecast[index].pop = day.containsKey("pop") ? day["pop"].as<float>() : 0.0f;
        // 雨量または雪量。
        float rain = 0.0f;
        if (day.containsKey("rain")) {
            rain = day["rain"].as<float>();
        }
        if (day.containsKey("snow")) {
            // 雪も降水量に加算
            rain += day["snow"].as<float>();
        }
        forecast[index].rain = rain;
        // weather の先頭要素の id を取得
        forecast[index].weatherId = day["weather"][0]["id"].as<uint16_t>();
        index++;
    }

    // 取得時刻（ローカル）を記録する。NTP 同期済みならその時刻、未同期時は現在のローカル時刻を使用。
    struct tm currentLocalTime;
    if (getLocalTime(&currentLocalTime)) {
        lastFetchLocalTime = currentLocalTime;
        lastFetchLocalTimeValid = true;
    } else {
        lastFetchLocalTimeValid = false;
    }
    return true;
}

// 曜日を日本語1文字で返すヘルパー
static const char* weekdayJP(int wday) {
    switch (wday) {
    case 0: return "日";
    case 1: return "月";
    case 2: return "火";
    case 3: return "水";
    case 4: return "木";
    case 5: return "金";
    case 6: return "土";
    }
    return "";
}

// グレースケールカラーの定義
static uint16_t colorFromGray(uint8_t level) {
    // level: 0 (黒) 〜 255 (白)
    return M5.Display.color565(level, level, level);
}

// 雲を描くヘルパー: 複数の丸を重ねて雲形を作る
static void drawCloud(int x, int y, int w, int h, uint16_t fillColor, uint16_t outlineColor) {
    auto &d = M5.Display;
    int r = h / 3;
    // 中央部
    d.fillRoundRect(x, y + r, w, h - r, r, fillColor);
    // 上部の丸
    d.fillCircle(x + r, y + r, r, fillColor);
    d.fillCircle(x + w / 2, y, r * 4 / 3, fillColor);
    d.fillCircle(x + w - r, y + r, r, fillColor);
    // 輪郭
    d.drawRoundRect(x, y + r, w, h - r, r, outlineColor);
    d.drawCircle(x + r, y + r, r, outlineColor);
    d.drawCircle(x + w / 2, y, r * 4 / 3, outlineColor);
    d.drawCircle(x + w - r, y + r, r, outlineColor);
}

// 太陽を描くヘルパー: 中心と半径および光線長
static void drawSun(int cx, int cy, int r, uint16_t color) {
    auto &d = M5.Display;
    // 本体
    d.fillCircle(cx, cy, r, color);
    // 光線 (8本)
    int len = r * 3 / 2;
    for (int i = 0; i < 8; ++i) {
        float angle = i * M_PI / 4.0f;
        int x1 = cx + cos(angle) * (r + 2);
        int y1 = cy + sin(angle) * (r + 2);
        int x2 = cx + cos(angle) * len;
        int y2 = cy + sin(angle) * len;
        d.drawLine(x1, y1, x2, y2, color);
    }
}

// 落雷を描くヘルパー: ジグザグの稲妻
static void drawLightning(int x, int y, int w, int h, uint16_t color) {
    auto &d = M5.Display;
    int x0 = x + w / 2;
    int y0 = y;
    int x1 = x0 - w / 6;
    int y1 = y + h / 3;
    int x2 = x0 + w / 6;
    int y2 = y + h * 2 / 3;
    int x3 = x0;
    int y3 = y + h;
    d.drawLine(x0, y0, x1, y1, color);
    d.drawLine(x1, y1, x2, y2, color);
    d.drawLine(x2, y2, x3, y3, color);
}

// 雨滴を描くヘルパー: 短い垂直線や丸
static void drawRainDrops(int x, int y, int w, int h, int count, uint16_t color) {
    auto &d = M5.Display;
    // ドロップを楕円＋尖りで表現してもう少し洗練させる
    for (int i = 0; i < count; ++i) {
        int rx = x + (w / (count + 1)) * (i + 1);
        int ry = y + h / 4;
        int rw = w / (count + 3);
        int rh = h * 3 / 4;
        // 上部の尖り
        d.fillTriangle(rx, ry, rx - rw/2, ry + rh/3, rx + rw/2, ry + rh/3, color);
        // 下部の楕円
        d.fillEllipse(rx, ry + rh/2, rw/2, rh/2, color);
    }
}

// 雪片を描くヘルパー: 星形を描画
static void drawSnowFlake(int cx, int cy, int size, uint16_t color) {
    auto &d = M5.Display;
    int r = size / 4;
    // 中心の丸
    d.fillCircle(cx, cy, r / 2, color);
    // 放射線 (6本)
    for (int i = 0; i < 6; ++i) {
        float angle = i * M_PI / 3.0f;
        int x1 = cx + cos(angle) * r;
        int y1 = cy + sin(angle) * r;
        int x2 = cx + cos(angle) * (r * 2);
        int y2 = cy + sin(angle) * (r * 2);
        d.drawLine(x1, y1, x2, y2, color);
    }
}

// 霧・もやを描くヘルパー: 水平方向の線を複数描画
static void drawFog(int x, int y, int w, int h, uint16_t color) {
    auto &d = M5.Display;
    int lines = 4;
    for (int i = 0; i < lines; ++i) {
        int yy = y + (h * (i + 1)) / (lines + 1);
        d.drawLine(x, yy, x + w, yy, color);
    }
}

// 天気 ID からアイコンを描画する。size はアイコンの幅、高さは幅に比例します。
static String getWeatherIconPath(uint16_t weatherId) {
    if (weatherId >= 200 && weatherId < 300) return String("/icons/thunder.png");
    if (weatherId >= 300 && weatherId < 400) return String("/icons/drizzle.png");
    if (weatherId >= 500 && weatherId < 600) return String("/icons/rain.png");
    if (weatherId >= 600 && weatherId < 700) return String("/icons/snow.png");
    if (weatherId >= 700 && weatherId < 800) return String("/icons/fog.png");
    if (weatherId == 800) return String("/icons/clear.png");
    if (weatherId > 800 && weatherId < 900) return String("/icons/clouds.png");
    return String("/icons/unknown.png");
}

static void drawWeatherIcon(uint16_t weatherId, int x, int y, int size) {
    auto &d = M5.Display;
    String path = getWeatherIconPath(weatherId);
    if (WEATHER_FS.exists(path)) {
        // drawPngFile(FS, path, x, y, maxW, maxH)
        // scale_x / scale_y に -1 を指定すると maxWidth / maxHeight に合わせて拡縮される
        d.drawPngFile(static_cast<fs::FS&>(WEATHER_FS), path.c_str(), x, y, size, size, 0, 0, -1.0f, -1.0f);
        return;
    }
    // fallback to vector drawing if PNG not available
    uint16_t fg = colorFromGray(0);
    uint16_t fillLight = colorFromGray(220);
    uint16_t fillDark = colorFromGray(160);
    if (weatherId >= 200 && weatherId < 300) {
        drawCloud(x, y + size / 4, size, size / 2, fillDark, fg);
        drawLightning(x + size / 4, y + size / 2, size / 2, size / 2, fg);
        drawRainDrops(x, y + size * 3 / 4, size, size / 4, 3, fg);
    } else if (weatherId >= 300 && weatherId < 400) {
        drawCloud(x, y + size / 4, size, size / 2, fillDark, fg);
        drawRainDrops(x, y + size * 3 / 4, size, size / 4, 2, fg);
    } else if (weatherId >= 500 && weatherId < 600) {
        drawCloud(x, y + size / 4, size, size / 2, fillDark, fg);
        drawRainDrops(x, y + size * 3 / 4, size, size / 4, 4, fg);
    } else if (weatherId >= 600 && weatherId < 700) {
        drawCloud(x, y + size / 4, size, size / 2, fillDark, fg);
        int cx = x + size / 4;
        int cy = y + size * 3 / 4;
        drawSnowFlake(cx, cy, size / 4, fg);
        drawSnowFlake(cx + size / 3, cy, size / 4, fg);
        drawSnowFlake(cx + 2 * size / 3, cy, size / 4, fg);
    } else if (weatherId >= 700 && weatherId < 800) {
        drawFog(x, y + size / 2, size, size / 3, fg);
    } else if (weatherId == 800) {
        drawSun(x + size / 2, y + size / 2, size / 3, fg);
    } else if (weatherId > 800 && weatherId < 900) {
        if (weatherId == 801 || weatherId == 802) {
            drawSun(x + size / 2, y + size / 2, size / 4, fg);
            drawCloud(x + size / 4, y + size / 3, size * 3 / 4, size / 2, fillDark, fg);
        } else {
            drawCloud(x, y + size / 4, size, size / 2, fillDark, fg);
            drawCloud(x + size / 6, y + size / 6, size, size / 2, fillLight, fg);
        }
    } else {
        d.setTextColor(fg);
        d.setTextSize(1);
        d.drawString("?", x + size / 4, y + size / 4);
    }
}

// グラフおよび情報を描画する
static void renderScreen() {
    auto &d = M5.Display;
    // 電子ペーパーは更新に時間がかかるため、最初に高速モードに切り替える
    d.setEpdMode(epd_mode_t::epd_quality);
    d.clear();
    // 画面サイズの取得
    int width = d.width();
    int height = d.height();

    // ヘッダー: 都市名と更新日時
    // 日本語を正しく表示するため M5Unified の組み込み日本語フォントを使う
    d.setFont(&fonts::lgfxJapanGothicP_24);
    d.setTextColor(colorFromGray(0));
    d.setCursor(10, 30);
    d.printf("%s の天気予報", CITY_NAME);
    // 更新日時（デバイスが保持するローカル時刻を使用）
    struct tm timeinfo;
    if (lastFetchLocalTimeValid) {
        timeinfo = lastFetchLocalTime;
    } else if (!getLocalTime(&timeinfo)) {
        // それでも取得できない場合は現在のシステム時刻をローカル変換して使用
        time_t nowSec = time(nullptr);
        localtime_r(&nowSec, &timeinfo);
    }
    char buf[32];
    strftime(buf, sizeof(buf), "%Y/%m/%d %H:%M", &timeinfo);
    d.setFont(&fonts::lgfxJapanGothicP_16);
    d.setCursor(10, 55);
    d.printf("更新: %s", buf);
    // NTP 同期状態を右上に表示（小さく）
    const char* ntpText = "";
    switch (g_ntpState) {
        case NtpState::Ok: ntpText = "NTP: OK"; break;
        case NtpState::InProgress: ntpText = "NTP: 同期中"; break;
        case NtpState::Timeout: ntpText = "NTP: タイムアウト"; break;
        case NtpState::NoWifi: ntpText = "NTP: Wi‑Fiなし"; break;
        case NtpState::NotAttempted: default: ntpText = "NTP: 未実施"; break;
    }
    d.setFont(&fonts::lgfxJapanGothicP_12);
    int16_t w = d.textWidth(ntpText);
    int16_t rightMargin = 10;
    int16_t rightX = d.width() - w - rightMargin;
    d.setCursor(rightX, 14);
    d.print(ntpText);
    // その下にバッテリー残量（%）と電圧を表示
    // WiFi起動後はADCが使えないため、事前にキャッシュした値を使用
    int batt = g_cachedBatteryLevel;
    float voltage = g_cachedBatteryVoltage;
    bool estimatedFromVoltage = g_batteryEstimatedFromVoltage;
    
    // パーセントと電圧を併記（電圧から推定した場合は * マークを付ける）
    char battText[40];
    if (batt >= 0 && batt <= 100 && voltage > 0.0f) {
        if (estimatedFromVoltage) {
            snprintf(battText, sizeof(battText), "電池: %d%%* (%.2fV)", batt, voltage);
        } else {
            snprintf(battText, sizeof(battText), "電池: %d%% (%.2fV)", batt, voltage);
        }
    } else {
        // それでも取得できない場合
        snprintf(battText, sizeof(battText), "電池: --%%");
    }
    int16_t bw = d.textWidth(battText);
    d.setCursor(d.width() - bw - rightMargin, 28);
    d.print(battText);

    // グラフ領域の設定
    const int marginLeft = 20;
    const int marginRight = 20;
    const int graphTop = 70;
    const int graphHeight = 300; // 温度グラフ + アイコン領域
    const int barHeight = 100;   // 降水確率・降水量バー領域
    const int graphBottom = graphTop + graphHeight;
    const int barTop = graphBottom;
    const int barBottom = barTop + barHeight;
    const int graphWidth = width - marginLeft - marginRight;
    const int dayCount = 7;
    const int dayWidth = graphWidth / dayCount;

    // 温度の最小・最大を求める
    float tMin = forecast[0].temp_min;
    float tMax = forecast[0].temp_max;
    for (int i = 1; i < dayCount; ++i) {
        if (forecast[i].temp_min < tMin) tMin = forecast[i].temp_min;
        if (forecast[i].temp_max > tMax) tMax = forecast[i].temp_max;
    }
    // 余裕を持たせる
    float margin = 2.0f;
    tMin -= margin;
    tMax += margin;
    if (tMin > tMax) {
        // 万が一逆転した場合は調整
        float tmp = tMin;
        tMin = tMax - 10;
        tMax = tmp + 10;
    }

    // 雨量の最大値を求める（0 の場合は 1 とする）
    float maxRain = 0.0f;
    for (int i = 0; i < dayCount; ++i) {
        if (forecast[i].rain > maxRain) maxRain = forecast[i].rain;
    }
    if (maxRain <= 0.0f) maxRain = 1.0f;

    // 各日の x 座標と温度の y 座標を計算
    int xPositions[dayCount];
    int yMaxPositions[dayCount];
    int yMinPositions[dayCount];
    for (int i = 0; i < dayCount; ++i) {
        // 各日の中央を x 座標とする
        xPositions[i] = marginLeft + i * dayWidth + dayWidth / 2;
        // 温度をピクセルに変換
        float ratioMax = (tMax - forecast[i].temp_max) / (tMax - tMin);
        float ratioMin = (tMax - forecast[i].temp_min) / (tMax - tMin);
        yMaxPositions[i] = graphTop + ratioMax * (graphHeight - 40); // 40px をアイコン領域に充てる
        yMinPositions[i] = graphTop + ratioMin * (graphHeight - 40);
    }

    // 温度線を描画（最高は濃い線、最低は薄い線）
    uint16_t lineMaxColor = colorFromGray(0);    // 黒
    uint16_t lineMinColor = colorFromGray(64);   // 濃い灰色
    for (int i = 0; i < dayCount; ++i) {
        if (i > 0) {
            d.drawLine(xPositions[i - 1], yMaxPositions[i - 1], xPositions[i], yMaxPositions[i], lineMaxColor);
            d.drawLine(xPositions[i - 1], yMinPositions[i - 1], xPositions[i], yMinPositions[i], lineMinColor);
        }
        // 点を描く
        d.fillCircle(xPositions[i], yMaxPositions[i], 3, lineMaxColor);
        d.fillCircle(xPositions[i], yMinPositions[i], 3, lineMinColor);
    }
    // 温度値をラベルとして表示（最大値は大きめフォント、最小値は少し小さめで視認性向上）
    d.setTextColor(colorFromGray(0));
    for (int i = 0; i < dayCount; ++i) {
        char tbuf[8];
        // 最高気温ラベル
        snprintf(tbuf, sizeof(tbuf), "%.0f", forecast[i].temp_max);
        String maxLabel = String(tbuf) + "°";
        d.setFont(&fonts::lgfxJapanGothicP_28);
        int16_t maxLabelWidth = d.textWidth(maxLabel);
        int16_t maxLabelY = yMaxPositions[i] - d.fontHeight() - 4;
        if (maxLabelY < graphTop + 4) {
            maxLabelY = graphTop + 4;
        }
        d.setCursor(xPositions[i] - maxLabelWidth / 2, maxLabelY);
        d.print(maxLabel);

        // 最低気温ラベル
        snprintf(tbuf, sizeof(tbuf), "%.0f", forecast[i].temp_min);
        String minLabel = String(tbuf) + "°";
        d.setFont(&fonts::lgfxJapanGothicP_24);
        int16_t minLabelWidth = d.textWidth(minLabel);
        int16_t minLabelY = yMinPositions[i] + 8;
        int16_t minLabelBottom = minLabelY + d.fontHeight();
        int16_t maxAllowedBottom = graphTop + graphHeight - 8;
        if (minLabelBottom > maxAllowedBottom) {
            minLabelY -= (minLabelBottom - maxAllowedBottom);
        }
        d.setCursor(xPositions[i] - minLabelWidth / 2, minLabelY);
        d.print(minLabel);
    }

    // アイコンを各日の上部に描画
    // PNG アイコンの端が欠けないよう、描画時に少し縮小して余白を確保する
    const int iconSize = dayWidth - 18;
    for (int i = 0; i < dayCount; ++i) {
        int iconX = marginLeft + i * dayWidth + (dayWidth - iconSize) / 2;
        int iconY = graphTop;
        drawWeatherIcon(forecast[i].weatherId, iconX, iconY, iconSize);
    }

    // 降水確率および降水量バーを描画
    uint16_t barColorPop = colorFromGray(128);
    uint16_t barColorRain = colorFromGray(64);
    int barMaxHeight = barHeight - 30;
    for (int i = 0; i < dayCount; ++i) {
        int barX = marginLeft + i * dayWidth + dayWidth / 4;
        int barW = dayWidth / 2;
        // 降水確率バーの高さ
        int hPop = (int)(forecast[i].pop * barMaxHeight);
        // 雨量バーの高さ (mm を最大値に基づきスケール)
        int hRain = (int)((forecast[i].rain / maxRain) * barMaxHeight);
        // 降水確率バー
        d.fillRect(barX, barTop + barMaxHeight - hPop, barW, hPop, barColorPop);
        // 雨量バー（細め）
        d.fillRect(barX + barW / 4, barTop + barMaxHeight - hRain, barW / 2, hRain, barColorRain);
        // 数値ラベル（小さめフォント）
        d.setTextColor(colorFromGray(0));
        d.setFont(&fonts::lgfxJapanGothicP_12);
        d.setCursor(barX - 10, barBottom - 20);
        d.printf("%d%%", (int)(forecast[i].pop * 100 + 0.5));
        d.setCursor(barX - 10, barBottom - 5);
        d.printf("%.1fmm", forecast[i].rain);
    }

    // 曜日を下部に表示
    d.setFont(&fonts::lgfxJapanGothicP_24);
    for (int i = 0; i < dayCount; ++i) {
        struct tm dayTime;
        localtime_r(&forecast[i].dt, &dayTime);
        const char *weekday = weekdayJP(dayTime.tm_wday);
        String dayLabel = weekday;
        int16_t labelWidth = d.textWidth(dayLabel);
        int16_t baseX = marginLeft + i * dayWidth + dayWidth / 2 - labelWidth / 2;
        int16_t baseY = barBottom + 26;
        d.setCursor(baseX, baseY);
        d.print(dayLabel);
    }

    // 描画内容を更新
    d.display();
}

void setup() {
    Serial.begin(115200);
    delay(1000); // シリアル接続が確立するまで待機
    Serial.println("\n\n=== M5Paper Weather App Starting ===");
    
    // 初期化設定
    Serial.println("Step 1: Configuring M5...");
    auto cfg = M5.config();
    // Deep Sleep（通常個体）では BM8563 を優先。
    // Light Sleep 強制個体では 内蔵RTC を使う（外付けRTCは触らない）。
#if PAPER_USE_LIGHTSLEEP
    cfg.external_rtc = false;
    cfg.internal_rtc = true;
#else
    cfg.external_rtc = true;
    cfg.output_power = true;     // AXP/電源IC経由の5V出力を有効化（必要に応じて）
#endif
    
    Serial.println("Step 2: M5.begin()...");
    M5.begin(cfg);
    Serial.println("Step 2: M5.begin() completed");
    
    // Power管理の明示的な初期化を追加
    Serial.println("Step 3: M5.Power.begin()...");
    M5.Power.begin();
    Serial.println("Step 3: M5.Power.begin() completed");

    // 画面の回転を横向きに設定
    Serial.println("Step 4: Display.setRotation()...");
    M5.Display.setRotation(1);
    Serial.println("Step 4: Display.setRotation() completed");
    
#if PAPER_USE_LIGHTSLEEP
    Serial.println("Step 5: Skipping external RTC init (light sleep mode)");
#else
    Serial.println("Step 5: Using default M5Unified RTC setup");
#endif
    
    // オフラインでもローカル時刻を扱えるように、TZ を先に JST に固定しておく
    Serial.println("Step 6: Setting timezone...");
    setenv("TZ", "JST-9", 1);
    tzset();
    Serial.println("Step 6: Timezone set completed");
    
    // RTC からの時刻同期はスキップ（NTP 同期後に必要であれば RTC へ書き戻す）
    Serial.println("Step 7: Skipping system time init from RTC (will use NTP)");
    // Filesystem をマウントしてアイコン PNG を読み込めるようにする
    Serial.println("Step 8: Mounting filesystem...");
    if (!WEATHER_FS.begin(true)) {
        Serial.println("Step 8: Filesystem mount failed. PNG icons will not be available.");
    } else {
        Serial.println("Step 8: Filesystem mounted successfully.");
    }
    
    // WiFi起動前にバッテリー情報を取得してキャッシュ
    // （WiFi起動後はESP32のADCが使用できなくなるため）
    Serial.println("Step 9: Reading battery info before WiFi startup...");
    
    // M5Unified APIで取得
    Serial.println("Step 9a: Getting battery voltage...");
    int battMv = M5.Power.getBatteryVoltage();
    Serial.println("Step 9b: Getting battery level...");
    int batt = (int)M5.Power.getBatteryLevel();
    Serial.println("Step 9c: Calculating voltage...");
    float voltage = battMv / 1000.0f; // mV → V
    
    Serial.printf("Step 9d: M5 Power API - Voltage: %d mV (%.2fV), Level: %d%%\n", battMv, voltage, batt);
    
    // バッテリー残量が取得できない場合は電圧から推定する
    g_batteryEstimatedFromVoltage = false;
    
    // 電圧が有効な範囲内かチェック
    if (voltage < 2.5f || voltage > 5.0f) {
        // 無効な値の場合はデフォルト値を使用
        Serial.println("Warning: Invalid battery voltage detected, using default values");
        voltage = 3.7f;
        batt = 50;
        g_batteryEstimatedFromVoltage = true;
    } else if (batt < 0 || batt > 100) {
        // 電圧は有効だが残量が無効な場合は電圧から推定
        g_batteryEstimatedFromVoltage = true;
        Serial.printf("Estimating battery level from voltage: %.2f V\n", voltage);
        // リチウムイオン電池の典型的な放電カーブから残量を推定
        // 4.2V = 100%, 3.7V = 50%, 3.0V = 0% として線形補間
        if (voltage >= 4.2f) {
            batt = 100;
        } else if (voltage <= 3.0f) {
            batt = 0;
        } else if (voltage >= 3.7f) {
            // 3.7V〜4.2V の範囲: 50%〜100%
            batt = 50 + (int)((voltage - 3.7f) / 0.5f * 50.0f);
        } else {
            // 3.0V〜3.7V の範囲: 0%〜50%
            batt = (int)((voltage - 3.0f) / 0.7f * 50.0f);
        }
        Serial.printf("Estimated battery level: %d%%\n", batt);
    } else {
        Serial.printf("Using battery level from Power API: %d%%\n", batt);
    }
    
    // キャッシュに保存
    g_cachedBatteryLevel = batt;
    g_cachedBatteryVoltage = voltage;
    Serial.printf("Cached battery: %d%% (%.2fV)%s\n", batt, voltage, 
                  g_batteryEstimatedFromVoltage ? " [estimated]" : "");
    
    Serial.println("Starting WiFi connection...");
    // Wi‑Fi 接続と時刻設定を行う
    if (connectWiFi()) {
        // NTP を開始
        g_ntpState = NtpState::InProgress;
        configTzTime("JST-9", ntpServers[0], ntpServers[1], ntpServers[2]);
        // NTP 同期の完了を監視（最大 20 秒）
        const uint32_t start = millis();
        bool synced = false;
#ifdef ARDUINO_ARCH_ESP32
        while (millis() - start < 20000) {
            auto st = sntp_get_sync_status();
            if (st == SNTP_SYNC_STATUS_COMPLETED) { synced = true; break; }
            delay(250);
        }
#else
        // フォールバック: 年が 2020 以降になれば同期できたとみなす
        struct tm ti = {};
        while (millis() - start < 20000) {
            if (getLocalTime(&ti, 250) && (ti.tm_year + 1900) >= 2020) { synced = true; break; }
        }
#endif
        if (synced) {
            g_ntpState = NtpState::Ok;
            // 最新ローカル時刻を RTC に反映（RTC 実装がある場合のみ）
            struct tm nowtm;
            if (getLocalTime(&nowtm)) {
                // 明示的な RTC 書き込みは環境によってクラッシュする報告があるためスキップ
                // 必要であれば安全が確認できた環境でのみ有効化すること
                // M5.Rtc.setDateTime(&nowtm);
            }
        } else {
            g_ntpState = NtpState::Timeout;
        }
    } else {
        g_ntpState = NtpState::NoWifi;
        // Wi‑Fi 未接続をその場で表示し、次回までスリープ
        showWifiErrorScreen();
        M5.Display.display();
        // 念のため無線をオフ
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        enterSleepFor(UPDATE_INTERVAL_SECONDS);
        return;
    }

    // 最初のデータ取得と描画（1ショット動作）
    if (fetchWeather()) {
        g_lastFetchError = "";
        renderScreen();
    } else {
        M5.Display.clear();
        M5.Display.setCursor(10, 50);
        M5.Display.setTextColor(colorFromGray(0));
        M5.Display.setFont(&fonts::lgfxJapanGothicP_24);
        M5.Display.println("天気情報の取得に失敗しました。\nWi-Fi や API キーを確認してください。");
        if (!g_lastFetchError.isEmpty()) {
            M5.Display.setFont(&fonts::lgfxJapanGothicP_16);
            M5.Display.setCursor(10, 130);
            M5.Display.println("Error detail:");
            M5.Display.setCursor(10, 155);
            M5.Display.print(g_lastFetchError);
        }
        M5.Display.display();
    }
    // 取得後に Wi‑Fi を切断して節電
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    // 指定時間後にタイマで起床（通常は deep sleep、設定により light sleep）。復帰後は setup() から再開される。
    enterSleepFor(UPDATE_INTERVAL_SECONDS);
}

void loop() {
    // スリープ復帰後は setup() から再実行されるため、loop は待機のみ。
    delay(1000);
}
