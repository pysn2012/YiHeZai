#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
SPI2 偶发丢回调 —— 长时串口采集与分析（测试电脑用，默认连跑 72 小时）

只读串口，默认不碰设备的复位线（DTR/RTS 保持释放），打开串口不会让设备重启。设备复位、
USB 重新枚举、端口被占用都会自动重连；运行期间阻止系统休眠；脚本内部任何异常都会
自恢复，统计数据随时能从原始日志重建。

用法（cmd）：
    python spi2_watch.py COM16
    python spi2_watch.py COM16 --hours 72 --out spi2_logs
    python spi2_watch.py COM16 --reset          启动时让设备复位一次，从开机横幅开始采
    python spi2_watch.py COM16,COM17           设备换端口号时轮着试
    python spi2_watch.py --list                列出本机串口
    python spi2_watch.py --report spi2_logs    不接设备，只根据已有日志重新出报告

停止：在输出目录里新建一个名为 STOP 的文件，或按 Ctrl+C，或直接关窗口。

输出（都在 --out 目录）：
    raw/serial_*.log   原始串口日志，每行前面加了电脑时间 [YYYY-MM-DD HH:MM:SS.mmm]
    events.csv         事件表：BOOT/RESET/RESET_REASON/GAP/LATE/SOFT/LOST/GURU/ABORT/WDT/PANIC/RECONNECT
    samples.csv        每个 SpiSyncFlush diag 行一条：各屏累计值、自上一行的增量、等待直方图、当时的 CPU/内存
    hourly.csv         按小时汇总
    summary.txt        最新报告（每 5 分钟以及退出时重写）
    status.txt         心跳（每 10 秒）
    error.log          脚本自身的异常

依赖：Python 3.8+，pyserial（pip install pyserial）。
"""
import argparse
import codecs
import collections
import csv
import ctypes
import datetime
import glob
import os
import re
import sys
import time
import traceback

try:
    import serial
    import serial.tools.list_ports
except ImportError:
    sys.stderr.write("缺少 pyserial：请先执行  pip install pyserial\n")
    sys.exit(2)

LINE_RE = re.compile(r'^([IWEDV])\s*\((\d+)\)\s*([^:]*):\s?(.*)$')
# 兼容各版固件：max_wait 之后的部分都是可选的。分组：1 屏名 2 flushes 3 timeouts 4 late
# 5 max_wait 6~10 直方图 11 gives 12 cmd_max 13 cmd_ge10ms 14 isr_max 15 isr_ge10ms 16 resume_max
DIAG_RE = re.compile(
    r'diag\[([^\]]+)\]:\s*flushes=(\d+)\s+timeouts=(\d+)\s+late=(\d+)'
    r'(?:\s+max_wait_ms=(\d+)\s+wait_hist=(\d+)/(\d+)/(\d+)/(\d+)/(\d+)\s+gives=(\d+)'
    r'(?:\s+cmd_max_ms=(\d+)\s+cmd_ge10ms=(\d+))?'
    r'(?:\s+isr_max_ms=(\d+)\s+isr_ge10ms=(\d+)\s+resume_max_ms=(\d+))?)?')
# 三段式（cmd / dma-isr / resume）与早先的两段式（isr / resume）都认
LATE_RE = re.compile(
    r'\[([^\]]+)\] late flush completion after (\d+) ms'
    r'(?: \(late=\d+, (?:cmd (\d+) ms \+ dma/isr (\d+) ms \+ resume (\d+) ms'
    r'|isr (\d+) ms \+ resume (\d+) ms)\))?')
SOFT_RE = re.compile(r'flush wait timeout, area \(([^)]*)\)-\(([^)]*)\)')
LOST_RE = re.compile(
    r'\[([^\]]+)\] flush completion lost:.*?scene: trans_result=(\S+) trans_len=(-?\d+) '
    r'int_raw=(0x[0-9a-fA-F]+) int_ena=(0x[0-9a-fA-F]+) int_st=(0x[0-9a-fA-F]+) '
    r'cmd=(0x[0-9a-fA-F]+) dma_conf=(0x[0-9a-fA-F]+) misc=(0x[0-9a-fA-F]+) '
    r'gives=(\d+) task_core=(-?\d+)(?: isr_age_ms=(\d+))?')
CPU_ITEM_RE = re.compile(r'(IDLE\d+|taskLVGL)=\s*(\d+)%')
SRAM_RE = re.compile(r'free sram: (\d+) minimal sram: (\d+)')
RAW_TS_RE = re.compile(r'^\[(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3})\] ?(.*)$')

# 设备侧的致命信号：出现即记事件（同一类 2 秒内只记一次，避免崩溃转储刷屏）
FATAL_PATTERNS = [
    ('GURU', re.compile(r'Guru Meditation')),
    ('ABORT', re.compile(r'abort\(\) was called')),
    ('WDT', re.compile(r'(Task watchdog|Interrupt watchdog)', re.I)),
    ('PANIC', re.compile(r'^Backtrace:|Rebooting\.\.\.|panic\'ed|Stack smashing', re.I)),
    ('BROWNOUT', re.compile(r'Brownout', re.I)),
]

EVENT_HEADER = ['pc_time', 'uptime_s', 'kind', 'detail']
SAMPLE_HEADER = [
    'pc_time', 'uptime_s', 'panel', 'flushes', 'timeouts', 'late',
    'd_flushes', 'd_timeouts', 'd_late', 'max_wait_ms',
    'lt2ms', '2to10ms', '10to100ms', '100to1000ms', 'gt1000ms', 'gives',
    'cmd_max_ms', 'd_cmd_ge10ms', 'isr_max_ms', 'd_isr_ge10ms', 'resume_max_ms',
    'new_max_wait_ms', 'new_cmd_max_ms', 'new_isr_max_ms', 'new_resume_max_ms',
    'idle0_pct', 'idle1_pct', 'task_lvgl_pct', 'min_sram', 'state',
]
RAW_ROTATE_BYTES = 200 * 1024 * 1024


def now_str(t=None):
    dt = datetime.datetime.fromtimestamp(t if t is not None else time.time())
    return dt.strftime('%Y-%m-%d %H:%M:%S') + '.%03d' % (dt.microsecond // 1000)


def parse_ts(text):
    try:
        return datetime.datetime.strptime(text, '%Y-%m-%d %H:%M:%S.%f').timestamp()
    except (ValueError, TypeError):
        return None


def classify_lost_scene(trans_result, int_raw):
    """把固件在硬超时前抓到的现场翻译成方向性结论（分类依据见 sync_flush.cc）。"""
    trans_done = (int(int_raw, 16) >> 12) & 1
    if trans_result == 'ESP_OK':
        return 'A 驱动层已有完成的事务，只是完成回调/信号量没送到（回调链路）'
    if trans_result == 'ESP_ERR_TIMEOUT' and trans_done:
        return 'B 传输已结束(trans_done=1)但中断没被响应（中断被关/所在核被占）'
    if trans_result == 'ESP_ERR_TIMEOUT':
        return 'C 传输没发完或没启动(trans_done=0)（总线/DMA/屏幕时序）'
    return '? 驱动层返回 %s，需结合寄存器原值判断' % trans_result


class Watch:
    def __init__(self, ports, out_dir, hours, silence_sec, run_id=None, reset_at_start=False):
        self.ports = ports
        self.out_dir = out_dir
        self.hours = hours
        self.silence_sec = silence_sec
        self.run_id = run_id or datetime.datetime.now().strftime('%Y%m%d_%H%M%S')
        self.reset_at_start = reset_at_start   # 第一次连上串口时复位一次，之后清掉
        self.deadline = None
        self.ser = None
        self.decoder = None
        self.partial = ''
        self.raw_file = None
        self.raw_path = None
        self.raw_bytes = 0
        self.raw_index = 0
        self.raw_day = ''
        self.events_file = None
        self.events_writer = None
        self.samples_file = None
        self.samples_writer = None
        self.error_path = os.path.join(out_dir, 'error.log')
        self.reset_stats()

    # ------------------------------------------------------------ 状态
    def reset_stats(self):
        self.write_rows = False      # 实时采集/出报告时写 CSV；只重建统计时不写
        self.total_lines = 0
        self.total_bytes = 0
        self.reconnects = 0
        self.first_line_pc = None
        self.last_line_pc = None
        self.last_uptime_ms = None
        self.last_boot_pc = 0.0
        self.boot_first_pc = None          # 本次开机第一行数据的电脑时间
        self.boot_end_uptime_s = 0.0       # 本次开机目前看到的最大 uptime
        self.boot_counted = False          # 本次开机的横幅/uptime 倒退采到了：计数从 0 起，全落在采集期内
        self.opened_once = False           # 本进程是否已经成功打开过串口（区分首次打开与断线重连）
        self.longest_boot_s = 0.0
        self.env = {}
        self.panels = {}
        self.counts = collections.Counter()
        self.recent_events = collections.deque(maxlen=200)
        self.tail = collections.deque(maxlen=6)
        self.hourly = collections.OrderedDict()
        self.bystate = collections.OrderedDict()
        self.last_fatal = {}

    def log_error(self, text):
        try:
            with open(self.error_path, 'a', encoding='utf-8') as f:
                f.write('[%s]\n%s\n' % (now_str(), text))
        except OSError:
            pass

    # ------------------------------------------------------------ 输出文件
    def open_raw(self):
        if self.raw_file is not None:
            return
        raw_dir = os.path.join(self.out_dir, 'raw')
        os.makedirs(raw_dir, exist_ok=True)
        while True:
            self.raw_index += 1
            path = os.path.join(raw_dir, 'serial_%s_%02d.log' % (self.run_id, self.raw_index))
            if not os.path.exists(path):
                break
        self.raw_file = open(path, 'a', encoding='utf-8')
        self.raw_path = path
        self.raw_bytes = os.path.getsize(path)
        self.raw_day = now_str()[:10]

    def write_raw(self, line):
        if self.raw_file is None:
            self.open_raw()
        elif self.raw_bytes > RAW_ROTATE_BYTES or now_str()[:10] != self.raw_day:
            self.raw_file.close()
            self.raw_file = None
            self.open_raw()
            line = line + '   [---- 已切换到 %s ----]' % os.path.basename(self.raw_path)
        data = line + '\n'
        self.raw_file.write(data)
        self.raw_file.flush()
        self.raw_bytes += len(data.encode('utf-8', errors='replace'))

    def open_outputs(self, rewrite=False):
        os.makedirs(self.out_dir, exist_ok=True)
        self.events_file, self.events_writer = self._open_csv(
            os.path.join(self.out_dir, 'events.csv'), EVENT_HEADER, rewrite)
        self.samples_file, self.samples_writer = self._open_csv(
            os.path.join(self.out_dir, 'samples.csv'), SAMPLE_HEADER, rewrite)
        self.write_rows = True

    def _open_csv(self, path, header, rewrite):
        exists = os.path.exists(path) and os.path.getsize(path) > 0
        # utf-8-sig：用 Excel 直接打开时中文不乱码
        f = open(path, 'w' if rewrite else 'a', newline='', encoding='utf-8-sig')
        w = csv.writer(f)
        if rewrite or not exists:
            w.writerow(header)
            f.flush()
        return f, w

    def close(self):
        for name in ('raw_file', 'events_file', 'samples_file'):
            f = getattr(self, name)
            if f is not None:
                try:
                    f.close()
                except OSError:
                    pass
                setattr(self, name, None)
        self.write_rows = False
        if self.ser is not None:
            try:
                self.ser.close()
            except Exception:
                pass
            self.ser = None

    def add_event(self, pc_ts, uptime_s, kind, detail=''):
        self.counts[kind] += 1
        self.recent_events.append((pc_ts, kind, detail))
        self.hourly.setdefault(pc_ts[:13], collections.Counter())[kind] += 1
        if self.write_rows and self.events_writer is not None:
            self.events_writer.writerow([pc_ts, '' if uptime_s is None else '%.1f' % uptime_s, kind, detail])
            self.events_file.flush()

    def keep_awake(self):
        """阻止系统自动休眠（请求只对当前线程有效，所以每次循环都调）。不影响关屏幕。"""
        if os.name != 'nt':
            return
        try:
            ctypes.windll.kernel32.SetThreadExecutionState(0x80000000 | 0x00000001)
        except Exception:
            pass

    def release_awake(self):
        if os.name == 'nt':
            try:
                ctypes.windll.kernel32.SetThreadExecutionState(0x80000000)
            except Exception:
                pass

    # ------------------------------------------------------------ 解析（采集与离线重建共用）
    def feed_line(self, pc_ts, line):
        self.total_lines += 1
        t = parse_ts(pc_ts)
        if t is not None:
            if self.first_line_pc is None:
                self.first_line_pc = t
            # 设备待机时每 10 秒必有输出；长时间一行都没有说明设备死机或 USB 断了
            if self.last_line_pc is not None and t - self.last_line_pc > self.silence_sec:
                self.add_event(pc_ts, None, 'GAP', '设备 %.0f 秒没有任何输出（上一行 %s）'
                               % (t - self.last_line_pc, now_str(self.last_line_pc)))
                self.boot_first_pc = t
            self.last_line_pc = t
        if line.startswith('[---- 串口重新打开'):
            self.reconnects += 1
            return
        if line.startswith('ESP-ROM:') or line.startswith('rst:'):
            self.on_boot(pc_ts)
            return
        m = LINE_RE.match(line)
        if m is None:
            self.check_fatal(pc_ts, t, line)     # Backtrace: … 这类原生输出没有 "I (ts) tag:" 前缀
            return
        uptime_ms = int(m.group(2))
        tag = m.group(3).strip()
        msg = m.group(4)
        uptime_s = uptime_ms / 1000.0
        if self.last_uptime_ms is not None and uptime_ms < self.last_uptime_ms - 500:
            # uptime 倒退 = 设备重启。ROM 横幅已经记过 BOOT 的那一次不重复记。
            if t is None or t - self.last_boot_pc > 5.0:
                self.on_reset(pc_ts, uptime_s)
        self.last_uptime_ms = uptime_ms
        self.boot_end_uptime_s = uptime_s
        if self.boot_first_pc is None:
            self.boot_first_pc = t
        periodic = (tag == 'SystemInfo' or msg.startswith('health:')
                    or (tag == 'SpiSyncFlush' and msg.startswith('diag['))
                    or msg.startswith('input peak'))
        if not periodic:
            self.tail.append('%s %s: %s' % (pc_ts, tag, msg[:200]))
        if tag == 'SpiSyncFlush':
            self.on_spi_line(pc_ts, uptime_s, msg)
        elif 'reset reason:' in msg:
            self.add_event(pc_ts, uptime_s, 'RESET_REASON', msg.strip())
        elif tag == 'SystemInfo':
            if msg.startswith('cpu:'):
                for name, value in CPU_ITEM_RE.findall(msg):
                    self.env[name] = int(value)
            else:
                sm = SRAM_RE.search(msg)
                if sm:
                    self.env['min_sram'] = int(sm.group(2))
        elif tag == 'StateMachine' and msg.startswith('State: '):
            self.env['state'] = msg[7:].split('->')[-1].strip()
        self.check_fatal(pc_ts, t, msg)

    def check_fatal(self, pc_ts, t, text):
        for kind, pattern in FATAL_PATTERNS:
            if pattern.search(text):
                if t is None or t - self.last_fatal.get(kind, 0.0) > 2.0:
                    self.add_event(pc_ts, None, kind, text[:300])
                    if t is not None:
                        self.last_fatal[kind] = t
                return

    def on_spi_line(self, pc_ts, uptime_s, msg):
        dm = DIAG_RE.search(msg)
        if dm:
            g = dm.group
            hist = [int(x) for x in dm.groups()[5:10]] if g(5) is not None else None
            self.note_diag(pc_ts, uptime_s, g(1), int(g(2)), int(g(3)), int(g(4)), hist,
                           int(g(5)) if g(5) is not None else None,
                           int(g(11)) if g(11) is not None else None,
                           int(g(12)) if g(12) is not None else None,
                           int(g(13)) if g(13) is not None else None,
                           int(g(14)) if g(14) is not None else None,
                           int(g(15)) if g(15) is not None else None,
                           int(g(16)) if g(16) is not None else None)
            return
        lm = LATE_RE.search(msg)
        if lm:
            detail = '%s: 完成事件迟到 %s ms' % (lm.group(1), lm.group(2))
            if lm.group(3) is not None:
                detail += '（发命令 %s ms + DMA/中断 %s ms + 任务恢复 %s ms）' % (
                    lm.group(3), lm.group(4), lm.group(5))
            elif lm.group(6) is not None:
                detail += '（DMA/中断 %s ms + 任务恢复 %s ms）' % (lm.group(6), lm.group(7))
            self.add_event(pc_ts, uptime_s, 'LATE', detail)
            return
        lost = LOST_RE.search(msg)
        if lost:
            detail = ('[%s] %s | trans_len=%s int_raw=%s int_ena=%s int_st=%s cmd=%s dma_conf=%s '
                      'misc=%s gives=%s task_core=%s'
                      % (lost.group(1), classify_lost_scene(lost.group(2), lost.group(4)),
                         lost.group(3), lost.group(4), lost.group(5), lost.group(6), lost.group(7),
                         lost.group(8), lost.group(9), lost.group(10), lost.group(11)))
            if lost.group(12) is not None:
                # isr_age 很小 = 回调刚来过但没送到；很大 = 这块的回调根本没来
                detail += ' isr_age_ms=%s' % lost.group(12)
            self.add_event(pc_ts, uptime_s, 'LOST', detail)
            return
        if 'flush completion lost' in msg:
            self.add_event(pc_ts, uptime_s, 'LOST', msg[:300])      # 旧固件：没有现场字段
            return
        sm = SOFT_RE.search(msg)
        if sm:
            self.add_event(pc_ts, uptime_s, 'SOFT', 'area (%s)-(%s)' % (sm.group(1), sm.group(2)))

    def note_diag(self, pc_ts, uptime_s, panel, flushes, timeouts, late, hist, max_wait, gives,
                  cmd_max, cmd_ge10, isr_max, isr_ge10, resume_max):
        old = self.panels.get(panel)
        # fresh：这一条的累计值从开机起就落在采集期间内（采到了开机横幅或 uptime 倒退），增量取全值。
        # 采集开始时设备已在运行的话，开机以来的值有多少落在采集期间无从得知，增量按 0 算（保守）
        fresh = (self.boot_counted if old is None else flushes < old['flushes'])
        if fresh:
            d_flush, d_to, d_late = flushes, timeouts, late
            d_hist = hist
            d_cmd_ge10 = cmd_ge10
            d_isr_ge10 = isr_ge10
        elif old is None:
            # 采集期间的第一条：开机以来的累计值里有多少发生在采集期间无从得知，增量按 0 算（保守）
            d_flush, d_to, d_late = 0, 0, 0
            d_hist = [0] * 5 if hist else None
            d_cmd_ge10 = 0 if cmd_ge10 is not None else None
            d_isr_ge10 = 0 if isr_ge10 is not None else None
        else:
            d_flush, d_to, d_late = flushes - old['flushes'], timeouts - old['timeouts'], late - old['late']
            d_hist = [a - b for a, b in zip(hist, old['hist'])] if hist and old['hist'] else None
            d_cmd_ge10 = cmd_ge10 - old['cmd_ge10'] if None not in (cmd_ge10, old['cmd_ge10']) else None
            d_isr_ge10 = isr_ge10 - old['isr_ge10'] if None not in (isr_ge10, old['isr_ge10']) else None

        def new_record(value, key):
            """最大值类比上一行大 = 这个区间里出了新纪录，返回这个值；否则 0。"""
            if value is None or (old is None and not fresh):
                return 0
            if fresh:
                return value      # 开机以来的最大值就发生在采集期间
            return value if old.get(key) is not None and value > old[key] else 0

        rec_wait = new_record(max_wait, 'max_wait')
        rec_cmd = new_record(cmd_max, 'cmd_max')
        rec_isr = new_record(isr_max, 'isr_max')
        rec_resume = new_record(resume_max, 'resume_max')
        self.panels[panel] = dict(flushes=flushes, timeouts=timeouts, late=late, hist=hist, gives=gives,
                                  max_wait=max_wait, cmd_max=cmd_max, cmd_ge10=cmd_ge10,
                                  isr_max=isr_max, isr_ge10=isr_ge10,
                                  resume_max=resume_max, pc=pc_ts, uptime=uptime_s)
        hour = self.hourly.setdefault(pc_ts[:13], collections.Counter())
        state = self.bystate.setdefault(self.env.get('state') or '?', collections.Counter())
        for bucket in (hour, state):
            bucket[panel + ':flushes'] += d_flush
            bucket[panel + ':late'] += d_late
            bucket[panel + ':soft'] += d_to
            for i, v in enumerate(d_hist or ()):
                bucket['%s:h%d' % (panel, i)] += v
            if d_cmd_ge10:
                bucket[panel + ':cmd_ge10'] += d_cmd_ge10
            if d_isr_ge10:
                bucket[panel + ':isr_ge10'] += d_isr_ge10
        # hourly.csv 里的“最长”取该小时内 diag 行报告过的最大值（开机以来累计口径）；
        # samples.csv 的 new_* 列才是“这个区间刷新了纪录”，用来定位纪录发生的时刻
        hour[panel + ':rec_wait'] = max(hour[panel + ':rec_wait'], max_wait or 0)
        hour[panel + ':rec_cmd'] = max(hour[panel + ':rec_cmd'], cmd_max or 0)
        hour[panel + ':rec_isr'] = max(hour[panel + ':rec_isr'], isr_max or 0)
        hour[panel + ':rec_resume'] = max(hour[panel + ':rec_resume'], resume_max or 0)
        if self.write_rows and self.samples_writer is not None:
            self.samples_writer.writerow([
                pc_ts, '%.1f' % uptime_s, panel, flushes, timeouts, late,
                d_flush, d_to, d_late, '' if max_wait is None else max_wait,
                *(d_hist if d_hist else ['', '', '', '', '']),
                '' if gives is None else gives,
                '' if cmd_max is None else cmd_max,
                '' if d_cmd_ge10 is None else d_cmd_ge10,
                '' if isr_max is None else isr_max,
                '' if d_isr_ge10 is None else d_isr_ge10,
                '' if resume_max is None else resume_max,
                rec_wait, rec_cmd, rec_isr, rec_resume,
                self.env.get('IDLE0', ''), self.env.get('IDLE1', ''),
                self.env.get('taskLVGL', ''), self.env.get('min_sram', ''),
                self.env.get('state', ''),
            ])
            self.samples_file.flush()

    def on_boot(self, pc_ts):
        t = parse_ts(pc_ts)
        if t is not None and t - self.last_boot_pc < 5.0:
            return                    # ROM 的启动横幅有好几行，只记一次
        if t is not None:
            self.last_boot_pc = t
        self.finish_boot()
        self.boot_counted = True
        self.add_event(pc_ts, None, 'BOOT', 'ROM 启动横幅；此前最后几行: %s' % ' | '.join(self.tail))
        self.tail.clear()
        self.boot_first_pc = t
        self.boot_end_uptime_s = 0.0
        self.last_uptime_ms = None

    def on_reset(self, pc_ts, uptime_s):
        self.finish_boot()
        self.boot_counted = True
        self.add_event(pc_ts, uptime_s, 'RESET', 'uptime 倒退到 %.1f s；重启前最后几行: %s'
                       % (uptime_s, ' | '.join(self.tail)))
        self.tail.clear()
        self.boot_first_pc = parse_ts(pc_ts)
        self.boot_end_uptime_s = uptime_s

    def finish_boot(self):
        if self.boot_first_pc is not None:
            end = self.last_line_pc if self.last_line_pc is not None else self.boot_first_pc
            self.longest_boot_s = max(self.longest_boot_s, self.boot_end_uptime_s,
                                      end - self.boot_first_pc)

    # ------------------------------------------------------------ 实时采集
    def open_port(self):
        last_error = ''
        for port in self.ports:
            try:
                s = serial.Serial()
                s.port = port
                s.baudrate = 115200
                s.timeout = 1.0
                s.dtr = False      # 保持复位线释放：打开串口不会让设备重启
                s.rts = False
                s.open()
                self.ser = s
                self.decoder = codecs.getincrementaldecoder('utf-8')('replace')
                self.partial = ''
                return True
            except Exception as e:      # 端口不存在 / 被占用 / 设备未接
                last_error = '%s: %s' % (port, e)
        self.last_open_error = last_error
        return False

    def reset_device(self):
        """拉一下 RTS 让设备复位再正常启动（与 esptool 烧录后的 "Hard resetting via RTS pin"
        是同一根线、同一种拉法）。DTR 全程保持释放，不会进下载模式。"""
        try:
            self.ser.rts = True              # EN 拉低：芯片保持复位
            time.sleep(0.1)
            self.ser.reset_input_buffer()    # 复位瞬间串口线上的毛刺不进日志
            self.ser.rts = False             # 释放：芯片重新启动
            self.partial = ''
            self.write_raw('[%s] [---- RTS 复位设备 ----]' % now_str())
        except Exception as e:
            self.write_raw('[%s] [---- RTS 复位失败: %s ----]' % (now_str(), e))

    def on_disconnect(self, why):
        try:
            if self.ser is not None:
                self.ser.close()
        except Exception:
            pass
        self.ser = None
        self.partial = ''
        self.disconnected_since = time.time()
        self.write_raw('[%s] [---- 串口断开: %s ----]' % (now_str(), why))

    def run(self):
        self.open_outputs()
        start = time.time()
        self.deadline = start + self.hours * 3600.0
        stop_path = os.path.join(self.out_dir, 'STOP')
        if os.path.exists(stop_path):
            os.remove(stop_path)      # 上一次运行留下的 STOP 不应立刻结束本次
        self.disconnected_since = start
        self.outage_reported = False
        self.last_status = start
        self.last_print = start
        self.last_summary = start
        self.write_raw('[==== 采集开始 %s，端口 %s，计划 %g 小时 ===='
                       % (now_str(start), ','.join(self.ports), self.hours))
        while True:
            now = time.time()
            if now >= self.deadline or os.path.exists(stop_path):
                break
            self.keep_awake()
            if self.ser is None:
                if not self.open_port():
                    # 开头就没接上、或断开超过 30 秒：记一次事件（USB 重新枚举的几秒钟不算）
                    if not self.outage_reported and now - self.disconnected_since > 30:
                        self.outage_reported = True
                        self.add_event(now_str(now), None, 'RECONNECT',
                                       '串口打不开: %s' % getattr(self, 'last_open_error', ''))
                        print('%s 串口打不开（每秒重试）: %s' % (now_str(now), getattr(self, 'last_open_error', '')))
                    time.sleep(1.0)
                    continue
                # 只有本进程里断过再连上才算重连；重启进程后的首次打开不算（统计是从 raw/ 接着算的）
                reopened = self.opened_once
                self.opened_once = True
                if reopened:
                    self.reconnects += 1
                self.outage_reported = False
                # 标记行也带时间戳：离线重建时才能数出重连次数
                self.write_raw('[%s] [---- 串口%s %s ----]'
                               % (now_str(now), '重新打开' if reopened else '打开', self.ser.port))
                if self.reset_at_start:
                    # 只在第一次连上时做：脚本异常自恢复、USB 抖动重连都不再复位设备
                    self.reset_at_start = False
                    self.reset_device()
                # 断开期间设备可能重启过：交给 BOOT 横幅 / uptime 倒退去判断
                self.finish_boot()
                self.boot_first_pc = None
                self.last_uptime_ms = None
            try:
                chunk = self.ser.read(4096)
            except Exception as e:
                self.on_disconnect('读取失败 %s' % e)
                continue
            now = time.time()
            if chunk:
                self.total_bytes += len(chunk)
                stamp = now_str(now)
                self.partial += self.decoder.decode(chunk)
                if '\n' in self.partial:
                    lines = self.partial.split('\n')
                    self.partial = lines.pop()
                    for line in lines:
                        line = line.rstrip('\r')
                        self.write_raw('[%s] %s' % (stamp, line))
                        self.feed_line(stamp, line)
                if len(self.partial) > 65536:
                    # 64 KB 都没有换行：按一行落盘，防止缓冲无限增长
                    self.write_raw('[%s] %s' % (stamp, self.partial))
                    self.feed_line(stamp, self.partial)
                    self.partial = ''
            if now - self.last_status >= 10.0:
                self.last_status = now
                self.write_status(now)
            if now - self.last_summary >= 300.0:
                self.last_summary = now
                self.write_hourly()
                self.write_report(now)
        self.finish_boot()
        # 设备若在采集临近结束时死机，之后不会再有行进来触发 GAP，这里补记
        if self.last_line_pc is not None and time.time() - self.last_line_pc > self.silence_sec:
            self.add_event(now_str(), None, 'GAP', '采集结束时设备已 %.0f 秒没有输出'
                           % (time.time() - self.last_line_pc))
        self.write_hourly()
        self.write_report(time.time())
        self.write_raw('[==== 采集结束 %s ====' % now_str())

    # ------------------------------------------------------------ 报告
    def write_status(self, now):
        main = self.panels.get('main', {})
        text = ('更新时间 %s | 已运行 %.2f h | 串口 %s | 设备 uptime %.0f s | 行数 %d\n'
                'main 刷屏 %s late %s timeouts %s | 重连 %d | BOOT %d RESET %d GAP %d\n'
                % (now_str(now), (now - (self.deadline - self.hours * 3600.0)) / 3600.0,
                   '已连接' if self.ser is not None else '未连接', self.boot_end_uptime_s, self.total_lines,
                   main.get('flushes', '?'), main.get('late', '?'), main.get('timeouts', '?'),
                   self.reconnects, self.counts['BOOT'], self.counts['RESET'], self.counts['GAP']))
        tmp = os.path.join(self.out_dir, 'status.txt.tmp')
        with open(tmp, 'w', encoding='utf-8') as f:
            f.write(text)
        os.replace(tmp, os.path.join(self.out_dir, 'status.txt'))
        if now - self.last_print >= 60.0:
            self.last_print = now
            print(text.strip().replace('\n', ' || '))
            sys.stdout.flush()

    def write_hourly(self):
        path = os.path.join(self.out_dir, 'hourly.csv')
        tmp = path + '.tmp'
        with open(tmp, 'w', newline='', encoding='utf-8-sig') as f:
            w = csv.writer(f)
            w.writerow(['hour'] + [p + s for p in ('main', 'secondary') for s in (
                '_flushes', '_late', '_soft', '_wait_ge10ms', '_cmd_ge10ms', '_isr_ge10ms',
                '_max_wait_ms', '_cmd_max_ms', '_isr_max_ms', '_resume_max_ms')]
                + ['BOOT', 'RESET', 'GAP', 'LOST', 'SOFT', 'LATE', 'GURU', 'ABORT', 'WDT', 'PANIC'])
            for hour, h in self.hourly.items():
                row = [hour]
                for p in ('main', 'secondary'):
                    row += [h[p + ':flushes'], h[p + ':late'], h[p + ':soft'],
                            h[p + ':h2'] + h[p + ':h3'] + h[p + ':h4'], h[p + ':cmd_ge10'], h[p + ':isr_ge10'],
                            h[p + ':rec_wait'], h[p + ':rec_cmd'], h[p + ':rec_isr'], h[p + ':rec_resume']]
                row += [h['BOOT'], h['RESET'], h['GAP'], h['LOST'], h['SOFT'], h['LATE'],
                        h['GURU'], h['ABORT'], h['WDT'], h['PANIC']]
                w.writerow(row)
        os.replace(tmp, path)

    def write_report(self, now):
        self.finish_boot()          # 最后一段开机在报告里也要计入连续运行时长
        c = self.counts
        first, last = self.first_line_pc, self.last_line_pc
        span_h = ((last - first) / 3600.0) if first is not None and last is not None else 0.0
        out = []
        out.append('================ SPI2 丢回调定位测试 · 采集报告 ================')
        out.append('生成: %s' % now_str(now))
        out.append('数据: %s ~ %s（%.1f 小时）'
                   % (now_str(first) if first else '-', now_str(last) if last else '-', span_h))
        out.append('原始日志: %d 行, %.1f MB' % (self.total_lines, self.total_bytes / 1e6))
        out.append('设备单次最长连续运行: %.1f 小时' % (self.longest_boot_s / 3600.0))
        out.append('')
        out.append('-- 连接 --')
        out.append('  串口重连 %d 次；设备无输出(GAP) %d 次' % (self.reconnects, c['GAP']))
        out.append('')
        out.append('-- 启动 / 复位 / 崩溃（次数）--')
        out.append('  BOOT %d, RESET %d, RESET_REASON %d, GURU %d, ABORT %d, WDT %d, PANIC %d, BROWNOUT %d'
                   % (c['BOOT'], c['RESET'], c['RESET_REASON'], c['GURU'], c['ABORT'],
                      c['WDT'], c['PANIC'], c['BROWNOUT']))
        out.append('')
        out.append('-- SpiSyncFlush（各屏，设备开机以来累计；以最后一条 diag 为准）--')
        for panel in sorted(self.panels):
            p = self.panels[panel]
            out.append('  %-10s flushes=%d timeouts=%d late=%d max_wait_ms=%s hist=%s gives=%s'
                       % (panel, p['flushes'], p['timeouts'], p['late'],
                          p['max_wait'] if p['max_wait'] is not None else 'n/a',
                          '/'.join(str(x) for x in p['hist']) if p['hist'] else 'n/a',
                          p['gives'] if p['gives'] is not None else 'n/a'))
            out.append('             （最后一条 %s，设备 uptime %.0f s）' % (p['pc'], p['uptime']))
            na = lambda v: 'n/a' if v is None else v
            out.append('             cmd_max_ms=%s cmd_ge10ms=%s isr_max_ms=%s isr_ge10ms=%s resume_max_ms=%s'
                       % (na(p['cmd_max']), na(p['cmd_ge10']), na(p['isr_max']), na(p['isr_ge10']),
                          na(p['resume_max'])))
        out.append('  hist 依次是 <2 / 2~10 / 10~100 / 100~1000 / >1000 ms 的块数；')
        out.append('  cmd_* 是“提交 → DMA 挂上总线”（发命令，在 LVGL 任务里，会被抢占），')
        out.append('  isr_* 是“DMA 挂上总线 → 完成回调”（DMA + 中断响应），')
        out.append('  resume_* 是“完成回调 → LVGL 任务恢复”（调度延迟）')
        # 采集期间的总刷屏数要累加各小时的增量：设备重启后累计值会清零
        total_flushes = sum(h['main:flushes'] + h['secondary:flushes'] for h in self.hourly.values())
        out.append('')
        out.append('-- 异常事件（SOFT/LATE/LOST/GAP/GURU/ABORT/WDT/PANIC/BROWNOUT/RESET/RECONNECT，最多 200 条）--')
        shown = 0
        for pc_ts, kind, detail in self.recent_events:
            if kind in ('BOOT', 'RESET_REASON'):
                continue
            out.append('  %s  %-9s %s' % (pc_ts, kind, detail))
            shown += 1
        if shown == 0:
            out.append('  （无）')
        out.append('')
        out.append('-- 启动记录（BOOT / RESET_REASON）--')
        shown = 0
        for pc_ts, kind, detail in self.recent_events:
            if kind in ('BOOT', 'RESET_REASON'):
                out.append('  %s  %-12s %s' % (pc_ts, kind, detail[:240]))
                shown += 1
        if shown == 0:
            out.append('  （无：采集开始时设备已在运行，且之后没有重启）')
        out.append('')
        out.append('-- 每小时 --')
        out.append('  小时          主屏刷屏  late  soft  ≥10ms块  命令段≥10ms  中断段≥10ms  等待最长  命令最长  中断最长  恢复最长  副屏刷屏  启动 GAP')
        for hour, h in self.hourly.items():
            out.append('  %-13s %8d %5d %5d %8d %11d %12d %9d %9d %9d %9d %9d %4d %3d'
                       % (hour, h['main:flushes'], h['main:late'], h['main:soft'],
                          h['main:h2'] + h['main:h3'] + h['main:h4'], h['main:cmd_ge10'],
                          h['main:isr_ge10'], h['main:rec_wait'], h['main:rec_cmd'], h['main:rec_isr'],
                          h['main:rec_resume'], h['secondary:flushes'],
                          h['BOOT'] + h['RESET'], h['GAP']))
        out.append('  （“最长”几列是主屏各段在该小时内报告过的最大值，开机以来累计口径；副屏的见 hourly.csv）')
        out.append('')
        panels = ('main', 'secondary')
        out.append('-- 按设备状态（diag 行打出时设备所处的状态；一个 10 秒窗口跨了状态切换时算在后一个）--')
        out.append('  状态          两屏刷屏  ≥10ms块   占比  命令段≥10ms  中断段≥10ms  late  soft')
        for state, s in self.bystate.items():
            fl = sum(s[p + ':flushes'] for p in panels)
            slow = sum(s['%s:h%d' % (p, i)] for p in panels for i in (2, 3, 4))
            out.append('  %-12s %9d %8d %6.2f%% %11d %12d %5d %5d'
                       % (state, fl, slow, 100.0 * slow / max(fl, 1),
                          sum(s[p + ':cmd_ge10'] for p in panels),
                          sum(s[p + ':isr_ge10'] for p in panels),
                          sum(s[p + ':late'] for p in panels), sum(s[p + ':soft'] for p in panels)))
        out.append('  对话时慢块多、空闲时几乎没有 = 任务调度（audio_afe 抢占 LVGL）；空闲时也多 = 另有原因。')
        out.append('')
        out.append('-- 判读（以下均为“采集期间”的次数，设备重启不清零）--')
        late, soft, lost = c['LATE'], c['SOFT'], c['LOST']
        if lost == 0 and soft == 0 and late == 0 and c['RESET'] == 0:
            out.append('  采集期间没有迟到、没有丢失、没有意外复位（采集期间两屏共 %d 次刷屏）。' % total_flushes)
            if total_flushes > 0:
                out.append('  0 次事件只能给上限：每百万笔发生率 < %.2f 次（95%% 置信，3e6/%d）。'
                           % (3e6 / total_flushes, total_flushes))
        else:
            out.append('  soft=%d late=%d lost=%d RESET=%d：看上面的“异常事件”和“启动记录”，'
                       'LOST 行开头的 A/B/C 就是丢失发生在哪一层。' % (soft, late, lost, c['RESET']))
        # 慢的块到底慢在哪一段：发命令（cmd）、DMA/中断（isr）还是任务恢复（resume）
        panels = ('main', 'secondary')
        slow = sum(h['%s:h%d' % (p, i)] for h in self.hourly.values() for p in panels for i in (2, 3, 4))
        cmd_slow = sum(h[p + ':cmd_ge10'] for h in self.hourly.values() for p in panels)
        isr_slow = sum(h[p + ':isr_ge10'] for h in self.hourly.values() for p in panels)
        if slow > 0:
            out.append('  采集期间有 %d 块等待 >=10 ms（占 %.2f%%）。按三段拆开（同一块可能计入多段）：'
                       % (slow, 100.0 * slow / max(total_flushes, 1)))
            out.append('    发命令阶段 >=10 ms：%d 块（提交 → DMA 挂上总线；在 LVGL 任务里，被同核更高优先级任务抢占）'
                       % cmd_slow)
            if isr_slow == 0:
                out.append('    DMA/中断响应 >=10 ms：0 块 —— 总线、DMA、中断响应没有慢过，慢的全是任务调度。')
            else:
                out.append('    DMA/中断响应 >=10 ms：%d 块（DMA 挂上总线 → 完成回调；与任务调度无关，'
                           '到 raw 日志里按时间点前后对照当时在做什么）。' % isr_slow)
            out.append('    其余约 %d 块上面两段都不到 10 ms，时间花在任务恢复上'
                       '（完成回调之后才轮到 LVGL 任务）。' % max(slow - cmd_slow - isr_slow, 0))
            out.append('  到 samples.csv 里按 new_max_wait_ms / new_cmd_max_ms / new_isr_max_ms / new_resume_max_ms '
                       '非零的行，对照同一行的 CPU 空闲率找相关性。')
        elif total_flushes > 0:
            out.append('  采集期间没有等待 >=10 ms 的块。')
        text = '\n'.join(out) + '\n'
        tmp = os.path.join(self.out_dir, 'summary.txt.tmp')
        with open(tmp, 'w', encoding='utf-8') as f:
            f.write(text)
        os.replace(tmp, os.path.join(self.out_dir, 'summary.txt'))
        print(text)
        sys.stdout.flush()

    # ------------------------------------------------------------ 离线重建
    def reparse(self, write=False):
        """从 raw/ 里的全部原始日志重建统计（启动/脚本自恢复后，或 --report 模式）。"""
        self.reset_stats()
        self.write_rows = write
        raw_dir = os.path.join(self.out_dir, 'raw')
        pattern = os.path.join(raw_dir, 'serial_*.log')
        for path in sorted(glob.glob(pattern)):
            with open(path, 'r', encoding='utf-8', errors='replace') as f:
                for raw in f:
                    raw = raw.rstrip('\n')
                    m = RAW_TS_RE.match(raw)
                    if m:
                        self.total_bytes += len(raw.encode('utf-8', errors='replace'))
                        self.feed_line(m.group(1), m.group(2))


def parse_args(argv):
    ap = argparse.ArgumentParser(description='SPI2 丢回调定位测试——长时串口采集与分析')
    ap.add_argument('port', nargs='?', help='串口，如 COM16；多个用逗号分隔')
    ap.add_argument('--hours', type=float, default=72.0, help='采集时长（小时），默认 72')
    ap.add_argument('--out', default='spi2_logs', help='输出目录，默认 spi2_logs')
    ap.add_argument('--silence', type=float, default=120.0, help='设备多少秒没有输出算 GAP，默认 120')
    ap.add_argument('--reset', action='store_true',
                    help='启动时拉一次 RTS 让设备复位，从开机横幅开始采（烧录后验证用）')
    ap.add_argument('--list', action='store_true', help='列出本机串口后退出')
    ap.add_argument('--report', action='store_true', help='不接设备，只根据 --out 里的原始日志出报告')
    return ap.parse_args(argv)


def main(argv):
    args = parse_args(argv)
    try:
        sys.stdout.reconfigure(errors='replace')
    except AttributeError:
        pass
    if args.list:
        for p in sorted(serial.tools.list_ports.comports(), key=lambda x: x.device):
            print('%-8s %s' % (p.device, p.description))
        return 0
    if args.report:
        # 目录可以写成位置参数（--report spi2_logs），也可以用 --out 指定
        w = Watch([], args.port or args.out, 0.0, args.silence)
        w.open_outputs(rewrite=True)
        w.reparse(write=True)
        w.write_hourly()
        w.write_report(time.time())
        w.close()
        return 0
    if not args.port:
        sys.stderr.write('用法: python spi2_watch.py COM16 [--hours 72] [--out spi2_logs]\n'
                         '      python spi2_watch.py --list        列出串口\n'
                         '      python spi2_watch.py --report spi2_logs\n')
        return 2
    ports = [p.strip() for p in args.port.split(',') if p.strip()]
    run_id = datetime.datetime.now().strftime('%Y%m%d_%H%M%S')
    hours = args.hours
    print('SPI2 丢回调定位测试采集：端口 %s，计划 %g 小时，输出目录 %s'
          % (','.join(ports), hours, args.out))
    if args.reset:
        print('启动时会让设备复位一次（--reset）。\n')
    print('停止方法：在输出目录新建 STOP 文件，或按 Ctrl+C。运行期间系统不会休眠。\n')
    deadline = None
    reset_pending = args.reset
    while True:
        w = Watch(ports, args.out, hours, args.silence, run_id=run_id, reset_at_start=reset_pending)
        reset_pending = False       # 脚本异常自恢复后不再复位设备
        try:
            # 输出目录里若已有原始日志（启动器重启过脚本、或上次没跑完），先全部重放进统计，数字不从头算
            w.reparse()
            w.run()
            w.close()
            w.release_awake()
            return 0
        except KeyboardInterrupt:
            try:
                w.finish_boot()
                w.write_report(time.time())
                w.write_raw('[==== 用户中断 %s ====' % now_str())
            except Exception:
                pass
            w.close()
            w.release_awake()
            return 0
        except Exception:
            w.log_error(traceback.format_exc())
            deadline = w.deadline or deadline
            try:
                w.close()
            except Exception:
                pass
            hours = max(0.0, (deadline - time.time()) / 3600.0) if deadline else hours
            if hours <= 0:
                return 0
            time.sleep(5.0)


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
