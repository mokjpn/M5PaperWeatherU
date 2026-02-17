#!/usr/bin/env python3
"""
generate_icons.py

Pillow (PIL) を使ってデバイス向けのモノクロ線画アイコンを
`data/icons/` に出力します（128x128、白背景・黒線）。

使い方:
  python3 scripts/generate_icons.py

必要パッケージ:
  pip install pillow

生成されるファイル:
  data/icons/clear.png
  data/icons/clouds.png
  data/icons/rain.png
  data/icons/drizzle.png
  data/icons/thunder.png
  data/icons/snow.png
  data/icons/fog.png
  data/icons/unknown.png

このスクリプトを実行後、PlatformIO の buildfs/uploadfs を実行して
SPIFFS に書き込み、デバイスでアイコンが利用可能になります。
"""

from PIL import Image, ImageDraw
import os

OUT_DIR = os.path.join(os.path.dirname(__file__), '..', 'data', 'icons')
os.makedirs(OUT_DIR, exist_ok=True)

SIZE = 128

def save(name, draw_func):
    im = Image.new('L', (SIZE, SIZE), 255)  # 白背景
    draw = ImageDraw.Draw(im)
    draw_func(draw)
    path = os.path.join(OUT_DIR, name)
    im.save(path)
    print('Saved', path)

# --- 描画関数群 ---

def draw_clear(draw):
    cx, cy = SIZE*0.5, SIZE*0.45
    r = SIZE*0.18
    # 太陽本体
    draw.ellipse((cx-r, cy-r, cx+r, cy+r), outline=0, fill=0)
    # 光線
    for i in range(8):
        import math
        angle = i * math.pi / 4
        x1 = cx + math.cos(angle) * (r + 6)
        y1 = cy + math.sin(angle) * (r + 6)
        x2 = cx + math.cos(angle) * (r + 22)
        y2 = cy + math.sin(angle) * (r + 22)
        draw.line((x1,y1,x2,y2), fill=0, width=3)

def draw_clouds(draw):
    # 複数の円を重ねる
    draw.ellipse((18,50,78,100), outline=0, fill=0)
    draw.ellipse((48,36,112,92), outline=0, fill=0)
    draw.rectangle((28,74,106,100), outline=0, fill=0)
    # 中央の輪郭を白抜きで整える
    draw.ellipse((28,62,88,116), outline=255, fill=255)
    draw.ellipse((58,48,122,104), outline=255, fill=255)
    draw.rectangle((38,86,96,100), outline=255, fill=255)
    # 最後に外枠
    draw.ellipse((18,50,78,100), outline=0)
    draw.ellipse((48,36,112,92), outline=0)
    draw.rectangle((28,74,106,100), outline=0)

def draw_rain(draw):
    # 上部雲
    draw_clouds(draw)
    # 雨滴を描く（楕円＋三角）
    for i in range(4):
        rx = 28 + i*22
        ry = 100
        # 楕円
        draw.ellipse((rx-6, ry-4, rx+6, ry+12), outline=0, fill=0)
        # 尖り（三角）
        draw.polygon([(rx, ry-12), (rx-8, ry), (rx+8, ry)], outline=0, fill=0)

def draw_drizzle(draw):
    draw_clouds(draw)
    # 細かい線で小雨
    for i in range(5):
        x = 28 + i*18
        draw.line((x, 96, x, 110), fill=0, width=2)

def draw_thunder(draw):
    draw_clouds(draw)
    # 稲妻（ポリゴン）
    bolt = [(70,80), (86,92), (74,92), (90,116), (70,98), (82,98)]
    draw.polygon(bolt, outline=0, fill=0)

def draw_snow(draw):
    draw_clouds(draw)
    # 雪片（小さな十字）
    for i in range(3):
        cx = 36 + i*28
        cy = 106
        draw.line((cx-6, cy, cx+6, cy), fill=0, width=2)
        draw.line((cx, cy-6, cx, cy+6), fill=0, width=2)
        draw.line((cx-4, cy-4, cx+4, cy+4), fill=0, width=2)
        draw.line((cx-4, cy+4, cx+4, cy-4), fill=0, width=2)

def draw_fog(draw):
    # 横線を複数描く
    for i in range(4):
        y = 70 + i*10
        draw.line((18, y, SIZE-18, y), fill=0, width=3)

def draw_unknown(draw):
    # 大きな ?
    draw.text((SIZE*0.35, SIZE*0.35), "?", fill=0)

# --- アイコン生成 ---

icons = [
    ("clear.png", draw_clear),
    ("clouds.png", draw_clouds),
    ("rain.png", draw_rain),
    ("drizzle.png", draw_drizzle),
    ("thunder.png", draw_thunder),
    ("snow.png", draw_snow),
    ("fog.png", draw_fog),
    ("unknown.png", draw_unknown),
]

if __name__ == '__main__':
    for name, fn in icons:
        save(name, fn)
    print('All icons generated to', OUT_DIR)
