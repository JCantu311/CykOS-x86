// The shared library of the dynamic-linking test (dyntest.cpp): built as
// LIBDYNTEST.SO and loaded by the kernel because DYNTEST.BIN names it
// (DT_NEEDED). It uses the program's libc and libstdc++.
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>

extern "C" {
int dynlib_data = 4242;            // the program reads a copy (R_386_COPY)
const char* dynlib_text = "text";  // a pointer: needs a relative relocation
thread_local int dynlib_tls = 7;   // one per thread, in the library's TLS block
}

static std::string constructed = "constructed";   // a constructor before main
static int calls;

extern "C" const char* dynlib_constructed() { return constructed.c_str(); }

// The program's data as the library sees it: the same object.
extern "C" int* dynlib_data_address() { return &dynlib_data; }

extern "C" int dynlib_tls_bump() { return ++dynlib_tls; }

// std::call_once keeps its state in the program's (libstdc++'s) TLS.
extern "C" int dynlib_once() {
    static std::once_flag flag;
    std::call_once(flag, [] { calls++; });
    std::call_once(flag, [] { calls++; });
    return calls;
}

// Memory from the program's malloc, freed by the program.
extern "C" char* dynlib_strdup(const char* text) {
    char* copy = static_cast<char*>(std::malloc(std::strlen(text) + 1));
    std::strcpy(copy, text);
    return copy;
}

extern "C++" void dynlib_throw(int value) {
    throw std::runtime_error(std::to_string(value));
}
