"""NetSpeed Lite v3：任务栏内嵌状态框 + 卡片式详情面板。

- 状态框：跨进程 SetParent 挂进 Explorer 任务栏，与驱动大师温度框同款形态；
  挂载失败自动降级为任务栏上方置顶浮窗。
- 采样：psutil 字节差值；连接聚合只在详情面板可见时执行（省内存/CPU）。
- 详情：GDI 卡片式布局，显示实时/峰值/累计、按 PID 聚合的连接与公网标记。
  说明：Windows 用户态拿不到每 PID 网络字节，显示的是连接级活动。
"""
from __future__ import annotations

import ctypes
import ipaddress
import json
import os
import sys
import threading
import time
from ctypes import wintypes

import psutil

if getattr(sys, "frozen", False):
    # PyInstaller onedir：配置与图标放 exe 根目录，跟着 exe 走
    BASE = os.path.dirname(os.path.abspath(sys.executable))
else:
    BASE = os.path.dirname(os.path.abspath(__file__))
CONFIG_PATH = os.path.join(BASE, "config.json")
ICON_PATH = os.path.join(BASE, "app.ico")

# ---------- ctypes 基础 ----------
LRESULT = ctypes.c_ssize_t
WPARAM = ctypes.c_size_t
LPARAM = ctypes.c_ssize_t
HWND = ctypes.c_void_p
HDC = ctypes.c_void_p
HBRUSH = ctypes.c_void_p
HPEN = ctypes.c_void_p
HFONT = ctypes.c_void_p
HMENU = ctypes.c_void_p
HICON = ctypes.c_void_p
HINSTANCE = ctypes.c_void_p
WNDPROC = ctypes.WINFUNCTYPE(LRESULT, HWND, ctypes.c_uint, WPARAM, LPARAM)
GWL_WNDPROC = -4
WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, HWND, LPARAM)


class POINT(ctypes.Structure):
    _fields_ = [("x", wintypes.LONG), ("y", wintypes.LONG)]


class RECT(ctypes.Structure):
    _fields_ = [("left", wintypes.LONG), ("top", wintypes.LONG),
                ("right", wintypes.LONG), ("bottom", wintypes.LONG)]


class PAINTSTRUCT(ctypes.Structure):
    _fields_ = [("hdc", HDC), ("fErase", wintypes.BOOL), ("rcPaint", RECT),
                ("fRestore", wintypes.BOOL), ("fIncUpdate", wintypes.BOOL),
                ("rgbReserved", ctypes.c_byte * 32)]


class MSG(ctypes.Structure):
    _fields_ = [("hwnd", HWND), ("message", wintypes.UINT), ("wParam", WPARAM),
                ("lParam", LPARAM), ("time", wintypes.DWORD), ("pt", POINT)]


class WNDCLASSEXW(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.UINT), ("style", wintypes.UINT),
                ("lpfnWndProc", WNDPROC), ("cbClsExtra", ctypes.c_int),
                ("cbWndExtra", ctypes.c_int), ("hInstance", HINSTANCE),
                ("hIcon", HICON), ("hCursor", HICON), ("hbrBackground", HBRUSH),
                ("lpszMenuName", wintypes.LPCWSTR),
                ("lpszClassName", wintypes.LPCWSTR), ("hIconSm", HICON)]


class GUID(ctypes.Structure):
    _fields_ = [("Data1", wintypes.DWORD), ("Data2", wintypes.WORD),
                ("Data3", wintypes.WORD), ("Data4", ctypes.c_byte * 8)]


class NOTIFYICONDATAW(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.DWORD), ("hWnd", HWND), ("uID", wintypes.UINT),
                ("uFlags", wintypes.UINT), ("uCallbackMessage", wintypes.UINT),
                ("hIcon", HICON), ("szTip", wintypes.WCHAR * 128),
                ("dwState", wintypes.DWORD), ("dwStateMask", wintypes.DWORD),
                ("szInfo", wintypes.WCHAR * 256), ("uTimeout", wintypes.UINT),
                ("szInfoTitle", wintypes.WCHAR * 64), ("dwInfoFlags", wintypes.DWORD),
                ("guidItem", GUID), ("hBalloonIcon", HICON)]


class APPBARDATA(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.DWORD), ("hWnd", HWND),
                ("uCallbackMessage", wintypes.UINT), ("uEdge", wintypes.UINT),
                ("rc", RECT), ("lParam", LPARAM)]


# ---------- DLL ----------
user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
shell32 = ctypes.WinDLL("shell32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
uxtheme = ctypes.WinDLL("uxtheme")


def _api(dll, name, argtypes, restype=None):
    fn = getattr(dll, name)
    fn.argtypes = argtypes
    if restype is not None:
        fn.restype = restype
    return fn


RegisterClassExW = _api(user32, "RegisterClassExW", [ctypes.POINTER(WNDCLASSEXW)], wintypes.ATOM)
SetWindowLongPtrW = _api(user32, "SetWindowLongPtrW",
                         [HWND, ctypes.c_int, ctypes.c_void_p], LPARAM)
CallWindowProcW = _api(user32, "CallWindowProcW",
                       [LPARAM, HWND, ctypes.c_uint, WPARAM, LPARAM], LRESULT)
CreateWindowExW = _api(user32, "CreateWindowExW",
                       [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
                        ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                        HWND, HMENU, HINSTANCE, ctypes.c_void_p], HWND)
DefWindowProcW = _api(user32, "DefWindowProcW", [HWND, wintypes.UINT, WPARAM, LPARAM], LRESULT)
GetMessageW = _api(user32, "GetMessageW", [ctypes.POINTER(MSG), HWND, wintypes.UINT, wintypes.UINT], wintypes.BOOL)
_api(user32, "TranslateMessage", [ctypes.POINTER(MSG)])
_api(user32, "DispatchMessageW", [ctypes.POINTER(MSG)])
_api(user32, "PostQuitMessage", [ctypes.c_int])
_api(user32, "ShowWindow", [HWND, ctypes.c_int])
_api(user32, "UpdateWindow", [HWND])
_api(user32, "InvalidateRect", [HWND, ctypes.POINTER(RECT), wintypes.BOOL])
_api(user32, "SetTimer", [HWND, ctypes.c_size_t, wintypes.UINT, ctypes.c_void_p])
SetTimer = user32.SetTimer
SetTimer.restype = ctypes.c_size_t
_api(user32, "KillTimer", [HWND, ctypes.c_size_t])
_api(user32, "GetWindowRect", [HWND, ctypes.POINTER(RECT)])
_api(user32, "MoveWindow", [HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.BOOL])
_api(user32, "SetWindowTextW", [HWND, wintypes.LPCWSTR])
_api(user32, "GetWindowTextW", [HWND, wintypes.LPCWSTR, ctypes.c_int], ctypes.c_int)
_api(user32, "GetWindowTextLengthW", [HWND], ctypes.c_int)
_api(user32, "GetCursorPos", [ctypes.POINTER(POINT)])
_api(user32, "SetForegroundWindow", [HWND])
_api(user32, "GetForegroundWindow", [], HWND)
CreatePopupMenu = _api(user32, "CreatePopupMenu", [], HMENU)
_api(user32, "AppendMenuW", [HMENU, wintypes.UINT, ctypes.c_size_t, wintypes.LPCWSTR])
TrackPopupMenu = _api(user32, "TrackPopupMenu",
                      [HMENU, wintypes.UINT, ctypes.c_int, ctypes.c_int, ctypes.c_int, HWND, ctypes.POINTER(RECT)],
                      wintypes.UINT)
_api(user32, "DestroyMenu", [HMENU])
_api(user32, "PostMessageW", [HWND, wintypes.UINT, WPARAM, LPARAM])
_api(user32, "SetCapture", [HWND])
_api(user32, "ReleaseCapture", [])
_api(user32, "DestroyWindow", [HWND])
GetSystemMetrics = _api(user32, "GetSystemMetrics", [ctypes.c_int], ctypes.c_int)
_api(user32, "LoadCursorW", [HINSTANCE, ctypes.c_void_p], HICON)
_api(user32, "SendMessageW", [HWND, wintypes.UINT, WPARAM, LPARAM], LRESULT)
_api(user32, "SetProcessDPIAware", [], wintypes.BOOL)
_api(user32, "BeginPaint", [HWND, ctypes.POINTER(PAINTSTRUCT)], HDC)
_api(user32, "EndPaint", [HWND, ctypes.POINTER(PAINTSTRUCT)], wintypes.BOOL)
_api(user32, "FillRect", [HDC, ctypes.POINTER(RECT), HBRUSH])
_api(user32, "IsWindow", [HWND], wintypes.BOOL)
_api(user32, "IsWindowVisible", [HWND], wintypes.BOOL)
_api(user32, "IsChild", [HWND, HWND], wintypes.BOOL)
_api(user32, "GetParent", [HWND], HWND)
_api(user32, "SetParent", [HWND, HWND], HWND)
_api(user32, "GetWindowLongW", [HWND, ctypes.c_int], ctypes.c_long)
_api(user32, "SetWindowLongW", [HWND, ctypes.c_int, ctypes.c_long], ctypes.c_long)
_api(user32, "SetWindowPos", [HWND, HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.UINT], wintypes.BOOL)
_api(user32, "EnumChildWindows", [HWND, WNDENUMPROC, LPARAM], wintypes.BOOL)
_api(user32, "GetClassNameW", [HWND, wintypes.LPCWSTR, ctypes.c_int], ctypes.c_int)
_api(user32, "FindWindowW", [wintypes.LPCWSTR, wintypes.LPCWSTR], HWND)
_api(user32, "LoadImageW", [HINSTANCE, wintypes.LPCWSTR, wintypes.UINT,
                            ctypes.c_int, ctypes.c_int, wintypes.UINT], HICON)
_api(kernel32, "GetModuleHandleW", [wintypes.LPCWSTR], HINSTANCE)

CreateSolidBrush = _api(gdi32, "CreateSolidBrush", [wintypes.DWORD], HBRUSH)
DeleteObject = _api(gdi32, "DeleteObject", [ctypes.c_void_p], wintypes.BOOL)
SelectObject = _api(gdi32, "SelectObject", [HDC, ctypes.c_void_p], ctypes.c_void_p)
_api(gdi32, "SetBkMode", [HDC, ctypes.c_int], ctypes.c_int)
_api(gdi32, "SetTextColor", [HDC, wintypes.DWORD], wintypes.DWORD)
_api(gdi32, "SetBkColor", [HDC, wintypes.DWORD], wintypes.DWORD)
_api(gdi32, "TextOutW", [HDC, ctypes.c_int, ctypes.c_int, wintypes.LPCWSTR, ctypes.c_int], wintypes.BOOL)
_api(gdi32, "RoundRect", [HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                          ctypes.c_int, ctypes.c_int], wintypes.BOOL)
CreateFontW = _api(gdi32, "CreateFontW", [ctypes.c_int] * 13 + [wintypes.LPCWSTR], HFONT)


# ---------- 进程图标（表格左侧栏） ----------
class SHFILEINFOW(ctypes.Structure):
    _fields_ = [("hIcon", HICON), ("iIcon", ctypes.c_int),
                ("dwAttributes", wintypes.DWORD),
                ("szDisplayName", wintypes.WCHAR * 260),
                ("szTypeName", wintypes.WCHAR * 80)]


SHGFI_ICON, SHGFI_SMALLICON = 0x000000100, 0x000000001
SHGFI_USEFILEATTRIBUTES = 0x000000010
FILE_ATTRIBUTE_NORMAL = 0x000000080
DI_NORMAL = 0x0003
EM_POSFROMCHAR = 0x00D6
SHGetFileInfoW = _api(shell32, "SHGetFileInfoW",
                      [wintypes.LPCWSTR, wintypes.DWORD,
                       ctypes.POINTER(SHFILEINFOW), wintypes.UINT, wintypes.UINT],
                      ctypes.c_size_t)
DrawIconEx = _api(user32, "DrawIconEx",
                  [HDC, ctypes.c_int, ctypes.c_int, HICON, ctypes.c_int,
                   ctypes.c_int, wintypes.UINT, HBRUSH, wintypes.UINT], wintypes.BOOL)
DestroyIcon = _api(user32, "DestroyIcon", [HICON], wintypes.BOOL)
_api(user32, "GetClientRect", [HWND, ctypes.POINTER(RECT)])
_api(user32, "MapWindowPoints", [HWND, HWND, ctypes.POINTER(POINT), wintypes.UINT],
     ctypes.c_int)

_api(shell32, "Shell_NotifyIconW", [wintypes.DWORD, ctypes.POINTER(NOTIFYICONDATAW)], wintypes.BOOL)
_api(shell32, "SHAppBarMessage", [wintypes.DWORD, ctypes.POINTER(APPBARDATA)], ctypes.c_size_t)

# ---------- 常量 ----------
WM_CREATE, WM_DESTROY, WM_CLOSE, WM_PAINT = 0x0001, 0x0002, 0x0010, 0x000F
WM_COMMAND, WM_TIMER, WM_ERASEBKGND = 0x0111, 0x0113, 0x0014
WM_LBUTTONDOWN, WM_LBUTTONUP, WM_MOUSEMOVE = 0x0201, 0x0202, 0x0200
WM_LBUTTONDBLCLK, WM_RBUTTONUP = 0x0203, 0x0205
WM_SETICON, WM_USER = 0x0080, 0x0400
WM_TRAY = WM_USER + 1

WS_POPUP, WS_OVERLAPPEDWINDOW, WS_VISIBLE = 0x80000000, 0x00CF0000, 0x10000000
WS_CHILD, WS_CLIPSIBLINGS = 0x40000000, 0x04000000
WS_EX_TOOLWINDOW, WS_EX_TOPMOST = 0x00000080, 0x00000008
CS_DBLCLKS, CS_HREDRAW, CS_VREDRAW = 0x0008, 0x0002, 0x0001
IDC_ARROW, IDI_APPLICATION = 32512, 32516
IMAGE_ICON, LR_LOADFROMFILE = 1, 0x10
NIF_MESSAGE, NIF_ICON, NIF_TIP = 0x1, 0x2, 0x4
NIM_ADD, NIM_MODIFY, NIM_DELETE = 0x0, 0x1, 0x2
MF_STRING, MF_SEPARATOR = 0x0, 0x800
TPM_RIGHTBUTTON, TPM_RETURNCMD = 0x2, 0x100
ABM_GETTASKBARPOS, ABE_LEFT, ABE_TOP, ABE_RIGHT, ABE_BOTTOM = 0x5, 0, 1, 2, 3
SW_HIDE, SW_SHOW = 0, 5
GWL_STYLE = -16
HWND_TOP = 0
SWP_NOSIZE, SWP_NOMOVE, SWP_NOZORDER = 0x0001, 0x0002, 0x0004
SWP_NOACTIVATE, SWP_SHOWWINDOW = 0x0010, 0x0040
TRANSPARENT = 1

# COLORREF = 0x00BBGGRR
C_BG = 0x29221E        # #1E2229
C_CARD = 0x362D27      # #272D36
C_CARD2 = 0x403830     # #303840
C_GREEN = 0xA0D65B     # #5BD6A0
C_ORANGE = 0x23A6F5    # #F5A623
C_TEXT = 0xF5EDD8      # #E8EDF5
C_SUB = 0xA6948A       # #8A94A6
C_LINE = 0x4A4238      # #38424A
C_BLUE = 0xF0B05A      # #5AB0F0
C_PURPLE = 0xC89A6E    # #6E9AC8
C_RED = 0x5050FF       # #FF5050 温度过热提示

BAR_W, BAR_H = 216, 36
NET_SPLIT = 88         # 状态框左半网络 / 右半机器的分隔线 x
DETAIL_W, DETAIL_H = 1080, 712
TABLE_X, TABLE_W = 42, 1008   # 左侧 22px 留给进程图标栏

# 原生 Edit 控件：表格可选中复制，搜索框实时筛选
ES_MULTILINE, ES_READONLY, ES_AUTOVSCROLL = 0x0004, 0x0800, 0x0040
ES_AUTOHSCROLL, WS_BORDER, WS_VSCROLL, WS_HSCROLL = 0x0080, 0x00800000, 0x00200000, 0x00100000
WS_EX_CLIENTEDGE = 0x00000200
EN_CHANGE, WM_SETFONT = 0x0300, 0x0030
WM_CTLCOLOREDIT, WM_CTLCOLORSTATIC = 0x0133, 0x0138
EM_SETBKCOLOR = 0x0442
EM_GETFIRSTVISIBLELINE, EM_SETSEL, EM_SCROLLCARET = 0x00CE, 0x00B1, 0x00B7
EM_LINEINDEX, EM_GETSEL, EM_GETLINECOUNT = 0x00BB, 0x00B0, 0x00BA
WM_VSCROLL, SB_THUMBPOSITION = 0x0115, 4
ID_SEARCH, ID_TABLE = 100, 101

ID_DETAIL, ID_EXIT, ID_ETW, ID_RESET = 1, 2, 3, 4
ID_INTERVAL_BASE = 10
ID_SORT_BASE = 200
ID_FILTER_BASE = 220
FILTER_MODES = ((None, "全部"), ("alive", "活"), ("dead", "死"))
FILTER_W = 54
SORT_KEYS = (("down", "↓实时"), ("up", "↑实时"),
             ("total_down", "↓总量"), ("total_up", "↑总量"),
             ("n", "连接"), ("name", "进程"), ("pid", "PID"))
SORT_X, SORT_Y, SORT_W, SORT_H, SORT_GAP = 530, 271, 74, 26, 2
FILTER_X = SORT_X - len(FILTER_MODES) * (FILTER_W + SORT_GAP) - 6
BS_PUSHBUTTON = 0
WM_CTLCOLORBTN = 0x0135

# ETW 采集器通信（独立提权进程写状态文件）
ETW_STATE = os.path.join(os.environ.get("LOCALAPPDATA", BASE), "NetSpeedLite", "etw_stats.json")
ETW_STOP = os.path.join(os.environ.get("LOCALAPPDATA", BASE), "NetSpeedLite", "etw_stop.flag")
ETW_COLLECTOR = os.path.join(BASE, "etw_collector.py")
ETW_RESET = os.path.join(os.environ.get("LOCALAPPDATA", BASE), "NetSpeedLite", "etw_reset.flag")
INTERVALS = (0.5, 1.0, 2.0, 5.0)


# ---------- 工具函数 ----------
def format_speed(bps: float) -> str:
    value = max(0.0, float(bps))
    for unit in ("B/s", "KB/s", "MB/s", "GB/s", "TB/s"):
        if value < 1024 or unit == "TB/s":
            if unit == "B/s":
                return f"{value:.0f} B/s"
            return f"{value:.2f} {unit}" if value < 10 else f"{value:.1f} {unit}"
        value /= 1024
    return f"{value:.1f} TB/s"


def speed_short(bps: float) -> str:
    """任务栏状态框用紧凑格式：1.2M / 256K / 512。"""
    value = max(0.0, float(bps))
    if value < 1024:
        return f"{value:.0f}"
    value /= 1024
    if value < 1024:
        return f"{value:.1f}K" if value < 10 else f"{value:.0f}K"
    value /= 1024
    return f"{value:.2f}M" if value < 10 else f"{value:.1f}M"


def fit(text: str, width: int) -> str:
    """按显示宽度截断/补空格；CJK 占 2 列，避免中文把列挤歪。"""
    s = str(text)
    w = 0
    out = []
    for ch in s:
        cw = 2 if ord(ch) > 0x2E80 else 1
        if w + cw > width:
            break
        out.append(ch)
        w += cw
    return "".join(out) + " " * (width - w)


def format_bytes(total: int) -> str:
    value = float(max(0, int(total)))
    for unit in ("B", "KB", "MB", "GB", "TB"):
        if value < 1024 or unit == "TB":
            return f"{value:.0f} B" if unit == "B" else f"{value:.2f} {unit}"
        value /= 1024
    return f"{value:.2f} TB"


def load_config() -> dict:
    cfg = {"interval": 1.0, "nic": "全部网卡", "offset": None, "embedded": True}
    try:
        with open(CONFIG_PATH, "r", encoding="utf-8") as f:
            cfg.update(json.load(f))
    except Exception:
        pass
    return cfg


def save_config(cfg: dict) -> None:
    try:
        with open(CONFIG_PATH, "w", encoding="utf-8") as f:
            json.dump(cfg, f, ensure_ascii=False, indent=2)
    except Exception:
        pass


def taskbar_pos():
    bar = APPBARDATA()
    bar.cbSize = ctypes.sizeof(APPBARDATA)
    if not shell32.SHAppBarMessage(ABM_GETTASKBARPOS, ctypes.byref(bar)):
        return None, None
    rc = bar.rc
    return int(bar.uEdge), (rc.left, rc.top, rc.right, rc.bottom,
                            (0, 0, GetSystemMetrics(0), GetSystemMetrics(1)))


def read_etw_state():
    """读取提权采集器写的状态文件；文件不存在或过期返回 None。"""
    try:
        with open(ETW_STATE, "r", encoding="utf-8") as f:
            d = json.load(f)
        if not d.get("enabled"):
            return None
        # 超过 5 秒没更新视为采集器已退出，避免显示陈旧数字
        import datetime
        t = datetime.datetime.strptime(d["updated"], "%H:%M:%S").time()
        now = datetime.datetime.now().time()
        delta = abs((now.hour * 3600 + now.minute * 60 + now.second)
                    - (t.hour * 3600 + t.minute * 60 + t.second))
        if delta > 5:
            return None
        return d
    except Exception:
        return None


def start_etw_collector() -> str:
    """提权启动采集器。返回提示文字。"""
    try:
        # 清掉遗留的停止标记
        try:
            os.remove(ETW_STOP)
        except Exception:
            pass
        if getattr(sys, "frozen", False):
            exe = os.path.join(BASE, "NetSpeedLiteEtw.exe")
            if not os.path.exists(exe):
                return "缺少 NetSpeedLiteEtw.exe"
            ret = shell32.ShellExecuteW(None, "runas", exe, "", BASE, 0)
        else:
            if not os.path.exists(ETW_COLLECTOR):
                return "缺少 etw_collector.py"
            pyw = sys.executable.replace("python.exe", "pythonw.exe")
            if not os.path.exists(pyw):
                pyw = sys.executable
            ret = shell32.ShellExecuteW(None, "runas", pyw,
                                        f'"{ETW_COLLECTOR}"', BASE, 0)
        if int(ret) <= 32:
            return f"启动失败，错误码 {ret}"
        return "已请求管理员权限"
    except Exception as e:
        return f"{type(e).__name__}: {e}"


def stop_etw_collector() -> None:
    try:
        os.makedirs(os.path.dirname(ETW_STOP), exist_ok=True)
        with open(ETW_STOP, "w", encoding="utf-8") as f:
            f.write("stop")
    except Exception:
        pass


# ---------- 机器传感器采集器（独立提权进程，LibreHardwareMonitor 后端） ----------
MACHINE_STATE = os.path.join(os.environ.get("LOCALAPPDATA", BASE),
                             "NetSpeedLite", "machine_stats.json")
MACHINE_STOP = os.path.join(os.environ.get("LOCALAPPDATA", BASE),
                            "NetSpeedLite", "machine_stop.flag")
MACHINE_COLLECTOR = os.path.join(BASE, "machine_collector.py")


def read_machine_state():
    """读取机器采集器状态；不存在/停用/超 5 秒返回 None，界面回退 '-'。"""
    try:
        with open(MACHINE_STATE, "r", encoding="utf-8") as f:
            d = json.load(f)
        if not d.get("enabled"):
            return None
        import datetime
        t = datetime.datetime.strptime(d["updated"], "%H:%M:%S").time()
        now = datetime.datetime.now().time()
        delta = abs((now.hour * 3600 + now.minute * 60 + now.second)
                    - (t.hour * 3600 + t.minute * 60 + t.second))
        if delta > 5:
            return None
        return d
    except Exception:
        return None


def start_machine_collector() -> str:
    """提权启动机器采集器（主程序已提权时不再弹 UAC）。"""
    try:
        try:
            os.remove(MACHINE_STOP)
        except Exception:
            pass
        if getattr(sys, "frozen", False):
            exe = os.path.join(BASE, "NetSpeedLiteMachine.exe")
            if not os.path.exists(exe):
                return "缺少 NetSpeedLiteMachine.exe"
            ret = shell32.ShellExecuteW(None, "runas", exe, "", BASE, 0)
        else:
            if not os.path.exists(MACHINE_COLLECTOR):
                return "缺少 machine_collector.py"
            pyw = sys.executable.replace("python.exe", "pythonw.exe")
            if not os.path.exists(pyw):
                pyw = sys.executable
            ret = shell32.ShellExecuteW(None, "runas", pyw,
                                        f'"{MACHINE_COLLECTOR}"', BASE, 0)
        if int(ret) <= 32:
            return f"启动失败，错误码 {ret}"
        return "机器采集器已启动"
    except Exception as e:
        return f"{type(e).__name__}: {e}"


def stop_machine_collector() -> None:
    try:
        os.makedirs(os.path.dirname(MACHINE_STOP), exist_ok=True)
        with open(MACHINE_STOP, "w", encoding="utf-8") as f:
            f.write("stop")
    except Exception:
        pass


def is_public(ip: str) -> bool:
    try:
        addr = ipaddress.ip_address(ip)
        return not (addr.is_private or addr.is_loopback or addr.is_link_local)
    except Exception:
        return False


# ---------- 数据层 ----------
class SpeedMonitor:
    def __init__(self, nic=None):
        self.reset(nic)

    def reset(self, nic=None):
        self.nic = nic if nic and nic != "全部网卡" else None
        self.last = self.last_t = None
        self.down = self.up = 0.0
        self.peak_down = self.peak_up = 0.0
        self.total_down = self.total_up = 0
        self.updated = time.strftime("%H:%M:%S")

    def _counters(self):
        if self.nic is None:
            return psutil.net_io_counters()
        try:
            return psutil.net_io_counters(pernic=True).get(self.nic)
        except Exception:
            return None

    def sample(self):
        cur = self._counters()
        now = time.monotonic()
        if cur is None:
            self.down = self.up = 0.0
            return
        if self.last and self.last_t and now > self.last_t:
            dt = now - self.last_t
            recv = max(0, cur.bytes_recv - self.last.bytes_recv)
            sent = max(0, cur.bytes_sent - self.last.bytes_sent)
            self.down, self.up = recv / dt, sent / dt
            self.peak_down = max(self.peak_down, self.down)
            self.peak_up = max(self.peak_up, self.up)
            self.total_down += recv
            self.total_up += sent
        self.last, self.last_t = cur, now
        self.updated = time.strftime("%H:%M:%S")


class ConnWatcher:
    """按 PID 聚合活动连接；用连接存在性标记新面孔，不伪造字节数。"""

    def __init__(self):
        self.names = {}
        self.seen = set()
        self.rows = []
        self.first = True
        self.total_conn = self.total_pid = 0
        self.prev_counts = {}   # pid -> 上次连接数，用于算 Δ连接
        self.alive = {}         # pid -> bool 活死缓存，供"活/死"筛选
        self.alive_ts = {}      # pid -> 上次检查时间戳（30 秒内不重查）
        self.etw = None         # 提权采集器的状态（按需刷新）
        self.etw_status = "未启用（托盘菜单可开启）"

    def is_alive(self, pid):
        """活死判断：结果缓存 30 秒（psutil 查名有开销，134 个 PID 不宜每秒全查）。"""
        now = time.monotonic()
        ts = self.alive_ts.get(pid)
        if ts is not None and now - ts < 30.0:
            return self.alive.get(pid, True)
        a = False
        try:
            psutil.Process(pid).name()
            a = True
        except psutil.NoSuchProcess:
            a = False
        except Exception:
            a = True  # 查询异常（如权限）宁可当活进程
        self.alive[pid] = a
        self.alive_ts[pid] = now
        return a

    def _name(self, pid):
        # 1) 采集器（管理员）记下的名字最可靠，覆盖已退出进程
        etw_names = (self.etw or {}).get("names") or {}
        n = etw_names.get(str(pid))
        if n:
            self.names[pid] = n
            return n
        # 2) 本地查询；失败结果不永久缓存——进程可能稍后出现（PID 复用/新进程）
        if pid not in self.names or str(self.names[pid]).startswith("?"):
            try:
                self.names[pid] = psutil.Process(pid).name()
            except psutil.NoSuchProcess:
                self.names[pid] = "(已退出)"
            except Exception:
                self.names[pid] = "?"
        return self.names[pid]

    def sample(self):
        self.etw = read_etw_state()
        self.etw_status = ("ETW 精确统计：运行中" if self.etw
                           else "ETW 未启用 · 托盘菜单开启")
        groups = {}
        try:
            conns = psutil.net_connections(kind="inet")
        except Exception:
            conns = []
        for c in conns:
            if not c.pid:
                continue
            r = c.raddr
            rip = r.ip if r else "-"
            rport = r.port if r else 0
            endpoint = (c.pid, rip, rport)
            g = groups.setdefault(c.pid, {"pid": c.pid, "n": 0, "endpoints": [], "ext": 0})
            g["n"] += 1
            if len(g["endpoints"]) < 3:
                g["endpoints"].append(f"{rip}:{rport}" if rport else rip)
            if is_public(rip):
                g["ext"] += 1

        current = set()
        for g in groups.values():
            for ep in g["endpoints"]:
                current.add(ep)
        etw_totals = (self.etw or {}).get("totals", {})
        etw_rates = (self.etw or {}).get("rates", {})
        rows = []
        seen_pids = set()
        for g in groups.values():
            new = (not self.first) and any(ep not in self.seen for ep in g["endpoints"])
            delta = g["n"] - self.prev_counts.get(g["pid"], g["n"]) if not self.first else 0
            key = str(g["pid"])
            tot = etw_totals.get(key, [0, 0])
            rate = etw_rates.get(key, [0, 0])
            rows.append({
                "pid": g["pid"], "name": self._name(g["pid"]), "n": g["n"],
                "delta": delta,
                "ep": g["endpoints"][0] if g["endpoints"] else "-",
                "ext": g["ext"] > 0, "new": new,
                "down": rate[0], "up": rate[1],
                "total_down": tot[0], "total_up": tot[1],
            })
            seen_pids.add(key)
        # 连接表里没有、但 ETW 有字节的进程也列出来（已退出的连接更重要）
        for key, tot in etw_totals.items():
            if key in seen_pids:
                continue
            rate = etw_rates.get(key, [0, 0])
            try:
                pid = int(key)
            except Exception:
                continue
            rows.append({
                "pid": pid, "name": self._name(pid), "n": 0, "delta": 0,
                "ep": "-", "ext": False, "new": False,
                "down": rate[0], "up": rate[1],
                "total_down": tot[0], "total_up": tot[1],
            })
        # 抓贼优先：有真实流量的按下载速度降序，其余按连接数
        for r in rows:
            r["alive"] = self.is_alive(r["pid"])
        rows.sort(key=lambda r: (bool(self.etw), r["down"], r["n"]), reverse=True)
        self.rows = rows[:300]
        self.total_pid = len(groups)
        self.total_conn = len(conns)
        self.seen = current
        self.prev_counts = {g["pid"]: g["n"] for g in groups.values()}
        self.first = False


# ---------- 应用 ----------
class App:
    def __init__(self):
        self.cfg = load_config()
        self.monitor = SpeedMonitor(self.cfg.get("nic"))
        self.conns = ConnWatcher()
        self.hwnd_bar = self.hwnd_detail = None
        self.hwnd_search = self.hwnd_table = None
        self.search_text = ""
        self.sort_key = "down"
        self.sort_desc = True
        self.filter_mode = None    # None=全部 / "alive"=活 / "dead"=死
        self.machine = None        # 机器采集器状态（温度/功率/负载）
        self.machine_status = ""
        self.sort_buttons = []
        self.filter_buttons = []
        self.icon_cache = {}
        self.icon_rows = []
        self.icon_default = None
        self.tray_hwnd = None
        self.embedded = False
        self.visible_detail = False
        self.dragging = False
        self.drag_pt = POINT()
        self.nid = None
        self.fonts = {}
        self.brushes = {}
        self._wndproc_ref = None

    # ---- 窗口创建 ----
    def register(self, name, proc):
        wc = WNDCLASSEXW()
        wc.cbSize = ctypes.sizeof(WNDCLASSEXW)
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS
        wc.lpfnWndProc = proc
        wc.hInstance = kernel32.GetModuleHandleW(None)
        wc.hCursor = user32.LoadCursorW(None, ctypes.c_void_p(IDC_ARROW))
        wc.lpszClassName = name
        if not RegisterClassExW(ctypes.byref(wc)):
            raise ctypes.WinError(ctypes.get_last_error())

    def _font(self, height, weight, name):
        return CreateFontW(height, 0, 0, 0, weight, 0, 0, 0, 0, 0, 0, 0, 0, name)

    def create(self):
        hinst = kernel32.GetModuleHandleW(None)
        hicon = user32.LoadImageW(None, ICON_PATH, IMAGE_ICON, 0, 0, LR_LOADFROMFILE)
        if not hicon:
            hicon = user32.LoadImageW(None, IDI_APPLICATION, IMAGE_ICON, 0, 0, 0)

        self.fonts["bar"] = self._font(14, 700, "Microsoft YaHei UI")
        self.fonts["title"] = self._font(21, 700, "Microsoft YaHei UI")
        self.fonts["num"] = self._font(24, 700, "Segoe UI")
        self.fonts["head"] = self._font(13, 700, "Microsoft YaHei UI")
        self.fonts["row"] = self._font(13, 400, "Microsoft YaHei UI")
        self.fonts["note"] = self._font(12, 400, "Microsoft YaHei UI")
        self.fonts["table"] = self._font(13, 400, "Consolas")
        self.fonts["search"] = self._font(13, 400, "Microsoft YaHei UI")
        for key, color in (("bg", C_BG), ("card", C_CARD), ("card2", C_CARD2),
                           ("line", C_LINE), ("green", C_GREEN),
                           ("orange", C_ORANGE), ("blue", C_BLUE), ("purple", C_PURPLE)):
            self.brushes[key] = CreateSolidBrush(color)

        proc = WNDPROC(self.wndproc)
        self._wndproc_ref = proc
        self.register("NetspeedLiteBar", proc)
        self.register("NetspeedLiteDetail", proc)

        self.hwnd_bar = CreateWindowExW(
            WS_EX_TOOLWINDOW | WS_EX_TOPMOST, "NetspeedLiteBar", "NetSpeed Lite",
            WS_POPUP | WS_VISIBLE, 0, 0, BAR_W, BAR_H, None, None, hinst, None)
        self.hwnd_detail = CreateWindowExW(
            0, "NetspeedLiteDetail", "PulseBar · 网络与机器监视器", WS_OVERLAPPEDWINDOW,
            180, 140, DETAIL_W, DETAIL_H, None, None, hinst, None)
        if hicon:
            user32.SendMessageW(self.hwnd_detail, WM_SETICON, 0, hicon)
        # Win10 19041+ 深色标题栏，避免白色标题栏与深色内容割裂
        try:
            dwm = ctypes.WinDLL("dwmapi")
            dwm.DwmSetWindowAttribute.argtypes = [HWND, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD]
            dark = ctypes.c_int(1)
            dwm.DwmSetWindowAttribute(self.hwnd_detail, 20, ctypes.byref(dark), 4)
        except Exception:
            pass

        # 原生 Edit：表格可选中复制；搜索框输入即时筛选（cue banner 替代外置标签）
        self.hwnd_search = CreateWindowExW(
            WS_EX_CLIENTEDGE, "Edit", "", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            20, 271, 336, 26, self.hwnd_detail, ctypes.c_void_p(ID_SEARCH), hinst, None)
        _api(uxtheme, "SetWindowTheme",
             [HWND, wintypes.LPCWSTR, wintypes.LPCWSTR], ctypes.c_long)(
                 self.hwnd_search, "", "")
        EM_SETCUEBANNER = 0x1501
        cue = ctypes.cast(ctypes.c_wchar_p("搜索进程名 / PID / IP"), ctypes.c_void_p).value or 0
        user32.SendMessageW(self.hwnd_search, EM_SETCUEBANNER, 1, cue)
        self.hwnd_table = CreateWindowExW(
            WS_EX_CLIENTEDGE, "Edit", "",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL
            | WS_VSCROLL | WS_HSCROLL,
            TABLE_X, 312, TABLE_W, 320, self.hwnd_detail, ctypes.c_void_p(ID_TABLE), hinst, None)
        user32.SendMessageW(self.hwnd_search, WM_SETFONT, self.fonts["search"], 1)
        user32.SendMessageW(self.hwnd_table, WM_SETFONT, self.fonts["table"], 1)
        # 排序按钮：禁用视觉样式后由 WM_CTLCOLORBTN 上深色，避免 Win10 灰按钮割裂
        for i, (_key, label) in enumerate(SORT_KEYS):
            btn = CreateWindowExW(
                0, "Button", label, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                SORT_X + i * (SORT_W + SORT_GAP), SORT_Y, SORT_W, SORT_H,
                self.hwnd_detail, ctypes.c_void_p(ID_SORT_BASE + i), hinst, None)
            user32.SendMessageW(btn, WM_SETFONT, self.fonts["note"], 1)
            _api(uxtheme, "SetWindowTheme",
                 [HWND, wintypes.LPCWSTR, wintypes.LPCWSTR], ctypes.c_long)(btn, "", "")
            self.sort_buttons.append(btn)
        # 活/死筛选按钮：插在搜索框与排序按钮之间的空档
        for i, (mode, label) in enumerate(FILTER_MODES):
            btn = CreateWindowExW(
                0, "Button", label, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                FILTER_X + i * (FILTER_W + SORT_GAP), SORT_Y, FILTER_W, SORT_H,
                self.hwnd_detail, ctypes.c_void_p(ID_FILTER_BASE + i), hinst, None)
            user32.SendMessageW(btn, WM_SETFONT, self.fonts["note"], 1)
            _api(uxtheme, "SetWindowTheme",
                 [HWND, wintypes.LPCWSTR, wintypes.LPCWSTR], ctypes.c_long)(btn, "", "")
            self.filter_buttons.append(btn)
        self.update_sort_buttons()
        # Win10 视觉样式下 Edit 忽略 WM_CTLCOLOREDIT 的背景色，禁主题后才吃深色画刷。
        _api(uxtheme, "SetWindowTheme",
             [HWND, wintypes.LPCWSTR, wintypes.LPCWSTR], ctypes.c_long)(
                 self.hwnd_search, "", "")
        # 只读表格用 EM_SETBKCOLOR；可编辑搜索框只靠 WM_CTLCOLOREDIT 返回画刷，
        # 否则 EM_SETBKCOLOR 的白色优先级更高，会覆盖深色主题。
        user32.SendMessageW(self.hwnd_table, EM_SETBKCOLOR, 0, C_BG)
        # 子类化表格：滚动时立刻重绘图标列，否则图标要等下一次 1s 刷新才对齐
        # 回调对象必须保存在实例上：临时对象被 ctypes 回收后，消息一到就跳进已释放内存
        self._table_proc_ref = WNDPROC(self._table_proc)
        self._table_oldproc = SetWindowLongPtrW(
            self.hwnd_table, GWL_WNDPROC, self._table_proc_ref)
        user32.InvalidateRect(self.hwnd_search, None, True)
        user32.UpdateWindow(self.hwnd_search)
        self.icon_default = self._default_icon()
        self.update_table()

        # 托盘图标必须在 attach_bar 之前注册：窗口还是顶层时 Shell_NotifyIconW
        # 是 15ms 级快调用；先 SetParent 进 Shell_TrayWnd 再注册会触发 Explorer
        # 跨进程同步消息死锁，卡到系统超时（实测 3~7 秒）。
        self.setup_tray(hicon)

        if self.cfg.get("embedded", True):
            self.embedded = self.attach_bar()
        if not self.embedded:
            self.place_bar_float()
        self.monitor.sample()
        user32.SetTimer(self.hwnd_bar, 1, int(float(self.cfg.get("interval", 1.0)) * 1000), None)
        user32.ShowWindow(self.hwnd_bar, SW_SHOW)

    def attach_bar(self) -> bool:
        """把状态框挂进 Explorer 任务栏；跨进程 SetParent，坐标相对父窗口。"""
        tray = user32.FindWindowW("Shell_TrayWnd", None)
        if not tray or not user32.IsWindow(tray):
            return False
        tr = RECT()
        user32.GetWindowRect(tray, ctypes.byref(tr))
        sw = GetSystemMetrics(0)
        lefts = []

        @WNDENUMPROC
        def collect(h, _):
            if h == self.hwnd_bar or not user32.IsWindowVisible(h):
                return True
            r = RECT()
            user32.GetWindowRect(h, ctypes.byref(r))
            if (r.top >= tr.top - 2 and r.bottom <= tr.bottom + 2
                    and r.left > tr.left + sw // 3
                    and (r.right - r.left) >= 12 and (r.bottom - r.top) >= 12):
                lefts.append(r.left)
            return True

        user32.EnumChildWindows(tray, collect, 0)
        if lefts:
            x_screen = min(lefts) - BAR_W - 6
        else:
            x_screen = tr.right - 300
        x_screen = max(tr.left, min(x_screen, tr.right - BAR_W))
        y_rel = max(0, (tr.bottom - tr.top - BAR_H) // 2)

        old_style = user32.GetWindowLongW(self.hwnd_bar, GWL_STYLE) & 0xFFFFFFFF
        user32.SetWindowLongW(self.hwnd_bar, GWL_STYLE,
                              ctypes.c_long(WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS))
        user32.SetParent(self.hwnd_bar, tray)
        user32.MoveWindow(self.hwnd_bar, int(x_screen - tr.left), int(y_rel), BAR_W, BAR_H, True)
        user32.ShowWindow(self.hwnd_bar, SW_SHOW)
        user32.SetWindowPos(self.hwnd_bar, HWND_TOP, 0, 0, 0, 0,
                            SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE)
        user32.InvalidateRect(self.hwnd_bar, None, True)
        if not user32.IsChild(tray, self.hwnd_bar):
            return False
        self.tray_hwnd = tray
        self.cfg["embedded"] = True
        self.dragging = False
        return True

    def detach_bar(self):
        """Explorer 重启或挂载失效时退回置顶浮窗。"""
        user32.SetParent(self.hwnd_bar, None)
        user32.SetWindowLongW(self.hwnd_bar, GWL_STYLE,
                              ctypes.c_long(WS_POPUP | WS_VISIBLE))
        user32.SetWindowPos(self.hwnd_bar, -1, 0, 0, 0, 0,
                            SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE)
        self.embedded = False
        self.tray_hwnd = None
        self.place_bar_float()

    def place_bar_float(self):
        w, h = BAR_W, BAR_H
        offset = self.cfg.get("offset")
        edge, tb = taskbar_pos()
        if offset and len(offset) == 2:
            x, y = offset
        elif tb:
            left, top, right, bottom, (wl, wt, wr, wb) = tb
            if edge == ABE_TOP:
                x, y = wr - w - 6, bottom + 6
            elif edge == ABE_LEFT:
                x, y = right + 6, wb - h - 6
            elif edge == ABE_RIGHT:
                x, y = left - w - 6, wb - h - 6
            else:
                x, y = wr - w - 6, top - h - 6
        else:
            x, y = GetSystemMetrics(0) - w - 8, GetSystemMetrics(1) - h - 48
        user32.MoveWindow(self.hwnd_bar, int(x), int(y), w, h, True)

    def setup_tray(self, hicon):
        self.nid = NOTIFYICONDATAW()
        self.nid.cbSize = ctypes.sizeof(NOTIFYICONDATAW)
        self.nid.hWnd = self.hwnd_bar
        self.nid.uID = 1
        self.nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP
        self.nid.uCallbackMessage = WM_TRAY
        self.nid.hIcon = hicon or 0
        self.nid.szTip = "PulseBar · 网络 × 机器"
        shell32.Shell_NotifyIconW(NIM_ADD, ctypes.byref(self.nid))

    # ---- 绘制 ----
    def _rect(self, l, t, r, b):
        return RECT(l, t, r, b)

    def paint_bar(self, hdc, rc):
        user32.FillRect(hdc, ctypes.byref(rc), self.brushes["bg"])
        gdi32.SetBkMode(hdc, TRANSPARENT)
        # 左半：网络
        gdi32.SelectObject(hdc, self.fonts["bar"])
        d, u = speed_short(self.monitor.down), speed_short(self.monitor.up)
        gdi32.SetTextColor(hdc, C_GREEN)
        gdi32.TextOutW(hdc, 5, 2, f"↓{d}", len(f"↓{d}"))
        gdi32.SetTextColor(hdc, C_ORANGE)
        gdi32.TextOutW(hdc, 5, 19, f"↑{u}", len(f"↑{u}"))
        # 分隔线
        user32.FillRect(hdc, ctypes.byref(self._rect(NET_SPLIT, 5, NET_SPLIT + 1, BAR_H - 5)),
                        self.brushes["line"])
        self._bar_machine(hdc)

    def _bar_machine(self, hdc):
        """右半：机器温度/功率/负载。采集器未运行时显示 '-'，不影响网络半区。"""
        m = (self.machine or {}).get("sensors") or {}

        def fmt_t(v):
            return "-" if v is None else f"{v:.0f}°"

        def fmt_p(v):
            return "-" if v is None or v < 0.5 else f"{v:.0f}W"

        def fmt_l(v):
            return "-" if v is None else f"{v:.0f}%"

        def temp_color(v):
            if v is None:
                return C_TEXT
            return C_RED if v >= 85 else (C_ORANGE if v >= 70 else C_TEXT)

        gdi32.SelectObject(hdc, self.fonts["note"])
        cpu = f"CPU {fmt_t(m.get('cpu_temp'))} {fmt_p(m.get('cpu_power'))} {fmt_l(m.get('cpu_load'))}"
        gpu = f"GPU {fmt_t(m.get('gpu_temp'))} {fmt_p(m.get('gpu_power'))} {fmt_l(m.get('gpu_load'))}"
        gdi32.SetTextColor(hdc, temp_color(m.get("cpu_temp")))
        gdi32.TextOutW(hdc, NET_SPLIT + 6, 3, cpu, len(cpu))
        gdi32.SetTextColor(hdc, temp_color(m.get("gpu_temp")))
        gdi32.TextOutW(hdc, NET_SPLIT + 6, 19, gpu, len(gpu))

    def _card(self, hdc, l, t, r, b, fill=C_CARD):
        user32.FillRect(hdc, ctypes.byref(self._rect(l, t, r, b)), self.brushes["bg"])
        old = gdi32.SelectObject(hdc, self.brushes["card"])
        gdi32.RoundRect(hdc, l, t, r, b, 10, 10)
        gdi32.SelectObject(hdc, old)

    def _text(self, hdc, x, y, text, color, font):
        gdi32.SetTextColor(hdc, color)
        gdi32.SelectObject(hdc, self.fonts[font])
        gdi32.TextOutW(hdc, x, y, text, len(text))

    def _default_icon(self):
        fi = SHFILEINFOW()
        r = SHGetFileInfoW(".exe", FILE_ATTRIBUTE_NORMAL, ctypes.byref(fi),
                           ctypes.sizeof(fi),
                           SHGFI_ICON | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES)
        return ctypes.c_void_p(fi.hIcon) if r and fi.hIcon else None

    def get_proc_icon(self, pid, name):
        key = str(name).lower()
        if key in self.icon_cache:
            return self.icon_cache[key]
        hicon = None
        try:
            exe = psutil.Process(pid).exe()
        except Exception:
            exe = ""
        if exe:
            fi = SHFILEINFOW()
            r = SHGetFileInfoW(exe, 0, ctypes.byref(fi), ctypes.sizeof(fi),
                               SHGFI_ICON | SHGFI_SMALLICON)
            if r and fi.hIcon:
                hicon = ctypes.c_void_p(fi.hIcon)
        if not hicon:
            hicon = self.icon_default
        self.icon_cache[key] = hicon
        return hicon

    def paint_icons(self, hdc):
        """表格左侧 22px 图标栏：坐标全部由 Edit 自身度量换算，不猜字体行高。"""
        if not self.hwnd_table or not self.icon_rows:
            return
        first = user32.SendMessageW(self.hwnd_table, EM_GETFIRSTVISIBLELINE, 0, 0)
        i0 = user32.SendMessageW(self.hwnd_table, EM_LINEINDEX, first, 0)
        i1 = user32.SendMessageW(self.hwnd_table, EM_LINEINDEX, first + 1, 0)
        p0 = user32.SendMessageW(self.hwnd_table, EM_POSFROMCHAR, i0, 0)
        p1 = user32.SendMessageW(self.hwnd_table, EM_POSFROMCHAR, i1, 0)
        y0 = ctypes.c_short((p0 >> 16) & 0xFFFF).value
        y1 = ctypes.c_short((p1 >> 16) & 0xFFFF).value
        line_h = y1 - y0 if y1 > y0 else 16
        pt = POINT(0, 0)
        user32.MapWindowPoints(self.hwnd_table, self.hwnd_detail,
                               ctypes.byref(pt), 1)
        rc = RECT()
        user32.GetClientRect(self.hwnd_table, ctypes.byref(rc))
        base_y = pt.y + y0
        bottom = pt.y + rc.bottom
        for i, hicon in enumerate(self.icon_rows):
            if not hicon or i < first:
                continue
            y = base_y + (i - first) * line_h
            if y < pt.y or y + 16 > bottom:
                continue
            DrawIconEx(hdc, 22, y, hicon, 16, 16, 0, None, DI_NORMAL)

    def _table_proc(self, hwnd, msg, wp, lp):
        # 滚动消息一到就重绘整个详情窗口，图标列与文本行立即对齐
        if msg in (WM_VSCROLL, 0x020A, 0x020E):   # VSCROLL / MOUSEWHEEL / MOUSEHWHEEL
            if self.hwnd_detail:
                user32.InvalidateRect(self.hwnd_detail, None, False)
        return CallWindowProcW(self._table_oldproc, hwnd, msg, wp, lp)

    def paint_detail(self, hdc, rc):
        user32.FillRect(hdc, ctypes.byref(rc), self.brushes["bg"])
        gdi32.SetBkMode(hdc, TRANSPARENT)
        m, c = self.monitor, self.conns

        # 标题区：左标题，右状态（ETW 运行状态比装饰性小字更有用）
        self._text(hdc, 20, 16, "PulseBar · 网络 × 机器", C_TEXT, "title")
        self._text(hdc, 706, 14,
                   self.machine_status or ("机器采集器运行中" if self.machine
                                           else "机器传感器未启用"),
                   C_GREEN if self.machine else C_SUB, "note")
        self._text(hdc, 706, 34, c.etw_status or "ETW 未启用",
                   C_GREEN if c.etw else C_SUB, "note")
        user32.FillRect(hdc, ctypes.byref(self._rect(20, 58, 1060, 60)), self.brushes["line"])

        # 四张指标卡：等宽 248 / 间距 16 / 顶条四色统一
        etw = getattr(c, "etw", None) or {}
        if etw:
            et = etw.get("totals", {})
            pairs = [v for v in et.values()
                     if isinstance(v, (list, tuple)) and len(v) >= 2]
            g_down = sum(v[0] for v in pairs)
            g_up = sum(v[1] for v in pairs)
            total_value = f"{format_bytes(g_down)} / {format_bytes(g_up)}"
            total_label = "累计 D/U · 自 " + (etw.get("since", "")[-8:] or "授权")
        else:
            total_value = f"{format_bytes(m.total_down)} / {format_bytes(m.total_up)}"
            total_label = "累计 D/U · 本次运行"
        cards = [
            ("实时下载", format_speed(m.down), C_GREEN, "green"),
            ("实时上传", format_speed(m.up), C_ORANGE, "orange"),
            ("峰值 D / U", f"{speed_short(m.peak_down)} / {speed_short(m.peak_up)}", C_TEXT, "blue"),
            (total_label, total_value, C_TEXT, "purple"),
        ]
        for i, (label, value, color, bar_key) in enumerate(cards):
            x = 20 + i * 264
            self._card(hdc, x, 72, x + 248, 164)
            user32.FillRect(hdc, ctypes.byref(self._rect(x, 72, x + 248, 75)),
                            self.brushes[bar_key])
            self._text(hdc, x + 14, 88, label, C_SUB, "note")
            self._text(hdc, x + 14, 114, value, color, "num" if i < 2 else "head")

        # 第二排：机器卡（温度/功率/负载/内存）。采集器未运行显示 '-'。
        m2 = (self.machine or {}).get("sensors") or {}

        def ft(v):
            return "-" if v is None else f"{v:.0f}°"

        def fp(v):
            return "-" if v is None or v < 0.5 else f"{v:.0f}W"

        def fl(v):
            return "-" if v is None else f"{v:.0f}%"

        cpu_t, gpu_t = m2.get("cpu_temp"), m2.get("gpu_temp")
        ram_used, ram_load = m2.get("ram_used"), m2.get("ram_load")
        ram_txt = ("-" if ram_used is None
                   else f"{ram_used:.1f} GB" + (f" · {ram_load:.0f}%" if ram_load is not None else ""))
        machine_cards = [
            ("CPU 温度 / 功率", f"{ft(cpu_t)} / {fp(m2.get('cpu_power'))}",
             C_RED if (cpu_t or 0) >= 85 else (C_ORANGE if (cpu_t or 0) >= 70 else C_TEXT), "green"),
            ("GPU 温度 / 功率", f"{ft(gpu_t)} / {fp(m2.get('gpu_power'))}",
             C_RED if (gpu_t or 0) >= 85 else (C_ORANGE if (gpu_t or 0) >= 70 else C_TEXT), "orange"),
            ("负载 CPU / GPU", f"{fl(m2.get('cpu_load'))} / {fl(m2.get('gpu_load'))}", C_TEXT, "blue"),
            ("内存", ram_txt, C_TEXT, "purple"),
        ]
        for i, (label, value, color, bar_key) in enumerate(machine_cards):
            x = 20 + i * 264
            self._card(hdc, x, 172, x + 248, 264)
            user32.FillRect(hdc, ctypes.byref(self._rect(x, 172, x + 248, 175)),
                            self.brushes[bar_key])
            self._text(hdc, x + 14, 188, label, C_SUB, "note")
            self._text(hdc, x + 14, 214, value, color, "num" if i < 2 else "head")

        # 搜索行：cue banner 在框内提示，排序按钮右缘与表格对齐
        user32.FillRect(hdc, ctypes.byref(self._rect(20, 644, 1060, 645)), self.brushes["line"])
        self._text(hdc, 20, 653,
                   f"连接 {c.total_conn} · 进程 {c.total_pid} · 刷新 {float(self.cfg.get('interval', 1.0)):g}s · 更新 {m.updated}",
                   C_SUB, "note")
        user32.FillRect(hdc, ctypes.byref(self._rect(40, 312, 41, 632)),
                        self.brushes["line"])
        self.paint_icons(hdc)

    def update_sort_buttons(self):
        for i, (key, label) in enumerate(SORT_KEYS):
            mark = ("▼" if self.sort_desc else "▲") if key == self.sort_key else ""
            user32.SetWindowTextW(self.sort_buttons[i], label + mark)
        for i, (mode, label) in enumerate(FILTER_MODES):
            mark = " ●" if self.filter_mode == mode else ""
            user32.SetWindowTextW(self.filter_buttons[i], label + mark)

    def update_table(self):
        """生成表格文本到原生 Edit 控件；刷新前后保持滚动位置不跳顶。"""
        if not self.hwnd_table:
            return
        # 0) 用户正在选中文本时不动控件，否则 Ctrl+C 复制会被每秒刷新打断
        sel_s, sel_e = wintypes.DWORD(), wintypes.DWORD()
        user32.SendMessageW(self.hwnd_table, EM_GETSEL,
                            ctypes.addressof(sel_s), ctypes.addressof(sel_e))
        if sel_e.value > sel_s.value:
            return
        # 1) 保存当前首可见行——这是用户"划到最下"后能停住的关键
        first_line = user32.SendMessageW(self.hwnd_table, EM_GETFIRSTVISIBLELINE, 0, 0)
        q = self.search_text.strip().lower()
        rows = [r for r in self.conns.rows
                if not q or q in r["name"].lower() or q in str(r["pid"])
                or q in r["ep"].lower()]
        if self.filter_mode == "alive":
            rows = [r for r in rows if r["alive"]]
        elif self.filter_mode == "dead":
            rows = [r for r in rows if not r["alive"]]
        if self.sort_key == "name":
            rows.sort(key=lambda r: str(r["name"]).lower(), reverse=self.sort_desc)
        else:
            rows.sort(key=lambda r: r.get(self.sort_key, 0) or 0, reverse=self.sort_desc)
        has_etw = bool(getattr(self.conns, "etw", None))
        lines = [
            f"{fit('PID',7)} {fit('进程',18)} {fit('↓实时',12)} {fit('↑实时',12)} "
            f"{fit('↓总量',11)} {fit('↑总量',11)} {fit('连接',4)} {fit('Δ',4)} 标记 主要远端",
            "-" * 104,
        ]
        for r in rows:
            d = r.get("delta", 0)
            ds = f"+{d}" if d > 0 else str(d)
            down = format_speed(r.get("down", 0)) if has_etw else "-"
            up = format_speed(r.get("up", 0)) if has_etw else "-"
            td = format_bytes(r.get("total_down", 0)) if has_etw else "-"
            tu = format_bytes(r.get("total_up", 0)) if has_etw else "-"
            flags = []
            if not r["alive"]:
                flags.append("DEAD")
            if r["ext"]:
                flags.append("EXT")
            if r["new"]:
                flags.append("NEW")
            line = (f"{fit(r['pid'], 7)} {fit(r['name'], 18)} "
                    f"{fit(down, 12)} {fit(up, 12)} {fit(td, 11)} {fit(tu, 11)} "
                    f"{fit(r['n'], 4)} {fit(ds, 4)} {' '.join(flags)} {r['ep'][:26]}")
            lines.append(line)
        if not rows:
            lines.append("(无匹配进程；清空搜索框显示全部)")
        since_txt = (getattr(self.conns, "etw", None) or {}).get("since", "") or "未启用"
        key_label = dict(SORT_KEYS).get(self.sort_key, self.sort_key)
        sort_tag = f"排序 {key_label}{'▼' if self.sort_desc else '▲'}"
        lines.extend([
            "",
            f"{self.conns.etw_status} · {sort_tag} · 筛选 {dict((m, l) for m, l in FILTER_MODES).get(self.filter_mode, '全部')}",
            f"累计自 {since_txt}（跨重启连续；托盘菜单可重置）· 连接数 = TCP/UDP 端点对数，不是网速",
            "EXT=公网远端 NEW=本秒新端点 DEAD=进程已结束(连接清零属正常) · ↓/↑实时与总量来自 ETW（需管理员），未启用显示 -",
            "(已退出) = 该进程已结束，名字是它在退出前被记录下来的才显示真名；2026-11-27 14:00 之前退出且未记录过名字的进程无法追溯，只保留 PID 与累计流量。新进程不会再出现无名死条目。",
        ])
        self.icon_rows = ([None, None]
                          + [self.get_proc_icon(r["pid"], r["name"]) for r in rows])
        self.icon_rows += [None] * max(0, len(lines) - len(self.icon_rows))
        user32.SetWindowTextW(self.hwnd_table, "\r\n".join(lines))
        # 2) 恢复滚动：直接用滚动条定位。EM_SCROLLCARET 只保证"可见"不保证"停在首行"，
        #    实测刷新后会漂回 0，必须用 WM_VSCROLL/SB_THUMBPOSITION 明确设位置。
        if first_line > 0:
            try:
                user32.SendMessageW(self.hwnd_table, WM_VSCROLL,
                                    (first_line << 16) | SB_THUMBPOSITION, 0)
            except Exception:
                pass

    def paint(self, hwnd):
        ps = PAINTSTRUCT()
        hdc = user32.BeginPaint(hwnd, ctypes.byref(ps))
        if hwnd == self.hwnd_bar:
            self.paint_bar(hdc, ps.rcPaint)
        else:
            self.paint_detail(hdc, ps.rcPaint)
        user32.EndPaint(hwnd, ctypes.byref(ps))

    # ---- 菜单与状态 ----
    def show_menu(self, hwnd):
        menu = CreatePopupMenu()
        user32.AppendMenuW(menu, MF_STRING, ID_DETAIL, "显示/隐藏详情")
        cur = float(self.cfg.get("interval", 1.0))
        for i, v in enumerate(INTERVALS):
            flag = 0x8 if abs(v - cur) < 0.01 else 0
            user32.AppendMenuW(menu, MF_STRING | flag, ID_INTERVAL_BASE + i, f"{v:g} 秒")
        user32.AppendMenuW(menu, MF_SEPARATOR, 0, None)
        etw_on = bool(read_etw_state())
        user32.AppendMenuW(menu, MF_STRING, ID_ETW,
                           "停止精确流量统计" if etw_on else "启用精确流量统计（需管理员）")
        user32.AppendMenuW(menu, MF_STRING, ID_RESET, "重置累计统计（从现在重新计）")
        user32.AppendMenuW(menu, MF_STRING, ID_EXIT, "退出")
        pt = POINT()
        user32.GetCursorPos(ctypes.byref(pt))
        user32.SetForegroundWindow(hwnd)
        cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD,
                             pt.x, pt.y, 0, hwnd, None)
        user32.DestroyMenu(menu)
        if cmd:
            user32.PostMessageW(hwnd, WM_COMMAND, cmd, 0)

    def on_command(self, cmd):
        if cmd == ID_DETAIL:
            self.toggle_detail()
        elif cmd == ID_EXIT:
            self.quit()
        elif cmd == ID_ETW:
            if read_etw_state():
                stop_etw_collector()
                self.conns.etw = None
                self.conns.etw_status = "正在停止 ETW…"
            else:
                msg = start_etw_collector()
                self.conns.etw_status = msg
            self.update_table()
            user32.InvalidateRect(self.hwnd_detail, None, True)
        elif ID_SORT_BASE <= cmd < ID_SORT_BASE + len(SORT_KEYS):
            key = SORT_KEYS[cmd - ID_SORT_BASE][0]
            if key == self.sort_key:
                self.sort_desc = not self.sort_desc
            else:
                self.sort_key, self.sort_desc = key, True
            self.update_sort_buttons()
            self.update_table()
            user32.InvalidateRect(self.hwnd_detail, None, True)
        elif ID_FILTER_BASE <= cmd < ID_FILTER_BASE + len(FILTER_MODES):
            mode = FILTER_MODES[cmd - ID_FILTER_BASE][0]
            self.filter_mode = None if self.filter_mode == mode else mode
            self.update_sort_buttons()
            self.update_table()
            user32.InvalidateRect(self.hwnd_detail, None, True)
        elif cmd == ID_RESET:
            try:
                os.makedirs(os.path.dirname(ETW_RESET), exist_ok=True)
                with open(ETW_RESET, "w", encoding="utf-8") as f:
                    f.write("reset")
                self.conns.etw_status = "已请求重置累计（下一秒生效）"
            except Exception as e:
                self.conns.etw_status = f"重置失败: {type(e).__name__}"
            self.update_table()
            user32.InvalidateRect(self.hwnd_detail, None, True)
        elif ID_INTERVAL_BASE <= cmd < ID_INTERVAL_BASE + len(INTERVALS):
            v = INTERVALS[cmd - ID_INTERVAL_BASE]
            self.cfg["interval"] = v
            save_config(self.cfg)
            user32.KillTimer(self.hwnd_bar, 1)
            user32.SetTimer(self.hwnd_bar, 1, int(v * 1000), None)
            self.refresh()

    def open_detail(self):
        if not self.visible_detail:
            self.visible_detail = True
            self.conns.sample()
            self.update_table()
            user32.ShowWindow(self.hwnd_detail, SW_SHOW)
        user32.SetForegroundWindow(self.hwnd_detail)
        user32.InvalidateRect(self.hwnd_detail, None, True)

    def toggle_detail(self):
        if self.visible_detail:
            self.visible_detail = False
            user32.ShowWindow(self.hwnd_detail, SW_HIDE)
        else:
            self.open_detail()

    def quit(self):
        if self.nid:
            shell32.Shell_NotifyIconW(NIM_DELETE, ctypes.byref(self.nid))
        # 正常退出时停掉两个采集器，不留孤儿提权进程
        stop_etw_collector()
        stop_machine_collector()
        for font in self.fonts.values():
            DeleteObject(font)
        for brush in self.brushes.values():
            DeleteObject(brush)
        seen = set()
        for h in list(self.icon_cache.values()) + [self.icon_default]:
            if not h:
                continue
            v = h.value if hasattr(h, "value") else h
            if v and v not in seen:
                seen.add(v)
                DestroyIcon(h)
        user32.PostQuitMessage(0)

    # ---- 消息循环 ----
    def wndproc(self, hwnd, msg, wparam, lparam):
        if msg == WM_CREATE:
            return 0
        if msg == WM_TIMER:
            if self.embedded and (not user32.IsWindow(self.tray_hwnd)
                                  or user32.GetParent(self.hwnd_bar) != self.tray_hwnd):
                if not self.attach_bar():
                    self.detach_bar()
            self.refresh()
            return 0
        if msg == WM_PAINT:
            self.paint(hwnd)
            return 0
        if msg == WM_ERASEBKGND:
            return 1
        if msg in (WM_CTLCOLOREDIT, WM_CTLCOLORSTATIC, WM_CTLCOLORBTN):
            hdc = ctypes.c_void_p(wparam)
            if msg == WM_CTLCOLORBTN:
                gdi32.SetBkColor(hdc, C_CARD)
                gdi32.SetTextColor(hdc, C_TEXT)
                return self.brushes["card"] or 0
            gdi32.SetBkColor(hdc, C_BG)
            gdi32.SetTextColor(hdc, C_TEXT)
            return self.brushes["bg"] or 0
        if msg == WM_TRAY:
            ev = lparam & 0xFFFF
            if ev == WM_RBUTTONUP:
                self.show_menu(hwnd)
            elif ev in (WM_LBUTTONDBLCLK, WM_LBUTTONUP):
                self.open_detail()
            return 0
        if msg == WM_COMMAND:
            code, cid = (wparam >> 16) & 0xFFFF, wparam & 0xFFFF
            if code == EN_CHANGE and cid == ID_SEARCH:
                n = user32.GetWindowTextLengthW(self.hwnd_search)
                buf = ctypes.create_unicode_buffer(n + 1)
                user32.GetWindowTextW(self.hwnd_search, buf, n + 1)
                self.search_text = buf.value
                self.update_table()
                return 0
            self.on_command(cid)
            return 0
        if msg in (WM_LBUTTONDBLCLK,) and hwnd == self.hwnd_bar:
            self.open_detail()  # 不是 toggle：双击不会先开后关
            return 0
        if msg == WM_RBUTTONUP and hwnd == self.hwnd_bar:
            self.show_menu(hwnd)
            return 0
        if msg == WM_LBUTTONDOWN and hwnd == self.hwnd_bar and not self.embedded:
            self.dragging = True
            # lParam 是两个 16 位打包坐标，绝不能当 POINT 指针解引用
            self.drag_pt = POINT(ctypes.c_short(lparam & 0xFFFF).value,
                                 ctypes.c_short((lparam >> 16) & 0xFFFF).value)
            user32.SetCapture(hwnd)
            return 0
        if msg == WM_MOUSEMOVE and self.dragging and hwnd == self.hwnd_bar:
            px = ctypes.c_short(lparam & 0xFFFF).value
            py = ctypes.c_short((lparam >> 16) & 0xFFFF).value
            r = RECT()
            user32.GetWindowRect(hwnd, ctypes.byref(r))
            user32.MoveWindow(hwnd, r.left + px - self.drag_pt.x,
                              r.top + py - self.drag_pt.y,
                              r.right - r.left, r.bottom - r.top, True)
            return 0
        if msg == WM_LBUTTONUP and hwnd == self.hwnd_bar:
            if self.dragging:
                self.dragging = False
                user32.ReleaseCapture()
                r = RECT()
                user32.GetWindowRect(hwnd, ctypes.byref(r))
                self.cfg["offset"] = [r.left, r.top]
                save_config(self.cfg)
            elif self.embedded:
                self.open_detail()
            return 0
        if msg == WM_CLOSE and hwnd == self.hwnd_detail:
            self.visible_detail = False
            user32.ShowWindow(hwnd, SW_HIDE)
            return 0
        if msg == WM_DESTROY and hwnd == self.hwnd_bar:
            user32.PostQuitMessage(0)
            return 0
        return DefWindowProcW(hwnd, msg, wparam, lparam)

    def refresh(self):
        self.monitor.sample()
        self.machine = read_machine_state()
        if self.visible_detail:
            self.conns.sample()
            self.update_table()
        if self.nid:
            self.nid.uFlags = NIF_TIP
            self.nid.szTip = f"D {format_speed(self.monitor.down)}  U {format_speed(self.monitor.up)}"
            shell32.Shell_NotifyIconW(NIM_MODIFY, ctypes.byref(self.nid))
        user32.InvalidateRect(self.hwnd_bar, None, True)
        if self.visible_detail:
            user32.InvalidateRect(self.hwnd_detail, None, True)

    def _auto_start_etw(self):
        """每次启动自动拉起两个提权采集器：先停旧实例，再弹一次 UAC。
        主程序自提权后此处不再触发第二次 UAC。"""
        def worker():
            try:
                stop_etw_collector()
                stop_machine_collector()
                time.sleep(1.5)
                self.conns.etw_status = start_etw_collector()
                self.machine_status = start_machine_collector()
            except Exception as e:
                self.conns.etw_status = f"ETW 自动启动失败: {type(e).__name__}"
        threading.Thread(target=worker, daemon=True).start()

    def run(self):
        try:
            ctypes.windll.shcore.SetProcessDpiAwareness(2)
        except Exception:
            try:
                user32.SetProcessDPIAware()
            except Exception:
                pass
        self.create()
        self._auto_start_etw()
        msg = MSG()
        while True:
            ret = GetMessageW(ctypes.byref(msg), None, 0, 0)
            if ret > 0:
                user32.TranslateMessage(ctypes.byref(msg))
                user32.DispatchMessageW(ctypes.byref(msg))
            else:
                break


def _ensure_admin() -> bool:
    """非管理员则弹 UAC 重启自己并返回 False。提权后活进程全部可取名、
    连接表可归属所有进程（含系统提权进程）。"""
    try:
        if shell32.IsUserAnAdmin():
            return True
    except Exception:
        return True  # 查询失败不拦，保持旧行为
    if getattr(sys, "frozen", False):
        exe, arg = sys.executable, ""
    else:
        pyw = sys.executable.replace("python.exe", "pythonw.exe")
        exe = pyw if os.path.exists(pyw) else sys.executable
        arg = f'"{os.path.abspath(sys.argv[0])}"'
    ret = shell32.ShellExecuteW(None, "runas", exe, arg, BASE, 0)
    return int(ret) <= 32  # 失败时返回 True，降级继续跑（不卡死用户）


if __name__ == "__main__":
    if _ensure_admin():
        App().run()
