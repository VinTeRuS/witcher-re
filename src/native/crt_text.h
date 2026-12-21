// MSVC text mode over a host descriptor: CRLF reads as LF, Ctrl-Z ends the file, LF is written as CRLF; positions
// are byte positions in the file, as MSVC's ftell gives them.
#pragma once

#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <string>

namespace native::crt {

struct TextStream {
    int fd;
    size_t pos = 0, len = 0;
    char raw[4096];

    explicit TextStream(int fd) : fd(fd) {}
    // At least `need` unread bytes in `raw`, unless the file ends first.
    bool Fill(size_t need) {
        if (len - pos >= need) return true;
        memmove(raw, raw + pos, len - pos);
        len -= pos;
        pos = 0;
        while (len < need) {
            ssize_t n = read(fd, raw + len, sizeof(raw) - len);
            if (n <= 0) return false;
            len += size_t(n);
        }
        return true;
    }
    long Read(char* out, size_t n) {
        size_t done = 0;
        while (done < n) {
            if (!Fill(1) || raw[pos] == 0x1a) break;
            if (raw[pos] == '\r' && Fill(2) && raw[pos + 1] == '\n') ++pos;
            out[done++] = raw[pos++];
        }
        return long(done);
    }
    // Moves the descriptor back over what was read ahead.
    void Drop() {
        if (len > pos) lseek(fd, -off_t(len - pos), SEEK_CUR);
        pos = len = 0;
    }
    long Write(const char* src, size_t n) {
        Drop();
        std::string out;
        out.reserve(n + 16);
        for (size_t i = 0; i < n; ++i) {
            if (src[i] == '\n') out += '\r';
            out += src[i];
        }
        for (size_t done = 0; done < out.size();) {
            ssize_t w = write(fd, out.data() + done, out.size() - done);
            if (w <= 0) return -1;
            done += size_t(w);
        }
        return long(n);
    }
    off_t Seek(off_t off, int whence) {
        if (whence == SEEK_CUR && !off) {  // tell: keep what was read ahead
            off_t at = lseek(fd, 0, SEEK_CUR);
            return at < 0 ? at : at - off_t(len - pos);
        }
        Drop();
        return lseek(fd, off, whence);
    }
};

}  // namespace native::crt
