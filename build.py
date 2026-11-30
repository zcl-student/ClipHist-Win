# -*- coding: utf-8 -*-
"""用 Python 驱动 MinGW-w64 gcc 构建 64 位 ClipHist.exe

与原工程 build.py 的差别：
  - 工具链从 Dev-Cpp\\MinGW32（32 位）换成 E:\\mingw64（x86_64-w64-mingw32）
  - 加 -m64 明确出 64 位
  - 加 -static -static-libgcc，产物不依赖任何额外 DLL
  - manifest 的 processorArchitecture 由 X86 改为 *
"""
import os, sys, subprocess, struct, shutil

# GitHub Actions 的 Windows runner 默认用 cp1252 管道编码，中文 print 会抛
# UnicodeEncodeError。这里让不可编码字符降级为 "?"，真正的 UTF-8 日志由
# workflow 里的 PYTHONIOENCODING=utf-8 负责。
for _stream in (sys.stdout, sys.stderr):
    if hasattr(_stream, "reconfigure"):
        _stream.reconfigure(errors="replace")

def find_mingw():
    r"""按 MINGW_BIN → MINGW_HOME\bin → E:\mingw64\bin → PATH 的顺序找工具链。"""
    candidates = []
    env_bin = os.environ.get("MINGW_BIN")
    if env_bin:
        candidates.append(env_bin)
    env_home = os.environ.get("MINGW_HOME")
    if env_home:
        candidates.append(os.path.join(env_home, "bin"))
    candidates.append(r"E:\mingw64\bin")
    gcc_in_path = shutil.which("gcc")
    if gcc_in_path:
        candidates.append(os.path.dirname(gcc_in_path))

    for d in candidates:
        if not d:
            continue
        if all(os.path.exists(os.path.join(d, exe)) for exe in ("gcc.exe", "g++.exe", "windres.exe")):
            return d
    return None

MINGW = find_mingw()
if not MINGW:
    print("!! 找不到 MinGW-w64 工具链（gcc.exe / g++.exe / windres.exe）。")
    print("   请设置环境变量 MINGW_BIN 指向 bin 目录，例如：")
    print(r'   $env:MINGW_BIN = "C:\msys64\mingw64\bin"')
    print("   或把 gcc 加入 PATH。")
    sys.exit(1)

GCC     = os.path.join(MINGW, "gcc.exe")
GPP     = os.path.join(MINGW, "g++.exe")
WINDRES = os.path.join(MINGW, "windres.exe")

print("== toolchain ==")
print("MINGW_BIN:", MINGW)

ROOT    = os.path.dirname(os.path.abspath(__file__))
SRC     = os.path.join(ROOT, "src", "cliphist.c")
CXXSRC  = os.path.join(ROOT, "src", "dw_text.cpp")
RES_DIR = os.path.join(ROOT, "res")
RC      = os.path.join(RES_DIR, "app.rc")
DIST    = os.path.join(ROOT, "dist")
TMP     = os.path.join(ROOT, "build_tmp")
OUT     = os.path.join(DIST, "ClipHist.exe")

os.makedirs(TMP, exist_ok=True)
os.makedirs(DIST, exist_ok=True)

env = os.environ.copy()
env["PATH"] = MINGW + ";" + env.get("PATH", "")
env["TMP"] = env["TEMP"] = TMP

for exe in (GCC, GPP, WINDRES):
    if not os.path.exists(exe):
        print("!! 找不到:", exe); sys.exit(1)

res_o = os.path.join(TMP, "app_res.o")
print("== windres ==")
r = subprocess.run([WINDRES, "-i", RC, "-o", res_o],
                   env=env, cwd=RES_DIR, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
for name, data in (("stdout", r.stdout), ("stderr", r.stderr)):
    if data:
        print(name + ": " + data.decode("utf-8", "replace")[:4000])
print("windres exit =", r.returncode)
if r.returncode != 0:
    sys.exit(1)

CCOMMON = [
    "-m64", "-O2", "-Wall",
    "-DWINVER=0x0600", "-D_WIN32_WINNT=0x0600",
    "-finput-charset=UTF-8", "-fexec-charset=UTF-8",
    "-ffunction-sections", "-fdata-sections",
]
CFLAGS = CCOMMON + ["-std=gnu11", "-fno-asynchronous-unwind-tables"]
CXXFLAGS = CCOMMON + ["-std=c++17"]
LINKFLAGS = [
    "-m64", "-mwindows", "-s",
    "-static", "-static-libgcc", "-static-libstdc++",
    "-Wl,--gc-sections",
]
LIBS = ["-luser32", "-lgdi32", "-lshell32", "-ladvapi32",
        "-lcomctl32", "-lole32", "-lcomdlg32", "-lmsimg32", "-lgdiplus",
        "-ldwrite", "-luuid"]

c_o = os.path.join(TMP, "cliphist.o")
cxx_o = os.path.join(TMP, "dw_text.o")

print("== gcc (C) ==")
r = subprocess.run([GCC] + CFLAGS + ["-c", SRC, "-o", c_o],
                   env=env, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
for name, data in (("stdout", r.stdout), ("stderr", r.stderr)):
    if data:
        print(name + ": " + data.decode("utf-8", "replace")[:12000])
print("gcc exit =", r.returncode)
if r.returncode != 0:
    sys.exit(1)

print("== g++ (DirectWrite) ==")
r = subprocess.run([GPP] + CXXFLAGS + ["-c", CXXSRC, "-o", cxx_o],
                   env=env, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
for name, data in (("stdout", r.stdout), ("stderr", r.stderr)):
    if data:
        print(name + ": " + data.decode("utf-8", "replace")[:12000])
print("g++ exit =", r.returncode)
if r.returncode != 0:
    sys.exit(1)

print("== link ==")
r = subprocess.run([GPP] + LINKFLAGS + [c_o, cxx_o, res_o, "-o", OUT] + LIBS,
                   env=env, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
for name, data in (("stdout", r.stdout), ("stderr", r.stderr)):
    if data:
        print(name + ": " + data.decode("utf-8", "replace")[:12000])
print("link exit =", r.returncode)
if r.returncode != 0:
    sys.exit(1)

d = open(OUT, "rb").read()
pe = struct.unpack_from("<I", d, 0x3C)[0]
mach = struct.unpack_from("<H", d, pe + 4)[0]
magic = struct.unpack_from("<H", d, pe + 24)[0]
subsys = struct.unpack_from("<H", d, pe + 24 + 68)[0]
print("== 产物 ==")
print("路径     :", OUT)
print("Machine  : 0x%04X  %s" % (mach, {0x14C: "32 位 x86", 0x8664: "64 位 x64"}.get(mach, "?")))
print("OptMagic : 0x%04X  %s" % (magic, {0x10B: "PE32", 0x20B: "PE32+"}.get(magic, "?")))
print("Subsystem:", subsys, "(2 = GUI)")
print("体积     : %.1f KB" % (len(d) / 1024.0))
print("含 manifest XML :", b"<assembly" in d)
