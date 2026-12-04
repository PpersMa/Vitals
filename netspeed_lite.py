"""NetSpeed Lite v3：任务栏内嵌状态框 + 卡片式详情面板。

- 状态框：跨进程 SetParent 挂进 Explorer 任务栏，与驱动大师温度框同款形态；
  挂载失败自动降级为任务栏上方置顶浮窗。
- 采样：psutil 字节差值；连接聚合只在详情面板可见时执行（省内存/CPU）。
- 详情：GDI 卡片式布局，显示实时/峰值/累计、按 PID 聚合的连接与公网标记。
  说明：Windows 用户态拿不到每 PID 网络字节，显示的是连接级活动。
- 视觉：B+ 混搭（Grid 专业信息密度骨架 + 标题渐变饰条 + 温度四档色阶），
  工具行按钮 owner-draw 四态，任务栏框分区悬停。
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


class SIZE(ctypes.Structure):
    _fields_ = [("cx", wintypes.LONG), ("cy", wintypes.LONG)]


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


class TRIVERTEX(ctypes.Structure):
    _fields_ = [("x", wintypes.LONG), ("y", wintypes.LONG),
                ("Red", wintypes.USHORT), ("Green", wintypes.USHORT),
                ("Blue", wintypes.USHORT), ("Alpha", wintypes.USHORT)]


class GRADIENT_RECT(ctypes.Structure):
    _fields_ = [("UpperLeft", wintypes.ULONG), ("LowerRight", wintypes.ULONG)]


class TRACKMOUSEEVENT(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.DWORD), ("dwFlags", wintypes.DWORD),
                ("hwndTrack", HWND), ("dwHoverTime", wintypes.DWORD)]


class SCROLLINFO(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.UINT), ("fMask", wintypes.UINT),
                ("nMin", ctypes.c_int), ("nMax", ctypes.c_int),
                ("nPage", wintypes.UINT), ("nPos", ctypes.c_int),
                ("nTrackPos", ctypes.c_int)]


class DRAWITEMSTRUCT(ctypes.Structure):
    _fields_ = [("CtlType", wintypes.UINT), ("CtlID", wintypes.UINT),
                ("itemID", wintypes.UINT), ("itemAction", wintypes.UINT),
                ("itemState", wintypes.UINT), ("hwndItem", HWND),
                ("hDC", HDC), ("rcItem", RECT), ("itemData", ctypes.c_size_t)]


# ---------- DLL ----------
user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
shell32 = ctypes.WinDLL("shell32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
uxtheme = ctypes.WinDLL("uxtheme")
msimg32 = ctypes.WinDLL("msimg32")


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
_api(user32, "FindWindowExW", [HWND, HWND, wintypes.LPCWSTR, wintypes.LPCWSTR], HWND)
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
GetTextExtentPoint32W = _api(gdi32, "GetTextExtentPoint32W",
                             [HDC, wintypes.LPCWSTR, ctypes.c_int, ctypes.POINTER(SIZE)],
                             wintypes.BOOL)
CreatePen = _api(gdi32, "CreatePen", [ctypes.c_int, ctypes.c_int, wintypes.DWORD], HPEN)
Polygon = _api(gdi32, "Polygon", [HDC, ctypes.POINTER(POINT), ctypes.c_int], wintypes.BOOL)
GetStockObject = _api(gdi32, "GetStockObject", [ctypes.c_int], ctypes.c_void_p)
GradientFill = _api(msimg32, "GradientFill",
                    [HDC, ctypes.POINTER(TRIVERTEX), wintypes.ULONG,
                     ctypes.POINTER(GRADIENT_RECT), wintypes.ULONG, wintypes.DWORD],
                    wintypes.BOOL)
TrackMouseEvent = _api(user32, "TrackMouseEvent", [ctypes.POINTER(TRACKMOUSEEVENT)], wintypes.BOOL)
SetCursor = _api(user32, "SetCursor", [HICON], HICON)
GetKeyState = _api(user32, "GetKeyState", [ctypes.c_int], ctypes.c_short)
SetFocus = _api(user32, "SetFocus", [HWND], HWND)
SetScrollInfo = _api(user32, "SetScrollInfo",
                     [HWND, ctypes.c_int, ctypes.POINTER(SCROLLINFO), wintypes.BOOL],
                     ctypes.c_int)
OpenClipboard = _api(user32, "OpenClipboard", [HWND], wintypes.BOOL)
EmptyClipboard = _api(user32, "EmptyClipboard", [])
CloseClipboard = _api(user32, "CloseClipboard", [])
SetClipboardData = _api(user32, "SetClipboardData", [wintypes.UINT, ctypes.c_void_p], ctypes.c_void_p)
GlobalAlloc = _api(kernel32, "GlobalAlloc", [wintypes.UINT, ctypes.c_size_t], ctypes.c_void_p)
GlobalLock = _api(kernel32, "GlobalLock", [ctypes.c_void_p], ctypes.c_void_p)
GlobalUnlock = _api(kernel32, "GlobalUnlock", [ctypes.c_void_p], wintypes.BOOL)
GlobalFree = _api(kernel32, "GlobalFree", [ctypes.c_void_p], ctypes.c_void_p)
GetCurrentThreadId = _api(kernel32, "GetCurrentThreadId", [], wintypes.DWORD)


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
WM_DRAWITEM, WM_MOUSELEAVE, WM_MOUSEWHEEL, WM_KEYDOWN = 0x002B, 0x02A3, 0x020A, 0x0100
MK_CONTROL, VK_ESCAPE, VK_CONTROL = 0x0008, 0x1B, 0x11
IDC_HAND = 32649
TME_LEAVE = 0x0002
SB_VERT = 1
SB_LINEUP, SB_LINEDOWN, SB_PAGEUP, SB_PAGEDOWN = 0, 1, 2, 3
SB_THUMBTRACK, SB_TOP, SB_BOTTOM = 5, 6, 7
SIF_RANGE, SIF_POS, SIF_PAGE = 0x0001, 0x0002, 0x0004
CF_UNICODETEXT, GMEM_MOVEABLE = 13, 2
GRADIENT_FILL_RECT_H = 0
NULL_PEN, PS_SOLID = 8, 0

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

# COLORREF = 0x00BBGGRR —— B+ 色板
C_BG = 0x261F1B        # #1B1F26 BG_WIN
C_CARD = 0x312822      # #222831 CARD
C_CARD2 = 0x2D2520     # #20252D ZEBRA（表格斑马纹）
C_STROKE = 0x3E342C    # #2C343E STROKE
C_GROUP = 0x50453A     # #3A4550 GROUP
C_TEXT = 0xEEE6DF      # #DFE6EE TEXT
C_SUB = 0xB0A197       # #97A1B0 SEC
C_FAINT = 0x87796E     # #6E7987 FAINT
C_ACCENT = 0xB88D5C    # #5C8DB8 ACCENT
C_SEL = 0x6B5233       # #33526B SEL_BG
C_GREEN = 0x97CF6F     # #6FCF97 GRN
C_ORANGE = 0x58A4E0    # #E0A458 ORG
C_BLUE = 0xDCA86E      # #6EA8DC BLU
C_PURPLE = 0xC48F9A    # #9A8FC4 PUR
C_RED = 0x5D5DE8       # #E85D5D RED
C_YELLOW = 0x48C0E0    # #E0C048 温度黄档
C_LINE = C_STROKE      # 兼容旧引用：分隔线统一 STROKE

BAR_W, BAR_H = 216, 36
NET_SPLIT = 88         # 状态框左半网络 / 右半机器的分隔线 x
DETAIL_W, DETAIL_H = 1080, 712
TABLE_X, TABLE_W = 20, 1040   # 自绘表格区（图标并入行内，不再留图标栏）
HEADER_H, ROW_H = 16, 20      # 表头高度 / 数据行高

# 自绘表格列定义：(表头, 宽, 对齐 "l"/"r", 数据键)
NET_COLS = (
    ("PID", 44, "r", "pid"),
    ("进程", 168, "l", "name"),
    ("↓实时", 92, "r", "down"),
    ("↑实时", 92, "r", "up"),
    ("↓总量", 92, "r", "tdown"),
    ("↑总量", 92, "r", "tup"),
    ("连接", 44, "r", "n"),
    ("Δ", 40, "r", "delta"),
    ("标记", 80, "l", "flags"),
    ("主要远端", 296, "l", "ep"),
)
MACH_COLS = (
    ("PID", 44, "r", "pid"),
    ("进程", 304, "l", "name"),
    ("内存", 92, "r", "mem"),
    ("占比", 60, "r", "mem_pct"),
    ("CPU%", 60, "r", "cpu"),
    ("磁盘读", 110, "r", "rate_r"),
    ("磁盘写", 110, "r", "rate_w"),
    ("累计读", 130, "r", "io_rd"),
    ("累计写", 130, "r", "io_wr"),
)

# 原生 Edit 控件：表格可选中复制，搜索框实时筛选
ES_MULTILINE, ES_READONLY, ES_AUTOVSCROLL = 0x0004, 0x0800, 0x0040
ES_AUTOHSCROLL, WS_BORDER, WS_VSCROLL, WS_HSCROLL = 0x0080, 0x00800000, 0x00200000, 0x00100000
WS_EX_CLIENTEDGE = 0x00000200
EN_CHANGE, WM_SETFONT = 0x0300, 0x0030
WM_CTLCOLOREDIT, WM_CTLCOLORSTATIC = 0x0133, 0x0138
EM_SETBKCOLOR = 0x0442
EM_GETFIRSTVISIBLELINE, EM_SETSEL, EM_SCROLLCARET = 0x00CE, 0x00B1, 0x00B7
EM_LINEINDEX, EM_GETSEL, EM_GETLINECOUNT = 0x00BB, 0x00B0, 0x00BA
EM_SETCUEBANNER = 0x1501
WM_VSCROLL, SB_THUMBPOSITION = 0x0115, 4
ID_SEARCH = 100

ID_DETAIL, ID_DETAIL2, ID_EXIT, ID_ETW, ID_RESET = 1, 5, 2, 3, 4
ID_INTERVAL_BASE = 10
ID_SORT_BASE = 200
ID_FILTER_BASE = 220
FILTER_MODES = ((None, "全部"), ("alive", "活跃"), ("dead", "已退出"))
FILTER_W = 54
NET_SORT_KEYS = (("down", "↓实时"), ("up", "↑实时"),
                 ("total_down", "↓总量"), ("total_up", "↑总量"),
                 ("n", "连接"), ("name", "进程"), ("pid", "PID"))
MACH_SORT_KEYS = (("mem", "内存"), ("mem_pct", "占比"), ("cpu", "CPU%"),
                  ("rate_r", "磁盘读"), ("rate_w", "磁盘写"),
                  ("name", "进程"), ("pid", "PID"))
SORT_X, SORT_W, SORT_H, SORT_GAP = 562, 66, 26, 6    # 组内间距 6：7 键缩窄至 66
FILTER_SEP_X = 549                                    # 筛选组 | 排序组 1px 竖线
ROW_NET, ROW_MACH = 184, 271          # 搜索/排序按钮行 y：网络窗去掉机器卡后上移
TABLE_Y_NET, TABLE_H_NET = 224, 408   # 网络窗表格随之加高
TABLE_Y_MACH, TABLE_H_MACH = 312, 320
# 组间 12 + 分隔线 1 + 组间 12 = 25
FILTER_X = SORT_X - 25 - len(FILTER_MODES) * (FILTER_W + SORT_GAP)
BS_OWNERDRAW = 0x0000000B
WM_CTLCOLORBTN = 0x0135

# ETW 采集器通信（独立提权进程写状态文件）
ETW_STATE = os.path.join(os.environ.get("LOCALAPPDATA", BASE), "NetSpeedLite", "etw_stats.json")
ETW_STOP = os.path.join(os.environ.get("LOCALAPPDATA", BASE), "NetSpeedLite", "etw_stop.flag")
ETW_COLLECTOR = os.path.join(BASE, "etw_collector.py")
ETW_RESET = os.path.join(os.environ.get("LOCALAPPDATA", BASE), "NetSpeedLite", "etw_reset.flag")
INTERVALS = (0.5, 1.0, 2.0, 5.0)

# 卡片脚注（FAINT 10px 一行，按 label 匹配）
CARD_FOOTNOTES = {
    "实时下载": "下行实时速率",
    "实时上传": "上行实时速率",
    "峰值 D / U": "本次运行以来峰值",
    "CPU 温度 / 功率": "封装温度 · 封装功耗",
    "GPU 温度 / 功率": "显卡温度 · 板卡功耗",
    "负载 CPU / GPU": "实时利用率",
    "内存 已用 / 总": "物理内存占用",
    "进程总数": "当前活跃进程",
    "进程内存合计": "Working Set 合计",
    "磁盘读合计": "全系统读速率",
    "磁盘写合计": "全系统写速率",
}


def _card_foot(label: str) -> str:
    if label.startswith("累计"):
        return "跨重启连续累计"
    return CARD_FOOTNOTES.get(label, "")


def temp_color4(v, cfg=None):
    """温度四档色阶，阈值由 config.json 的 temp_warm/temp_hot/temp_crit 决定。
    默认 60/70/85；传入 cfg 时按其阈值分档，超临界档用 RED。"""
    if v is None:
        return C_TEXT
    c = cfg or {}
    warm = float(c.get("temp_warm", 60))
    hot = float(c.get("temp_hot", 70))
    crit = float(c.get("temp_crit", 85))
    if v >= crit:
        return C_RED
    if v >= hot:
        return C_ORANGE
    if v >= warm:
        return C_YELLOW
    return C_TEXT


def _c565(r, g, b):
    """GradientFill 顶点色：COLORREF 16bit 分量 565 格式。"""
    return (r >> 3) << 11, (g >> 2) << 5, b >> 3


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


def format_bytes(total: int) -> str:
    value = float(max(0, int(total)))
    for unit in ("B", "KB", "MB", "GB", "TB"):
        if value < 1024 or unit == "TB":
            return f"{value:.0f} B" if unit == "B" else f"{value:.2f} {unit}"
        value /= 1024
    return f"{value:.2f} TB"


def fmt_rate_c(bps: float) -> str:
    """自绘表格用合并单位格："12.3 MB/s"；≥1000 进位保留 1 位小数、<1000 整数。"""
    value = max(0.0, float(bps))
    for unit in ("B/s", "KB/s", "MB/s", "GB/s", "TB/s"):
        if value < 1000 or unit == "TB/s":
            return f"{value:.0f} {unit}" if unit == "B/s" else f"{value:.1f} {unit}"
        value /= 1000
    return f"{value:.1f} TB/s"


def fmt_bytes_c(total) -> str:
    """自绘表格用紧凑字节量："512.4 MB"；≥1000 进位保留 1 位小数、<1000 整数。"""
    value = float(max(0, int(total)))
    for unit in ("B", "KB", "MB", "GB", "TB"):
        if value < 1000 or unit == "TB":
            return f"{value:.0f} {unit}" if unit == "B" else f"{value:.1f} {unit}"
        value /= 1000
    return f"{value:.1f} TB"


def load_config() -> dict:
    cfg = {"interval": 1.0, "nic": "全部网卡", "offset": None, "embedded": True,
           "temp_warm": 60, "temp_hot": 70, "temp_crit": 85}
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
        try:
            os.remove(ETW_STOP)
        except Exception:
            pass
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
        self.alive = {}         # pid -> bool 活死缓存，供"活跃/已退出"筛选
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


class ProcSampler:
    """机器详情：每进程 内存 / CPU% / 磁盘 IO。
    采样只在后台线程跑（一轮约 0.4~1.3s，绝不能占 UI 线程），
    UI 每 tick 只读 self.rows 现成快照。"""

    def __init__(self):
        self.rows = []
        self.mem_total = 0.0
        self.nproc = 0
        self.updated = ""
        self._prev_io = {}   # pid -> (mono_t, read_bytes, write_bytes)

    def sample(self):
        now = time.monotonic()
        rows = []
        mem_total = 0.0
        phys_total = psutil.virtual_memory().total or 1
        # 只查 4 个必需属性；memory_percent 自己算（省 300 次 OpenProcess）
        attrs = ("pid", "name", "memory_info", "cpu_percent")
        for p in psutil.process_iter(attrs=attrs, ad_value=None):
            info = p.info
            if (info.get("name") or "") == "System Idle Process":
                continue   # 空闲进程的 CPU% 是空闲时间累计，无意义且会霸榜
            mi = info.get("memory_info")
            mem = mi.rss if mi else 0
            mem_total += mem or 0
            try:
                io = p.io_counters()
                rd, wr = io.read_bytes, io.write_bytes
            except Exception:
                rd = wr = None
            if rd is not None:
                prev = self._prev_io.get(info["pid"])
                if prev and now > prev[0]:
                    dt = max(0.1, now - prev[0])
                    rate_r = max(0, rd - prev[1]) / dt
                    rate_w = max(0, wr - prev[2]) / dt
                else:
                    rate_r = rate_w = 0.0
                self._prev_io[info["pid"]] = (now, rd, wr)
            else:
                rate_r = rate_w = None
            rows.append({
                "pid": info["pid"],
                "name": info.get("name") or f"pid {info['pid']}",
                "mem": mem or 0,
                "mem_pct": (mem / phys_total * 100.0) if mem else None,
                "cpu": info.get("cpu_percent"),
                "io_rd": rd, "io_wr": wr,
                "rate_r": rate_r, "rate_w": rate_w,
            })
        self.rows = rows
        self.mem_total = mem_total
        self.nproc = len(rows)
        self.updated = time.strftime("%H:%M:%S")


# ---------- 应用 ----------
class App:
    def __init__(self):
        self.cfg = load_config()
        self.monitor = SpeedMonitor(self.cfg.get("nic"))
        self.conns = ConnWatcher()
        self.hwnd_bar = None
        self.panes = {}        # "net" / "machine" -> 详情面板状态
        self.win2pane = {}     # 详情窗口 hwnd -> pane
        self.ctl2pane = {}     # 子控件 hwnd -> pane（搜索框/按钮分发用）
        self.machine = None        # 机器采集器状态（温度/功率/负载）
        self.machine_status = ""
        self.proc = ProcSampler()
        self._proc_wake = threading.Event()   # 唤醒后台采样线程
        self._proc_stop = threading.Event()   # 退出时停线程
        self.icon_cache = {}
        self.icon_default = None
        self.tray_hwnd = None
        self.embedded = False
        self.dragging = False
        self.drag_pt = POINT()
        self.nid = None
        self.fonts = {}
        self.brushes = {}
        self.pens = {}
        self.main_tid = 0
        # owner-draw 按钮四态（normal/hover/down + 选中由 pane 数据决定）
        self.btn_meta = {}     # 按钮 hwnd -> (pane_kind, "sort"/"filter", index)
        self.btn_state = {}    # 按钮 hwnd -> "normal"/"hover"/"down"
        self.hover_btn = None
        self._btn_proc_ref = None
        self._btn_oldprocs = {}
        self.bar_hover = None  # 任务栏框悬停半区："net"/"machine"/None
        self.hand_cursor = None
        self._charw_val = None   # Consolas 字符宽缓存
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
        self.fonts["title"] = self._font(15, 700, "Microsoft YaHei UI")
        self.fonts["num15"] = self._font(15, 700, "Consolas")     # 卡片数值右对齐
        self.fonts["note"] = self._font(12, 400, "Microsoft YaHei UI")
        self.fonts["tiny"] = self._font(10, 400, "Microsoft YaHei UI")   # 卡片脚注
        self.fonts["thead"] = self._font(9, 600, "Microsoft YaHei UI")   # 表头
        self.fonts["empty"] = self._font(14, 400, "Microsoft YaHei UI")  # 空态主文案
        self.fonts["row"] = self._font(13, 400, "Microsoft YaHei UI")
        self.fonts["table"] = self._font(13, 400, "Consolas")
        self.fonts["search"] = self._font(13, 400, "Microsoft YaHei UI")
        for key, color in (("bg", C_BG), ("card", C_CARD), ("card2", C_CARD2),
                           ("stroke", C_STROKE), ("group", C_GROUP), ("sel", C_SEL),
                           ("accent", C_ACCENT), ("line", C_LINE), ("green", C_GREEN),
                           ("orange", C_ORANGE), ("blue", C_BLUE), ("purple", C_PURPLE),
                           ("text", C_TEXT)):
            self.brushes[key] = CreateSolidBrush(color)
        self.pens = {"stroke": CreatePen(PS_SOLID, 1, C_STROKE),
                     "text": CreatePen(PS_SOLID, 1, C_TEXT),
                     "null": GetStockObject(NULL_PEN)}
        self.hand_cursor = user32.LoadCursorW(None, ctypes.c_void_p(IDC_HAND))
        self.main_tid = GetCurrentThreadId()

        proc = WNDPROC(self.wndproc)
        self._wndproc_ref = proc
        self.register("NetspeedLiteBar", proc)
        self.register("NetspeedLiteDetail", proc)

        self.hwnd_bar = CreateWindowExW(
            WS_EX_TOOLWINDOW | WS_EX_TOPMOST, "NetspeedLiteBar", "NetSpeed Lite",
            WS_POPUP | WS_VISIBLE, 0, 0, BAR_W, BAR_H, None, None, hinst, None)

        self.icon_default = self._default_icon()
        # owner-draw 按钮回调只建一次，全部按钮共用
        self._btn_proc_ref = WNDPROC(self._btn_proc)
        self._create_detail("net", "PulseBar · 网络监视器", 180, 140, hicon)
        self._create_detail("machine", "PulseBar · 机器监视器", 240, 190, hicon)
        # 机器进程采样放后台线程：一轮 0.4~1.3s，绝不能占 UI 线程
        threading.Thread(target=self._proc_worker, daemon=True).start()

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

    def _create_detail(self, kind, title, x, y, hicon):
        """创建一个详情窗口（net=网络 / machine=机器），控件布局按 kind 微调。"""
        hinst = kernel32.GetModuleHandleW(None)
        pane = {"kind": kind, "hwnd": None, "search": None,
                "search_text": "",
                "sort_key": "down" if kind == "net" else "mem",
                "sort_desc": True, "filter_mode": None,
                "sort_buttons": [], "filter_buttons": [],
                "rows_view": [], "scroll": 0, "sel": set(), "hover_row": -1,
                "status_left": "", "sampling": False,
                "visible": False}
        hwnd = CreateWindowExW(
            0, "NetspeedLiteDetail", title, WS_OVERLAPPEDWINDOW | WS_VSCROLL,
            x, y, DETAIL_W, DETAIL_H, None, None, hinst, None)
        pane["hwnd"] = hwnd
        if hicon:
            user32.SendMessageW(hwnd, WM_SETICON, 0, hicon)
        # Win10 19041+ 深色标题栏
        try:
            dwm = ctypes.WinDLL("dwmapi")
            dwm.DwmSetWindowAttribute.argtypes = [HWND, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD]
            dark = ctypes.c_int(1)
            dwm.DwmSetWindowAttribute(hwnd, 20, ctypes.byref(dark), 4)
        except Exception:
            pass

        row_y = ROW_NET if kind == "net" else ROW_MACH
        pane["search"] = CreateWindowExW(
            WS_EX_CLIENTEDGE, "Edit", "", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            20, row_y, 336, 26, hwnd, ctypes.c_void_p(ID_SEARCH), hinst, None)
        _api(uxtheme, "SetWindowTheme",
             [HWND, wintypes.LPCWSTR, wintypes.LPCWSTR], ctypes.c_long)(
                 pane["search"], "", "")
        cue_text = "搜索进程名 / PID / IP" if kind == "net" else "搜索进程名 / PID"
        cue = ctypes.cast(ctypes.c_wchar_p(cue_text), ctypes.c_void_p).value or 0
        user32.SendMessageW(pane["search"], EM_SETCUEBANNER, 1, cue)
        user32.SendMessageW(pane["search"], WM_SETFONT, self.fonts["search"], 1)

        # 排序按钮：BS_OWNERDRAW，四态由父窗口 WM_DRAWITEM 绘制
        keys = NET_SORT_KEYS if kind == "net" else MACH_SORT_KEYS
        for i, (_key, label) in enumerate(keys):
            btn = CreateWindowExW(
                0, "Button", label, WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                SORT_X + i * (SORT_W + SORT_GAP), row_y, SORT_W, SORT_H,
                hwnd, ctypes.c_void_p(ID_SORT_BASE + i), hinst, None)
            self.btn_meta[btn] = (kind, "sort", i)
            self._btn_oldprocs[btn] = SetWindowLongPtrW(
                btn, GWL_WNDPROC, self._btn_proc_ref)
            pane["sort_buttons"].append(btn)
            self.ctl2pane[btn] = kind
        # 活/死筛选只对网络详情有意义：机器表里的进程都是活的
        if kind == "net":
            for i, (mode, label) in enumerate(FILTER_MODES):
                btn = CreateWindowExW(
                    0, "Button", label, WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                    FILTER_X + i * (FILTER_W + SORT_GAP), row_y, FILTER_W, SORT_H,
                    hwnd, ctypes.c_void_p(ID_FILTER_BASE + i), hinst, None)
                self.btn_meta[btn] = (kind, "filter", i)
                self._btn_oldprocs[btn] = SetWindowLongPtrW(
                    btn, GWL_WNDPROC, self._btn_proc_ref)
                pane["filter_buttons"].append(btn)
                self.ctl2pane[btn] = kind
        self.refresh_buttons(pane)
        user32.InvalidateRect(pane["search"], None, True)
        user32.UpdateWindow(pane["search"])
        self.ctl2pane[pane["search"]] = kind
        self.win2pane[hwnd] = pane
        self.panes[kind] = pane
        if kind == "net":
            self.update_net_table(pane)
        else:
            self.update_machine_table(pane)

    def _proc_worker(self):
        """机器进程采样后台线程：只算数据不碰 UI，快照由 UI tick 读取。"""
        while not self._proc_stop.is_set():
            mach = self.panes.get("machine")
            if mach and mach["visible"]:
                try:
                    self.proc.sample()          # 0.4~1.3s，在后台无所谓
                except Exception:
                    pass
                self._proc_wake.wait(2.0)       # 每 2 秒一轮（窗口可见时）
            else:
                self._proc_wake.wait(1.0)       # 不可见时低频轮询可见性
            self._proc_wake.clear()

    def _tray_layout(self, tray, tr):
        """求状态框在任务栏上的屏幕 x：硬边界 = 通知区 ^ 折叠按钮左缘。
        图标增减只改变 ^ 按钮位置，状态框跟着让位，永不覆盖它。
        返回 (x_screen, 边界值)；边界值用于每秒检测是否该重定位。"""
        # 精确定位通知区容器与 ^ 折叠按钮（Win10/11 类名 Button + 父 TrayNotifyWnd）
        notify = user32.FindWindowExW(tray, None, "TrayNotifyWnd", None)
        btn = None
        nrect = RECT()
        if notify and user32.IsWindowVisible(notify):
            btn = user32.FindWindowExW(notify, None, "Button", None)
            user32.GetWindowRect(notify, ctypes.byref(nrect))
        if btn and user32.IsWindowVisible(btn):
            br = RECT()
            user32.GetWindowRect(btn, ctypes.byref(br))
            boundary = br.left          # ^ 按钮左缘：状态框右缘不得越过
        elif notify and user32.IsWindowVisible(notify):
            boundary = nrect.left       # 退化：通知区整体左缘
        else:
            # 最后兜底：枚举右侧可见子窗口，保留旧行为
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
            boundary = min(lefts) if lefts else tr.right - 300
        x_screen = max(tr.left, min(boundary - BAR_W - 6, tr.right - BAR_W))
        return int(x_screen), int(boundary)

    def attach_bar(self) -> bool:
        """把状态框挂进 Explorer 任务栏；跨进程 SetParent，坐标相对父窗口。"""
        tray = user32.FindWindowW("Shell_TrayWnd", None)
        if not tray or not user32.IsWindow(tray):
            return False
        tr = RECT()
        user32.GetWindowRect(tray, ctypes.byref(tr))
        x_screen, boundary = self._tray_layout(tray, tr)
        self.bar_boundary = boundary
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
        # 分区悬停：半区底色 CARD
        if self.bar_hover == "net":
            user32.FillRect(hdc, ctypes.byref(self._rect(0, 0, NET_SPLIT, BAR_H)),
                            self.brushes["card"])
        elif self.bar_hover == "machine":
            user32.FillRect(hdc, ctypes.byref(self._rect(NET_SPLIT + 1, 0, BAR_W, BAR_H)),
                            self.brushes["card"])
        gdi32.SetBkMode(hdc, TRANSPARENT)
        # 左半：网络。标签左对齐，数值 Consolas 右对齐到 NET_SPLIT-6，
        # 列宽固定 ⇒ 数值位数变化时标签不抖、单位列稳定。
        d, u = speed_short(self.monitor.down), speed_short(self.monitor.up)
        gdi32.SelectObject(hdc, self.fonts["note"])
        gdi32.SetTextColor(hdc, C_SUB)
        gdi32.TextOutW(hdc, 5, 2, "↓", 1)
        gdi32.TextOutW(hdc, 5, 19, "↑", 1)
        gdi32.SelectObject(hdc, self.fonts["bar"])
        self._bar_num(hdc, NET_SPLIT - 6, 1, d, C_GREEN)
        self._bar_num(hdc, NET_SPLIT - 6, 18, u, C_ORANGE)
        # 分隔线
        user32.FillRect(hdc, ctypes.byref(self._rect(NET_SPLIT, 5, NET_SPLIT + 1, BAR_H - 5)),
                        self.brushes["line"])
        self._bar_machine(hdc)

    def _bar_num(self, hdc, x_right, y, text, color):
        """状态框数字右对齐：宽度实测后左移，不靠猜字符宽。"""
        sz = SIZE()
        GetTextExtentPoint32W(hdc, text, len(text), ctypes.byref(sz))
        gdi32.SetTextColor(hdc, color)
        gdi32.TextOutW(hdc, int(x_right - sz.cx), y, text, len(text))

    def _bar_machine(self, hdc):
        """右半：机器温度/功率/负载。温度数字单独按阈值着色，其余次级色。"""
        m = (self.machine or {}).get("sensors") or {}

        def fmt_t(v):
            return "-" if v is None else f"{v:.0f}°"

        def fmt_p(v):
            return "-" if v is None or v < 0.5 else f"{v:.0f}W"

        def fmt_l(v):
            return "-" if v is None else f"{v:.0f}%"

        # 三段定宽列：标签 22px / 温度 30px / 功率 32px / 负载 28px
        x_label = NET_SPLIT + 6
        x_temp, x_pow, x_load = NET_SPLIT + 28, NET_SPLIT + 58, NET_SPLIT + 90
        gdi32.SelectObject(hdc, self.fonts["note"])
        for i, key in enumerate(("cpu", "gpu")):
            y = 3 + i * 16
            prefix = key.upper()
            temp = m.get(key + "_temp")
            gdi32.SetTextColor(hdc, C_SUB)
            gdi32.TextOutW(hdc, x_label, y, prefix, len(prefix))
            # 温度列：只有它随阈值变色
            gdi32.SetTextColor(hdc, temp_color4(temp, self.cfg))
            t = fmt_t(temp)
            gdi32.TextOutW(hdc, x_temp, y, t, len(t))
            # 功率 / 负载列：固定次级色，不随温度跳色
            gdi32.SetTextColor(hdc, C_TEXT)
            p = fmt_p(m.get(key + "_power"))
            gdi32.TextOutW(hdc, x_pow, y, p, len(p))
            gdi32.SetTextColor(hdc, C_SUB)
            l = fmt_l(m.get(key + "_load"))
            gdi32.TextOutW(hdc, x_load, y, l, len(l))

    def _text(self, hdc, x, y, text, color, font):
        gdi32.SetTextColor(hdc, color)
        gdi32.SelectObject(hdc, self.fonts[font])
        gdi32.TextOutW(hdc, x, y, text, len(text))

    def _accent_bar(self, hdc, x, y):
        """标题饰条：40×3px，青#4FC8E8→紫#7A6CF0 水平渐变（msimg32）。"""
        c1 = _c565(0x4F, 0xC8, 0xE8)
        c2 = _c565(0x7A, 0x6C, 0xF0)
        verts = (TRIVERTEX * 2)(
            TRIVERTEX(x, y, c1[0], c1[1], c1[2], 0),
            TRIVERTEX(x + 40, y + 3, c2[0], c2[1], c2[2], 0))
        mesh = GRADIENT_RECT(0, 1)
        try:
            ok = GradientFill(hdc, verts, 2, ctypes.byref(mesh), 1, GRADIENT_FILL_RECT_H)
        except Exception:
            ok = False
        if not ok:
            user32.FillRect(hdc, ctypes.byref(self._rect(x, y, x + 40, y + 3)),
                            self.brushes["accent"])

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

    def _btn_proc(self, hwnd, msg, wp, lp):
        """owner-draw 按钮子类化：维护 hover/down 状态，绘制交给父窗口 WM_DRAWITEM。"""
        if msg == WM_MOUSEMOVE:
            if self.btn_state.get(hwnd, "normal") != "down":
                if self.btn_state.get(hwnd, "normal") != "hover":
                    self.btn_state[hwnd] = "hover"
                    self.hover_btn = hwnd
                    user32.InvalidateRect(hwnd, None, False)
            tme = TRACKMOUSEEVENT(ctypes.sizeof(TRACKMOUSEEVENT), TME_LEAVE, hwnd, 0)
            TrackMouseEvent(ctypes.byref(tme))
        elif msg == WM_MOUSELEAVE:
            if self.btn_state.get(hwnd, "normal") == "hover":
                self.btn_state[hwnd] = "normal"
                if self.hover_btn == hwnd:
                    self.hover_btn = None
                user32.InvalidateRect(hwnd, None, False)
            return 0
        elif msg == WM_LBUTTONDOWN:
            self.btn_state[hwnd] = "down"
            user32.InvalidateRect(hwnd, None, False)
        elif msg == WM_LBUTTONUP:
            self.btn_state[hwnd] = "hover"
            user32.InvalidateRect(hwnd, None, False)
        old = self._btn_oldprocs.get(hwnd)
        if not old:
            return DefWindowProcW(hwnd, msg, wp, lp)
        return CallWindowProcW(old, hwnd, msg, wp, lp)

    def _draw_button(self, dis):
        """owner-draw 按钮四态：默认 CARD/SEC 无边框；hover STROKE/TEXT 圆角；
        按下 GROUP；选中实心 SEL_BG。排序项右侧 7×5 实心三角。"""
        hwnd = dis.hwndItem
        meta = self.btn_meta.get(hwnd)
        if not meta:
            return
        kind, role, i = meta
        pane = self.panes[kind]
        if role == "sort":
            keys = NET_SORT_KEYS if kind == "net" else MACH_SORT_KEYS
            label = keys[i][1]
            selected = keys[i][0] == pane["sort_key"]
            arrow_desc = pane["sort_desc"] if selected else None
        else:
            mode, label = FILTER_MODES[i]
            selected = pane["filter_mode"] == mode
            arrow_desc = None
        state = self.btn_state.get(hwnd, "normal")
        rc = dis.rcItem
        l, t, r, b = rc.left, rc.top, rc.right, rc.bottom
        hdc = dis.hDC
        if state == "down":
            fill, txt, pen = "group", C_TEXT, "null"
        elif selected:
            fill, txt, pen = "sel", C_TEXT, "null"
        elif state == "hover":
            fill, txt, pen = "stroke", C_TEXT, "stroke"
        else:
            fill, txt, pen = "card", C_SUB, "null"
        old_pen = gdi32.SelectObject(hdc, self.pens[pen])
        old_brush = gdi32.SelectObject(hdc, self.brushes[fill])
        gdi32.RoundRect(hdc, l, t, r, b, 8, 8)
        gdi32.SelectObject(hdc, old_pen)
        gdi32.SelectObject(hdc, old_brush)
        # 文本居中；排序项右侧留出 4px 间隙 + 7px 三角
        gdi32.SetBkMode(hdc, TRANSPARENT)
        gdi32.SelectObject(hdc, self.fonts["note"])
        gdi32.SetTextColor(hdc, txt)
        sz = SIZE()
        GetTextExtentPoint32W(hdc, label, len(label), ctypes.byref(sz))
        aw = 11 if arrow_desc is not None else 0
        x0 = l + ((r - l) - sz.cx - aw) // 2
        ty = t + ((b - t) - sz.cy) // 2
        gdi32.TextOutW(hdc, x0, ty, label, len(label))
        if arrow_desc is not None:
            ax = x0 + sz.cx + 4
            ay = t + ((b - t) - 5) // 2
            if arrow_desc:   # 降序朝下
                pts = (POINT * 3)(POINT(ax, ay), POINT(ax + 6, ay), POINT(ax + 3, ay + 4))
            else:            # 升序朝上
                pts = (POINT * 3)(POINT(ax, ay + 4), POINT(ax + 6, ay + 4), POINT(ax + 3, ay))
            p0 = gdi32.SelectObject(hdc, self.pens["null"])
            b0 = gdi32.SelectObject(hdc, self.brushes["text"])
            gdi32.Polygon(hdc, pts, 3)
            gdi32.SelectObject(hdc, p0)
            gdi32.SelectObject(hdc, b0)

    def _net_cards(self):
        """网络四张卡的数据。"""
        m, c = self.monitor, self.conns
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
        return [
            ("实时下载", format_speed(m.down), C_TEXT, "green"),
            ("实时上传", format_speed(m.up), C_TEXT, "orange"),
            ("峰值 D / U", f"{speed_short(m.peak_down)} / {speed_short(m.peak_up)}", C_TEXT, "blue"),
            (total_label, total_value, C_TEXT, "purple"),
        ]

    def _machine_sensor_cards(self):
        """机器传感器四张卡：温度/功率/负载/内存。采集器未运行显示 '-'。"""
        m2 = (self.machine or {}).get("sensors") or {}

        def ft(v):
            return "-" if v is None else f"{v:.0f}°"

        def fp(v):
            return "-" if v is None or v < 0.5 else f"{v:.0f}W"

        def fl(v):
            return "-" if v is None else f"{v:.0f}%"

        cpu_t, gpu_t = m2.get("cpu_temp"), m2.get("gpu_temp")
        ram_used, ram_load = m2.get("ram_used"), m2.get("ram_load")
        ram_total = (ram_used / (ram_load / 100.0)
                     if ram_used is not None and ram_load else None)
        ram_txt = ("-" if ram_used is None
                   else f"{ram_used:.1f} GB" + (f" / {ram_total:.1f} GB · {ram_load:.0f}%" if ram_total else ""))
        return [
            ("CPU 温度 / 功率", f"{ft(cpu_t)} / {fp(m2.get('cpu_power'))}",
             temp_color4(cpu_t, self.cfg), "green"),
            ("GPU 温度 / 功率", f"{ft(gpu_t)} / {fp(m2.get('gpu_power'))}",
             temp_color4(gpu_t, self.cfg), "orange"),
            ("负载 CPU / GPU", f"{fl(m2.get('cpu_load'))} / {fl(m2.get('gpu_load'))}", C_TEXT, "blue"),
            ("内存 已用 / 总", ram_txt, C_TEXT, "purple"),
        ]

    def _machine_proc_cards(self):
        """机器窗第二排卡：下方进程表的汇总视图。"""
        p = self.proc
        rate_r = sum(r["rate_r"] for r in p.rows if r.get("rate_r") is not None)
        rate_w = sum(r["rate_w"] for r in p.rows if r.get("rate_w") is not None)
        return [
            ("进程总数", str(p.nproc), C_TEXT, "green"),
            ("进程内存合计", format_bytes(p.mem_total), C_TEXT, "orange"),
            ("磁盘读合计", format_speed(rate_r) if p.rows else "-", C_TEXT, "blue"),
            ("磁盘写合计", format_speed(rate_w) if p.rows else "-", C_TEXT, "purple"),
        ]

    def _paint_cards(self, hdc, cards, top):
        """一排四张 64px 紧凑卡：单基线行（label 左 / value 右）+ 脚注，
        顶部 2px 满宽语义色线，圆角 4。"""
        for i, (label, value, color, bar_key) in enumerate(cards):
            x = 20 + i * 264
            l, r, b = x, x + 248, top + 64
            old_pen = gdi32.SelectObject(hdc, self.pens["null"])
            old_brush = gdi32.SelectObject(hdc, self.brushes["card"])
            gdi32.RoundRect(hdc, l, top, r, b, 8, 8)
            gdi32.SelectObject(hdc, old_pen)
            gdi32.SelectObject(hdc, old_brush)
            user32.FillRect(hdc, ctypes.byref(self._rect(l, top, r, top + 2)),
                            self.brushes[bar_key])
            self._text(hdc, l + 12, top + 8, label, C_SUB, "note")
            gdi32.SelectObject(hdc, self.fonts["num15"])
            gdi32.SetTextColor(hdc, color)
            sz = SIZE()
            GetTextExtentPoint32W(hdc, value, len(value), ctypes.byref(sz))
            gdi32.TextOutW(hdc, r - 12 - sz.cx, top + 24, value, len(value))
            foot = _card_foot(label)
            if foot:
                self._text(hdc, l + 12, top + 46, foot, C_FAINT, "tiny")

    def _status_left(self, pane):
        """状态行左端：选中冻结 > 采集中 > 常规。"""
        if pane["sel"]:
            return f"已暂停刷新 · 选中 {len(pane['sel'])} 行", C_ORANGE
        if pane.get("sampling"):
            return "正在采集系统数据…", C_ORANGE
        return pane.get("status_left") or "", C_SUB

    def _status_right(self, pane):
        up = self.monitor.updated if pane["kind"] == "net" else (self.proc.updated or "--:--:--")
        return f"更新于 {up} · 刷新 {float(self.cfg.get('interval', 1.0)):g}s"

    def _status_row(self, hdc, pane):
        """表格下方状态行：左右两段。"""
        user32.FillRect(hdc, ctypes.byref(self._rect(20, 644, 1060, 645)), self.brushes["line"])
        left, lcolor = self._status_left(pane)
        self._text(hdc, 20, 653, left, lcolor, "note")
        right = self._status_right(pane)
        gdi32.SelectObject(hdc, self.fonts["note"])
        sz = SIZE()
        GetTextExtentPoint32W(hdc, right, len(right), ctypes.byref(sz))
        gdi32.SetTextColor(hdc, C_SUB)
        gdi32.TextOutW(hdc, 1060 - sz.cx, 653, right, len(right))

    def paint_net_detail(self, hdc, rc, pane):
        user32.FillRect(hdc, ctypes.byref(rc), self.brushes["bg"])
        gdi32.SetBkMode(hdc, TRANSPARENT)
        c = self.conns

        self._text(hdc, 20, 16, "PulseBar · 网络监视器", C_TEXT, "title")
        self._accent_bar(hdc, 20, 36)
        self._text(hdc, 706, 14, c.etw_status or "ETW 未启用", C_SUB, "note")
        user32.FillRect(hdc, ctypes.byref(self._rect(20, 58, 1060, 60)), self.brushes["line"])

        self._paint_cards(hdc, self._net_cards(), 72)

        # 工具行分组：筛选组 | 排序组之间 1px 竖线，上下各留 6px
        user32.FillRect(hdc, ctypes.byref(self._rect(FILTER_SEP_X, ROW_NET + 6,
                                                     FILTER_SEP_X + 1, ROW_NET + SORT_H - 6)),
                        self.brushes["stroke"])

        self._status_row(hdc, pane)
        self._draw_table(hdc, pane, NET_COLS)

    def paint_machine_detail(self, hdc, rc, pane):
        user32.FillRect(hdc, ctypes.byref(rc), self.brushes["bg"])
        gdi32.SetBkMode(hdc, TRANSPARENT)
        p = self.proc

        status = self.machine_status or ("机器采集器运行中" if self.machine
                                         else "机器传感器未启用")
        self._text(hdc, 20, 16, "PulseBar · 机器监视器", C_TEXT, "title")
        self._accent_bar(hdc, 20, 36)
        self._text(hdc, 706, 14, status, C_SUB, "note")
        user32.FillRect(hdc, ctypes.byref(self._rect(20, 58, 1060, 60)), self.brushes["line"])

        # 第一排：传感器（温度/功率/负载/内存）
        self._paint_cards(hdc, self._machine_sensor_cards(), 72)
        # 第二排：下方进程表的汇总
        self._paint_cards(hdc, self._machine_proc_cards(), 172)

        self._status_row(hdc, pane)
        self._draw_table(hdc, pane, MACH_COLS)

    def refresh_buttons(self, pane):
        """owner-draw 按钮无可设文本：排序/筛选状态变化后失效重绘即可。"""
        for h in pane["sort_buttons"] + pane["filter_buttons"]:
            user32.InvalidateRect(h, None, False)

    # ---- 自绘表格 ----
    def _table_geom(self, pane):
        if pane["kind"] == "net":
            return TABLE_Y_NET, TABLE_H_NET
        return TABLE_Y_MACH, TABLE_H_MACH

    def _vis_rows(self, pane):
        ty, th = self._table_geom(pane)
        return max(1, (th - HEADER_H - 1) // ROW_H)

    def _clamp_scroll(self, pane):
        """刷新数据后保持滚动位置（clamp 到新范围）并同步滚动条。"""
        rows = pane["rows_view"]
        maxs = max(0, len(rows) - self._vis_rows(pane))
        if pane["scroll"] > maxs:
            pane["scroll"] = maxs
        if pane["scroll"] < 0:
            pane["scroll"] = 0
        si = SCROLLINFO(ctypes.sizeof(SCROLLINFO),
                        SIF_RANGE | SIF_POS | SIF_PAGE,
                        0, max(0, len(rows) - 1), self._vis_rows(pane), pane["scroll"], 0)
        SetScrollInfo(pane["hwnd"], SB_VERT, ctypes.byref(si), True)

    def _charw(self, hdc):
        """Consolas 等宽字符宽（浮点，右对齐按 charCount×charW 计算）。"""
        if not self._charw_val:
            old = gdi32.SelectObject(hdc, self.fonts["table"])
            sz = SIZE()
            GetTextExtentPoint32W(hdc, "0000", 4, ctypes.byref(sz))
            gdi32.SelectObject(hdc, old)
            self._charw_val = max(1.0, sz.cx / 4.0)
        return self._charw_val

    def _fit_text(self, hdc, text, maxw):
        """超宽截尾 '…'（按实际显示宽度测量，CJK 安全）。"""
        text = str(text)
        if maxw <= 4:
            return ""
        sz = SIZE()
        GetTextExtentPoint32W(hdc, text, len(text), ctypes.byref(sz))
        if sz.cx <= maxw:
            return text
        GetTextExtentPoint32W(hdc, "…", 1, ctypes.byref(sz))
        ellw = sz.cx
        lo, hi = 0, len(text)
        while lo < hi:
            mid = (lo + hi + 1) // 2
            GetTextExtentPoint32W(hdc, text[:mid], mid, ctypes.byref(sz))
            if sz.cx + ellw <= maxw:
                lo = mid
            else:
                hi = mid - 1
        return text[:lo] + "…"

    def _cell(self, key, r):
        """单元格文本（与自绘一致，供绘制与复制共用）。"""
        if key == "pid":
            return str(r["pid"])
        if key in ("down", "up"):
            if not getattr(self.conns, "etw", None):
                return "-"
            return fmt_rate_c(r.get(key, 0))
        if key in ("tdown", "tup"):
            if not getattr(self.conns, "etw", None):
                return "-"
            return fmt_bytes_c(r.get("total_down" if key == "tdown" else "total_up", 0))
        if key == "n":
            return str(r["n"])
        if key == "delta":
            d = r.get("delta", 0)
            return f"+{d}" if d > 0 else (str(d) if d < 0 else "·")
        if key == "flags":
            flags = []
            if not r.get("alive", True):
                flags.append("DEAD")
            if r.get("ext"):
                flags.append("EXT")
            if r.get("new"):
                flags.append("NEW")
            return " ".join(flags)
        if key == "mem":
            return fmt_bytes_c(r.get("mem", 0))
        if key == "mem_pct":
            v = r.get("mem_pct")
            if v is None:
                return "-"
            return f"{v:.1f}%" if v < 10 else f"{v:.0f}%"
        if key == "cpu":
            v = r.get("cpu")
            if v is None:
                return "-"
            return f"{v:.1f}" if v < 10 else f"{v:.0f}"
        if key in ("rate_r", "rate_w"):
            v = r.get(key)
            return "-" if v is None else fmt_rate_c(v)
        if key in ("io_rd", "io_wr"):
            v = r.get(key)
            return "-" if v is None else fmt_bytes_c(v)
        return ""

    def _cell_color(self, key, r):
        if key == "delta":
            d = r.get("delta", 0)
            return C_GREEN if d > 0 else (C_RED if d < 0 else C_FAINT)
        if key in ("mem_pct", "cpu"):
            v = r.get(key)
            if v is None:
                return C_SUB
            return C_RED if v >= 85 else (C_ORANGE if v >= 50 else C_SUB)
        return C_TEXT

    def _dead_boundary(self, pane):
        """静默分组：已退出行 ≥3 且成连续块（不与活跃行交错）返回 (边界行号, 条数)。"""
        if pane["kind"] != "net":
            return None
        rows = pane["rows_view"]
        dead = [i for i, r in enumerate(rows) if not r.get("alive", True)]
        if len(dead) < 3 or dead[0] == 0:
            return None
        if dead[-1] - dead[0] + 1 != len(dead):
            return None   # 交错，该帧不画
        return dead[0], len(dead)

    def _draw_cell(self, hdc, pane, r, key, cl, cr, y, q):
        if key == "name":
            hicon = self.get_proc_icon(r["pid"], r["name"])
            if hicon:
                DrawIconEx(hdc, cl + 2, y + 2, hicon, 16, 16, 0, None, DI_NORMAL)
            gdi32.SelectObject(hdc, self.fonts["table"])
            text = self._fit_text(hdc, str(r["name"]), cr - cl - 26)
            if q and q in text.lower():
                # 搜索命中高亮：三段绘制，命中段 BLU（按实测宽度定位，CJK 安全）
                i = text.lower().find(q)
                pre, hit, post = text[:i], text[i:i + len(q)], text[i + len(q):]
                x = cl + 22
                for seg, color in ((pre, C_TEXT), (hit, C_BLUE), (post, C_TEXT)):
                    if seg:
                        gdi32.SetTextColor(hdc, color)
                        gdi32.TextOutW(hdc, x, y + 3, seg, len(seg))
                        sz = SIZE()
                        GetTextExtentPoint32W(hdc, seg, len(seg), ctypes.byref(sz))
                        x += sz.cx
            else:
                gdi32.SetTextColor(hdc, C_TEXT)
                gdi32.TextOutW(hdc, cl + 22, y + 3, text, len(text))
            return
        if key == "ep":
            gdi32.SelectObject(hdc, self.fonts["table"])
            gdi32.SetTextColor(hdc, C_SUB)
            text = self._fit_text(hdc, str(r.get("ep", "-")), cr - cl - 8)
            gdi32.TextOutW(hdc, cl, y + 3, text, len(text))
            return
        text = self._cell(key, r)
        color = self._cell_color(key, r)
        gdi32.SelectObject(hdc, self.fonts["table"])
        gdi32.SetTextColor(hdc, color)
        x = int(cr - 8 - len(text) * self._charw(hdc))
        gdi32.TextOutW(hdc, x, y + 3, text, len(text))

    def _draw_empty(self, hdc, pane, tx, tw, rows_top, rows_h):
        """空态：采样中 / 搜索无结果，居中两行提示。"""
        q = pane["search_text"].strip()
        if pane.get("sampling"):
            main = "正在采样" + "." * (1 + int(time.time() * 1.5) % 3)
            sub = "窗口已弹出，数据就绪后自动刷新"
        elif q:
            main = f'无匹配 "{q}"'
            sub = "试试更短的关键词，或点击「全部」清除筛选"
        else:
            return
        cy = rows_top + max(0, rows_h // 2 - 20)
        gdi32.SelectObject(hdc, self.fonts["empty"])
        sz = SIZE()
        GetTextExtentPoint32W(hdc, main, len(main), ctypes.byref(sz))
        gdi32.SetTextColor(hdc, C_TEXT)
        gdi32.TextOutW(hdc, tx + (tw - sz.cx) // 2, cy, main, len(main))
        gdi32.SelectObject(hdc, self.fonts["note"])
        GetTextExtentPoint32W(hdc, sub, len(sub), ctypes.byref(sz))
        gdi32.SetTextColor(hdc, C_SUB)
        gdi32.TextOutW(hdc, tx + (tw - sz.cx) // 2, cy + 24, sub, len(sub))

    def _draw_table(self, hdc, pane, cols):
        """自绘表格：表头 + 斑马纹行 + 图标列 + hover/选中底色 + 静默分组线。"""
        tx, tw = TABLE_X, TABLE_W
        ty, th = self._table_geom(pane)
        rows = pane["rows_view"]
        vis = self._vis_rows(pane)
        # 表头：9px FAINT 灰字，底线下 1px GROUP
        gdi32.SelectObject(hdc, self.fonts["thead"])
        gdi32.SetTextColor(hdc, C_FAINT)
        x = tx
        for label, w, align, _key in cols:
            if align == "r":
                sz = SIZE()
                GetTextExtentPoint32W(hdc, label, len(label), ctypes.byref(sz))
                gdi32.TextOutW(hdc, x + w - 8 - sz.cx, ty + 2, label, len(label))
            else:
                gdi32.TextOutW(hdc, x, ty + 2, label, len(label))
            x += w
        user32.FillRect(hdc, ctypes.byref(self._rect(tx, ty + HEADER_H, tx + tw, ty + HEADER_H + 1)),
                        self.brushes["group"])
        rows_top = ty + HEADER_H + 1
        if not rows:
            self._draw_empty(hdc, pane, tx, tw, rows_top, th - HEADER_H - 1)
            return
        gdi32.SelectObject(hdc, self.fonts["table"])
        q = pane["search_text"].strip().lower()
        boundary = self._dead_boundary(pane)
        start = pane["scroll"]
        for vi in range(min(vis, len(rows) - start)):
            ri = start + vi
            y = rows_top + vi * ROW_H
            r = rows[ri]
            # 行底色：选中 > hover > 斑马纹
            if ri in pane["sel"]:
                user32.FillRect(hdc, ctypes.byref(self._rect(tx, y, tx + tw, y + ROW_H)),
                                self.brushes["sel"])
            elif ri == pane["hover_row"]:
                user32.FillRect(hdc, ctypes.byref(self._rect(tx, y, tx + tw, y + ROW_H)),
                                self.brushes["stroke"])
            elif vi & 1:
                user32.FillRect(hdc, ctypes.byref(self._rect(tx, y, tx + tw, y + ROW_H)),
                                self.brushes["card2"])
            # 静默分组线：活跃块与已退出块的边界
            if boundary is not None and ri == boundary[0]:
                user32.FillRect(hdc, ctypes.byref(self._rect(tx, y, tx + tw, y + 1)),
                                self.brushes["group"])
                tag = f"— 已退出进程 · {boundary[1]} 条 —"
                gdi32.SelectObject(hdc, self.fonts["note"])
                sz = SIZE()
                GetTextExtentPoint32W(hdc, tag, len(tag), ctypes.byref(sz))
                user32.FillRect(hdc, ctypes.byref(self._rect(tx + 4, y - 17, tx + 12 + sz.cx,
                                                             y)),
                                self.brushes["bg"])
                gdi32.SetTextColor(hdc, C_SUB)
                gdi32.TextOutW(hdc, tx + 8, y - 15, tag, len(tag))
                gdi32.SelectObject(hdc, self.fonts["table"])
            # 单元格
            x = tx
            for _label, w, _align, key in cols:
                self._draw_cell(hdc, pane, r, key, x, x + w, y, q)
                x += w

    def _hit_row(self, pane, y):
        """客户区 y -> 绝对行号（不可见/越界返回 -1）。"""
        ty, th = self._table_geom(pane)
        rows_top = ty + HEADER_H + 1
        vi = (y - rows_top) // ROW_H
        if vi < 0 or vi >= self._vis_rows(pane):
            return -1
        ri = pane["scroll"] + vi
        if ri >= len(pane["rows_view"]):
            return -1
        return ri

    def _row_rect(self, pane, ri):
        """绝对行号 -> 该行矩形（不可见返回 None）。"""
        ty, th = self._table_geom(pane)
        rows_top = ty + HEADER_H + 1
        vi = ri - pane["scroll"]
        if vi < 0 or vi >= self._vis_rows(pane):
            return None
        y = rows_top + vi * ROW_H
        return self._rect(TABLE_X, y, TABLE_X + TABLE_W, y + ROW_H)

    def copy_selection(self, pane):
        """Ctrl+C：选中行复制为制表符分隔文本（列名头行 + 数据行）。"""
        rows = pane["rows_view"]
        idxs = sorted(i for i in pane["sel"] if 0 <= i < len(rows))
        if not idxs:
            return
        cols = NET_COLS if pane["kind"] == "net" else MACH_COLS
        lines = ["\t".join(c[0] for c in cols)]
        for i in idxs:
            r = rows[i]
            cells = []
            for _label, _w, _align, key in cols:
                if key == "name":
                    cells.append(str(r["name"]))
                elif key == "ep":
                    cells.append(str(r.get("ep", "-")))
                else:
                    cells.append(self._cell(key, r))
            lines.append("\t".join(cells))
        text = "\r\n".join(lines) + "\r\n"
        buf = ctypes.create_unicode_buffer(text)
        nbytes = (len(text) + 1) * 2
        h = GlobalAlloc(GMEM_MOVEABLE, nbytes)
        if not h:
            return
        p = GlobalLock(h)
        if p:
            ctypes.memmove(ctypes.c_void_p(p), buf, nbytes)
            GlobalUnlock(h)
            if OpenClipboard(pane["hwnd"]):
                EmptyClipboard()
                SetClipboardData(CF_UNICODETEXT, ctypes.c_void_p(p.value if hasattr(p, "value") else p))
                CloseClipboard()
            else:
                GlobalFree(h)
        else:
            GlobalFree(h)

    def _resume_refresh(self, pane):
        """清除选中后立即恢复表格刷新。"""
        if pane["kind"] == "net":
            self.update_net_table(pane)
        else:
            self.update_machine_table(pane)
        user32.InvalidateRect(pane["hwnd"], None, False)

    def update_net_table(self, pane):
        """网络详情表格：筛选 + 排序后生成结构化行数据（自绘消费）。"""
        q = pane["search_text"].strip().lower()
        rows = [r for r in self.conns.rows
                if not q or q in r["name"].lower() or q in str(r["pid"])
                or q in r["ep"].lower()]
        if pane["filter_mode"] == "alive":
            rows = [r for r in rows if r["alive"]]
        elif pane["filter_mode"] == "dead":
            rows = [r for r in rows if not r["alive"]]
        if pane["sort_key"] == "name":
            rows.sort(key=lambda r: str(r["name"]).lower(), reverse=pane["sort_desc"])
        else:
            rows.sort(key=lambda r: r.get(pane["sort_key"], 0) or 0, reverse=pane["sort_desc"])
        pane["rows_view"] = rows
        pane["sampling"] = False
        pane["status_left"] = f"共 {len(self.conns.rows)} 行 · 筛选后 {len(rows)} 行"
        self._clamp_scroll(pane)

    def update_machine_table(self, pane):
        """机器详情表格：读后台线程快照，筛选排序后生成结构化行数据。"""
        if not self.proc.rows:
            # 首次打开：后台第一轮采样还没完，空态提示由 _draw_empty 每帧动态画
            pane["rows_view"] = []
            pane["sampling"] = True
            pane["status_left"] = ""
            self._clamp_scroll(pane)
            return
        pane["sampling"] = False
        q = pane["search_text"].strip().lower()
        rows = [r for r in self.proc.rows
                if not q or q in r["name"].lower() or q in str(r["pid"])]
        key = pane["sort_key"]
        if key == "name":
            rows.sort(key=lambda r: str(r["name"]).lower(), reverse=pane["sort_desc"])
        else:
            rows.sort(key=lambda r: r.get(key) or 0, reverse=pane["sort_desc"])
        pane["rows_view"] = rows
        pane["status_left"] = f"共 {self.proc.nproc} 行 · 筛选后 {len(rows)} 行"
        self._clamp_scroll(pane)

    def paint(self, hwnd):
        ps = PAINTSTRUCT()
        hdc = user32.BeginPaint(hwnd, ctypes.byref(ps))
        if hwnd == self.hwnd_bar:
            self.paint_bar(hdc, ps.rcPaint)
        else:
            pane = self.win2pane.get(hwnd)
            if pane:
                if pane["kind"] == "net":
                    self.paint_net_detail(hdc, ps.rcPaint, pane)
                else:
                    self.paint_machine_detail(hdc, ps.rcPaint, pane)
        user32.EndPaint(hwnd, ctypes.byref(ps))

    # ---- 菜单与状态 ----
    def show_menu(self, hwnd):
        menu = CreatePopupMenu()
        user32.AppendMenuW(menu, MF_STRING, ID_DETAIL, "显示/隐藏网络详情")
        user32.AppendMenuW(menu, MF_STRING, ID_DETAIL2, "显示/隐藏机器监视器")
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

    def on_command(self, cmd, pane_key=None):
        if cmd == ID_DETAIL:
            self.toggle_detail("net")
        elif cmd == ID_DETAIL2:
            self.toggle_detail("machine")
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
            self._table_changed("net")
        elif ID_SORT_BASE <= cmd < ID_SORT_BASE + max(len(NET_SORT_KEYS), len(MACH_SORT_KEYS)):
            kind = pane_key or "net"
            pane = self.panes[kind]
            keys = NET_SORT_KEYS if kind == "net" else MACH_SORT_KEYS
            if cmd - ID_SORT_BASE >= len(keys):
                return
            key = keys[cmd - ID_SORT_BASE][0]
            if key == pane["sort_key"]:
                pane["sort_desc"] = not pane["sort_desc"]
            else:
                pane["sort_key"], pane["sort_desc"] = key, True
            self.refresh_buttons(pane)
            self._table_changed(kind)
        elif ID_FILTER_BASE <= cmd < ID_FILTER_BASE + len(FILTER_MODES):
            pane = self.panes["net"]   # 只有网络窗有筛选按钮
            mode = FILTER_MODES[cmd - ID_FILTER_BASE][0]
            pane["filter_mode"] = None if pane["filter_mode"] == mode else mode
            self.refresh_buttons(pane)
            self._table_changed("net")
        elif cmd == ID_RESET:
            try:
                os.makedirs(os.path.dirname(ETW_RESET), exist_ok=True)
                with open(ETW_RESET, "w", encoding="utf-8") as f:
                    f.write("reset")
                self.conns.etw_status = "已请求重置累计（下一秒生效）"
            except Exception as e:
                self.conns.etw_status = f"重置失败: {type(e).__name__}"
            self._table_changed("net")
        elif ID_INTERVAL_BASE <= cmd < ID_INTERVAL_BASE + len(INTERVALS):
            v = INTERVALS[cmd - ID_INTERVAL_BASE]
            self.cfg["interval"] = v
            save_config(self.cfg)
            user32.KillTimer(self.hwnd_bar, 1)
            user32.SetTimer(self.hwnd_bar, 1, int(v * 1000), None)
            self.refresh()

    def _table_changed(self, kind):
        """表格状态（排序/筛选/ETW/搜索）变化后：清选中、重建 + 重绘所属窗口。"""
        pane = self.panes[kind]
        pane["sel"].clear()
        pane["hover_row"] = -1
        if kind == "net":
            self.update_net_table(pane)
        else:
            self.update_machine_table(pane)
        user32.InvalidateRect(pane["hwnd"], None, True)

    def open_detail(self, kind="net"):
        pane = self.panes[kind]
        if not pane["visible"]:
            # 先弹窗后填数：网络路径 ~0.3s、机器采样在后台（1s 内补上），
            # 保证双击到窗口出现之间没有任何秒级阻塞
            pane["visible"] = True
            user32.ShowWindow(pane["hwnd"], SW_SHOW)
            if kind == "net":
                self.conns.sample()
                self.update_net_table(pane)
            else:
                self.update_machine_table(pane)
                self._proc_wake.set()   # 立刻唤醒后台采样，不等轮询
        user32.SetForegroundWindow(pane["hwnd"])
        user32.InvalidateRect(pane["hwnd"], None, True)

    def toggle_detail(self, kind="net"):
        pane = self.panes[kind]
        if pane["visible"]:
            pane["visible"] = False
            user32.ShowWindow(pane["hwnd"], SW_HIDE)
        else:
            self.open_detail(kind)

    def quit(self):
        self._proc_stop.set()
        self._proc_wake.set()   # 让后台线程尽快看到停止标记
        if self.nid:
            shell32.Shell_NotifyIconW(NIM_DELETE, ctypes.byref(self.nid))
        # 正常退出时停掉两个采集器，不留孤儿提权进程
        stop_etw_collector()
        stop_machine_collector()
        for font in self.fonts.values():
            DeleteObject(font)
        for brush in self.brushes.values():
            DeleteObject(brush)
        for key, pen in self.pens.items():
            if key != "null":   # NULL_PEN 是 stock 对象，不删
                DeleteObject(pen)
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
            if self.embedded and user32.IsWindow(self.tray_hwnd) \
                    and user32.GetParent(self.hwnd_bar) == self.tray_hwnd:
                tr = RECT()
                user32.GetWindowRect(self.tray_hwnd, ctypes.byref(tr))
                x_screen, boundary = self._tray_layout(self.tray_hwnd, tr)
                if boundary != getattr(self, "bar_boundary", None):
                    # 托盘图标增减 ⇒ ^ 按钮移位 ⇒ 状态框自动让位
                    self.bar_boundary = boundary
                    y_rel = max(0, (tr.bottom - tr.top - BAR_H) // 2)
                    user32.MoveWindow(self.hwnd_bar, int(x_screen - tr.left),
                                      int(y_rel), BAR_W, BAR_H, True)
                    user32.InvalidateRect(self.hwnd_bar, None, True)
            elif self.embedded and (not user32.IsWindow(self.tray_hwnd)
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
        if msg == WM_DRAWITEM:
            if wparam:
                dis = DRAWITEMSTRUCT.from_address(int(lparam))
                self._draw_button(dis)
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
                self.open_detail("net")
            return 0
        if msg == WM_COMMAND:
            code, cid = (wparam >> 16) & 0xFFFF, wparam & 0xFFFF
            kind = self.ctl2pane.get(lparam)   # 消息来自哪个面板的子控件
            if code == EN_CHANGE and cid == ID_SEARCH and kind:
                pane = self.panes[kind]
                n = user32.GetWindowTextLengthW(pane["search"])
                buf = ctypes.create_unicode_buffer(n + 1)
                user32.GetWindowTextW(pane["search"], buf, n + 1)
                pane["search_text"] = buf.value
                self._table_changed(kind)
                return 0
            self.on_command(cid, kind)
            return 0
        if msg == WM_MOUSEMOVE:
            if self.dragging and hwnd == self.hwnd_bar:
                px = ctypes.c_short(lparam & 0xFFFF).value
                py = ctypes.c_short((lparam >> 16) & 0xFFFF).value
                r = RECT()
                user32.GetWindowRect(hwnd, ctypes.byref(r))
                user32.MoveWindow(hwnd, r.left + px - self.drag_pt.x,
                                  r.top + py - self.drag_pt.y,
                                  r.right - r.left, r.bottom - r.top, True)
                return 0
            if hwnd == self.hwnd_bar:
                # 任务栏框分区悬停：半区高亮 + 手型光标
                x = ctypes.c_short(lparam & 0xFFFF).value
                side = "net" if x < NET_SPLIT else "machine"
                if side != self.bar_hover:
                    self.bar_hover = side
                    user32.InvalidateRect(hwnd, ctypes.byref(self._rect(0, 0, NET_SPLIT, BAR_H)), False)
                    user32.InvalidateRect(hwnd, ctypes.byref(self._rect(NET_SPLIT + 1, 0, BAR_W, BAR_H)), False)
                tme = TRACKMOUSEEVENT(ctypes.sizeof(TRACKMOUSEEVENT), TME_LEAVE, hwnd, 0)
                TrackMouseEvent(ctypes.byref(tme))
                user32.SetCursor(self.hand_cursor)
                return 0
            pane = self.win2pane.get(hwnd)
            if pane:
                # 表格 hover 行：变化时只失效该行矩形
                y = ctypes.c_short((lparam >> 16) & 0xFFFF).value
                ri = self._hit_row(pane, y)
                if ri != pane["hover_row"]:
                    for old_ri in (pane["hover_row"], ri):
                        if old_ri >= 0:
                            rc = self._row_rect(pane, old_ri)
                            if rc:
                                user32.InvalidateRect(hwnd, ctypes.byref(rc), False)
                    pane["hover_row"] = ri
                tme = TRACKMOUSEEVENT(ctypes.sizeof(TRACKMOUSEEVENT), TME_LEAVE, hwnd, 0)
                TrackMouseEvent(ctypes.byref(tme))
                return 0
        if msg == WM_MOUSELEAVE:
            if hwnd == self.hwnd_bar:
                if self.bar_hover:
                    self.bar_hover = None
                    user32.InvalidateRect(hwnd, None, False)
                return 0
            pane = self.win2pane.get(hwnd)
            if pane and pane["hover_row"] >= 0:
                rc = self._row_rect(pane, pane["hover_row"])
                pane["hover_row"] = -1
                if rc:
                    user32.InvalidateRect(hwnd, ctypes.byref(rc), False)
            return 0
        if msg == WM_VSCROLL and hwnd in self.win2pane:
            pane = self.win2pane[hwnd]
            code = wparam & 0xFFFF
            vis = self._vis_rows(pane)
            maxs = max(0, len(pane["rows_view"]) - vis)
            pos = pane["scroll"]
            if code == SB_LINEUP:
                pos -= 1
            elif code == SB_LINEDOWN:
                pos += 1
            elif code == SB_PAGEUP:
                pos -= vis
            elif code == SB_PAGEDOWN:
                pos += vis
            elif code in (SB_THUMBPOSITION, SB_THUMBTRACK):
                pos = (wparam >> 16) & 0xFFFF
            elif code == SB_TOP:
                pos = 0
            elif code == SB_BOTTOM:
                pos = maxs
            pos = max(0, min(pos, maxs))
            if pos != pane["scroll"]:
                pane["scroll"] = pos
                self._clamp_scroll(pane)
                ty, th = self._table_geom(pane)
                user32.InvalidateRect(hwnd, ctypes.byref(self._rect(TABLE_X, ty, TABLE_X + TABLE_W, ty + th)), False)
            return 0
        if msg == WM_MOUSEWHEEL and hwnd in self.win2pane:
            pane = self.win2pane[hwnd]
            delta = ctypes.c_short((wparam >> 16) & 0xFFFF).value
            maxs = max(0, len(pane["rows_view"]) - self._vis_rows(pane))
            pos = max(0, min(pane["scroll"] - (3 if delta > 0 else -3), maxs))
            if pos != pane["scroll"]:
                pane["scroll"] = pos
                self._clamp_scroll(pane)
                ty, th = self._table_geom(pane)
                user32.InvalidateRect(hwnd, ctypes.byref(self._rect(TABLE_X, ty, TABLE_X + TABLE_W, ty + th)), False)
            return 0
        if msg == WM_LBUTTONDOWN and hwnd in self.win2pane:
            pane = self.win2pane[hwnd]
            SetFocus(hwnd)
            y = ctypes.c_short((lparam >> 16) & 0xFFFF).value
            ri = self._hit_row(pane, y)
            if ri < 0:
                if pane["sel"]:   # 点击空白清除选中并恢复刷新
                    pane["sel"].clear()
                    self._resume_refresh(pane)
                return 0
            if wparam & MK_CONTROL:   # Ctrl+点 = 切换多选
                if ri in pane["sel"]:
                    pane["sel"].discard(ri)
                else:
                    pane["sel"].add(ri)
            else:                     # 单点 = 单选（冻结重建）
                pane["sel"].clear()
                pane["sel"].add(ri)
            user32.InvalidateRect(hwnd, None, False)
            return 0
        if msg == WM_KEYDOWN and hwnd in self.win2pane:
            pane = self.win2pane[hwnd]
            if wparam == VK_ESCAPE and pane["sel"]:   # Esc 清选中
                pane["sel"].clear()
                self._resume_refresh(pane)
                return 0
            if wparam == 0x43 and (GetKeyState(VK_CONTROL) & 0x8000):
                self.copy_selection(pane)             # Ctrl+C 复制选中行
                return 0
        if msg in (WM_LBUTTONDBLCLK,) and hwnd == self.hwnd_bar:
            # 双击左半区弹网络详情，右半区弹机器详情（分隔线 NET_SPLIT）
            x = ctypes.c_short(lparam & 0xFFFF).value
            self.open_detail("net" if x < NET_SPLIT else "machine")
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
        if msg == WM_LBUTTONUP and hwnd == self.hwnd_bar:
            if self.dragging:
                self.dragging = False
                user32.ReleaseCapture()
                r = RECT()
                user32.GetWindowRect(hwnd, ctypes.byref(r))
                self.cfg["offset"] = [r.left, r.top]
                save_config(self.cfg)
            elif self.embedded:
                x = ctypes.c_short(lparam & 0xFFFF).value
                self.open_detail("net" if x < NET_SPLIT else "machine")
            return 0
        if msg == WM_CLOSE:
            pane = self.win2pane.get(hwnd)
            if pane:
                pane["visible"] = False
                user32.ShowWindow(hwnd, SW_HIDE)
                return 0
        if msg == WM_DESTROY and hwnd == self.hwnd_bar:
            user32.PostQuitMessage(0)
            return 0
        return DefWindowProcW(hwnd, msg, wparam, lparam)

    def refresh(self):
        self.monitor.sample()
        self.machine = read_machine_state()
        net = self.panes.get("net")
        mach = self.panes.get("machine")
        if net and net["visible"]:
            self.conns.sample()
            if not net["sel"]:   # 选中期间冻结表格重建（复制不被打断）
                self.update_net_table(net)
        if mach and mach["visible"] and not mach["sel"]:
            self.update_machine_table(mach)   # 只读后台线程的现成快照
        if self.nid:
            self.nid.uFlags = NIF_TIP
            self.nid.szTip = f"D {format_speed(self.monitor.down)}  U {format_speed(self.monitor.up)}"
            shell32.Shell_NotifyIconW(NIM_MODIFY, ctypes.byref(self.nid))
        user32.InvalidateRect(self.hwnd_bar, None, True)
        for pane in (net, mach):
            if pane and pane["visible"]:
                user32.InvalidateRect(pane["hwnd"], None, True)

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
