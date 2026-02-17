# M5PaperWeatherU

## 日本語

### 機能
- M5Paper / M5Paper S3 向けの週間天気予報表示アプリです。
- OpenWeather One Call API から 7 日分の予報を取得し、電子ペーパーに描画します。
- 気温（最高/最低）、降水確率、降水量、天気アイコン、取得時刻を表示します。
- 一定間隔で更新し、更新後はスリープして省電力動作します。

### 動作条件
- PlatformIO + Arduino framework
- 対応機種: M5Paper, M5Paper S3
- OpenWeather API キー
- Wi-Fi 接続環境

APIキー、WiFi接続情報は、include/secrets.h-example を参考に、include/secrets.h として作成してください。

### 設定方法
1. `include/secrets.h` に Wi-Fi 情報、OpenWeather API キー、緯度経度、都市名、更新間隔を設定します。
2. `platformio.ini` で使用する環境（`m5paper`、`m5paper-lightsleep`、`PaperS3`）を選択します。
3. 必要に応じて `data/icons` を更新し、`uploadfs` で反映します。
4. ファームウェアを書き込みます（`upload`）。

### 注意
- PaperS3 (Arduino-ESP32 3.0.5) では HTTPClient が HTTPS begin を受け付けない構成があるため、
  OpenWeather API への接続は暫定的に `http://` を使用しています。

### アイコン
- 作者は [https://icooon-mono.com/](https://icooon-mono.com/) 様の素材を使用しましたが、再配布を避けるため、画像ファイルはリポジトリに同梱していません。
  `data/icons/README.md` の手順で各自作成してください。

## English

### Features
- Weekly weather signage app for M5Paper / M5Paper S3.
- Fetches 7-day forecast data from OpenWeather One Call API and renders it on e-paper.
- Shows max/min temperature, precipitation probability, rain/snow amount, weather icons, and fetch time.
- Updates periodically, then enters sleep mode for low power consumption.

### Requirements
- PlatformIO + Arduino framework
- Supported devices: M5Paper, M5Paper S3
- OpenWeather API key
- Wi-Fi network access

### Configuration
Create `include/secrets.h` from `include/secrets.h-example` and fill in your values.

1. Edit `include/secrets.h` with Wi-Fi credentials, OpenWeather API key, latitude/longitude, city name, and update interval.
2. Select target environment in `platformio.ini` (`m5paper`, `m5paper-lightsleep`, or `PaperS3`).
3. Optionally update `data/icons` and upload filesystem image with `uploadfs`.
4. Upload firmware with `upload`.

### Note
- On PaperS3 (Arduino-ESP32 3.0.5), some HTTPClient builds reject HTTPS `begin()`.
  Therefore this project currently uses `http://` for OpenWeather API as a temporary workaround.

### Icons
- The author used assets from [https://icooon-mono.com/](https://icooon-mono.com/), but this repository does not include icon image files to avoid redistributing third-party assets.
  Please create them locally by following `data/icons/README.md`.
