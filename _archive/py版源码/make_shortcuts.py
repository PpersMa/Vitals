"""用 ctypes 直接调 IShellLinkW / IPersistFile 创建 .lnk（不依赖 WScript.Shell）。"""
import ctypes
import os
import sys
from ctypes import wintypes, POINTER, c_void_p, c_wchar_p, c_int

BASE = os.path.dirname(os.path.abspath(__file__))
# 优先用打包好的 exe（免 Python 环境）；dist 里没有时回退源码模式
EXE = os.path.join(BASE, "dist", "NetSpeedLite", "NetSpeedLite.exe")
if os.path.exists(EXE):
    TARGET, ARGS, WORKDIR, ICON = EXE, "", os.path.join(BASE, "dist", "NetSpeedLite"), \
        os.path.join(BASE, "dist", "NetSpeedLite", "app.ico")
else:
    PYW = r"C:\Python313\pythonw.exe"
    if not os.path.exists(PYW):
        PYW = r"C:\Windows\pyw.exe"
    TARGET, ARGS, WORKDIR, ICON = PYW, os.path.join(BASE, "netspeed_lite.py"), BASE, \
        os.path.join(BASE, "app.ico")


class GUID(ctypes.Structure):
    _fields_ = [("Data1", wintypes.DWORD), ("Data2", wintypes.WORD),
                ("Data3", wintypes.WORD), ("Data4", ctypes.c_ubyte * 8)]


def guid(text):
    p = text.strip("{}").split("-")
    g = GUID()
    g.Data1 = int(p[0], 16)
    g.Data2 = int(p[1], 16)
    g.Data3 = int(p[2], 16)
    for i, b in enumerate(bytes.fromhex(p[3] + p[4])):
        g.Data4[i] = b
    return g


CLSID_SHELL_LINK = guid("00021401-0000-0000-C000-000000000046")
IID_SHELL_LINK_W = guid("000214F9-0000-0000-C000-000000000046")
IID_PERSIST_FILE = guid("0000010B-0000-0000-C000-000000000046")

ole32 = ctypes.windll.ole32
ole32.CoInitialize(None)

HRESULT = ctypes.c_long


def vcall(obj, index, restype, argtypes, *args):
    vtbl = ctypes.cast(obj, POINTER(POINTER(c_void_p))).contents
    fn = ctypes.WINFUNCTYPE(restype, c_void_p, *argtypes)(vtbl[index])
    return fn(obj, *args)


def make_lnk(path, target, args, workdir, icon, desc):
    link = c_void_p()
    hr = ole32.CoCreateInstance(ctypes.byref(CLSID_SHELL_LINK), None, 1,
                                ctypes.byref(IID_SHELL_LINK_W), ctypes.byref(link))
    if hr != 0:
        raise OSError(f"CoCreateInstance failed: {hr:#x}")
    try:
        # IShellLinkW vtable after IUnknown(0-2)
        vcall(link, 7, HRESULT, [c_wchar_p], desc)            # SetDescription
        vcall(link, 9, HRESULT, [c_wchar_p], workdir)         # SetWorkingDirectory
        vcall(link, 11, HRESULT, [c_wchar_p], args)           # SetArguments
        vcall(link, 17, HRESULT, [c_wchar_p, c_int], icon, 0)  # SetIconLocation
        vcall(link, 20, HRESULT, [c_wchar_p], target)         # SetPath

        persist = c_void_p()
        hr = vcall(link, 0, HRESULT, [POINTER(GUID), POINTER(c_void_p)],
                   ctypes.byref(IID_PERSIST_FILE), ctypes.byref(persist))
        if hr != 0:
            raise OSError(f"QueryInterface IPersistFile failed: {hr:#x}")
        try:
            vcall(persist, 6, HRESULT, [c_wchar_p, wintypes.BOOL], path, True)  # Save
        finally:
            vcall(persist, 2, wintypes.ULONG, [])
    finally:
        vcall(link, 2, wintypes.ULONG, [])
    return path


def special_folder(csidl):
    buf = ctypes.create_unicode_buffer(260)
    shell32 = ctypes.windll.shell32
    shell32.SHGetFolderPathW(None, csidl, None, 0, buf)
    return buf.value


if __name__ == "__main__":
    desktop = special_folder(0)    # CSIDL_DESKTOP
    startup = special_folder(7)    # CSIDL_STARTUP
    for folder in (desktop, startup):
        out = os.path.join(folder, "NetSpeedLite.lnk")
        make_lnk(out, TARGET, ARGS, WORKDIR, ICON, "NetSpeed Lite")
        size = os.path.getsize(out)
        print(f"Created: {out} ({size} bytes) -> {TARGET}")
