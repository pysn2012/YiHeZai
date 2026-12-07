#!/usr/bin/env python3
"""GIF -> RGB565 RLE 预解码转换器（YiHezai 双眼动画）。

把眼睛 GIF 在 PC 端离线转成固件可直接播放的 .rle 文件，运行时彻底省掉
LZW 解码和 ARGB8888->RGB565 全屏颜色转换（原帧率瓶颈）。

处理流程：
  1. 逐帧 seek 并 convert('RGB')——Pillow 按 disposal 自动合成完整帧；
  2. 每帧转 RGB565 大端 u16（即 SPI 屏线上的字节序，屏端 swap_bytes=0，
     省掉 esp_lvgl_port 刷屏前整块的 CPU 字节交换）；
  3. 内容相同的帧去重，只存一份；
  4. 每帧 RLE 游程编码：<u16 像素值, u16 游程> 序列（黑底线条动画压缩率极高）。
     RLE 里的像素字节序与大端画布一致（C 端 memcpy 直通不感知字节序）。

输出文件格式（头部表小端，像素数据大端）：
  偏移 0   : "REYE"
  偏移 4   : u16 version (=1)
  偏移 6   : u16 width
  偏移 8   : u16 height
  偏移 10  : u16 frame_count
  偏移 12  : u32 frame_offset[frame_count]   每帧 RLE 数据的绝对偏移（去重后可重复）
  之后     : u16 frame_delay_ms[frame_count] 每帧停留毫秒
  之后     : RLE 数据块

用法：python gif_to_rgb565.py 输入.gif 输出.rle
依赖：Pillow（pip install pillow）
"""

import hashlib
import struct
import sys

from PIL import Image

MAGIC = b"REYE"
VERSION = 1


def frame_to_rgb565_be(rgb: Image.Image) -> bytes:
    """RGB 图 -> RGB565 大端 u16 字节流（SPI 屏线上字节序，高字节在前）。"""
    w, h = rgb.size
    raw = rgb.tobytes()
    out = bytearray(w * h * 2)
    j = 0
    for i in range(w * h):
        v = ((raw[3 * i] >> 3) << 11) | ((raw[3 * i + 1] >> 2) << 5) | (raw[3 * i + 2] >> 3)
        out[j] = v >> 8
        out[j + 1] = v & 0xFF
        j += 2
    return bytes(out)


def rle_encode(px: bytes) -> bytes:
    """对 RGB565 像素流做 <u16 值, u16 游程> 编码。

    输入是大端字节流；此函数只比较相等性并原样往返字节，编码结果与输入
    字节序一致（固件端 memcpy 直通，不感知字节序）。"""
    out = bytearray()
    n = len(px) // 2
    prev = -1
    run = 0
    for i in range(n):
        v = px[2 * i] | (px[2 * i + 1] << 8)
        if v == prev:
            run += 1
            continue
        if run:
            out += struct.pack("<HH", prev, run)
        prev = v
        run = 1
    if run:
        out += struct.pack("<HH", prev, run)
    return bytes(out)


def convert(gif_path: str, rle_path: str) -> None:
    im = Image.open(gif_path)
    frames = []  # [(rgb565_be bytes, delay_ms)]
    try:
        while True:
            im.seek(im.tell())
            frames.append((frame_to_rgb565_be(im.convert("RGB")), im.info.get("duration", 100)))
            im.seek(im.tell() + 1)
    except EOFError:
        pass
    if not frames:
        sys.exit(f"error: no frames in {gif_path}")

    width, height = im.size
    total_px = width * height

    # 去重：内容相同的帧共用同一份 RLE 数据，播放顺序与延时表保持原样
    blobs = []           # [rle bytes]
    blob_index_by_hash = {}
    frame_blob = []      # 每帧 -> blob 下标
    for px, _ in frames:
        h_ = hashlib.md5(px).hexdigest()
        if h_ not in blob_index_by_hash:
            blob_index_by_hash[h_] = len(blobs)
            blobs.append(rle_encode(px))
        frame_blob.append(blob_index_by_hash[h_])

    header_size = 12 + 4 * len(frames) + 2 * len(frames)
    offsets = []
    cursor = header_size
    blob_offsets = []
    for b in blobs:
        blob_offsets.append(cursor)
        cursor += len(b)
    offsets = [blob_offset for blob_offset in (blob_offsets[i] for i in frame_blob)]

    with open(rle_path, "wb") as f:
        f.write(MAGIC)
        f.write(struct.pack("<HHHH", VERSION, width, height, len(frames)))
        for off in offsets:
            f.write(struct.pack("<I", off))
        for _, delay in frames:
            f.write(struct.pack("<H", delay))
        for b in blobs:
            f.write(b)

    raw_total = len(frames) * total_px * 2
    rle_total = cursor - header_size
    print(f"{gif_path}: {width}x{height}, {len(frames)} 帧 ({len(blobs)} 唯一), "
          f"延时 {sorted(set(d for _, d in frames))} ms, "
          f"原始 RGB565 {raw_total / 1024:.0f}KB -> RLE {rle_total / 1024:.0f}KB "
          f"({rle_total * 100 // raw_total}%)")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(f"usage: {sys.argv[0]} 输入.gif 输出.rle")
    convert(sys.argv[1], sys.argv[2])
