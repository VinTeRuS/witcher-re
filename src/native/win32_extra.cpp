// Win32 imports (kernel32, user32, gdi32, winmm, ole32, ...) of witcher.exe and its recompiled DLLs that the shared
// host files do not provide. Functions for features the port lacks return the documented failure.
#include <SDL2/SDL.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

#include "win.h"

namespace native {

extern SDL_Window* g_sdl_window;
void ClientSize(int* w, int* h);  // user32.cpp

namespace {

#define F(name) void f_##name(Ctx* c)

// Stdcall import popping N dwords that returns V / fails with last error E.
template <int N, uint32_t V>
void Ret(Ctx* c) { Return(c, V, N); }
template <int N, uint32_t E, uint32_t V = 0>
void Fail(Ctx* c) {
    SetLastError(E);
    Return(c, V, N);
}
// HRESULT failure that clears the out pointer in argument I.
template <int N, int I, uint32_t HR>
void FailOut(Ctx* c) {
    if (Arg(c, I)) W32(Arg(c, I), 0);
    Return(c, HR, N);
}

constexpr uint32_t kBadFunction = 1, kFileNotFound = 2, kAccessDenied = 5, kBadHandle = 6, kNoMoreFiles = 18,
                   kBadParameter = 87, kNoMoreItems = 259, kPartialCopy = 299, kNoResourceType = 1813;
constexpr uint32_t kMainWindow = 0x00010010u;  // user32.cpp

// ---------------- kernel32: strings, numbers, time ----------------
F(lstrlenA) { Return(c, Arg(c, 0) ? uint32_t(strlen(Str(Arg(c, 0)))) : 0, 1); }
F(lstrcatA) {
    strcat(Str(Arg(c, 0)), Str(Arg(c, 1)));
    Return(c, Arg(c, 0), 2);
}
F(lstrcpyW) {
    uint32_t d = Arg(c, 0), s = Arg(c, 1), i = 0;
    uint16_t ch;
    do {
        ch = R16(s + 2 * i);
        W16(d + 2 * i++, ch);
    } while (ch);
    Return(c, d, 2);
}
F(MulDiv) {
    int64_t p = int64_t(int32_t(Arg(c, 0))) * int32_t(Arg(c, 1)), d = int32_t(Arg(c, 2));
    int64_t r = -1;
    if (d) {
        if (d < 0) p = -p, d = -d;
        r = (p + (p < 0 ? -d / 2 : d / 2)) / d;  // rounds half away from zero
        if (r < INT32_MIN || r > INT32_MAX) r = -1;
    }
    Return(c, uint32_t(r), 3);
}
F(FileTimeToDosDateTime) {
    uint64_t ft = R64(Arg(c, 0));
    time_t t = time_t(ft / 10000000ull) - 11644473600ll;
    struct tm tm;
    if (!gmtime_r(&t, &tm) || tm.tm_year < 80 || tm.tm_year > 207) {
        SetLastError(kBadParameter);
        Return(c, 0, 3);
        return;
    }
    W16(Arg(c, 1), uint16_t((tm.tm_year - 80) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday));
    W16(Arg(c, 2), uint16_t(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2));
    Return(c, 1, 3);
}

// ---------------- kernel32: files and directories ----------------
F(SetCurrentDirectoryW) {
    std::string dir = FullGuestPath(WideToUtf8(Arg(c, 0)).c_str());
    struct stat st;
    if (stat(HostPath(dir.c_str()).c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        SetLastError(kFileNotFound);
        Return(c, 0, 1);
        return;
    }
    SetGuestCurrentDir(dir);
    Return(c, 1, 1);
}
F(ExpandEnvironmentStringsW) {
    static const char* const vars[][2] = {
        {"SystemRoot", "C:\\Windows"}, {"windir", "C:\\Windows"}, {"SystemDrive", "C:"}, {"TEMP", "C:\\Temp"},
        {"TMP", "C:\\Temp"}, {"USERPROFILE", "C:\\Users\\Player"}, {"APPDATA", "C:\\Users\\Player\\AppData\\Roaming"},
        {"LOCALAPPDATA", "C:\\Users\\Player\\AppData\\Local"}, {"ProgramFiles", "C:\\Program Files"}};
    std::string s = WideToUtf8(Arg(c, 0)), out;
    for (size_t i = 0; i < s.size();) {
        size_t end = s[i] == '%' ? s.find('%', i + 1) : std::string::npos;
        const char* value = nullptr;
        if (end != std::string::npos) {
            std::string name = s.substr(i + 1, end - i - 1);
            for (auto& v : vars)
                if (strcasecmp(v[0], name.c_str()) == 0) value = v[1];
        }
        if (value) {
            out += value;
            i = end + 1;
        } else {
            out += s[i++];  // unknown variables stay as written
        }
    }
    uint32_t cap = Arg(c, 2), n = PutWideString(Arg(c, 1), cap, out);
    Return(c, n < cap ? n + 1 : n, 3);  // the size with the terminator
}
F(GetDiskFreeSpaceExW) {
    struct statvfs s;
    if (statvfs(g_game_dir, &s) != 0) {
        SetLastError(kFileNotFound);
        Return(c, 0, 4);
        return;
    }
    uint64_t avail = uint64_t(s.f_bavail) * s.f_frsize;
    if (Arg(c, 1)) W64(Arg(c, 1), avail);
    if (Arg(c, 2)) W64(Arg(c, 2), uint64_t(s.f_blocks) * s.f_frsize);
    if (Arg(c, 3)) W64(Arg(c, 3), avail);
    Return(c, 1, 4);
}
F(GetFileSizeEx) {
    struct stat st;
    int fd = FileDescriptor(Arg(c, 0));
    if (fd < 0 || fstat(fd, &st) != 0) {
        SetLastError(kBadHandle);
        Return(c, 0, 2);
        return;
    }
    W64(Arg(c, 1), uint64_t(st.st_size));
    Return(c, 1, 2);
}
F(GetShortPathNameW) {  // no 8.3 names: the long path is its own short path, as on a volume with them disabled
    std::string p = WideToUtf8(Arg(c, 0));
    struct stat st;
    if (stat(HostReadPath(p.c_str()).c_str(), &st) != 0) {
        SetLastError(kFileNotFound);
        Return(c, 0, 3);
        return;
    }
    Return(c, PutWideString(Arg(c, 1), Arg(c, 2), p), 3);
}

// ---- profile (.ini) files. Writes under C:\Game go to a copy in userdata (the install is never written); these
// functions read the copy once it exists.
// shortcut: CreateFile still sees the shipped file, and UTF-16 ini files are not decoded; redirect in CreateFileA
// if the game turns out to re-read a written ini through it.
std::mutex g_ini_mutex;

std::string IniPath(const std::string& name, bool write) {
    std::string full = FullGuestPath(name.c_str());
    if (strncasecmp(full.c_str(), "C:\\Game\\", 8) != 0 || strncasecmp(full.c_str(), "C:\\Game\\userdata\\", 17) == 0)
        return HostPath(full.c_str());
    std::string copy = HostPath(("C:\\Game\\userdata\\ini\\" + full.substr(8)).c_str());
    if (access(copy.c_str(), F_OK) == 0) return copy;
    if (!write) return HostPath(full.c_str());
    MakeDirs(copy.substr(0, copy.find_last_of('/')));
    if (FILE* in = fopen(HostPath(full.c_str()).c_str(), "rb")) {
        if (FILE* out = fopen(copy.c_str(), "wb")) {
            char buf[4096];
            for (size_t n; (n = fread(buf, 1, sizeof(buf), in)) > 0;) fwrite(buf, 1, n, out);
            fclose(out);
        }
        fclose(in);
    }
    return copy;
}

std::vector<std::string> ReadLines(const std::string& path) {
    std::vector<std::string> lines;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return lines;
    std::string line;
    for (int ch; (ch = fgetc(f)) != EOF;) {
        if (ch == '\n') {
            lines.push_back(line);
            line.clear();
        } else if (ch != '\r') {
            line += char(ch);
        }
    }
    if (!line.empty()) lines.push_back(line);
    fclose(f);
    return lines;
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
bool SectionName(const std::string& line, std::string* name) {
    std::string t = Trim(line);
    size_t end = t.find(']');
    if (t.empty() || t[0] != '[' || end == std::string::npos) return false;
    *name = Trim(t.substr(1, end - 1));
    return true;
}
bool KeyOf(const std::string& line, std::string* key, std::string* value) {
    size_t eq = line.find('=');
    std::string t = Trim(line);
    if (eq == std::string::npos || t[0] == ';') return false;
    *key = Trim(line.substr(0, eq));
    *value = Trim(line.substr(eq + 1));
    return true;
}

F(GetPrivateProfileStringA) {  // app, key, default, buffer, size, file
    uint32_t app = Arg(c, 0), key = Arg(c, 1), def = Arg(c, 2), buf = Arg(c, 3), size = Arg(c, 4);
    std::lock_guard<std::mutex> lock(g_ini_mutex);
    std::string result = def ? Str(def) : "", section, k, v;
    while (!result.empty() && result.back() == ' ') result.pop_back();
    std::string list;  // names, each with its terminator (app or key == NULL)
    bool in = false;
    for (const std::string& line : ReadLines(IniPath(Str(Arg(c, 5)), false))) {
        if (SectionName(line, &section)) {
            if (!app) list += section + '\0';
            in = app && strcasecmp(section.c_str(), Str(app)) == 0;
        } else if (in && KeyOf(line, &k, &v)) {
            if (!key) {
                list += k + '\0';
            } else if (strcasecmp(k.c_str(), Str(key)) == 0) {
                if (v.size() >= 2 && (v[0] == '"' || v[0] == '\'') && v.back() == v[0]) v = v.substr(1, v.size() - 2);
                result = v;
                break;
            }
        }
    }
    const bool multi = !app || !key;
    if (multi && !list.empty()) result = list;
    uint32_t n = 0;
    if (buf && size) {
        const uint32_t reserve = multi ? 2 : 1;
        n = size >= reserve ? std::min(uint32_t(result.size()), size - reserve + (multi && result.size() < size)) : 0;
        memcpy(Str(buf), result.data(), n);
        Str(buf)[n] = 0;
        if (multi && n + 1 < size) Str(buf)[n + 1] = 0;
    }
    Return(c, n, 6);
}

// UTF-16 -> the ANSI code page (Latin-1 subset, as MultiByteToWideChar in kernel32.cpp).
std::string Ansi(uint32_t a) {
    std::string s;
    for (; a && R16(a); a += 2) s += R16(a) < 0x100 ? char(R16(a)) : '?';
    return s;
}

F(WritePrivateProfileStringW) {  // app, key, value, file
    uint32_t app = Arg(c, 0), key = Arg(c, 1), value = Arg(c, 2);
    if (!app) {  // flush request
        Return(c, 1, 4);
        return;
    }
    std::lock_guard<std::mutex> lock(g_ini_mutex);
    const std::string path = IniPath(WideToUtf8(Arg(c, 3)), true), sec = Ansi(app), name = Ansi(key);
    std::vector<std::string> lines = ReadLines(path);
    std::string section, k, v;
    size_t begin = 0;
    while (begin < lines.size() && !(SectionName(lines[begin], &section) && strcasecmp(section.c_str(), sec.c_str()) == 0))
        ++begin;
    size_t end = begin < lines.size() ? begin + 1 : begin;
    while (end < lines.size() && !SectionName(lines[end], &section)) ++end;
    if (!key) {
        lines.erase(lines.begin() + long(begin), lines.begin() + long(end));
    } else {
        size_t at = begin + 1;
        while (at < end && !(KeyOf(lines[at], &k, &v) && strcasecmp(k.c_str(), name.c_str()) == 0)) ++at;
        if (at < end) {
            if (value) lines[at] = name + "=" + Ansi(value);
            else lines.erase(lines.begin() + long(at));
        } else if (value) {
            if (begin == lines.size()) {
                lines.push_back("[" + sec + "]");
                end = lines.size();
            }
            while (end > begin + 1 && Trim(lines[end - 1]).empty()) --end;
            lines.insert(lines.begin() + long(end), name + "=" + Ansi(value));
        }
    }
    // Through a temporary file: a failed write must not destroy the settings.
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    bool ok = f != nullptr;
    if (f) {
        for (const std::string& line : lines) ok &= fprintf(f, "%s\r\n", line.c_str()) >= 0;
        ok &= fclose(f) == 0;
    }
    ok = ok && rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) SetLastError(kAccessDenied);
    Return(c, ok, 4);
}
F(GetProfileStringA) {  // win.ini does not exist: the default
    uint32_t def = Arg(c, 2), buf = Arg(c, 3), size = Arg(c, 4), n = 0;
    if (buf && size) {
        n = def ? std::min(uint32_t(strlen(Str(def))), size - 1) : 0;
        if (n) memcpy(Str(buf), Str(def), n);
        Str(buf)[n] = 0;
    }
    Return(c, n, 5);
}

// ---------------- kernel32: processes and heaps ----------------
F(GetProcessId) { Return(c, Arg(c, 0) == kCurrentProcess ? 0x1000 : 0, 1); }
F(GetExitCodeProcess) {  // the only process handle is the current one
    bool self = Arg(c, 0) == kCurrentProcess;
    if (self) W32(Arg(c, 1), 259);  // STILL_ACTIVE
    else SetLastError(kBadHandle);
    Return(c, self, 2);
}
F(CreateProcessA) {
    Log("CreateProcessA(%s): refused", Arg(c, 0) ? Str(Arg(c, 0)) : Arg(c, 1) ? Str(Arg(c, 1)) : "");
    SetLastError(kAccessDenied);
    Return(c, 0, 10);
}
F(CreateProcessW) {
    Log("CreateProcessW(%s): refused", WideToUtf8(Arg(c, 0) ? Arg(c, 0) : Arg(c, 1)).c_str());
    SetLastError(kAccessDenied);
    Return(c, 0, 10);
}
F(LocalSize) { Return(c, Arg(c, 0) ? HeapSize(Arg(c, 0)) : 0, 1); }
F(GetProcessHeaps) {
    if (Arg(c, 0) && Arg(c, 1)) W32(Arg(c, 1), 0x00ee0000u);  // GetProcessHeap (kernel32.cpp)
    Return(c, 1, 2);
}
F(DebugBreak) {  // no debugger: continue instead of dying
    Log("DebugBreak from %08x", R32(c->esp));
    Return(c, 0);
}
F(FatalAppExitA) {
    Log("FatalAppExit: %s", Arg(c, 1) ? Str(Arg(c, 1)) : "");
    _exit(1);
}

// ---------------- shell32 / shlwapi ----------------
F(SHGetFolderPathAndSubDirW) {  // hwnd, csidl, token, flags, subdir, path
    uint32_t csidl = Arg(c, 1), sub = Arg(c, 4), out = Arg(c, 5);
    const char* folder = ShellFolder(csidl & 0xff);
    if (!folder || !out) {
        Log("SHGetFolderPathAndSubDirW(csidl %04x): unknown folder", csidl);
        Return(c, 0x80070057u, 6);  // E_INVALIDARG
        return;
    }
    std::string path = folder;
    if (sub && R16(sub)) path += "\\" + WideToUtf8(sub);
    std::string host = HostPath(path.c_str());
    if (csidl & 0x8000) MakeDirs(host);  // CSIDL_FLAG_CREATE
    struct stat st;
    if (stat(HostReadPath(path.c_str()).c_str(), &st) != 0) {
        Return(c, 0x80070003u, 6);  // ERROR_PATH_NOT_FOUND
        return;
    }
    PutWideString(out, 260, path);
    Return(c, 0, 6);
}
F(PathFileExistsW) {
    struct stat st;
    bool ok = Arg(c, 0) && stat(HostReadPath(WideToUtf8(Arg(c, 0)).c_str()).c_str(), &st) == 0;
    if (!ok) SetLastError(kFileNotFound);
    Return(c, ok, 1);
}

// ---------------- user32: one screen, one SDL window ----------------
struct Mode {
    int w, h;
};
std::vector<Mode> Modes() {
    int w, h;
    ClientSize(&w, &h);
    std::vector<Mode> modes;
    for (Mode m : {Mode{800, 600}, {1024, 768}, {1280, 720}, {1280, 800}, {1280, 1024}, {1440, 900}, {1600, 900},
                   {1680, 1050}, {1920, 1080}, {2560, 1440}})
        if (m.w <= w && m.h <= h && (m.w != w || m.h != h)) modes.push_back(m);
    modes.push_back({w, h});
    return modes;
}
F(EnumDisplaySettingsA) {  // device, mode number, DEVMODEA (156 bytes)
    uint32_t index = Arg(c, 1), dm = Arg(c, 2);
    std::vector<Mode> modes = Modes();
    Mode m;
    uint32_t bpp = 32;
    if (index >= 0xfffffffeu) {  // ENUM_CURRENT_SETTINGS / ENUM_REGISTRY_SETTINGS
        m = modes.back();
    } else if (index < 2 * modes.size()) {
        m = modes[index % modes.size()];
        if (index < modes.size()) bpp = 16;
    } else {
        Return(c, 0, 3);
        return;
    }
    memset(Ptr<void>(dm), 0, 124);
    strcpy(Str(dm), "\\\\.\\DISPLAY1");
    W16(dm + 32, 0x401);
    W16(dm + 36, 156);
    W32(dm + 40, 0x007c0000u);  // BITSPERPEL | PELSWIDTH | PELSHEIGHT | DISPLAYFLAGS | DISPLAYFREQUENCY
    W32(dm + 104, bpp);
    W32(dm + 108, uint32_t(m.w));
    W32(dm + 112, uint32_t(m.h));
    W32(dm + 120, 60);
    Return(c, 1, 3);
}
// The desktop mode never changes (the window is scaled at present), so every request succeeds.
F(ChangeDisplaySettingsA) { Return(c, 0, 2); }  // DISP_CHANGE_SUCCESSFUL
F(ClipCursor) {
    SDL_SetWindowGrab(g_sdl_window, Arg(c, 0) ? SDL_TRUE : SDL_FALSE);
    Return(c, 1, 1);
}
F(SetForegroundWindow) { Return(c, Arg(c, 0) == kMainWindow, 1); }
F(IsWindow) { Return(c, (Arg(c, 0) & 0xffff0000u) == 0x00010000u, 1); }  // user32.cpp's handle range
F(GetTopWindow) { Return(c, Arg(c, 0) ? 0 : kMainWindow, 1); }
F(GetWindowInfo) {  // WINDOWINFO (60 bytes): cbSize, rcWindow, rcClient, style, exstyle, status, ...
    uint32_t wi = Arg(c, 1);
    if (!wi) {
        Return(c, 0, 2);
        return;
    }
    int w, h;
    ClientSize(&w, &h);
    memset(Ptr<uint8_t>(wi) + 4, 0, 56);
    for (uint32_t rect : {wi + 4, wi + 20}) {
        W32(rect + 8, uint32_t(w));
        W32(rect + 12, uint32_t(h));
    }
    W32(wi + 36, 0x90000000u);  // WS_POPUP | WS_VISIBLE
    W32(wi + 44, 1);            // WS_ACTIVECAPTION
    Return(c, 1, 2);
}
F(OffsetRect) {
    uint32_t r = Arg(c, 0);
    for (int i = 0; i < 4; ++i) W32(r + 4 * i, R32(r + 4 * i) + Arg(c, 1 + (i & 1)));
    Return(c, 1, 3);
}
F(EqualRect) { Return(c, memcmp(Ptr<void>(Arg(c, 0)), Ptr<void>(Arg(c, 1)), 16) == 0, 2); }

// ---------------- ole32 ----------------
F(CoTaskMemAlloc) { Return(c, HeapAlloc(Arg(c, 0)), 1); }
F(CoTaskMemFree) {
    if (Arg(c, 0)) HeapFree(Arg(c, 0));
    Return(c, 0, 1);
}
F(StringFromCLSID) {  // also StringFromIID
    uint32_t g = Arg(c, 0);
    char s[40];
    snprintf(s, sizeof(s), "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", R32(g), R16(g + 4), R16(g + 6),
             R8(g + 8), R8(g + 9), R8(g + 10), R8(g + 11), R8(g + 12), R8(g + 13), R8(g + 14), R8(g + 15));
    uint32_t w = HeapAlloc(78);
    PutWideString(w, 39, s);
    W32(Arg(c, 1), w);
    Return(c, 0, 2);
}
F(CLSIDFromProgID) {
    memset(Ptr<void>(Arg(c, 1)), 0, 16);
    Return(c, 0x800401f3u, 2);  // CO_E_CLASSSTRING
}
// Class factories may be registered; no other process will ever ask for them.
F(CoRegisterClassObject) {
    W32(Arg(c, 4), 1);
    Return(c, 0, 5);
}

// ---------------- oleaut32: BSTR, VARIANT, SAFEARRAY, DATE ----------------
// BSTR: byte length, UTF-16 units, terminator; the pointer is to the units.
uint32_t Bstr(uint32_t src, uint32_t units) {
    uint32_t b = HeapAlloc(4 + 2 * units + 2);
    W32(b, 2 * units);
    if (src) memcpy(Ptr<void>(b + 4), Ptr<void>(src), 2 * units);
    else memset(Ptr<void>(b + 4), 0, 2 * units);
    W16(b + 4 + 2 * units, 0);
    return b + 4;
}
void FreeBstr(uint32_t s) {
    if (s) HeapFree(s - 4);
}
uint32_t CopyBstr(uint32_t s) { return s ? Bstr(s, R32(s - 4) / 2) : 0; }
F(SysAllocString) {
    uint32_t s = Arg(c, 0), n = 0;
    if (s)
        while (R16(s + 2 * n)) ++n;
    Return(c, s ? Bstr(s, n) : 0, 1);
}
F(SysAllocStringLen) { Return(c, Bstr(Arg(c, 0), Arg(c, 1)), 2); }
F(SysStringLen) { Return(c, Arg(c, 0) ? R32(Arg(c, 0) - 4) / 2 : 0, 1); }
F(SysFreeString) {
    FreeBstr(Arg(c, 0));
    Return(c, 0, 1);
}

constexpr uint16_t kVtBstr = 8, kVtDispatch = 9, kVtVariant = 12, kVtUnknown = 13, kVtArray = 0x2000,
                   kVtByRef = 0x4000;
uint32_t VtSize(uint16_t vt) {
    switch (vt) {
        case 16: case 17: return 1;                              // I1, UI1
        case 2: case 11: case 18: return 2;                      // I2, BOOL, UI2
        case 3: case 4: case 8: case 9: case 10: case 13: case 19: case 22: case 23: return 4;
        case 5: case 6: case 7: case 20: case 21: return 8;      // R8, CY, DATE, I8, UI8
        case 12: case 14: return 16;                             // VARIANT, DECIMAL
    }
    return 0;
}
void Method(uint32_t obj, int index) {  // IUnknown::AddRef (1) / Release (2)
    if (obj) GuestCall(R32(R32(obj) + 4 * index), {obj});
}

// SAFEARRAY: cDims, fFeatures (16), cbElements, cLocks, pvData, {cElements, lLbound}[cDims] rightmost first; the
// element VARTYPE sits in the dword before it (FADF_HAVEVARTYPE).
uint32_t ArrayCount(uint32_t sa) {
    uint32_t n = 1;
    for (uint32_t i = 0; i < R16(sa); ++i) n *= R32(sa + 16 + 8 * i);
    return n;
}
void DestroyArray(uint32_t sa);
uint32_t CopyArray(uint32_t sa);
void ClearVariant(uint32_t v) {
    uint16_t vt = R16(v);
    if (!(vt & kVtByRef)) {
        if (vt & kVtArray) DestroyArray(R32(v + 8));
        else if (vt == kVtBstr) FreeBstr(R32(v + 8));
        else if (vt == kVtDispatch || vt == kVtUnknown) Method(R32(v + 8), 2);
    }
    W16(v, 0);  // VT_EMPTY
}
void CopyVariant(uint32_t dst, uint32_t src) {  // dst holds nothing
    memcpy(Ptr<void>(dst), Ptr<void>(src), 16);
    uint16_t vt = R16(src);
    if (vt & kVtByRef) return;
    if (vt & kVtArray) W32(dst + 8, CopyArray(R32(src + 8)));
    else if (vt == kVtBstr) W32(dst + 8, CopyBstr(R32(src + 8)));
    else if (vt == kVtDispatch || vt == kVtUnknown) Method(R32(src + 8), 1);
}
// One element of type vt, from guest memory to guest memory that holds nothing.
void CopyElement(uint32_t dst, uint32_t src, uint16_t vt, uint32_t size) {
    if (vt == kVtVariant) {
        CopyVariant(dst, src);
        return;
    }
    memcpy(Ptr<void>(dst), Ptr<void>(src), size);
    if (vt == kVtBstr) W32(dst, CopyBstr(R32(src)));
    else if (vt == kVtDispatch || vt == kVtUnknown) Method(R32(src), 1);
}
void ClearElement(uint32_t p, uint16_t vt) {
    if (vt == kVtVariant) ClearVariant(p);
    else if (vt == kVtBstr) FreeBstr(R32(p));
    else if (vt == kVtDispatch || vt == kVtUnknown) Method(R32(p), 2);
}
uint32_t NewArray(uint16_t vt, uint32_t dims, const uint32_t* bounds /* {count, lbound} rightmost first */) {
    uint32_t size = VtSize(vt);
    if (!size || !dims || dims > 32) return 0;
    uint64_t count = 1;
    for (uint32_t i = 0; i < dims; ++i) count *= bounds[2 * i];
    if (count * size > 0x10000000u) return 0;
    uint32_t block = HeapAlloc(4 + 16 + 8 * dims), data = HeapAlloc(uint32_t(count * size) + 1);
    if (!block || !data) return 0;
    memset(Ptr<void>(data), 0, size_t(count * size));
    uint32_t sa = block + 4;
    W32(block, vt);
    W16(sa, uint16_t(dims));
    W16(sa + 2, 0x80);
    W32(sa + 4, size);
    W32(sa + 8, 0);
    W32(sa + 12, data);
    for (uint32_t i = 0; i < 2 * dims; ++i) W32(sa + 16 + 4 * i, bounds[i]);
    return sa;
}
void DestroyArray(uint32_t sa) {
    if (!sa) return;
    uint16_t vt = uint16_t(R32(sa - 4));
    for (uint32_t i = 0, n = ArrayCount(sa); i < n; ++i) ClearElement(R32(sa + 12) + i * R32(sa + 4), vt);
    HeapFree(R32(sa + 12));
    HeapFree(sa - 4);
}
uint32_t CopyArray(uint32_t sa) {
    if (!sa) return 0;
    uint16_t vt = uint16_t(R32(sa - 4));
    std::vector<uint32_t> bounds;
    for (uint32_t i = 0; i < 2u * R16(sa); ++i) bounds.push_back(R32(sa + 16 + 4 * i));
    uint32_t r = NewArray(vt, R16(sa), bounds.data()), size = R32(sa + 4);
    for (uint32_t i = 0, n = r ? ArrayCount(sa) : 0; i < n; ++i)
        CopyElement(R32(r + 12) + i * size, R32(sa + 12) + i * size, vt, size);
    return r;
}
// Address of the element at indices[] (leftmost dimension first, it varies fastest); 0 when out of bounds.
uint32_t Element(uint32_t sa, uint32_t indices) {
    uint32_t dims = R16(sa), offset = 0, stride = 1;
    for (uint32_t k = 0; k < dims; ++k) {
        uint32_t bound = sa + 16 + 8 * (dims - 1 - k), i = R32(indices + 4 * k) - R32(bound + 4);
        if (i >= R32(bound)) return 0;
        offset += i * stride;
        stride *= R32(bound);
    }
    return R32(sa + 12) + offset * R32(sa + 4);
}
F(SafeArrayCreate) {  // vt, cDims, rgsabound (leftmost first)
    uint32_t dims = Arg(c, 1), in = Arg(c, 2);
    std::vector<uint32_t> bounds;
    for (uint32_t i = dims <= 32 ? dims : 0; i-- > 0;) {
        bounds.push_back(R32(in + 8 * i));
        bounds.push_back(R32(in + 8 * i + 4));
    }
    Return(c, bounds.empty() ? 0 : NewArray(uint16_t(Arg(c, 0)), dims, bounds.data()), 3);
}
F(SafeArrayCreateVector) {  // vt, lLbound, cElements
    uint32_t bounds[2] = {Arg(c, 2), Arg(c, 1)};
    Return(c, NewArray(uint16_t(Arg(c, 0)), 1, bounds), 3);
}
constexpr uint32_t kBadIndex = 0x8002000bu, kInvalidArg = 0x80070057u;
F(SafeArrayDestroy) {
    uint32_t sa = Arg(c, 0);
    if (sa && R32(sa + 8)) {
        Return(c, 0x8002000du, 1);  // DISP_E_ARRAYISLOCKED
        return;
    }
    DestroyArray(sa);
    Return(c, 0, 1);
}
F(SafeArrayGetDim) { Return(c, Arg(c, 0) ? R16(Arg(c, 0)) : 0, 1); }
F(SafeArrayAccessData) {
    uint32_t sa = Arg(c, 0);
    if (!sa || !Arg(c, 1)) {
        Return(c, kInvalidArg, 2);
        return;
    }
    W32(sa + 8, R32(sa + 8) + 1);
    W32(Arg(c, 1), R32(sa + 12));
    Return(c, 0, 2);
}
F(SafeArrayUnaccessData) {
    uint32_t sa = Arg(c, 0);
    if (!sa || !R32(sa + 8)) {
        Return(c, 0x8000ffffu, 1);  // E_UNEXPECTED
        return;
    }
    W32(sa + 8, R32(sa + 8) - 1);
    Return(c, 0, 1);
}
F(SafeArrayGetElement) {
    uint32_t sa = Arg(c, 0), out = Arg(c, 2);
    uint32_t p = sa && out ? Element(sa, Arg(c, 1)) : 0;
    if (p) CopyElement(out, p, uint16_t(R32(sa - 4)), R32(sa + 4));
    Return(c, p ? 0 : sa && out ? kBadIndex : kInvalidArg, 3);
}
F(SafeArrayPutElement) {  // for BSTR and interfaces the third argument is the value itself
    uint32_t sa = Arg(c, 0);
    uint32_t p = sa ? Element(sa, Arg(c, 1)) : 0;
    if (!p) {
        Return(c, sa ? kBadIndex : kInvalidArg, 3);
        return;
    }
    uint16_t vt = uint16_t(R32(sa - 4));
    ClearElement(p, vt);
    bool by_value = vt == kVtBstr || vt == kVtDispatch || vt == kVtUnknown;
    CopyElement(p, by_value ? c->esp + 12 : Arg(c, 2), vt, R32(sa + 4));
    Return(c, 0, 3);
}
F(VariantInit) {
    W16(Arg(c, 0), 0);
    Return(c, 0, 1);
}
F(VariantClear) {
    ClearVariant(Arg(c, 0));
    Return(c, 0, 1);
}
F(VariantCopy) {
    uint32_t dst = Arg(c, 0), src = Arg(c, 1);
    if (dst != src) {
        ClearVariant(dst);
        CopyVariant(dst, src);
    }
    Return(c, 0, 2);
}
F(VariantCopyInd) {
    uint32_t dst = Arg(c, 0), src = Arg(c, 1);
    uint16_t vt = R16(src), base = vt & ~kVtByRef;
    uint32_t tmp = HeapAlloc(16), hr = 0;  // dst may be src
    memset(Ptr<void>(tmp), 0, 16);
    if (!(vt & kVtByRef)) {
        CopyVariant(tmp, src);
    } else if (base == kVtVariant) {
        CopyVariant(tmp, R32(src + 8));
    } else if (base & kVtArray) {
        W16(tmp, base);
        W32(tmp + 8, CopyArray(R32(R32(src + 8))));
    } else if (base == 14) {  // DECIMAL fills the whole VARIANT
        memcpy(Ptr<void>(tmp), Ptr<void>(R32(src + 8)), 16);
        W16(tmp, base);
    } else if (VtSize(base)) {
        W16(tmp, base);
        CopyElement(tmp + 8, R32(src + 8), base, VtSize(base));
    } else {
        hr = kInvalidArg;
    }
    if (!hr) {
        ClearVariant(dst);
        memcpy(Ptr<void>(dst), Ptr<void>(tmp), 16);
    }
    HeapFree(tmp);
    Return(c, hr, 2);
}

// DATE: days since 1899-12-30.
F(SystemTimeToVariantTime) {  // SYSTEMTIME*, DOUBLE*
    uint32_t st = Arg(c, 0);
    struct tm t = {};
    t.tm_year = R16(st) - 1900;
    t.tm_mon = R16(st + 2) - 1;
    t.tm_mday = R16(st + 6);
    t.tm_hour = R16(st + 8);
    t.tm_min = R16(st + 10);
    t.tm_sec = R16(st + 12);
    bool ok = t.tm_mon >= 0 && t.tm_mon < 12 && t.tm_mday >= 1 && t.tm_mday <= 31;
    if (ok) {
        double d = double(timegm(&t)) / 86400.0 + 25569.0, v = d;
        if (d < 0) v = std::floor(d) - (d - std::floor(d));  // negative dates: the fraction counts forward
        memcpy(Ptr<void>(Arg(c, 1)), &v, 8);
    }
    Return(c, ok, 2);
}
F(VariantTimeToSystemTime) {  // DOUBLE (2 dwords), SYSTEMTIME*
    double v = ArgD(c, 0);
    uint32_t st = Arg(c, 2);
    bool ok = v > -657435.0 && v < 2958466.0;
    if (ok) {
        double whole = std::trunc(v), days = whole + std::fabs(v - whole);
        time_t secs = time_t(std::llround((days - 25569.0) * 86400.0));
        struct tm t;
        gmtime_r(&secs, &t);
        const int fields[8] = {t.tm_year + 1900, t.tm_mon + 1, t.tm_wday, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, 0};
        for (int i = 0; i < 8; ++i) W16(st + 2 * i, uint16_t(fields[i]));
    }
    Return(c, ok, 3);
}
F(DispGetIDsOfNames) {  // typeinfo, names, count, ids: no type libraries exist
    for (uint32_t i = 0; i < Arg(c, 2); ++i) W32(Arg(c, 3) + 4 * i, 0xffffffffu);
    Return(c, 0x80020006u, 4);  // DISP_E_UNKNOWNNAME
}

#undef F

#define E(dll, name) {dll, #name, f_##name}
constexpr uint32_t kBadDevice = 2, kBadMm = 5, kNoDriver = 6;  // MMSYSERR_*
constexpr uint32_t kSocketError = 0xffffffffu, kInvalid = 0xffffffffu;
const ImportDef kWin32Extra[] = {
    // ---- kernel32
    {"kernel32.dll", "lstrlenA", f_lstrlenA}, {"kernel32.dll", "lstrcatA", f_lstrcatA},
    {"kernel32.dll", "lstrcpyW", f_lstrcpyW}, {"kernel32.dll", "MulDiv", f_MulDiv},
    {"kernel32.dll", "FileTimeToDosDateTime", f_FileTimeToDosDateTime},
    {"kernel32.dll", "IsDBCSLeadByteEx", Ret<2, 0>},  // code page 1252 (GetACP)
    {"kernel32.dll", "SetCurrentDirectoryW", f_SetCurrentDirectoryW},
    {"kernel32.dll", "ExpandEnvironmentStringsW", f_ExpandEnvironmentStringsW},
    {"kernel32.dll", "GetDiskFreeSpaceExW", f_GetDiskFreeSpaceExW}, {"kernel32.dll", "GetFileSizeEx", f_GetFileSizeEx},
    {"kernel32.dll", "GetShortPathNameW", f_GetShortPathNameW},
    {"kernel32.dll", "GetPrivateProfileStringA", f_GetPrivateProfileStringA},
    {"kernel32.dll", "WritePrivateProfileStringW", f_WritePrivateProfileStringW},
    {"kernel32.dll", "GetProfileStringA", f_GetProfileStringA},
    {"kernel32.dll", "GetProcessId", f_GetProcessId}, {"kernel32.dll", "GetExitCodeProcess", f_GetExitCodeProcess},
    {"kernel32.dll", "CreateProcessA", f_CreateProcessA}, {"kernel32.dll", "CreateProcessW", f_CreateProcessW},
    {"kernel32.dll", "OpenMutexA", Fail<3, kFileNotFound>},  // no other instance
    {"kernel32.dll", "VirtualAllocEx", Fail<5, kAccessDenied>}, {"kernel32.dll", "VirtualFreeEx", Fail<4, kAccessDenied>},
    {"kernel32.dll", "VirtualQueryEx", Fail<4, kAccessDenied>},           // crash log only
    {"kernel32.dll", "ReadProcessMemory", Fail<5, kPartialCopy>},         // crash log only
    {"kernel32.dll", "LocalSize", f_LocalSize}, {"kernel32.dll", "GetProcessHeaps", f_GetProcessHeaps},
    {"kernel32.dll", "HeapSetInformation", Ret<4, 1>},                    // tuning hint: nothing to tune
    {"kernel32.dll", "HeapLock", Ret<1, 1>}, {"kernel32.dll", "HeapUnlock", Ret<1, 1>},  // the heap locks itself
    {"kernel32.dll", "HeapValidate", Ret<3, 1>},                          // stub: the heap is not checked
    {"kernel32.dll", "HeapWalk", Fail<2, kNoMoreItems>},                  // memory statistics: nothing to list
    {"kernel32.dll", "CreateToolhelp32Snapshot", Fail<2, kAccessDenied, kInvalid>},
    {"kernel32.dll", "Module32First", Fail<2, kNoMoreFiles>}, {"kernel32.dll", "Module32Next", Fail<2, kNoMoreFiles>},
    {"kernel32.dll", "DebugBreak", f_DebugBreak}, {"kernel32.dll", "FatalAppExitA", f_FatalAppExitA},
    {"kernel32.dll", "GetConsoleOutputCP", Ret<0, 0>}, {"kernel32.dll", "WriteConsoleA", Fail<5, kBadHandle>},
    // ---- shell32 / shlwapi / version / psapi / advapi32
    E("shell32.dll", SHGetFolderPathAndSubDirW), E("shlwapi.dll", PathFileExistsW),
    {"shlwapi.dll", "SHDeleteKeyA", Ret<2, kFileNotFound>},  // COM unregistration only
    {"version.dll", "GetFileVersionInfoSizeW", Fail<2, kNoResourceType>},
    {"psapi.dll", "GetModuleBaseNameA", Fail<4, kBadHandle>},
    {"advapi32.dll", "RegEnumKeyExA", Ret<8, kNoMoreItems>},
    {"advapi32.dll", "OpenProcessToken", Fail<3, kAccessDenied>},
    {"advapi32.dll", "LookupPrivilegeValueA", Fail<3, kAccessDenied>},
    {"advapi32.dll", "AdjustTokenPrivileges", Fail<6, kAccessDenied>},
    // ---- user32 (GetMessageA: user32.cpp)
    E("user32.dll", EnumDisplaySettingsA), E("user32.dll", ChangeDisplaySettingsA), E("user32.dll", ClipCursor),
    E("user32.dll", SetForegroundWindow), E("user32.dll", IsWindow), E("user32.dll", GetTopWindow), E("user32.dll", GetWindowInfo),
    E("user32.dll", OffsetRect), E("user32.dll", EqualRect),
    {"user32.dll", "MapWindowPoints", Ret<4, 0>},  // every window's client area is at the screen origin
    {"user32.dll", "GetWindow", Ret<2, 0>}, {"user32.dll", "GetParent", Ret<1, 0>},  // top-level windows only
    {"user32.dll", "GetCursor", Ret<0, 0>}, {"user32.dll", "GetClassLongA", Ret<2, 0>},
    {"user32.dll", "RedrawWindow", Ret<4, 1>},     // stub: only the GDI splash window uses it
    {"user32.dll", "InvertRect", Ret<2, 0>}, {"user32.dll", "DrawTextExA", Ret<6, 0>},
    {"user32.dll", "SetWindowRgn", Ret<3, 0>}, {"user32.dll", "WinHelpA", Ret<4, 0>},
    // ---- gdi32: nothing is drawn; objects are opaque handles, drawing and DC state calls fail
    {"gdi32.dll", "CreateCompatibleBitmap", Ret<3, 0x00120000u>}, {"gdi32.dll", "CreatePen", Ret<3, 0x00130000u>},
    {"gdi32.dll", "CreateRectRgn", Ret<4, 0x00140000u>}, {"gdi32.dll", "CreateRectRgnIndirect", Ret<1, 0x00140000u>},
    {"gdi32.dll", "SetDeviceGammaRamp", Ret<2, 0>}, {"gdi32.dll", "SelectClipRgn", Ret<2, 0>},
    {"gdi32.dll", "GetClipBox", Ret<2, 0>}, {"gdi32.dll", "OffsetViewportOrgEx", Ret<4, 0>},
    {"gdi32.dll", "SetViewportOrgEx", Ret<4, 0>}, {"gdi32.dll", "SetWindowOrgEx", Ret<4, 0>},
    {"gdi32.dll", "SetViewportExtEx", Ret<4, 0>}, {"gdi32.dll", "SetWindowExtEx", Ret<4, 0>},
    {"gdi32.dll", "BitBlt", Ret<9, 0>}, {"gdi32.dll", "StretchBlt", Ret<11, 0>},
    {"gdi32.dll", "SetStretchBltMode", Ret<2, 0>}, {"gdi32.dll", "GetDIBits", Ret<7, 0>},
    {"gdi32.dll", "GetPixel", Ret<3, kInvalid>}, {"gdi32.dll", "SetPixel", Ret<4, kInvalid>},
    // ---- imm32: no input method editor
    {"imm32.dll", "ImmIsIME", Ret<1, 0>}, {"imm32.dll", "ImmGetCompositionStringA", Ret<4, 0>},
    // ---- winmm: no wave, MIDI, mixer or aux devices (sound goes through DirectSound, dsound.cpp)
    {"winmm.dll", "waveOutGetID", Ret<2, kBadMm>}, {"winmm.dll", "waveOutPause", Ret<1, kBadMm>},
    {"winmm.dll", "waveOutRestart", Ret<1, kBadMm>}, {"winmm.dll", "waveOutSetVolume", Ret<2, kBadMm>},
    {"winmm.dll", "midiOutOpen", FailOut<5, 0, kBadDevice>}, {"winmm.dll", "midiOutClose", Ret<1, kBadMm>},
    {"winmm.dll", "midiOutReset", Ret<1, kBadMm>}, {"winmm.dll", "midiOutShortMsg", Ret<2, kBadMm>},
    {"winmm.dll", "midiOutLongMsg", Ret<3, kBadMm>}, {"winmm.dll", "midiOutPrepareHeader", Ret<3, kBadMm>},
    {"winmm.dll", "midiOutUnprepareHeader", Ret<3, kBadMm>}, {"winmm.dll", "mixerGetNumDevs", Ret<0, 0>},
    {"winmm.dll", "mixerOpen", FailOut<5, 0, kBadDevice>}, {"winmm.dll", "mixerClose", Ret<1, kBadMm>},
    {"winmm.dll", "mixerGetLineInfoA", Ret<3, kNoDriver>}, {"winmm.dll", "mixerGetLineControlsA", Ret<3, kNoDriver>},
    {"winmm.dll", "mixerGetControlDetailsA", Ret<3, kNoDriver>},
    {"winmm.dll", "mixerSetControlDetails", Ret<3, kNoDriver>}, {"winmm.dll", "auxGetNumDevs", Ret<0, 0>},
    {"winmm.dll", "auxGetDevCapsA", Ret<3, kBadDevice>}, {"winmm.dll", "auxGetVolume", Ret<2, kBadDevice>},
    {"winmm.dll", "auxSetVolume", Ret<2, kBadDevice>},
    // ---- ws2_32: no window-message sockets (online services)
    {"ws2_32.dll", "WSAAsyncSelect", Ret<4, kSocketError>},
    // ---- ole32: the D'jinni editor's COM server; no classes, monikers or OLE objects exist
    E("ole32.dll", CoTaskMemAlloc), E("ole32.dll", CoTaskMemFree), E("ole32.dll", StringFromCLSID), E("ole32.dll", CLSIDFromProgID),
    E("ole32.dll", CoRegisterClassObject), {"ole32.dll", "StringFromIID", f_StringFromCLSID},
    {"ole32.dll", "CoRevokeClassObject", Ret<1, 0>},
    {"ole32.dll", "ProgIDFromCLSID", FailOut<2, 1, 0x80040154u>},      // REGDB_E_CLASSNOTREG
    {"ole32.dll", "OleRegGetUserType", FailOut<3, 2, 0x80040154u>},
    {"ole32.dll", "MkParseDisplayName", FailOut<4, 3, 0x800401e4u>},   // MK_E_SYNTAX
    {"ole32.dll", "CreateBindCtx", FailOut<2, 1, 0x8007000eu>},        // E_OUTOFMEMORY
    {"ole32.dll", "CreateOleAdviseHolder", FailOut<1, 0, 0x8007000eu>},
    // ---- oleaut32
    E("oleaut32.dll", SysAllocString), E("oleaut32.dll", SysAllocStringLen), E("oleaut32.dll", SysStringLen),
    E("oleaut32.dll", SysFreeString), E("oleaut32.dll", VariantInit), E("oleaut32.dll", VariantClear), E("oleaut32.dll", VariantCopy),
    E("oleaut32.dll", VariantCopyInd), E("oleaut32.dll", SafeArrayCreate), E("oleaut32.dll", SafeArrayCreateVector),
    E("oleaut32.dll", SafeArrayDestroy), E("oleaut32.dll", SafeArrayGetDim), E("oleaut32.dll", SafeArrayAccessData),
    E("oleaut32.dll", SafeArrayUnaccessData), E("oleaut32.dll", SafeArrayGetElement), E("oleaut32.dll", SafeArrayPutElement),
    E("oleaut32.dll", SystemTimeToVariantTime), E("oleaut32.dll", VariantTimeToSystemTime), E("oleaut32.dll", DispGetIDsOfNames),
    {"oleaut32.dll", "GetActiveObject", FailOut<3, 2, 0x800401e3u>},   // MK_E_UNAVAILABLE
    {"oleaut32.dll", "LoadTypeLibEx", FailOut<3, 2, 0x80029c4au>},     // TYPE_E_CANTLOADLIBRARY
    {"oleaut32.dll", "LoadRegTypeLib", FailOut<5, 4, 0x8002801du>},    // TYPE_E_LIBNOTREGISTERED
    {"oleaut32.dll", "UnRegisterTypeLib", Ret<5, 0x8002801du>},
    {"oleaut32.dll", "LHashValOfNameSys", Ret<3, 0>},                  // stub: no type libraries to search
    // ---- dbghelp: no symbols, stack walks or minidumps
    {"dbghelp.dll", "SymFromAddr", Fail<5, kBadFunction>}, {"dbghelp.dll", "SymUnloadModule64", Fail<3, kBadFunction>},
    {"dbghelp.dll", "SymLoadModule", Fail<6, kBadFunction>},
    {"dbghelp.dll", "SymFunctionTableAccess", Fail<2, kBadFunction>},
    {"dbghelp.dll", "SymGetModuleBase", Fail<2, kBadFunction>}, {"dbghelp.dll", "StackWalk", Ret<9, 0>},
    {"dbghelp.dll", "SymGetSymFromAddr", Fail<4, kBadFunction>},
    {"dbghelp.dll", "MiniDumpWriteDump", Fail<7, kBadFunction>},
    {"dbghelp.dll", "SymSetContext", Fail<3, kBadFunction>}, {"dbghelp.dll", "SymEnumSymbols", Fail<6, kBadFunction>},
    {"dbghelp.dll", "SymGetLineFromAddr", Fail<4, kBadFunction>}, {"dbghelp.dll", "SymGetOptions", Ret<0, 0>},
    {"dbghelp.dll", "EnumerateLoadedModules64", Fail<3, kBadFunction>},
    {"dbghelp.dll", "SymGetModuleInfo64", Fail<4, kBadFunction>},
};
#undef E
ImportRegistrar g_win32_extra(kWin32Extra);

// ---- ddraw: the game asks it only for the video memory size (0x813130) ----
// One adapter; an IDirectDraw7 whose other methods are named thunks without a handler, so a use of them is reported.
void dd_DirectDrawEnumerateExA(Ctx* c) {  // (callback(guid, description, name, context, monitor), context, flags)
    static const uint32_t desc = GuestStrdup("Primary Display Driver"), name = GuestStrdup("\\\\.\\DISPLAY1");
    GuestCall(Arg(c, 0), {0, desc, name, Arg(c, 1), 0});
    Return(c, 0, 3);
}
void dd_DirectDrawCreateEx(Ctx* c) {  // (guid, out, iid, outer)
    static const uint32_t obj = [] {
        uint32_t vt = HeapAlloc(4 * 30), o = HeapAlloc(4);
        for (uint32_t k = 0; k < 30; ++k) {
            std::string n = k == 2 ? "Release" : k == 20 ? "SetCooperativeLevel" : k == 23 ? "GetAvailableVidMem" : "method" + std::to_string(k);
            W32(vt + 4 * k, ImportThunk("ddraw.object", n.c_str()));
        }
        W32(o, vt);
        return o;
    }();
    W32(Arg(c, 1), obj);
    Return(c, 0, 4);
}
void dd_Release(Ctx* c) { Return(c, 0, 1); }
void dd_SetCooperativeLevel(Ctx* c) { Return(c, 0, 3); }
void dd_GetAvailableVidMem(Ctx* c) {  // (this, caps, total, free)
    const uint32_t bytes = uint32_t(SettingInt("vram_mb", 512)) << 20;
    if (Arg(c, 2)) W32(Arg(c, 2), bytes);
    if (Arg(c, 3)) W32(Arg(c, 3), bytes);
    Return(c, 0, 4);
}
const ImportDef kDDraw[] = {
    {"ddraw.dll", "DirectDrawEnumerateExA", dd_DirectDrawEnumerateExA},
    {"ddraw.dll", "DirectDrawCreateEx", dd_DirectDrawCreateEx},
    {"ddraw.object", "Release", dd_Release},
    {"ddraw.object", "SetCooperativeLevel", dd_SetCooperativeLevel},
    {"ddraw.object", "GetAvailableVidMem", dd_GetAvailableVidMem},
};
ImportRegistrar g_ddraw(kDDraw);

}  // namespace
}  // namespace native
