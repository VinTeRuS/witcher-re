// CRT state of msvcrt.cpp that crt80.cpp shares.
#pragma once

#include <ctime>

#include "win.h"

namespace native {

std::string GuestFormat(const char* fmt, uint32_t args);
// wprintf family: the same formatter with %s/%c taking wide arguments; result in UTF-8.
std::string GuestFormatWide(const char* fmt, uint32_t args);
// Scans the string `str`, or the stream `f` when non-null.
int GuestScan(const char* str, FILE* f, const char* fmt, uint32_t args, bool secure);

uint32_t CrtIob();  // the guest _iob[20]
FILE* HostFile(uint32_t guest_file);
uint32_t FmodeAddr();  // _fmode
// A guest FILE over `fd` in the given fopen mode (text or binary); 0 on failure, the descriptor stays open.
uint32_t WrapGuestFile(int fd, const char* mode);
bool GuestFileBinary(uint32_t guest_file);
void RemapGuestFile(uint32_t guest_file, FILE* f);  // null drops the entry and frees the block
uint32_t OpenGuestFile(const char* name, const char* mode);
int32_t& Errno();
uint32_t ErrnoAddr();
uint32_t StrTok(uint32_t s, const char* delim);  // msvcrt strtok
uint32_t WriteTm(const struct tm& t);
struct tm ReadTm(uint32_t a);
void StatTo64(Ctx* c, const std::string& guest_path, uint32_t out);

std::string FullGuestPath(const char* win_path);  // kernel32.cpp

}  // namespace native
