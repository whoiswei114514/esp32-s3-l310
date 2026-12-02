"""生成 WebUI 中的维护图案预览，不生成打印机协议或替代驱动。"""
from pathlib import Path
from PIL import Image, ImageDraw

target = Path(__file__).resolve().parents[1] / "web" / "pattern.png"
image = Image.new("RGB", (96, 96))
draw = ImageDraw.Draw(image)
for box, color in [
    ((0, 0, 47, 47), (0, 255, 255)),
    ((48, 0, 95, 47), (255, 0, 255)),
    ((0, 48, 47, 95), (255, 255, 0)),
    ((48, 48, 95, 95), (0, 0, 0)),
]:
    draw.rectangle(box, fill=color)
image.save(target, optimize=True)
print(target)
