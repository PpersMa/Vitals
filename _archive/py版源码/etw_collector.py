"""ETW 每进程真实网络字节采集器（pyetwkit 后端，独立进程，需管理员）。

- Provider: Microsoft-Windows-Kernel-Network
  {7dd42a49-5329-4832-8dfd-43d979153a88}
- 事件: TCP/UDP、IPv4/IPv6 的 SEND/RECV（10/11、26/27、42/43、58/59）。
- 真实 PID 在事件属性 "PID"（事件头 process_id 恒为 0），字节数在 "size"。
- 每秒写 per-PID 累计字节 / 瞬时速度 / 事件数到状态文件，主程序读取合并显示。
- 累计持久化到 etw_totals.json：跨采集器重启连续，开机后首次授权为起点，
  只有跨开机或用户重置才清零；状态文件带 since 供界面显示起点。
- 停止：主程序写 etw_stop.flag；重置：主程序写 etw_reset.flag。

历史：自建 ctypes ETW 消费者在本机 StartTrace/EnableTrace/OpenTrace 均成功但
ProcessTrace 收不到任何事件；改用 pyetwkit（Rust 后端）后实测可稳定收到事件。
"""
from __future__ import annotations

import ctypes
import json
import os
import subprocess
import sys
import threading
import time

from pyetwkit._core import EtwProvider, EtwSession

# ---------- 常量 ----------
SESSION = "NetSpeedLiteEtw"
PROVIDER_GUID = "7dd42a49-5329-4832-8dfd-43d979153a88"
LEVEL_VERBOSE = 5
MAX_PACKET = 64 * 1024 * 1024

# IPv4 TCP 10/11，IPv6 TCP 26/27，IPv4 UDP 42/43，IPv6 UDP 58/59
SEND_IDS = {10, 26, 42, 58}
RECV_IDS = {11, 27, 43, 59}

BASE = os.path.dirname(os.path.abspath(__file__))
STATE_DIR = os.path.join(os.environ.get("LOCALAPPDATA", BASE), "NetSpeedLite")
STATE_PATH = os.path.join(STATE_DIR, "etw_stats.json")
STOP_PATH = os.path.join(STATE_DIR, "etw_stop.flag")
TOTALS_PATH = os.path.join(STATE_DIR, "etw_totals.json")
RESET_PATH = os.path.join(STATE_DIR, "etw_reset.flag")


def boot_id() -> int:
    """本次开机标识 = 开机绝对时刻（秒）。重启后必变，休眠/唤醒不变。"""
    try:
        k = ctypes.windll.kernel32
        k.GetTickCount64.argtypes = []
        k.GetTickCount64.restype = ctypes.c_ulonglong
        return int(time.time() - k.GetTickCount64() / 1000.0)
    except Exception:
        return 0


def load_totals():
    """读取上次累计基线；跨开机或文件损坏则从零开始并重置起点。"""
    now = time.strftime("%Y-%m-%d %H:%M:%S")
    try:
        with open(TOTALS_PATH, "r", encoding="utf-8") as f:
            d = json.load(f)
        bid = d.get("boot")
        if not bid or bid != boot_id():
            return {}, now
        totals = {int(k): [int(v[0]), int(v[1])]
                  for k, v in d.get("totals", {}).items()}
        return totals, d.get("since") or now
    except Exception:
        return {}, now


def save_totals(totals, since) -> None:
    try:
        os.makedirs(STATE_DIR, exist_ok=True)
        data = {"boot": boot_id(), "since": since,
                "totals": {str(k): v for k, v in totals.items()}}
        tmp = TOTALS_PATH + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(data, f)
        os.replace(tmp, TOTALS_PATH)
    except Exception:
        pass


class EtwCollector:
    def __init__(self):
        self.lock = threading.Lock()
        self.totals = {}       # pid -> [down_total, up_total]
        self.names = {}        # pid -> 进程名（管理员侧查询，供主程序显示）
        self.rates = {}        # pid -> [down_bps, up_bps]
        self.evt_counts = {}   # pid -> [down_pkts, up_pkts]
        self.session = None
        self._prev_totals = {}
        self._running = False
        self.start_error = ""
        self.since = ""

    def _callback(self, ev):
        eid = ev.event_id
        if eid in RECV_IDS:
            side = 0
        elif eid in SEND_IDS:
            side = 1
        else:
            return
        try:
            props = ev.properties or {}
            pid = int(props.get("PID", 0) or 0)
            size = int(props.get("size", 0) or 0)
            if not pid or size <= 0 or size > MAX_PACKET:
                return
            with self.lock:
                t = self.totals.setdefault(pid, [0, 0])
                t[side] += size
                c = self.evt_counts.setdefault(pid, [0, 0])
                c[side] += 1
        except Exception:
            pass

    def start(self) -> bool:
        if not ctypes.windll.shell32.IsUserAnAdmin():
            self.start_error = "需要管理员权限"
            return False
        try:
            self.session = EtwSession(SESSION)
            provider = EtwProvider(PROVIDER_GUID).level(LEVEL_VERBOSE)
            self.session.add_provider(provider)
            self.session.start()
            self._running = True
            return True
        except Exception as e:
            self.start_error = f"{type(e).__name__}: {e}"
            return False

    def pump_once(self, timeout=100):
        """同步取一条事件（与已验证的诊断脚本同一调用模式）。"""
        try:
            ev = self.session.next_event_timeout(timeout)
            if ev is not None:
                self._callback(ev)
        except Exception:
            pass

    def stop(self):
        self._running = False
        try:
            if self.session is not None:
                self.session.stop()
        except Exception:
            pass

    def snapshot(self, dt: float):
        """取快照并算速度。返回 (totals, counts)。"""
        with self.lock:
            totals = {k: list(v) for k, v in self.totals.items()}
            counts = {k: list(v) for k, v in self.evt_counts.items()}
        # 管理员权限下补记进程名：PID 还活着就记下，退出后主程序仍能显示真名
        try:
            import psutil
            for pid in totals:
                if pid not in self.names:
                    try:
                        self.names[pid] = psutil.Process(pid).name()
                    except psutil.Error:
                        pass
        except Exception:
            pass
        rates = {}
        for pid, (d, u) in totals.items():
            pd, pu = self._prev_totals.get(pid, (d, u))
            rates[pid] = [max(0, d - pd) / dt if dt > 0 else 0,
                          max(0, u - pu) / dt if dt > 0 else 0]
        self._prev_totals = totals
        self.rates = rates
        return totals, counts

    def write_state(self, totals, counts):
        data = {
            "enabled": True,
            "updated": time.strftime("%H:%M:%S"),
            "since": self.since,
            "totals": {str(k): v for k, v in totals.items()},
            "rates": {str(k): v for k, v in self.rates.items()},
            "events": {str(k): v for k, v in counts.items()},
            "names": {str(k): v for k, v in self.names.items()},
        }
        try:
            os.makedirs(STATE_DIR, exist_ok=True)
            tmp = STATE_PATH + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(data, f)
            os.replace(tmp, STATE_PATH)
        except Exception:
            pass


def cleanup_stale_sessions():
    """清理异常退出遗留的同名 ETW 会话——它们会占住 provider 让新会话收不到事件。"""
    try:
        out = subprocess.run(["logman", "query", "-ets"], capture_output=True,
                             text=True, timeout=10).stdout
        for line in out.splitlines():
            parts = line.split()
            if parts and parts[0].startswith("NetSpeedLite") and parts[0] != SESSION:
                subprocess.run(["logman", "stop", parts[0], "-ets"],
                               capture_output=True, timeout=10)
    except Exception:
        pass


def do_reset(c):
    with c.lock:
        c.totals = {}
        c.evt_counts = {}
    c._prev_totals = {}
    c.since = time.strftime("%Y-%m-%d %H:%M:%S")
    save_totals(c.totals, c.since)


def main():
    cleanup_stale_sessions()
    if os.path.exists(STOP_PATH):
        try:
            os.remove(STOP_PATH)
        except OSError:
            pass
    c = EtwCollector()
    c.totals, c.since = load_totals()
    # 基线必须同时喂给速率计算，否则第一秒会把历史累计全部算成瞬时速度
    c._prev_totals = {k: list(v) for k, v in c.totals.items()}
    if not c.start():
        print(c.start_error, file=sys.stderr)
        os.makedirs(STATE_DIR, exist_ok=True)
        with open(STATE_PATH, "w", encoding="utf-8") as f:
            json.dump({"enabled": False, "error": c.start_error,
                       "updated": time.strftime("%H:%M:%S")}, f)
        return 1
    print(f"ETW 采集已启动 session={SESSION} since={c.since}", flush=True)
    last = time.monotonic()
    try:
        while True:
            if os.path.exists(STOP_PATH):
                break
            if os.path.exists(RESET_PATH):
                try:
                    os.remove(RESET_PATH)
                except OSError:
                    pass
                do_reset(c)
            for _ in range(10):
                c.pump_once(100)
            now = time.monotonic()
            dt = now - last
            last = now
            totals, counts = c.snapshot(dt)
            c.write_state(totals, counts)
            save_totals(totals, c.since)
    except KeyboardInterrupt:
        pass
    finally:
        c.stop()
        try:
            subprocess.run(["logman", "stop", SESSION, "-ets"],
                           capture_output=True, timeout=10)
        except Exception:
            pass
        try:
            with c.lock:
                save_totals(c.totals, c.since)
            state = {"enabled": False, "updated": time.strftime("%H:%M:%S"),
                     "since": c.since}
            with open(STATE_PATH, "w", encoding="utf-8") as f:
                json.dump(state, f)
        except Exception:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
