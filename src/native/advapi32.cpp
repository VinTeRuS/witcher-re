// ADVAPI32 for the native host: a registry (HKCU is kept in userdata/registry.txt) seeded with the game's settings (language as written by
// the installer; Language Packs/*.reg), and CryptoAPI stubs.
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>

#include "win.h"

namespace native {

namespace {

struct Value {
    uint32_t type;
    std::string data;
};

std::mutex g_mutex;
std::map<std::string, std::map<std::string, Value>> g_keys;  // lower-case full path -> values
std::map<uint32_t, std::string> g_open;                       // handle -> path
uint32_t g_next = 0x2000;

std::string Lower(std::string s) {
    for (char& ch : s) ch = char(tolower((unsigned char)ch));
    return s;
}

std::string RootName(uint32_t h) {
    switch (h) {
        case 0x80000000u: return "hkcr";
        case 0x80000001u: return "hkcu";
        case 0x80000002u: return "hklm";
        case 0x80000003u: return "hku";
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_open.find(h);
    return it == g_open.end() ? std::string() : it->second;
}

std::string StorePath() { return HostPath("C:\\Game\\userdata\\registry.txt"); }

// One value a line: key, name, type and data, tab-separated; strings as hex.
std::string Hex(const std::string& s) {
    std::string out;
    char b[3];
    for (unsigned char ch : s) snprintf(b, sizeof(b), "%02x", ch), out += b;
    return out;
}
bool Unhex(const std::string& s, std::string* out) {
    if (s.size() % 2 || s.find_first_not_of("0123456789abcdef") != std::string::npos) return false;
    out->clear();
    for (size_t i = 0; i < s.size(); i += 2) *out += char(strtoul(s.substr(i, 2).c_str(), nullptr, 16));
    return true;
}
void Load() {
    std::ifstream in(StorePath());
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream fields(line);
        std::string key, name, type, data, k, n, d;
        std::getline(fields, key, '\t'), std::getline(fields, name, '\t'), std::getline(fields, type, '\t'), std::getline(fields, data);
        if (type.empty() || !Unhex(key, &k) || !Unhex(name, &n) || !Unhex(data, &d) || k.compare(0, 4, "hkcu") != 0) {
            Log("registry.txt: bad line skipped");
            continue;
        }
        g_keys[k][n] = Value{uint32_t(strtoul(type.c_str(), nullptr, 10)), d};
    }
}
// Called with g_mutex held. The old file stays until the new one is complete.
void Save() {
    const std::string path = StorePath(), tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (auto& [key, values] : g_keys)
            if (key.compare(0, 4, "hkcu") == 0)
                for (auto& [name, v] : values) out << Hex(key) << '\t' << Hex(name) << '\t' << v.type << '\t' << Hex(v.data) << '\n';
        out.close();
        if (!out) return Log("registry: cannot write %s", tmp.c_str());
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) Log("registry: cannot replace %s", path.c_str());
}

void Seed() {
    static std::once_flag once;
    bool first = false;
    std::call_once(once, [&] { first = true; });
    if (!first) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    auto sz = [](const char* s) { return Value{1, std::string(s) + '\0'}; };
    auto dw = [](uint32_t v) { return Value{4, std::string(reinterpret_cast<const char*>(&v), 4)}; };
    // What the GOG installer writes (32-bit view). Languages are the game's ids; 3 is the reference install's.
    const std::string text = Setting("text_language", "3"), voice = Setting("voice_language", "3");
    auto& game = g_keys["hklm\\software\\cd projekt red\\the witcher"];
    game["installfolder"] = sz("C:\\Game\\");
    game["language"] = sz(text.c_str());
    game["regionversion"] = sz("WE");
    game["isdjinniinstalled"] = dw(1);
    auto& user = g_keys["hkcu\\software\\cd projekt red\\witcher\\settings"];
    user["textlanguage"] = sz(text.c_str());
    user["voicelanguage"] = sz(voice.c_str());
    Load();
    // For reports from phones: the game's own options that change what is heard and how often actors are animated.
    std::string options;
    for (const char* name : {"disablesound", "mastervolume", "sfxvolume", "voicesvolume", "eaxenabled", "charactervisibility"})
        if (auto it = user.find(name); it != user.end()) options += std::string(" ") + name + "=" + it->second.data.c_str();
    Log("game options:%s", options.empty() ? " none saved yet" : options.c_str());
    // The port's "Resolution" setting is the game's video mode: it matches the client area (user32.cpp InitClientSize).
    if (TouchMode()) {
        int w = 0, h = 0;
        ClientSize(&w, &h);
        user["videomodewidth"] = sz(std::to_string(w).c_str());
        user["videomodeheight"] = sz(std::to_string(h).c_str());
    }
}

uint32_t OpenPath(uint32_t parent, const std::string& sub, bool create) {
    Seed();
    std::string path = RootName(parent);
    if (path.empty()) return 0;
    if (!sub.empty()) path += "\\" + Lower(sub.c_str());
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_keys.count(path)) {
        if (!create) return 0;
        g_keys[path];
    }
    uint32_t h = g_next;
    g_next += 4;
    g_open[h] = path;
    return h;
}
uint32_t Open(uint32_t parent, uint32_t sub, bool create) { return OpenPath(parent, sub ? Str(sub) : "", create); }

#define A(name) void a_##name(Ctx* c)

A(RegOpenKeyExA) {
    uint32_t h = Open(Arg(c, 0), Arg(c, 1), false);
    if (!h) Log("RegOpenKeyExA(%08x, \"%s\") -> not found", Arg(c, 0), Arg(c, 1) ? Str(Arg(c, 1)) : "");
    if (h) W32(Arg(c, 4), h);
    Return(c, h ? 0 : 2, 5);  // ERROR_FILE_NOT_FOUND
}
A(RegOpenKeyA) {
    uint32_t h = Open(Arg(c, 0), Arg(c, 1), false);
    if (h) W32(Arg(c, 2), h);
    Return(c, h ? 0 : 2, 3);
}
A(RegCreateKeyExA) {
    uint32_t h = Open(Arg(c, 0), Arg(c, 1), true);
    W32(Arg(c, 7), h);
    if (Arg(c, 8)) W32(Arg(c, 8), 2);  // REG_OPENED_EXISTING_KEY
    Return(c, h ? 0 : 2, 9);
}
A(RegCloseKey) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_open.erase(Arg(c, 0));
    Return(c, 0, 1);
}
A(RegQueryValueExA) {
    std::string path = RootName(Arg(c, 0));
    std::string name = Arg(c, 1) ? Lower(Str(Arg(c, 1))) : "";
    uint32_t type_out = Arg(c, 3), data = Arg(c, 4), size_out = Arg(c, 5);
    static const bool trace = SettingInt("trace_registry", 0) != 0;
    if (trace) Log("RegQueryValueExA(%s\\%s)", path.c_str(), name.c_str());
    std::lock_guard<std::mutex> lock(g_mutex);
    auto k = g_keys.find(path);
    if (k == g_keys.end() || !k->second.count(name)) {
        Return(c, 2, 6);
        return;
    }
    const Value& v = k->second[name];
    if (type_out) W32(type_out, v.type);
    uint32_t need = uint32_t(v.data.size());
    if (data) {
        if (!size_out || R32(size_out) < need) {
            if (size_out) W32(size_out, need);
            Return(c, 234, 6);  // ERROR_MORE_DATA
            return;
        }
        memcpy(Ptr<void>(data), v.data.data(), need);
    }
    if (size_out) W32(size_out, need);
    Return(c, 0, 6);
}
A(RegSetValueExA) {
    std::string path = RootName(Arg(c, 0));
    std::string name = Arg(c, 1) ? Lower(Str(Arg(c, 1))) : "";
    static const bool trace = SettingInt("trace_registry", 0) != 0;
    if (trace) Log("RegSetValueExA(%s\\%s, type %u, %u bytes, dword %u)", path.c_str(), name.c_str(), Arg(c, 3),
                   Arg(c, 5), Arg(c, 5) >= 4 ? R32(Arg(c, 4)) : 0);
    std::lock_guard<std::mutex> lock(g_mutex);
    Value v{Arg(c, 3), std::string(Str(Arg(c, 4)), Arg(c, 5))};
    Value& old = g_keys[path][name];
    if (old.type != v.type || old.data != v.data) {
        old = v;
        if (path.compare(0, 4, "hkcu") == 0) Save();
    }
    Return(c, 0, 6);
}
A(RegEnumKeyA) { Return(c, 259, 4); }  // ERROR_NO_MORE_ITEMS

// CryptoAPI: the engine uses it for online features and random seeds only.
A(CryptAcquireContextA) {
    W32(Arg(c, 0), 0x3000);
    Return(c, 1, 5);
}
A(CryptReleaseContext) { Return(c, 1, 2); }
A(CryptGenRandom) {
    uint32_t buf = Arg(c, 2);
    for (uint32_t i = 0; i < Arg(c, 1); ++i) W8(buf + i, uint8_t(rand()));
    Return(c, 1, 3);
}
A(CryptCreateHash) { Return(c, 0, 5); }
A(CryptHashData) { Return(c, 0, 4); }
A(CryptGetHashParam) { Return(c, 0, 5); }
A(CryptDestroyHash) { Return(c, 1, 1); }
A(CryptImportKey) { Return(c, 0, 6); }
A(CryptEncrypt) { Return(c, 0, 7); }
A(CryptDestroyKey) { Return(c, 1, 1); }

// Wide variants: names in UTF-16; string values are stored as UTF-8 and handed back as UTF-16.
A(RegOpenKeyExW) {
    uint32_t h = OpenPath(Arg(c, 0), WideToUtf8(Arg(c, 1)), false);
    static const bool trace = SettingInt("trace_registry", 0) != 0;
    if (trace) Log("RegOpenKeyExW(%s) -> %s", WideToUtf8(Arg(c, 1)).c_str(), h ? "ok" : "not found");
    if (h) W32(Arg(c, 4), h);
    Return(c, h ? 0 : 2, 5);
}
A(RegQueryValueExW) {
    std::string path = RootName(Arg(c, 0));
    std::string name = Lower(WideToUtf8(Arg(c, 1)).c_str());
    uint32_t type_out = Arg(c, 3), data = Arg(c, 4), size_out = Arg(c, 5);
    static const bool trace = SettingInt("trace_registry", 0) != 0;
    if (trace) Log("RegQueryValueExW(%s\\%s)", path.c_str(), name.c_str());
    std::lock_guard<std::mutex> lock(g_mutex);
    auto k = g_keys.find(path);
    if (k == g_keys.end() || !k->second.count(name)) {
        Return(c, 2, 6);
        return;
    }
    const Value& v = k->second[name];
    std::string bytes = v.data;
    if (v.type == 1 || v.type == 2) {  // REG_SZ / REG_EXPAND_SZ
        std::string text = v.data.substr(0, v.data.find('\0'));
        bytes.clear();
        uint32_t tmp = HeapAlloc(uint32_t(text.size() + 1) * 4 + 4);
        uint32_t n = PutWideString(tmp, uint32_t(text.size()) * 2 + 2, text);
        bytes.assign(Ptr<char>(tmp), 2 * (n + 1));
        HeapFree(tmp);
    }
    if (type_out) W32(type_out, v.type);
    uint32_t need = uint32_t(bytes.size());
    if (data) {
        if (!size_out || R32(size_out) < need) {
            if (size_out) W32(size_out, need);
            Return(c, 234, 6);  // ERROR_MORE_DATA
            return;
        }
        memcpy(Ptr<void>(data), bytes.data(), need);
    }
    if (size_out) W32(size_out, need);
    Return(c, 0, 6);
}
A(RegEnumKeyExW) { Return(c, 259, 8); }  // ERROR_NO_MORE_ITEMS
void PutUserName(uint32_t buf, uint32_t size_ptr, bool wide) {
    const char* name = "Player";
    uint32_t cap = R32(size_ptr), need = uint32_t(strlen(name)) + 1;
    if (cap >= need) {
        if (wide) PutWideString(buf, cap, name);
        else strcpy(Str(buf), name);
    }
    W32(size_ptr, need);
}
A(GetUserNameA) {
    PutUserName(Arg(c, 0), Arg(c, 1), false);
    Return(c, 1, 2);
}
A(GetUserNameW) {
    PutUserName(Arg(c, 0), Arg(c, 1), true);
    Return(c, 1, 2);
}
// Event log: accepted and dropped (the game reports crashes there).
A(RegisterEventSourceA) { Return(c, 0x4000u, 2); }
A(ReportEventA) { Return(c, 1, 9); }
A(DeregisterEventSource) { Return(c, 1, 1); }

#undef A

#define E(name) {"advapi32.dll", #name, a_##name}
const ImportDef kAdvapi32[] = {
    E(RegOpenKeyExA), E(RegOpenKeyA), E(RegCreateKeyExA), E(RegCloseKey), E(RegQueryValueExA), E(RegSetValueExA),
    E(RegEnumKeyA), E(CryptAcquireContextA), E(CryptReleaseContext), E(CryptGenRandom), E(CryptCreateHash),
    E(CryptHashData), E(CryptGetHashParam), E(CryptDestroyHash), E(CryptImportKey), E(CryptEncrypt),
    E(CryptDestroyKey), E(RegOpenKeyExW), E(RegQueryValueExW), E(RegEnumKeyExW), E(GetUserNameA), E(GetUserNameW),
    E(RegisterEventSourceA), E(ReportEventA), E(DeregisterEventSource),
};
#undef E
ImportRegistrar g_advapi32(kAdvapi32);

}  // namespace

}  // namespace native
