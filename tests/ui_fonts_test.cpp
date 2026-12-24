// g++ -std=c++17 tests/ui_fonts_test.cpp -o /tmp/t && /tmp/t <empty dir>
#include <sys/stat.h>

#include <cassert>

#include "../src/native/ui_fonts.h"

int main(int, char** argv) {
    using namespace native;
    const std::string game = argv[1], file = game + "/Data/fonts.2da";
    mkdir((game + "/Data").c_str(), 0755);
    assert(FontsTable(false, 1.0f).find("subtitle arial 20 1 11") != std::string::npos);
    assert(FontsTable(true, 1.4f).find("tutorial garabd 24 0 11") != std::string::npos);
    assert(FontsTable(true, 1.4f).find("subtitle arial 24 1 11") != std::string::npos);
    assert(FontsTable(true, 1.4f).find("choices arial 16 1 11") != std::string::npos);
    assert(FontsTable(true, 9.0f) == FontsTable(true, 1.4f));
    struct stat st;
    assert(WriteUiFonts(game, 1.4f) && stat(file.c_str(), &st) == 0);
    assert(WriteUiFonts(game, 1.0f) && stat(file.c_str(), &st) != 0);
    fclose(fopen(file.c_str(), "wb"));  // somebody else's table
    assert(!WriteUiFonts(game, 1.4f) && WriteUiFonts(game, 1.0f));
    assert(stat(file.c_str(), &st) == 0 && st.st_size == 0);
    std::puts("ok");
}
