"""机器传感器采集器（LibreHardwareMonitor 后端，独立进程，需管理员）。

- CPU: 温度(CPU Package)/功率(CPU Package)/总负载(CPU Total)
- GPU: 温度(GPU Core)/功率(GPU Power)/负载(GPU Core)/显存占用(GPU Memory Used)
- 内存: 已用 GB / 占用 %
- 温度与功率读 MSR 需要 Ring0 内核驱动——非管理员时这些值为 None，只出负载。
- 每秒写 machine_stats.json；停止：主程序写 machine_stop.flag。
- 主程序读旧值超 5 秒视为失效，界面回退 '-'，采集器崩溃不影响网络功能。
"""
from __future__ import annotations

import ctypes
import json
import os
import sys
import time

BASE = os.path.dirname(os.path.abspath(__file__))
if not getattr(sys, "frozen", False):
    sys.path.append(os.path.join(BASE, "lib"))

STATE_DIR = os.path.join(os.environ.get("LOCALAPPDATA", BASE), "NetSpeedLite")
STATE_PATH = os.path.join(STATE_DIR, "machine_stats.json")
STOP_PATH = os.path.join(STATE_DIR, "machine_stop.flag")

POLL_SEC = 1.0


def is_admin() -> bool:
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def _num(v):
    """pythonnet 返回 float/None；转普通 float。"""
    try:
        return None if v is None else float(v)
    except Exception:
        return None


def pick(sensors, stype, names):
    """按 (SensorType, 名称精确或前缀) 选传感器值，返回首个命中非 None 值。"""
    for name in names:
        for t, n, v in sensors:
            if t == stype and (n == name or n.startswith(name)):
                if v is not None:
                    return v
    return None


class MachineCollector:
    def __init__(self):
        import clr
        clr.AddReference("LibreHardwareMonitorLib")
        from LibreHardwareMonitor import Hardware
        self.Hardware = Hardware
        self.comp = Hardware.Computer()
        self.comp.IsCpuEnabled = True
        self.comp.IsGpuEnabled = True
        self.comp.IsMemoryEnabled = True
        self.comp.IsStorageEnabled = False
        self.comp.IsNetworkEnabled = False
        self.comp.IsControllerEnabled = False
        self.comp.IsPsuEnabled = False
        self.admin = is_admin()
        self.ok = False
        self.err = ""
        try:
            self.comp.Open()
            self.ok = True
        except Exception as e:
            self.err = repr(e)[:120]

    def _all_sensors(self):
        """遍历全部硬件（含子硬件），产出 (SensorType名, 名称, 值)。"""
        out = []
        for hw in self.comp.Hardware:
            try:
                hw.Update()
            except Exception:
                pass
            for s in hw.Sensors:
                out.append((str(s.SensorType), str(s.Name), _num(s.Value)))
            for sub in hw.SubHardware:
                try:
                    sub.Update()
                except Exception:
                    pass
                for s in sub.Sensors:
                    out.append((str(s.SensorType), str(s.Name), _num(s.Value)))
        return out

    def poll(self) -> dict:
        s = self._all_sensors()
        cpu_t = pick(s, "Temperature", ["CPU Package"])
        if cpu_t is None:  # 部分主板无 Package，退核心最高温
            cores = [v for t, n, v in s
                     if t == "Temperature" and ("Core" in n or "CPU" in n)
                     and v is not None]
            cpu_t = max(cores) if cores else None
        ram_used = pick(s, "Data", ["Memory Used"])
        return {
            "cpu_temp": cpu_t,
            "cpu_power": pick(s, "Power", ["CPU Package", "CPU Cores"]),
            "cpu_load": pick(s, "Load", ["CPU Total"]),
            "gpu_temp": pick(s, "Temperature", ["GPU Core", "GPU Hot Spot"]),
            "gpu_power": pick(s, "Power", ["GPU Power", "GPU 3V3 Power"]),
            "gpu_load": pick(s, "Load", ["GPU Core"]),
            "gpu_mem_used": pick(s, "Data", ["GPU Memory Used"]),
            "ram_used": ram_used,
            "ram_total": (round(ram_used / (pick(s, "Load", ["Memory"]) or 1) * 100)
                          if ram_used and pick(s, "Load", ["Memory"]) else None),
            "ram_load": pick(s, "Load", ["Memory"]),
        }

    def write_state(self, sensors):
        data = {
            "enabled": True,
            "updated": time.strftime("%H:%M:%S"),
            "admin": self.admin,
            "ok": self.ok,
            "sensors": {k: (round(v, 1) if isinstance(v, float) else v)
                        for k, v in sensors.items()},
        }
        try:
            os.makedirs(STATE_DIR, exist_ok=True)
            tmp = STATE_PATH + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(data, f)
            os.replace(tmp, STATE_PATH)
        except Exception:
            pass

    def close(self):
        try:
            self.comp.Close()
        except Exception:
            pass


def main():
    os.makedirs(STATE_DIR, exist_ok=True)
    try:  # 启动即清旧停止标记
        os.remove(STOP_PATH)
    except Exception:
        pass

    c = None
    try:
        c = MachineCollector()
        c.write_state(c.poll())   # 先写一帧，界面立即可读（可能全是负载）
        while True:
            time.sleep(POLL_SEC)
            if os.path.exists(STOP_PATH):
                break
            try:
                c.write_state(c.poll())
            except Exception as e:
                # 单次轮询失败不退出，写入错误帧
                c.write_state({k: None for k in (
                    "cpu_temp", "cpu_power", "cpu_load", "gpu_temp",
                    "gpu_power", "gpu_load", "gpu_mem_used",
                    "ram_used", "ram_total", "ram_load")})
                time.sleep(3)
    except Exception as e:
        err = repr(e)[:200]
        try:
            with open(STATE_PATH + ".err", "w", encoding="utf-8") as f:
                f.write(err)
        except Exception:
            pass
    finally:
        if c is not None:
            c.close()
        try:  # 退出时写失效帧，主程序立即回退 '-'
            with open(STATE_PATH, "w", encoding="utf-8") as f:
                json.dump({"enabled": False,
                           "updated": time.strftime("%H:%M:%S")}, f)
        except Exception:
            pass


if __name__ == "__main__":
    main()
