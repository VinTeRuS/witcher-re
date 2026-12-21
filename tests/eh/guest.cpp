// Guest side of the exception test: a PE32 with MSVC EH data (clang -target i686-pc-windows-msvc), no CRT.
extern "C" {
int __cdecl printf(const char*, ...);
void __cdecl qsort(void*, unsigned, unsigned, int(__cdecl*)(const void*, const void*));
__declspec(dllimport) unsigned __cdecl host_sp();    // host stack pointer under this call
__declspec(dllimport) unsigned __cdecl host_heap();  // bytes allocated in the guest heap
__declspec(dllimport) void __stdcall RaiseException(unsigned long, unsigned long, unsigned long, const void*);
void* __cdecl fopen(const char*, const char*);
int __cdecl fclose(void*);
unsigned __cdecl fread(void*, unsigned, unsigned, void*);
char* __cdecl fgets(char*, int, void*);
int __cdecl fputs(const char*, void*);
long __cdecl ftell(void*);
int __cdecl fseek(void*, long, int);
int __cdecl strcpy_s(char*, unsigned, const char*);
int __cdecl strcmp(const char*, const char*);
int _fltused = 0;
int type_info_vtable asm("??_7type_info@@6B@") = 0;
}
void operator delete(void*) noexcept {}
void operator delete(void*, unsigned) noexcept {}

namespace std {
bool __cdecl uncaught_exception() noexcept;
class exception {
public:
    exception() {}
    virtual ~exception() {}
    virtual const char* what() const { return "base"; }
};
}
extern "C" bool __cdecl __uncaught_exception();

static int failures;
#define CHECK(x) ((x) ? (void)0 : (void)(++failures, printf("FAIL line %d: %s\n", __LINE__, #x)))

static int alive, copies;
static char order[64];
static int norder;
static void mark(char c) { if (norder < 63) order[norder++] = c; }
static bool order_is(const char* s) {
    int i = 0;
    for (; s[i] && order[i] == s[i]; ++i) {}
    bool r = !s[i] && i == norder;
    if (!r) { order[norder] = 0; printf("  order was '%s'\n", order); }
    norder = 0;
    return r;
}

struct Obj {
    int v;
    Obj(int v) : v(v) { ++alive; }
    Obj(const Obj& o) : v(o.v) { ++alive; ++copies; }
    ~Obj() { --alive; }
};
struct Base { int b = 1; virtual int who() { return 1; } };
struct Other { int o = 77; };
struct Derived : Other, Base { int who() override { return 2; } };
struct MyError : std::exception { const char* what() const override { return "my error"; } };
struct Guard {
    char c;
    Guard(char c) : c(c) {}
    ~Guard() { mark(c); }
};
struct Uncaught {
    int* out;
    ~Uncaught() { *out = __uncaught_exception(); }
};

__declspec(noinline) void throw_int(int v) { throw v; }
__declspec(noinline) void throw_obj(int v) { Obj o(v); throw o; }
__declspec(noinline) void nest3() { Guard g('c'); throw_int(3); }
__declspec(noinline) void nest2() { Guard g('b'); nest3(); }
__declspec(noinline) void nest1() { Guard g('a'); nest2(); }

__declspec(noinline) void basics() {
    int got = 0;
    try { throw_int(42); } catch (int e) { got = e; }
    CHECK(got == 42);

    try { throw_obj(7); } catch (Obj o) { got = o.v; }
    CHECK(got == 7);
    CHECK(alive == 0);
    CHECK(copies >= 1);

    try { throw_obj(8); } catch (const Obj& o) { got = o.v; CHECK(alive == 1); }
    CHECK(got == 8 && alive == 0);

    Derived d;
    try { throw d; } catch (Base& b) { got = b.who() * 10 + b.b; }
    CHECK(got == 21);
    try { throw &d; } catch (Base* b) { got = b->who() * 10 + b->b; CHECK(b == static_cast<Base*>(&d)); }
    CHECK(got == 21);
    try { throw d; } catch (Base b) { got = b.who() * 10 + b.b; }  // sliced copy
    CHECK(got == 11);

    got = 0;
    try { throw 1.5f; } catch (int) { got = 1; } catch (...) { got = 2; }
    CHECK(got == 2);
    try { throw "text"; } catch (int) { got = 1; } catch (const char* s) { got = s[0]; } catch (...) { got = 2; }
    CHECK(got == 't');
    try { throw MyError(); } catch (const std::exception& e) { got = e.what()[0]; }
    CHECK(got == 'm');
    const int ci = 5;
    const int* pci = &ci;
    try { throw pci; } catch (int*) { got = 1; } catch (const int* p) { got = *p; }
    CHECK(got == 5);

    norder = 0;
    try { nest1(); } catch (int e) { mark('!'); got = e; }
    CHECK(got == 3);
    CHECK(order_is("cba!"));

    int during = -1;
    try { Uncaught u{&during}; throw 1; } catch (int) { CHECK(!__uncaught_exception()); }
    CHECK(during == 1);
}

__declspec(noinline) void rethrower(const Obj** seen) {
    Guard g('r');
    try { throw_obj(9); } catch (const Obj& o) { *seen = &o; mark('1'); throw; }
}
__declspec(noinline) void rethrow_and_nested() {
    const Obj* seen = nullptr;
    norder = 0;
    try { rethrower(&seen); } catch (const Obj& o) { CHECK(&o == seen); CHECK(o.v == 9); CHECK(alive == 1); mark('2'); }
    CHECK(alive == 0);
    CHECK(order_is("1r2"));

    // throw inside catch, caught by the caller: the first object dies
    int got = 0;
    try {
        try { throw_obj(1); } catch (Obj&) { Guard g('g'); throw_int(2); }
    } catch (int e) { got = e; CHECK(alive == 0); }
    CHECK(got == 2 && alive == 0);
    CHECK(order_is("g"));

    // try inside a catch block, in the same function
    got = 0;
    try {
        throw_obj(4);
    } catch (const Obj& outer) {
        try { throw_int(5); } catch (int e) { got = e; }
        CHECK(outer.v == 4 && alive == 1);
        try { throw_obj(6); } catch (const Obj& inner) { got = got * 10 + inner.v; CHECK(alive == 2); }
        CHECK(alive == 1);
        got = got * 10 + outer.v;
    }
    CHECK(got == 564 && alive == 0);

    // rethrow caught inside the same catch block
    got = 0;
    try {
        throw_obj(3);
    } catch (const Obj&) {
        try { throw; } catch (const Obj& again) { got = again.v; CHECK(alive == 1); }
        CHECK(alive == 1);
    }
    CHECK(got == 3 && alive == 0);

    // the outer try of the same function takes what a catch block throws
    got = 0;
    try {
        try { throw_int(1); } catch (int) { Guard g('h'); throw_int(8); }
    } catch (int e) { got = e; }
    CHECK(got == 8);
    CHECK(order_is("h"));
}

__declspec(noinline) void throw_one(int i) { Obj o(i); if (i >= 0) throw o; }
__declspec(noinline) void loop() {
    int caught = 0;
    unsigned sp0 = 0, sp1 = 0, heap0 = 0, heap1 = 0;
    for (int i = 0; i < 100000; ++i) {
        try { throw_one(i); } catch (const Obj& o) { caught += o.v == i; }
        if (i == 10) sp0 = host_sp(), heap0 = host_heap();
        if (i == 99990) sp1 = host_sp(), heap1 = host_heap();
    }
    CHECK(caught == 100000 && alive == 0);
    CHECK(sp0 == sp1);
    CHECK(heap0 == heap1);
    printf("loop: 100000 throws, host sp %08x -> %08x, guest heap %u -> %u\n", sp0, sp1, heap0, heap1);

    // the same from inside a catch block
    caught = 0;
    try { throw_int(0); } catch (int) {
        for (int i = 0; i < 10000; ++i) {
            try { throw_one(i); } catch (const Obj& o) { caught += o.v == i; }
            if (i == 10) sp0 = host_sp();
            if (i == 9990) sp1 = host_sp();
        }
    }
    CHECK(caught == 10000 && alive == 0);
    CHECK(sp0 == sp1);
}

static int __cdecl throwing_compare(const void*, const void*) { throw_int(11); return 0; }
static int __cdecl catching_compare(const void* a, const void* b) {
    try { throw_int(*static_cast<const int*>(a) - *static_cast<const int*>(b)); } catch (int d) { return d; }
    return 0;
}
__declspec(noinline) void callbacks() {
    int v[5] = {3, 1, 4, 1, 5}, got = 0;
    qsort(v, 5, 4, catching_compare);
    CHECK(v[0] == 1 && v[2] == 3 && v[4] == 5);
    try { Guard g('q'); qsort(v, 5, 4, throwing_compare); } catch (int e) { got = e; }
    CHECK(got == 11);
    CHECK(order_is("q"));
}

// The host CRT's FILE handlers: text mode, and fclose giving the guest FILE block back.
__declspec(noinline) void files() {
    void* f = fopen("C:\\Game\\eh_text.txt", "w");
    CHECK(f);
    fputs("one\ntwo\n", f);
    CHECK(ftell(f) == 10);
    fclose(f);
    char b[32] = {};
    f = fopen("C:\\Game\\eh_text.txt", "rb");
    CHECK(fread(b, 1, sizeof b, f) == 10 && b[3] == '\r' && b[4] == '\n');
    fclose(f);
    f = fopen("C:\\Game\\eh_text.txt", "r");
    CHECK(fgets(b, sizeof b, f) && !strcmp(b, "one\n"));
    long at = ftell(f);
    CHECK(at == 5);
    CHECK(fgets(b, sizeof b, f) && !strcmp(b, "two\n"));
    CHECK(!fgets(b, sizeof b, f));
    CHECK(fseek(f, at, 0) == 0 && fgets(b, sizeof b, f) && !strcmp(b, "two\n"));
    fclose(f);
    unsigned heap = 0;
    for (int i = 0; i < 1000; ++i) {
        fclose(fopen("C:\\Game\\eh_text.txt", "r"));
        if (i == 10) heap = host_heap();
    }
    CHECK(heap == host_heap());
    char d[4];
    CHECK(strcpy_s(d, sizeof d, "abcd") == 34 && !d[0]);
}

extern "C" int __cdecl run() {
    printf("files\n");
    files();
    printf("basics\n");
    basics();
    printf("rethrow and nested\n");
    rethrow_and_nested();
    printf("loop\n");
    loop();
    printf("callbacks\n");
    callbacks();
    return failures;
}
extern "C" int __cdecl run_uncaught() {
    throw MyError();
}
