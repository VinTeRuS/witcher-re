// Larger text for a phone: the game's own font table (fonts.2da, fonts_rus.2da) read from Data/, which overrides the
// copy in its archives. The interface is laid out in Lua on a fixed 768-line screen, so it cannot be scaled as a whole.
#pragma once
#include <algorithm>
#include <cstdio>
#include <string>

namespace native {

// scale 1 = the game's sizes, 1.4 = the largest ones seen to be drawn. A text too large for its box is not drawn at all
// (the dialogue line takes subtitle 24 and is gone at 26), so only fonts checked in the game are enlarged.
inline std::string FontsTable(bool russian, float scale) {
    struct Font { const char *label, *ttf, *ttf_rus; int base, large, outline, min; };
    static const Font kFonts[] = {
        {"default", "arial", "arial", 16, 16, 1, 11},        {"console", "lucon", "lucon", 14, 14, 1, 10},
        {"smallinfo", "arial", "arial", 16, 16, 1, 11},      {"gui_infopanel", "garamond", "garabd", 30, 30, 1, 11},
        {"gui_default", "garamonds", "garabd", 18, 18, 0, 11}, {"gui_label", "garamonds", "garabd", 24, 24, 1, 11},
        {"gui_bigger", "garamonds", "garabd", 24, 24, 1, 11}, {"gui_huge", "garamond", "garabd", 30, 30, 1, 11},
        {"gui_icon", "garamonds", "garabd", 18, 18, 0, 11},  {"gui_infopanel_big", "garamond", "garabd", 30, 30, 1, 10},
        {"fnt_galahad14", "arial", "arial", 16, 16, 1, 11},  {"subtitle", "arial", "arial", 20, 24, 1, 11},
        {"choices", "arial", "arial", 16, 16, 1, 11},        {"tutorial", "garamond", "garabd", 20, 24, 0, 11},
        {"credits", "garamond", "garabd", 30, 30, 1, 11}};
    const float t = (std::clamp(scale, 1.0f, 1.4f) - 1.0f) / 0.4f;
    std::string out = "2DA V2.0\r\n\r\n\tLabel TrueType Points Outline MinSize\r\n";
    int row = 0;
    for (const Font& f : kFonts) {
        char line[96];
        std::snprintf(line, sizeof(line), "%d %s %s %d %d %d\r\n", row++, f.label, russian ? f.ttf_rus : f.ttf,
                      f.base + int((f.large - f.base) * t + 0.5f), f.outline, f.min);
        out += line;
    }
    return out;
}

// Writes the two tables into <game>/Data, or removes them at scale 1. A table somebody else put there is left alone:
// ours are the ones listed by the marker file.
inline bool WriteUiFonts(const std::string& game_dir, float scale) {
    const std::string data = game_dir + "/Data/", marker = data + "witcherre-fonts";
    auto exists = [](const std::string& p) {
        FILE* f = std::fopen(p.c_str(), "rb");
        if (f) std::fclose(f);
        return f != nullptr;
    };
    auto write = [](const std::string& p, const std::string& s) {
        FILE* f = std::fopen(p.c_str(), "wb");
        if (!f) return false;
        const bool ok = std::fwrite(s.data(), 1, s.size(), f) == s.size();
        return std::fclose(f) == 0 && ok;
    };
    const bool ours = exists(marker);
    if (!(scale > 1.0f)) {
        if (ours)
            for (const char* n : {"fonts.2da", "fonts_rus.2da", "witcherre-fonts"}) std::remove((data + n).c_str());
        return true;
    }
    if (!ours && (exists(data + "fonts.2da") || exists(data + "fonts_rus.2da"))) return false;
    return write(marker, "") && write(data + "fonts.2da", FontsTable(false, scale)) &&
           write(data + "fonts_rus.2da", FontsTable(true, scale));
}

}  // namespace native
