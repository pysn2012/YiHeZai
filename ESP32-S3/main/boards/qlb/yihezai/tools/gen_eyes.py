#!/usr/bin/env python3
"""易盒崽眼睛表情生成器：渲染正常角色的 21 种情绪 + 3 个状态联动表情，以及写轮眼角色的三勾玉打底、万花筒/永恒万花筒/轮回眼三种瞳术素材和 5 个写轮眼专属表情（sharingan_happy/angry/surprised/look_left/look_right），并转换成固件播放器用的 REYE 素材。

用法（在 ESP32-S3/main/boards/qlb/yihezai/tools 目录下）：
  python gen_eyes.py                 # 重新生成全部素材：GIF 源文件写到本目录，.rle 写到 ../assets
  python gen_eyes.py --preview-only  # 只刷新预览图，不写素材
  python gen_eyes.py --keyframes     # 另外生成 preview_keyframes.png（每种情绪的全部不同画面）
  python gen_eyes.py --out <目录>    # 输出到指定目录（gif/ rle/ 预览图），用于试样式，不改仓库素材

命名规则内（<名字>_left / <名字>_right）但本次没有生成的旧文件会被删掉，
免得改了情绪表之后旧素材还留在目录里被打进固件。

产物与命名（固件按文件名查找素材，见 yihezai_eye_display.cc 的 ApplyEmotionEyes）：
  <情绪>_right.rle   主屏必用，也是预览图里观众视角右边的那只眼
  <情绪>_left.rle    副屏；仅"两眼画面不同"的情绪才有，没有时副屏用 _right
  right_eye.rle      开机默认眼（neutral），嵌在 app 里，由 CMake 的 EMBED_FILES 引用
  状态联动表情（listening 聆听中、look_left / look_right 看向机器人自己的左/右侧）同上命名，
  两眼画面相同，只有 _right
  写轮眼角色素材：
    sharingan_3tomoe  三勾玉写轮眼（默认/中性/聆听中；旋转；两眼相同，只有 _right）
    mangekyo          万花筒写轮眼（写轮眼角色的瞳术表情；旋转；只有 _right）
    eternal_mangekyo  永恒万花筒写轮眼（瞳术表情；旋转；只有 _right）
    rinnegan          轮回眼（瞳术表情；正圆同心环、静止单帧；只有 _right）
    sharingan_happy / sharingan_surprised / sharingan_look_left / sharingan_look_right
                      两眼画面相同，只有 _right
    sharingan_angry   上眼皮有倾斜，左右眼画面不同，_right 和 _left 各一份
  写轮眼素材不是服务端情绪词：写轮眼角色下由固件按情绪/状态映射（见 eye_expression.h），
  其中 mangekyo / eternal_mangekyo / rinnegan / angry / furious / happy / surprised 也可通过
  self.eyes.set_expression 在写轮眼角色下临时点名

左右约定（v0.4 按真机实测修正）：主屏（加载 _right 素材）上，画面的左侧朝向另一只眼，
外侧在画面右侧；副屏（_left）相反。也就是站在机器人正前方看，_right 是右边那只眼、
_left 是左边那只眼，与厂商对屏幕的叫法一致。注意这不是机器人自身的左右。
v0.2、v0.3 曾按"主屏是机器人的右眼、内侧在画面右侧"去画，结果两眼的内外侧整体画反：
斗鸡眼变成往外看，困的 Z 出现在两眼之间。

原理与约束：
  - 画面 240x240，圆屏可见半径 120；每帧间隔按固件下限 80ms 制作（config.h 的
    EYE_GIF_MIN_FRAME_INTERVAL_MS），更短的帧会被播放器拉长。
  - REYE 是 RGB565 游程编码，体积只取决于色块边缘数：所以全部平涂色块，不用渐变、
    阴影和噪点；内容相同的帧在文件里共用一份数据，所以"停住不动"不占体积。
  - 抗锯齿 = 4 倍超采样后盒式滤波缩小，再量化到固定调色板（各原色 + 任意两色的
    50% 混合色），每条边缘只有 1 个过渡像素。
  - 两只眼睛分别渲染：有"内/外侧"含义的量（眼皮倾斜、配件位置）按 side 镜像；
    视线、星光、整眼抖动是画面方向，两眼保持一致（光源方向相同、看向同一处），
    高光位置也不镜像。
  - 素材名最长 31 字节（固件的资产表字段宽度），情绪名不要超过 20 个字符。
  - 正常角色的 21 个情绪名同时写在固件 MCP 工具 self.eyes.set_expression 的描述里
    （YiHezai.cc 的 kExpressionHelp），增删或改名情绪时要同步修改那里；状态联动表情和
    写轮眼角色的素材名、映射关系要与固件的 eye_expression.h 保持一致。
"""

import argparse
import math
import subprocess
import sys
import tempfile
from dataclasses import dataclass, replace
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

SIZE = 240
FRAME_MS = 80
CX, CY = 120, 120
A, B = 98.0, 72.0           # 眼白半宽、半高
HERE = Path(__file__).resolve().parent

# ---------------------------------------------------------------- 调色板

# 全部原色；任意两色的 50% 混合色会在 build_palette_image 里自动补齐
COLORS = {
    "bg": (0, 0, 0),
    "sclera": (255, 255, 255),
    "iris": (255, 138, 31),       # 易橙
    "ring": (196, 84, 0),
    "pupil": (12, 12, 16),
    "anger": (255, 64, 54),
    "tear": (120, 200, 255),
    "blush": (255, 150, 170),
    "heart": (255, 60, 100),
    "star": (255, 214, 64),
    "doze": (255, 236, 160),      # 瞌睡的 Z
    "sharingan": (188, 6, 10),        # 写轮眼/万花筒/轮回写轮眼亮红
    "sharingan_mid": (164, 4, 8),     # 写轮眼红中层（虹膜/中心渐变）
    "sharingan_deep": (138, 4, 10),   # 写轮眼红内层（靠瞳孔的深红）
    "sharingan_ring": (110, 10, 18),  # 暗红细环：勾玉环、花瓣分隔、轮回写轮眼同心环
    "sharingan_dark": (52, 4, 8),     # 轮回写轮眼中心的暗红瞳
    "rinnegan": (147, 139, 160),      # 轮回眼虹膜淡紫灰
    "rinnegan_rim": (128, 114, 142),  # 轮回眼外缘稍深的紫灰
}


def _mix(a, b):
    return tuple((x + y) // 2 for x, y in zip(a, b))


# 瞳术专用色只在画瞳术时进调色板：普通表情的调色板和混合色保持 v0.4 原样，
# 重新生成时原有素材逐字节不变
DOJUTSU_COLOR_KEYS = ("sharingan", "sharingan_mid", "sharingan_deep", "sharingan_ring",
                      "sharingan_dark", "rinnegan", "rinnegan_rim")


def build_palette_image(with_blends: bool = True, dojutsu: bool = False) -> Image.Image:
    keys = list(COLORS) if dojutsu else [k for k in COLORS if k not in DOJUTSU_COLOR_KEYS]
    colors = list(dict.fromkeys(COLORS[k] for k in keys))
    if with_blends:
        base = list(colors)
        for i, a in enumerate(base):
            for b in base[i + 1:]:
                m = _mix(a, b)
                if m not in colors:
                    colors.append(m)
    assert len(colors) <= 256, "调色板超过 256 色"
    pal = Image.new("P", (1, 1))
    flat = [c for col in colors for c in col]
    flat.extend([0, 0, 0] * (256 - len(colors)))
    pal.putpalette(flat)
    return pal


# ---------------------------------------------------------------- 姿态参数

@dataclass
class Pose:
    """一帧里单眼的状态。有"内/外侧"含义的量按"内侧在右"的那只眼定义（side=+1）。"""
    shape: str = "open"      # open：睁眼；smile：弯月眯眼
    open: float = 0.94       # 眼睛睁开程度 0..1（0 = 闭上）
    squint: float = 0.0      # 闭合量中由下眼皮分担的比例 0..1（大于 0 才是"眯成缝"）
    tilt: float = 0.0        # 上眼皮倾斜：正 = 外侧高、内侧低（生气），负 = 相反（委屈）
    gaze_x: float = 0.0      # 视线偏移，单位为虹膜半径；正 = 向画面右侧看（两眼同向，不镜像）
    gaze_y: float = 0.0
    iris_scale: float = 1.0
    pupil_scale: float = 1.0
    pupil: str = "round"     # round / heart / star
    dx: float = 0.0          # 整眼位移（像素），画面方向，两眼同向
    dy: float = 0.0
    anger: float = 0.0       # 怒气记号 0..1
    tear: float = 0.0        # 泪珠下滑进度 0..1，0 = 没有
    tear_stream: float = 0.0 # >0：从外眼角垂下泪柱
    sweat: float = 0.0       # 汗滴下滑进度 0..1，0 = 没有
    blush: float = 0.0       # 腮红 0..1
    heart: float = 0.0       # 小爱心上飘进度 0..1，0 = 没有
    zzz: int = 0             # 显示几个 Z（0..3）
    sparkle: float = -1.0    # 星光扫过虹膜的位置 0..1，负数 = 没有
    sharingan: str = ""      # 瞳术图案：空 = 普通眼睛；tomoe1/2/3、mangekyo、eternal_mangekyo、rinnegan、rinne_sharingan
    spin: float = 0.0        # 图案的旋转角（度，屏幕顺时针为正）


@dataclass
class Expression:
    name: str                 # 情绪名 = 素材文件名前缀（小智服务端下发的情绪词）
    frames: list              # 每项是 Pose（两眼镜像）或 (Pose, Pose) = (主屏姿态, 副屏姿态)

    def poses(self):
        """展开成 [(主屏姿态, 副屏姿态)]。"""
        return [(f, f) if isinstance(f, Pose) else tuple(f) for f in self.frames]


# ---------------------------------------------------------------- 几何工具

def _qbez(p0, p1, p2, n=48):
    pts = []
    for i in range(n + 1):
        t = i / n
        pts.append(((1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * p1[0] + t ** 2 * p2[0],
                    (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * p1[1] + t ** 2 * p2[1]))
    return pts


def _superellipse(a, b, n=2.4, steps=180):
    """比椭圆更饱满、边角圆润的眼白形状，中心在原点。"""
    pts = []
    for i in range(steps):
        t = 2 * math.pi * i / steps
        c, s = math.cos(t), math.sin(t)
        pts.append((a * math.copysign(abs(c) ** (2 / n), c), b * math.copysign(abs(s) ** (2 / n), s)))
    return pts


def _heart(size, steps=72):
    pts = []
    for i in range(steps):
        t = 2 * math.pi * i / steps
        x = 16 * math.sin(t) ** 3
        y = -(13 * math.cos(t) - 5 * math.cos(2 * t) - 2 * math.cos(3 * t) - math.cos(4 * t))
        pts.append((x * size / 16, y * size / 16))
    return pts


def _star(r, n=5, inner=0.42):
    pts = []
    for i in range(2 * n):
        ang = -math.pi / 2 + i * math.pi / n
        rr = r if i % 2 == 0 else r * inner
        pts.append((rr * math.cos(ang), rr * math.sin(ang)))
    return pts


def _drop(r, steps=48):
    """水滴：尖头朝上。"""
    pts = [(0, -2.3 * r)]
    for i in range(steps + 1):
        ang = math.radians(-52 + 284 * i / steps)
        pts.append((r * math.cos(ang), r * math.sin(ang)))
    return pts


def _lerp_table(table, x):
    """分段线性插值；table 为 [(x0, y0), ...]，x0 递增。"""
    if x <= table[0][0]:
        return table[0][1]
    if x >= table[-1][0]:
        return table[-1][1]
    for (x0, y0), (x1, y1) in zip(table, table[1:]):
        if x <= x1:
            return y0 + (y1 - y0) * (x - x0) / (x1 - x0)
    return table[-1][1]


def _polar(radius, deg):
    a = math.radians(deg)
    return radius * math.cos(a), radius * math.sin(a)


# ---------------------------------------------------------------- 瞳术几何
# 以下坐标全部以虹膜半径 1 为基准（渲染时乘 44*k），角度 0° 向右、屏幕顺时针为正。
# 几何与配色按 deliverables/eyes/t1.4 下 7 张参考图（1440x1440）的逐像素测量确定。

# 勾玉：尾巴轮廓以圆头半径为单位，给出相对圆头中心 (向外, 顺时针切向) 的点。
# 尾巴从圆头逆时针一侧长出，向外伸的同时顺时针勾出，末梢收成细尖；圆头单独画圆。
TOMOE_HEAD_R = 0.133
TOMOE_TAIL_OUT = [(0.0, -1.0), (0.45, -0.95), (0.75, -0.875), (1.05, -0.745), (1.35, -0.55),
                  (1.50, -0.40), (1.65, -0.195), (1.80, 0.09), (1.95, 0.54), (2.08, 0.80)]
TOMOE_TAIL_BACK = [(1.95, 0.80), (1.80, 0.72), (1.65, 0.48), (1.50, 0.31), (1.35, 0.19),
                   (1.20, 0.08), (1.05, 0.01), (0.90, 0.34), (0.75, 0.64)]

# 单/双/三勾玉写轮眼：黑外框、虹膜红渐变、穿过勾玉圆头的暗红细环、勾玉、瞳孔
# 径向渐变用调色板里的原色和 50% 混合色分带近似（(外半径, 色名)）：
#   c_dim=深红+暗红环色，c_151=中红+深红，c_163=亮红+深红，c_176=亮红+中红
TOMOE_RIM = 0.066
TOMOE_BANDS = ((0.90, "c176"), (0.80, "sharingan"), (0.52, "c163"), (0.42, "c151"),
               (0.31, "sharingan_deep"), (0.20, "cdim"))
TOMOE_RING_R, TOMOE_RING_W = 0.600, 0.026
TOMOE_ORBIT = 0.600                # 勾玉圆头中心所在半径
TOMOE_PUPIL = 0.167

# 万花筒写轮眼（六芒星）：6 个花瓣尖朝 -90°+60°k，红色底盘半径 0.505。
#   - 外缘 MK_OUT(a)、花瓣内缘/花瓣间黑色弧带中线 MK_ARC(a)：a 为离最近瓣尖的角距（0..30°，60° 周期），查表。
#   - MK_ARC 绕一圈是一条宽 MK_ARC_W 的波浪黑带：瓣尖方向半径最小（与中央波浪环相切），
#     谷底方向最大；谷底带子内缘正好落在红底边缘 0.505，超出红底的部分并进黑底。
#   - 中央波浪黑环：中线半径查 MK_RING1（a=0 瓣尖方向最靠外、a=30 谷底方向最靠里），环宽 MK_RING_W。
#   - 花瓣分带：>0.85 中红，0.74–0.85 亮红+中红，<0.74 亮红。
MK_TIP0 = -90.0
MK_BASE = 0.505
MK_OUT = [(0, 0.935), (3, 0.887), (6, 0.830), (9, 0.775), (12, 0.724), (15, 0.678),
          (18, 0.634), (21, 0.597), (24, 0.564), (27, 0.534), (30, 0.505)]
MK_ARC = [(0, 0.372), (3, 0.377), (6, 0.387), (7, 0.394), (8, 0.3975), (9, 0.4015),
          (10, 0.406), (11, 0.410), (12, 0.414), (13, 0.419), (14, 0.4235), (15, 0.4285),
          (16, 0.434), (17, 0.439), (18, 0.444), (19, 0.4505), (20, 0.4555), (21, 0.462),
          (22, 0.469), (23, 0.475), (24, 0.4825), (25, 0.489), (26, 0.497), (27, 0.504),
          (28, 0.511), (29, 0.518), (30, 0.525)]
MK_ARC_W = 0.041
MK_PETAL_BANDS = ((0.935, "sharingan_mid"), (0.85, "c176"), (0.74, "sharingan"))
# 中央波浪黑环：中线半径查 MK_RING1（a 为离瓣尖角距，a=0 瓣尖处最靠外、a=30 谷底最靠里），环宽 MK_RING_W
MK_RING1 = [(0, 0.372), (3, 0.364), (6, 0.358), (9, 0.3515), (12, 0.3465), (15, 0.343),
            (18, 0.3395), (21, 0.337), (24, 0.3355), (27, 0.3345), (30, 0.334)]
MK_RING_W = 0.035
MK_CORE_BANDS = ((0.31, "sharingan_mid"), (0.28, "c151"), (0.235, "sharingan_deep"), (0.19, "cdim"))
MK_PUPIL = 0.134

# 永恒万花筒写轮眼：万花筒图案上叠 3 片黑色刀刃（朝 90°/210°/330°，与星形尖错开 60°），中心盖红色圆瞳。
# ET_BLADE 以离刀刃中轴的角距 δ（0..60°）查刀刃外缘半径。
ET_BLADE = [(0, 0.723), (2, 0.678), (4, 0.619), (6, 0.568), (8, 0.520), (10, 0.476), (12, 0.438),
            (14, 0.406), (16, 0.378), (18, 0.356), (20, 0.334), (22, 0.312), (24, 0.294),
            (26, 0.280), (28, 0.267), (30, 0.254), (32, 0.244), (34, 0.234), (36, 0.225),
            (38, 0.217), (40, 0.210), (44, 0.199), (48, 0.188), (52, 0.179), (56, 0.171), (60, 0.166)]
ET_BLADES = (90.0, 210.0, 330.0)
ET_CORE = 0.134

# 轮回眼：淡紫灰虹膜 + 6 重黑色同心圆环 + 很小的瞳孔；每环都是正圆，静止单帧，不加扫光/高光
RINNEGAN_RIM = 0.024
RINNEGAN_RINGS = (0.150, 0.289, 0.427, 0.565, 0.703, 0.841)
RINNEGAN_RING_W = 0.031
RINNEGAN_PUPIL = 0.033

# 轮回写轮眼：红虹膜 + 3 重暗红同心环，每环 3 个勾玉（共 9 个），中心暗红圆瞳。
# RS_TOMOE：(环半径/勾玉圆头所在半径, 3 个勾玉圆头的方向)；三环彼此错开 60°。
RS_RIM = 0.049
RS_RING_W = 0.022
RS_CORE = 0.134
RS_HEAD_R = 0.065
RS_TAIL_SCALE = 1.02
RS_TOMOE = ((0.808, (0.0, 120.0, 240.0)), (0.574, (60.0, 180.0, 300.0)), (0.328, (0.0, 120.0, 240.0)))


def _tomoe(head_deg, orbit, head_r, tail_scale=1.0):
    """勾玉：返回 (圆头圆心, 尾巴多边形)，归一化坐标（虹膜半径=1）。"""
    th = math.radians(head_deg)
    ux, uy = math.cos(th), math.sin(th)        # 向外
    vx, vy = -uy, ux                           # 顺时针切向（屏幕 y 向下）
    hx, hy = orbit * ux, orbit * uy
    pts = []
    for u, v in TOMOE_TAIL_OUT + TOMOE_TAIL_BACK:
        u *= tail_scale
        v *= tail_scale
        pts.append((hx + head_r * (u * ux + v * vx), hy + head_r * (u * uy + v * vy)))
    return (hx, hy), pts


def _draw_sharingan(d, P, cx, cy, k, pattern, spin, col, s):
    """在虹膜位置 (cx, cy) 画瞳术（含虹膜底色和外框）；k 为虹膜缩放，spin 为顺时针旋转角（度）。

    图案坐标以虹膜半径 44 为基准（用 k 缩放），全部画在半径 44*k 以内。
    pattern：tomoe1 / tomoe2 / tomoe3（单/双/三勾玉）、mangekyo（万花筒）、
    eternal_mangekyo（永恒万花筒）、rinnegan（轮回眼）、rinne_sharingan（轮回写轮眼）。
    """
    red, red_mid, red_deep = col["sharingan"], col["sharingan_mid"], col["sharingan_deep"]
    red_ring, red_dark = col["sharingan_ring"], col["sharingan_dark"]
    purple, purple_rim = col["rinnegan"], col["rinnegan_rim"]
    black = col["pupil"]
    cdim = _mix(red_deep, red_ring)      # 最深的红：瞳缘/内圈
    c151 = _mix(red_mid, red_deep)       # 深红到中红之间
    c163 = _mix(red, red_deep)           # 中红到亮红之间
    c176 = _mix(red, red_mid)            # 亮红到中红之间
    tones = {"sharingan": red, "sharingan_mid": red_mid, "sharingan_deep": red_deep,
             "c176": c176, "c163": c163, "c151": c151, "cdim": cdim}

    def Q(x, y):              # 归一化坐标（虹膜半径=1）→ 画布坐标
        return P(cx + x * 44 * k, cy + y * 44 * k)

    def disc(x, y, r, fill=black):
        x0, y0 = Q(x - r, y - r)
        x1, y1 = Q(x + r, y + r)
        d.ellipse((x0, y0, x1, y1), fill=fill)

    def poly(pts, fill=black):
        d.polygon([Q(x, y) for x, y in pts], fill=fill)

    def ring(radius, width, fill=black):
        """以 radius 为中线、width 为宽度的圆环。"""
        r = radius + width / 2
        w = max(1, round(width * 44 * k * s))
        d.ellipse((Q(-r, -r), Q(r, r)), outline=fill, width=w)

    def bands(steps):
        """从大到小叠画同心圆，逐步露出内层颜色（steps: (外半径, 色名)）。"""
        for radius, key in steps:
            disc(0, 0, radius, tones[key])

    if pattern in ("tomoe1", "tomoe2", "tomoe3"):
        count = int(pattern[-1])
        disc(0, 0, 1.0, black)                       # 外框
        disc(0, 0, 1.0 - TOMOE_RIM, red_mid)         # 最外圈略暗
        bands(TOMOE_BANDS)                           # 虹膜径向渐变
        ring(TOMOE_RING_R, TOMOE_RING_W, red_ring)   # 穿过勾玉圆头中心的暗红细环
        for i in range(count):
            (hx, hy), tail = _tomoe(spin - 60 + i * 360.0 / count, TOMOE_ORBIT, TOMOE_HEAD_R)
            disc(hx, hy, TOMOE_HEAD_R)
            poly(tail)
        disc(0, 0, TOMOE_PUPIL)
        return

    if pattern in ("mangekyo", "eternal_mangekyo"):
        disc(0, 0, 1.0, black)                       # 黑色虹膜底（含外框）
        disc(0, 0, MK_BASE, red)                     # 红色底盘：相邻花瓣在谷底相连

        def petal(tip, r_cap):
            """一片叶形花瓣：外缘半径 min(MK_OUT(a), r_cap)，内缘 min(MK_ARC(a), MK_OUT(a))（谷底收成一点）。"""
            out = [(a, min(_lerp_table(MK_OUT, a), r_cap)) for a in range(0, 31, 2)]
            inn = [(a, min(_lerp_table(MK_ARC, a), _lerp_table(MK_OUT, a))) for a in range(0, 31, 2)]
            return ([_polar(r, tip + a) for a, r in out] + [_polar(r, tip + a) for a, r in reversed(inn)] +
                    [_polar(r, tip - a) for a, r in inn] + [_polar(r, tip - a) for a, r in reversed(out)])

        for i in range(6):                           # 6 片花瓣：从外到内叠 3 层分带
            tip = spin + MK_TIP0 + 60 * i
            for r_cap, key in MK_PETAL_BANDS:
                poly(petal(tip, r_cap), tones[key])

        outer, inner = [], []                        # 花瓣内侧的黑色波浪环（MK_ARC 绕一圈）
        half = MK_ARC_W / 2
        for deg in range(0, 361):
            a = abs(((deg - MK_TIP0 + 30) % 60) - 30)        # 离最近瓣尖的角距 0..30
            rr = _lerp_table(MK_ARC, a)
            outer.append(_polar(rr + half, spin + deg))
            inner.append(_polar(rr - half, spin + deg))
        poly(outer + inner[::-1], black)

        outer, inner = [], []                        # 中央波浪黑环
        for deg in range(0, 361):
            a = abs(((deg - MK_TIP0 + 30) % 60) - 30)
            rr = _lerp_table(MK_RING1, a)
            outer.append(_polar(rr + MK_RING_W / 2, spin + deg))
            inner.append(_polar(rr - MK_RING_W / 2, spin + deg))
        poly(outer + inner[::-1], black)
        bands(MK_CORE_BANDS)                         # 中央红区渐变（环内）

        if pattern == "eternal_mangekyo":
            for blade in ET_BLADES:                  # 3 片黑色刀刃（覆盖内圈）
                pts = [_polar(_lerp_table(ET_BLADE, abs(dd)), spin + blade + dd) for dd in range(-60, 61, 2)]
                poly(pts, black)
            disc(0, 0, ET_CORE, red_mid)             # 红色圆瞳
        else:
            disc(0, 0, MK_PUPIL)                     # 黑色瞳孔
        return

    if pattern == "rinnegan":
        disc(0, 0, 1.0, purple_rim)                  # 细的深紫灰外缘
        disc(0, 0, 1.0 - RINNEGAN_RIM, purple)
        for radius in RINNEGAN_RINGS:
            ring(radius, RINNEGAN_RING_W, black)
        disc(0, 0, RINNEGAN_PUPIL)
        return

    if pattern == "rinne_sharingan":
        disc(0, 0, 1.0, black)                       # 外框
        disc(0, 0, 1.0 - RS_RIM, red)
        ring(0.745, 0.075, red_mid)                  # 外/中环之间的暗带
        ring(0.45, 0.18, c176)                       # 中/内环之间的暗带
        disc(0, 0, 0.24, c176)                       # 中心亮晕往瞳缘渐暗
        disc(0, 0, 0.19, red_mid)
        disc(0, 0, 0.155, c151)
        for orbit, _ in RS_TOMOE:
            ring(orbit, RS_RING_W, red_ring)         # 穿过勾玉圆头中心的同心环
        disc(0, 0, RS_CORE, red_dark)                # 中心暗红瞳
        for orbit, angles in RS_TOMOE:
            for ang in angles:
                (hx, hy), tail = _tomoe(spin + ang, orbit, RS_HEAD_R, RS_TAIL_SCALE)
                disc(hx, hy, RS_HEAD_R)
                poly(tail)
        return

    raise ValueError(f"未知瞳术图案: {pattern}")


# ---------------------------------------------------------------- 渲染

def render_eye(pose: Pose, *, side: int = 1, aa: bool = True) -> Image.Image:
    """渲染一只眼睛，返回 240x240 的 P 模式图像（固定调色板）。

    side=+1：内侧在右；side=-1：内侧在左。只有"内/外侧"含义的量（眼皮倾斜、
    怒气记号、腮红、泪、汗、Z、爱心）按 side 镜像；视线、星光、高光是画面方向，两眼一致。
    """
    s = 4 if aa else 1
    S = SIZE * s
    col = {k: v + (255,) for k, v in COLORS.items()}

    def P(x, y):          # 设计坐标 -> 画布坐标（含整眼位移）
        return (round((CX + x + pose.dx) * s), round((CY + y + pose.dy) * s))

    def ox(x):            # 有左右含义的横坐标：按 side 镜像
        return side * x

    out = Image.new("RGB", (S, S), COLORS["bg"])

    if pose.shape == "smile":
        layer = Image.new("RGBA", (S, S), (0, 0, 0, 0))
        d = ImageDraw.Draw(layer)
        x0, y0 = P(-88, -24)
        x1, y1 = P(88, 152)
        d.arc((x0, y0, x1, y1), start=200, end=340, fill=col["sclera"], width=round(22 * s))
        out.paste(layer, (0, 0), layer)
    else:
        # ---- 眼球内容画在透明层上，再用"可见区域"蒙版贴到背景
        layer = Image.new("RGBA", (S, S), (0, 0, 0, 0))
        d = ImageDraw.Draw(layer)

        def disc(cx, cy, rx, ry, fill):
            x0, y0 = P(cx - rx, cy - ry)
            x1, y1 = P(cx + rx, cy + ry)
            d.ellipse((x0, y0, x1, y1), fill=fill)

        body = [P(x, y) for x, y in _superellipse(A, B)]
        d.polygon(body, fill=col["sclera"])
        gx, gy = pose.gaze_x * 48.0, pose.gaze_y * 48.0
        k = pose.iris_scale
        if pose.sharingan:
            # 瞳术：虹膜底色、外框、渐变和图案全部由 _draw_sharingan 画（半径 44*k），不画高光
            _draw_sharingan(d, P, gx, gy - 2, k, pose.sharingan, pose.spin, col, s)
        else:
            disc(gx, gy - 2, 52 * k, 52 * k, col["ring"])
            disc(gx, gy - 2, 44 * k, 44 * k, col["iris"])
            if pose.pupil == "heart":
                d.polygon([(P(gx + x, gy - 2 + y)) for x, y in _heart(27 * pose.pupil_scale)], fill=col["heart"])
            elif pose.pupil == "star":
                d.polygon([(P(gx + x, gy - 2 + y)) for x, y in _star(27 * pose.pupil_scale)], fill=col["star"])
            else:
                disc(gx, gy - 2, 22 * pose.pupil_scale, 22 * pose.pupil_scale, col["pupil"])
            disc(gx - 19 * k, gy - 20 * k, 15 * k, 12 * k, col["sclera"])   # 大高光，固定在左上
            disc(gx + 17 * k, gy + 19 * k, 6 * k, 5 * k, col["sclera"])     # 小高光，固定在右下

        mask = Image.new("L", (S, S), 0)
        m = ImageDraw.Draw(mask)
        m.polygon(body, fill=255)
        o = max(0.0, min(1.0, pose.open))
        sq = max(0.0, min(1.0, pose.squint))
        tilt = 36 * pose.tilt

        def contour(x, top):
            # 眼白上沿（top=True）或下沿在 x 处的 y 坐标
            t = min(abs(x), A) / A
            y = B * (1 - t ** 2.4) ** (1 / 2.4)
            return -y if top else y

        # 闭合量 close = 1 - open 由上下眼皮分担：上眼皮下滑 close*travel*(1-squint)，
        # 下眼皮上抬 close*travel*squint。所以 open 就是"眼睛还睁着多少"，
        # squint 只决定剩下那条缝偏上还是偏下，两者怎么组合都不会把眼睛整个盖没。
        travel = 2 * B + 24                  # 上眼皮从贴着上沿滑到盖过下沿的距离
        close = 1.0 - o
        up_drop = close * travel * (1 - sq)
        lo_rise = close * travel * sq
        xs = [(-A - 20) + i * (2 * A + 40) / 96 for i in range(97)]
        upper = []
        for x in xs:
            # 上眼皮：贴合眼白上沿的轮廓线整体下滑，越闭中间越往下弯；倾斜按内/外侧镜像
            u = side * min(abs(x), A) / A          # 内侧为正
            y = contour(x, True) + up_drop - 12 * close * (1 - sq) * (1 - u * u) + tilt * u
            upper.append(P(x, y))
        upper += [P(A + 30, -B - 60), P(-A - 30, -B - 60)]     # 封口要高过眼白顶点
        m.polygon(upper, fill=0)
        # 下眼皮：同理，沿下沿轮廓上抬
        lower = []
        for x in xs:
            y = contour(x, False) - lo_rise + 0.5 * tilt * (side * min(abs(x), A) / A)
            lower.append(P(x, y))
        lower += [P(A + 30, B + 50), P(-A - 30, B + 50)]
        m.polygon(lower, fill=0)
        out.paste(layer, (0, 0), mask)

        gap = 2 * B - up_drop + 12 * close * (1 - sq) - lo_rise   # 眼睛中缝的剩余高度
        if gap < 6:
            # 闭眼：一条微微下弯的线
            line = Image.new("RGBA", (S, S), (0, 0, 0, 0))
            ld = ImageDraw.Draw(line)
            ld.line(_qbez(P(-76, 8), P(0, 26), P(76, 8)), fill=col["sclera"], width=round(6 * s), joint="curve")
            out.paste(line, (0, 0), line)

    # ---- 配件（画在眼白之外，直接按透明度贴上去）
    acc = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    ad = ImageDraw.Draw(acc)

    def poly(points, fill, cx=0, cy=0):
        ad.polygon([P(cx + x, cy + y) for x, y in points], fill=fill)

    # 配件都摆在圆屏可见范围（半径 120）以内，位置靠外侧、避开眼白
    if pose.anger > 0:
        mx, my = P(ox(-50), -84)
        c = COLORS["anger"] + (round(255 * pose.anger),)
        w = round(7 * s)
        for ang in (45, 135, 225, 315):          # 怒气记号：中间留空的叉形
            r = math.radians(ang)
            r0, r1 = 7 * s, 21 * s
            ad.line((mx + math.cos(r) * r0, my + math.sin(r) * r0, mx + math.cos(r) * r1, my + math.sin(r) * r1),
                    fill=c, width=w)
    if pose.blush > 0:
        x, y = P(ox(-88), 60)
        ad.ellipse((x - 17 * s, y - 9 * s, x + 17 * s, y + 9 * s), fill=col["blush"][:3] + (round(255 * pose.blush),))
    if pose.sparkle >= 0:
        t = max(0.0, min(1.0, pose.sparkle))
        r = 17 * math.sin(math.pi * t) + 4
        if pose.shape == "smile":
            poly(_star(r, n=4, inner=0.2), col["sclera"], -12 + 56 * t, -66 + 12 * t)  # 弧线上方，不压弧线
        else:
            poly(_star(r, n=4, inner=0.2), col["sclera"], -34 + 68 * t, -12 + 20 * t)
    if pose.sweat > 0:
        t = max(0.0, min(1.0, pose.sweat))
        poly(_drop(10), col["tear"], ox(-66), -74 + 16 * t)
    if pose.heart > 0:
        t = max(0.0, min(1.0, pose.heart))
        poly(_heart(11 + 3 * t), col["heart"], ox(-64), -56 - 26 * t)
    if pose.tear > 0:
        t = max(0.0, min(1.0, pose.tear))
        poly(_drop(11), col["tear"], ox(-84), 40 + 62 * t)
    if pose.tear_stream > 0:
        x0 = ox(-78)
        pts = [P(x0, 44), P(x0 + 7, 66), P(x0 - 7, 90), P(x0 + 6, 114), P(x0 - 4, 132)]
        ad.line(pts, fill=col["tear"], width=round(13 * s), joint="curve")
    if pose.zzz > 0:
        sizes = (15, 19, 24)
        spots = ((-70, -74), (-46, -92), (-16, -106))
        for i in range(min(3, pose.zzz)):
            w, h = sizes[i], sizes[i] * 0.8
            x0, y0 = P(ox(spots[i][0]), spots[i][1])
            x1, y1 = P(ox(spots[i][0]) + w, spots[i][1] + h)
            ad.line((x0, y0, x1, y0, x0, y1, x1, y1), fill=col["doze"], width=round(5.5 * s), joint="curve")
    out.paste(acc, (0, 0), acc)

    if s != 1:
        out = out.resize((SIZE, SIZE), Image.Resampling.BOX)
    return out.quantize(palette=build_palette_image(with_blends=aa, dojutsu=bool(pose.sharingan)),
                        dither=Image.Dither.NONE)


# ---------------------------------------------------------------- 情绪定义

def _hold(pose, n):
    return [pose] * n


def _blink(base: Pose):
    """一次眨眼：半闭 → 闭眼线 → 半闭，共 3 帧（240ms）。"""
    return [replace(base, open=base.open * 0.5), replace(base, open=0.0), replace(base, open=base.open * 0.5)]


def _neutral():
    """平静：静观 → 眨眼 → 静观 → 往旁边瞥一眼再回来。也是开机默认眼。"""
    calm = Pose()
    return (_hold(calm, 9) + _blink(calm) + _hold(calm, 8)
            + _hold(replace(calm, gaze_x=-0.30), 4) + _hold(replace(calm, gaze_x=-0.15), 2)
            + _hold(replace(calm, gaze_x=0.15), 2) + _hold(replace(calm, gaze_x=0.30), 4) + _hold(calm, 3))


def _happy():
    """开心：弯月眼上下弹跳，带腮红。"""
    return [Pose(shape="smile", dy=-2 * round(abs(math.sin(math.pi * i / 10)) * 3), blush=0.8) for i in range(20)]


def _laughing():
    """大笑：弯月眼大幅弹跳。"""
    seq = []
    for i in range(14):
        up = round(abs(math.sin(math.pi * i / 7)) * 4)
        seq.append(Pose(shape="smile", dy=-2 * up, blush=1.0))
    return seq


def _angry():
    """生气：眼皮内侧压低带倾斜，左右轻抖，外上角有怒气记号。"""
    base = Pose(open=0.74, tilt=0.62, iris_scale=0.9, pupil_scale=0.74, dy=6, anger=1.0)
    seq = []
    for i in range(16):
        seq.append(replace(base, dx=-2 if (i // 2) % 2 == 0 else 2, open=0.74 if (i // 4) % 2 == 0 else 0.78))
    return seq


def _sad():
    """难过：眼角外垂，视线向下，一颗泪慢慢滑落。"""
    base = Pose(open=0.64, tilt=-0.45, gaze_y=0.25, pupil_scale=0.9)
    seq = []
    for tear in (0.0, 0.18, 0.4, 0.65, 0.9):
        seq += _hold(replace(base, tear=tear), 8)
    return seq


def _crying():
    """大哭：眼睛挤成缝，外眼角垂下泪柱，微微发抖。"""
    a = Pose(open=0.34, squint=0.42, tilt=-0.3, tear_stream=1.0)
    b = replace(a, dy=-2, open=0.30)
    seq = []
    for i in range(12):
        seq += _hold(a if i % 2 == 0 else b, 2)
    return seq


def _relaxed():
    """放松：眼睛半闭，缓慢地"呼吸"。"""
    seq = []
    for o in (0.52, 0.47, 0.42, 0.47):
        seq += _hold(Pose(open=o, squint=0.15), 4)
    return seq


def _sleepy():
    """困：眼皮越来越沉，睡着后浮出 Z，再猛地睁开一点。"""
    seq = (_hold(Pose(open=0.60), 6) + _hold(Pose(open=0.34, zzz=1), 6) + _hold(Pose(open=0.12, zzz=2), 6)
           + _hold(Pose(open=0.0, zzz=3), 12) + _hold(Pose(open=0.14, zzz=1), 2) + _hold(Pose(open=0.36), 2)
           + _hold(Pose(open=0.60), 6))
    return seq


def _surprised():
    """惊讶：完全睁开，瞳孔缩小。"""
    wide = Pose(open=1.0, pupil_scale=0.5, iris_scale=0.95)
    return _hold(wide, 8) + _hold(replace(wide, open=0.92), 3) + _hold(wide, 5)


def _shocked():
    """震惊：瞪圆眼、瞳孔缩成一点，轻微发抖。"""
    base = Pose(open=1.0, pupil_scale=0.32, iris_scale=0.9)
    seq = []
    for i in range(12):
        seq.append(replace(base, dx=-3 if (i // 2) % 2 == 0 else 3, iris_scale=0.9 if (i // 4) % 2 == 0 else 0.86))
    return seq


def _thinking():
    """思考：视线抬向斜上方并停住，期间眨一次眼。"""
    mid = Pose(open=0.72, gaze_x=0.25, gaze_y=-0.3)
    up = Pose(open=0.72, gaze_x=0.5, gaze_y=-0.55)
    return _hold(Pose(open=0.72), 3) + _hold(mid, 2) + _hold(up, 8) + _blink(up) + _hold(up, 8)


def _confused():
    """疑惑：一只眼瞪大、一只眼眯起，外侧冒一滴汗。两眼画面不同。"""
    def pair(sweat):
        return (Pose(open=0.98, pupil_scale=0.8, sweat=sweat), Pose(open=0.42, tilt=0.45, gaze_x=0.2))
    seq = []
    for sw in (0.0, 0.35, 0.7, 1.0):
        seq += _hold(pair(sw), 4)
    return seq


def _embarrassed():
    """尴尬：视线飘向一边，脸红，一滴汗滑下。"""
    seq = []
    for sw in (0.0, 0.3, 0.6, 0.9):
        seq += _hold(Pose(open=0.62, gaze_x=-0.5, blush=1.0, sweat=sw), 4)
    return seq


def _cool():
    """酷：眼皮半垂，一道星光扫过虹膜。"""
    base = Pose(open=0.42, pupil_scale=0.75)
    seq = _hold(base, 4)
    for t in (0.0, 0.2, 0.4, 0.6, 0.8, 1.0):
        seq.append(replace(base, sparkle=t))
    return seq + _hold(base, 6)


def _confident():
    """得意：眼皮内侧微压，下眼皮抬起，星光扫过。"""
    base = Pose(open=0.58, tilt=0.3, squint=0.15, pupil_scale=0.85)
    seq = _hold(base, 4)
    for t in (0.0, 0.25, 0.5, 0.75, 1.0):
        seq.append(replace(base, sparkle=t))
    return seq + _hold(base, 6)


def _loving():
    """喜欢：爱心瞳孔一跳一跳，带腮红。"""
    base = Pose(open=0.8, squint=0.15, pupil="heart", blush=1.0)
    return _hold(base, 4) + _hold(replace(base, pupil_scale=1.18, open=0.74), 3) + _hold(base, 3) \
        + _hold(replace(base, pupil_scale=1.18, open=0.74), 3)


def _kissy():
    """亲亲：眼睛眯成柔和的缝，外侧飘起一颗小爱心。"""
    base = Pose(open=0.5, squint=0.45, pupil_scale=0.85, blush=0.9)
    seq = []
    for h in (0.0, 0.33, 0.66, 1.0):
        seq += _hold(replace(base, heart=h, dy=-2 if h == 1.0 else 0.0), 4)
    return seq


def _delicious():
    """美味：满足的弯月眼，带腮红，上方星光闪烁。"""
    seq = []
    for i in range(16):
        up = 2 * round(abs(math.sin(math.pi * i / 8)) * 2)
        seq.append(Pose(shape="smile", dy=-up, blush=0.8, sparkle=(i % 8) / 7))
    return seq


def _silly():
    """搞怪：斗鸡眼，两眼瞳孔一大一小，晃来晃去。两眼画面不同。"""
    def pair(w):
        # 两眼都看向中间：主屏（观众视角右边那只眼）的内侧在画面左侧，副屏的内侧在画面右侧
        return (Pose(open=0.86, gaze_x=-(0.55 + w), pupil_scale=1.05), Pose(open=0.86, gaze_x=0.55 - w, pupil_scale=0.55))
    seq = []
    for w in (0.0, 0.08, 0.0, -0.08):
        seq += _hold(pair(w), 3)
    return seq


def _funny():
    """滑稽：一只眼瞪大冒星星，一只眼笑成缝。两眼画面不同。"""
    a = (Pose(open=1.0, pupil="star", pupil_scale=1.0), Pose(open=0.34, squint=0.42))
    b = (Pose(open=1.0, pupil="star", pupil_scale=0.8), Pose(open=0.30, squint=0.42))
    return _hold(a, 3) + _hold(b, 3) + _hold(a, 3) + _hold(b, 3)


def _winking():
    """眨眼：两眼睁着，观众视角左边那只眼快速眨一下，稍停再来一次。两眼画面不同。"""
    open_eye, shut = Pose(), Pose(open=0.0)
    half = replace(open_eye, open=0.5)
    wink = _hold((open_eye, half), 1) + _hold((open_eye, shut), 1) + _hold((open_eye, half), 1)
    return _hold((open_eye, open_eye), 10) + wink + _hold((open_eye, open_eye), 10) + wink


# ---------------------------------------------------------------- 写轮眼角色素材

# 写轮眼角色沿用/新增的瞳术素材（不是服务端情绪词，名字由固件按角色映射）。
# 除轮回眼外都匀速旋转：周期角度 = 图案的对称角（3 重 120°、6 重 60°），最后一帧再转一步
# 正好回到第一帧，循环无缝；按 80ms/帧，一次循环都在 1–3 秒内。
# 轮回眼是正圆同心环（旋转对称），静止单帧，不加扫光/高光。图案两眼相同，只用 _right 素材。
SHARINGAN_STYLES = [
    ("sharingan_3tomoe", "tomoe3", 18, 120.0),             # 三勾玉写轮眼（写轮眼默认/中性/聆听）：120° / 18 帧，1440ms
    ("mangekyo", "mangekyo", 18, 60.0),                    # 万花筒写轮眼（六芒星）：60° / 18 帧，1440ms
    ("eternal_mangekyo", "eternal_mangekyo", 24, 120.0),   # 永恒万花筒写轮眼：120° / 24 帧，1920ms
    ("rinnegan", "rinnegan", 1, 0.0),                       # 轮回眼：正圆同心环，静止单帧（不旋转、不扫描）
]


def _sharingan(pattern, frames, period_deg):
    base = Pose(open=1.0, iris_scale=1.30, sharingan=pattern)
    return [replace(base, spin=period_deg * i / frames) for i in range(frames)]


SHARINGAN_BASE_EXPRESSIONS = [Expression(name, _sharingan(pattern, frames, step))
                              for name, pattern, frames, step in SHARINGAN_STYLES]

# 写轮眼角色专属表情：只用三勾玉 + 眼部动作（眼皮、倾斜、视线），不加大号贴纸；
# 只做偏激进/基础的情绪（愉悦冷笑、生气/暴怒、惊讶）和两个静态转向眼神，
# 伤心/哭/喜欢/困等不做，固件把它们回退到三勾玉。旋转表情与三勾玉同角速度：
# 18 帧 × 6.67° = 120°，80ms/帧，1440ms/圈。
SHARINGAN_SPIN_FRAMES = 18
SHARINGAN_SPIN_PERIOD = 120.0


def _sharingan_spin():
    return [SHARINGAN_SPIN_PERIOD * i / SHARINGAN_SPIN_FRAMES
            for i in range(SHARINGAN_SPIN_FRAMES)]


def _sharingan_happy():
    """写轮眼·愉悦/冷笑：下眼皮上抬眯眼（不闭眼），三勾玉保持可见并旋转；左右眼对称。"""
    seq = []
    for i, spin in enumerate(_sharingan_spin()):
        open_ = 0.64 if (i // 3) % 2 == 0 else 0.60
        seq.append(Pose(open=open_, squint=0.62, iris_scale=1.30, sharingan="tomoe3", spin=spin))
    return seq


def _sharingan_angry():
    """写轮眼·生气/暴怒：上眼皮压低、强倾斜（内侧低外侧高）、眯成窄缝，带轻微抖动；
    左右眼倾斜相反，需要 _right 和 _left 两份素材。"""
    seq = []
    for i, spin in enumerate(_sharingan_spin()):
        phase = i % 6
        seq.append(Pose(open=0.62 if phase < 3 else 0.58, squint=0.20,
                        tilt=0.74 if phase < 3 else 0.78,
                        dx=-1 if phase in (1, 4) else 1 if phase in (2, 5) else 0,
                        iris_scale=1.30, sharingan="tomoe3", spin=spin))
    return seq


def _sharingan_surprised():
    """写轮眼·惊讶：完全睁开、虹膜略缩（比默认三勾玉小一圈），仍见三勾玉并旋转；左右眼对称。"""
    base = Pose(open=1.0, iris_scale=1.18, sharingan="tomoe3")
    return [replace(base, spin=spin) for spin in _sharingan_spin()]


def _sharingan_look(gaze):
    """写轮眼·看向一侧：视线大幅偏过去并停住，三勾玉静止单帧。"""
    return _hold(Pose(open=0.96, gaze_x=gaze, iris_scale=1.30, sharingan="tomoe3", spin=0.0), 1)


SHARINGAN_EXPRESSIONS = [
    Expression("sharingan_happy", _sharingan_happy()),
    Expression("sharingan_angry", _sharingan_angry()),
    Expression("sharingan_surprised", _sharingan_surprised()),
    Expression("sharingan_look_left", _sharingan_look(0.8)),
    Expression("sharingan_look_right", _sharingan_look(-0.8)),
]


# ---------------------------------------------------------------- 状态联动表情

# 不是情绪词：固件按对话状态和动作自动切换（见 eye_expression.h），素材命名与情绪相同，
# 但不进 self.eyes.set_expression 的清单。


def _listening():
    """聆听中：睁大眼睛专注地看着对方，不乱看，每 2.6 秒眨一次眼。"""
    attentive = Pose(open=1.0, pupil_scale=1.08, iris_scale=1.03, gaze_y=-0.06)
    return _hold(attentive, 24) + _blink(attentive) + _hold(attentive, 5)


def _look(gaze):
    """看向一侧：视线大幅偏过去并停住。单帧静态。"""
    return _hold(Pose(open=0.96, gaze_x=gaze), 1)


# 方向按机器人自身的左右，与 basic_control 的 turn_left / turn_right 一致：
# 机器人的左侧 = 观众视角的右侧 = 画面右侧，所以 look_left 的 gaze_x 为正。
STATE_EXPRESSIONS = [
    Expression("listening", _listening()),
    Expression("look_left", _look(0.8)),
    Expression("look_right", _look(-0.8)),
]


# 情绪名与小智服务端下发的情绪词一致；顺序沿用旧版 preview_all.png
EXPRESSIONS = [
    Expression("angry", _angry()),
    Expression("confident", _confident()),
    Expression("cool", _cool()),
    Expression("crying", _crying()),
    Expression("delicious", _delicious()),
    Expression("embarrassed", _embarrassed()),
    Expression("funny", _funny()),
    Expression("happy", _happy()),
    Expression("kissy", _kissy()),
    Expression("laughing", _laughing()),
    Expression("loving", _loving()),
    Expression("neutral", _neutral()),
    Expression("relaxed", _relaxed()),
    Expression("sad", _sad()),
    Expression("shocked", _shocked()),
    Expression("silly", _silly()),
    Expression("sleepy", _sleepy()),
    Expression("surprised", _surprised()),
    Expression("thinking", _thinking()),
    Expression("winking", _winking()),
    Expression("confused", _confused()),
]


# ---------------------------------------------------------------- 体积统计

def rle_bytes(img: Image.Image) -> int:
    """估算一帧的游程字节数（<u16 像素, u16 游程>，跨行连续）。

    按颜色值的变化次数来数：固定调色板里颜色的 RGB565 编码互不相同，
    "颜色变化"等价于"游程结束"。注意不能对 RGB 的 tobytes() 逐字节比较，
    那是每像素 3 字节，会把游程数高估约 8 倍。真实字节数以转换器输出的文件为准。
    """
    data = img.tobytes()               # P 模式：每像素 1 字节调色板索引
    if not data:
        return 0
    return (1 + sum(a != b for a, b in zip(data, data[1:]))) * 4


# ---------------------------------------------------------------- 输出

def _circle(img: Image.Image, bezel=(30, 30, 33)) -> Image.Image:
    """模拟圆形屏幕：圆外涂成边框色。"""
    mask = Image.new("L", img.size, 0)
    ImageDraw.Draw(mask).ellipse((0, 0, img.size[0] - 1, img.size[1] - 1), fill=255)
    out = Image.new("RGB", img.size, bezel)
    out.paste(img.convert("RGB"), (0, 0), mask)
    return out


def _pair(left: Image.Image, right: Image.Image) -> Image.Image:
    canvas = Image.new("RGB", (SIZE * 2 + 24, SIZE), (18, 18, 20))
    canvas.paste(_circle(left), (0, 0))
    canvas.paste(_circle(right), (SIZE + 24, 0))
    return canvas


def _font(size):
    for name in ("msyh.ttc", "simhei.ttf", "simsun.ttc", "arial.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            continue
    return ImageFont.load_default()


def render_expression(expr: Expression, aa: bool = True):
    """返回 (frames, needs_left)。

    frames：[(主屏画面, 副屏画面, 每帧停留 ms)]，即 [(_right 素材, _left 素材, ms)]。
    needs_left：两眼画面是否存在差异（眼皮倾斜、腮红、泪、汗、Z 这类有内外侧含义的东西
    都会造成差异）。有差异才需要 _left 素材；完全一致时副屏直接用 _right，不浪费空间。
    主屏（_right）是观众视角右边那只眼，内侧在画面左侧，所以用 side=-1 画；副屏用 side=+1。
    """
    main = [render_eye(r, side=-1, aa=aa) for r, _ in expr.poses()]
    other = [render_eye(l, side=1, aa=aa) for _, l in expr.poses()]
    needs_left = any(a.tobytes() != b.tobytes() for a, b in zip(main, other))
    secondary = other if needs_left else main
    return list(zip(main, secondary, [FRAME_MS] * len(main))), needs_left


def write_asset(frames, stem: str, gif_dir: Path, rle_dir: Path) -> int:
    """写 GIF 源文件并用仓库的转换器转成 .rle，返回 .rle 的字节数。"""
    gif_dir.mkdir(parents=True, exist_ok=True)
    rle_dir.mkdir(parents=True, exist_ok=True)
    gif = gif_dir / f"{stem}.gif"
    frames[0].save(gif, save_all=True, append_images=frames[1:], duration=FRAME_MS, loop=0, disposal=1)
    rle = rle_dir / f"{stem}.rle"
    subprocess.run([sys.executable, str(HERE / "gif_to_rgb565.py"), str(gif), str(rle)], check=True, capture_output=True)
    return rle.stat().st_size


def clean_stale(gif_dir: Path, rle_dir: Path, keep: set) -> int:
    """删除 <名字>_left/_right 命名规则内、但不在 keep 里的旧 gif/rle，返回删掉的个数。"""
    removed = 0
    for d, ext in ((gif_dir, ".gif"), (rle_dir, ".rle")):
        if not d.is_dir():
            continue
        for f in sorted(list(d.glob(f"*_left{ext}")) + list(d.glob(f"*_right{ext}"))):
            if f.stem not in keep:
                f.unlink()
                removed += 1
    return removed


def build_previews(rendered: dict, out_dir: Path, tag: str = "", keyframes: bool = False) -> None:
    """rendered: {情绪名: [(主屏, 副屏, ms), ...]}。生成总览图，按需再生成关键帧图。

    预览按观众视角排列：副屏素材（_left）在左边，主屏素材（_right）在右边。
    """
    out_dir.mkdir(parents=True, exist_ok=True)
    f_title, f_label = _font(26), _font(19)
    pad, head, label_h = 20, 92, 34
    cell_w, cell_h = SIZE * 2 + 24, SIZE + label_h
    names = list(rendered)
    pair_of = lambda main, secondary: _pair(secondary, main)   # (观众左, 观众右)
    shared = {name for name in names if all(m.tobytes() == s.tobytes() for m, s, _ in rendered[name])}

    # ---- 总览图：每种情绪一格，取第 0 帧（静帧）
    cols = 4
    rows = math.ceil(len(names) / cols)
    sheet = Image.new("RGB", (pad + cols * (cell_w + pad), head + rows * (cell_h + pad)), (245, 245, 247))
    d = ImageDraw.Draw(sheet)
    d.text((pad, 16), "易盒崽眼睛表情总览（静帧，观众视角；动图见 tools/*.gif）", fill=(20, 20, 24), font=f_title)
    for i, name in enumerate(names):
        x = pad + (i % cols) * (cell_w + pad)
        y = head + (i // cols) * (cell_h + pad)
        main, secondary, _ = rendered[name][0]
        sheet.paste(pair_of(main, secondary), (x, y))
        d.text((x + 6, y + SIZE + 6), f"{name}    ·    {'两屏共用一份素材' if name in shared else '左右眼各一份素材'}",
               fill=(40, 40, 46), font=f_label)
    sheet.save(out_dir / f"preview_all{tag}.png")
    if not keyframes:
        return

    # ---- 关键帧图：只列画面内容不同的帧，标出每种画面的段数
    sc = 0.5
    pw, ph = int((SIZE * 2 + 24) * sc), int(SIZE * sc)
    blocks = []
    for name in names:
        order, seen = [], {}
        for main, secondary, _ in rendered[name]:
            key = (main.tobytes(), secondary.tobytes())
            if key not in seen:
                seen[key] = [main, secondary, 0]
                order.append(seen[key])
            seen[key][2] += 1
        blocks.append((name, order))
    cols = max(len(order) for _, order in blocks)
    sheet = Image.new("RGB", (pad + cols * (pw + 10), pad + len(blocks) * (36 + ph + 36)), (245, 245, 247))
    d = ImageDraw.Draw(sheet)
    y = pad
    for name, order in blocks:
        d.text((pad, y), f"{name} — 共 {len(rendered[name])} 帧，去重后 {len(order)} 种画面", fill=(20, 20, 24), font=f_label)
        y += 34
        for i, (main, secondary, count) in enumerate(order):
            sheet.paste(pair_of(main, secondary).resize((pw, ph), Image.Resampling.LANCZOS), (pad + i * (pw + 10), y))
            d.text((pad + i * (pw + 10) + 6, y + ph + 2), f"出现 {count} 次", fill=(90, 90, 96), font=_font(15))
        y += ph + 36
    sheet.save(out_dir / f"preview_keyframes{tag}.png")


def main() -> int:
    ap = argparse.ArgumentParser(description="生成易盒崽眼睛表情素材")
    ap.add_argument("--out", help="输出到指定目录的 gif/ 和 rle/（试样式用，不改仓库素材）")
    ap.add_argument("--preview-only", action="store_true", help="只刷新预览图")
    ap.add_argument("--no-aa", action="store_true", help="关闭抗锯齿（硬边），仅用于对比")
    ap.add_argument("--tag", default="", help="预览图文件名后缀")
    ap.add_argument("--keyframes", action="store_true", help="另外生成关键帧图 preview_keyframes.png")
    args = ap.parse_args()

    sys.stdout.reconfigure(encoding="utf-8")
    if args.out:
        gif_dir, rle_dir, preview_dir = Path(args.out) / "gif", Path(args.out) / "rle", Path(args.out)
    else:
        gif_dir = HERE
        rle_dir = HERE.parent / "assets" / "emotions"
        preview_dir = HERE
    aa = not args.no_aa

    rows, rendered, keep = [], {}, set()
    all_exprs = EXPRESSIONS + STATE_EXPRESSIONS + SHARINGAN_BASE_EXPRESSIONS + SHARINGAN_EXPRESSIONS
    assert len({e.name for e in all_exprs}) == len(all_exprs), "表情名有重复"
    for expr in all_exprs:
        assert len(expr.name) <= 20, f"表情名过长：{expr.name}"
        frames, needs_left = render_expression(expr, aa=aa)
        rendered[expr.name] = frames
        stems = [f"{expr.name}_right", f"{expr.name}_left"] if needs_left else [f"{expr.name}_right"]
        keep.update(stems)
        total, largest = 0, 0
        for stem in stems:
            eye = 0 if stem.endswith("_right") else 1
            imgs = [f[eye] for f in frames]
            if not args.preview_only:
                total += write_asset(imgs, stem, gif_dir, rle_dir)
            uniq = {im.tobytes(): rle_bytes(im) for im in imgs}
            largest = max(largest, max(uniq.values(), default=0))
        rows.append((expr.name, len(frames), len({f[0].tobytes() for f in frames}), total, largest,
                     "左右各一份" if needs_left else "两屏共用"))

    build_previews(rendered, preview_dir, args.tag, keyframes=args.keyframes)

    print("表情\t总帧数\t主屏独立帧\t素材合计(字节)\t最大单帧(字节)\t素材方式")
    for name, n, uniq, total, largest, mode in rows:
        print(f"{name}\t{n}\t{uniq}\t{total}\t{largest}\t{mode}")
    if not args.preview_only:
        print(f"合计：{sum(r[3] for r in rows)} 字节")
        if not args.out:
            # 开机默认眼：neutral 的主屏素材另存一份给 CMake 嵌入（两屏共用）。
            # 它与 neutral_right.gif 内容相同，中间 GIF 放临时目录，不在 tools/ 里留重复文件。
            boot = [f[0] for f in rendered["neutral"]]
            with tempfile.TemporaryDirectory() as tmp:
                size = write_asset(boot, "right_eye", Path(tmp), HERE.parent / "assets")
            print(f"开机默认眼 right_eye.rle：{size} 字节")
        removed = clean_stale(gif_dir, rle_dir, keep)
        if removed:
            print(f"已删除 {removed} 个不再使用的旧素材文件")
    return 0


if __name__ == "__main__":
    sys.exit(main())
