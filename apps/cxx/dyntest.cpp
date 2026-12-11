// Dynamic linking of high-address programs: this program is linked against
// LIBDYNTEST.SO (dynlib.cpp) with -specs=cykos-dynamic.specs, so the kernel
// loads the library and links both. Prints "dyntest: N failed".
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <thread>

extern "C" {
extern int dynlib_data;
extern const char* dynlib_text;
const char* dynlib_constructed();
int* dynlib_data_address();
int dynlib_tls_bump();
int dynlib_once();
char* dynlib_strdup(const char* text);
}
void dynlib_throw(int value);

static int failed;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL line %d: %s\n", __LINE__, #cond); failed++; } } while (0)

int main() {
    CHECK(dynlib_data == 4242);
    CHECK(dynlib_data_address() == &dynlib_data);
    dynlib_data = 5;
    CHECK(*dynlib_data_address() == 5);
    CHECK(std::strcmp(dynlib_text, "text") == 0);
    CHECK(std::strcmp(dynlib_constructed(), "constructed") == 0);
    CHECK(dynlib_once() == 1);

    char* copy = dynlib_strdup("shared heap");
    CHECK(copy && std::strcmp(copy, "shared heap") == 0);
    std::free(copy);

    CHECK(dynlib_tls_bump() == 8);
    int other = 0;
    std::thread([&] { other = dynlib_tls_bump(); }).join();
    CHECK(other == 8);
    CHECK(dynlib_tls_bump() == 9);

    bool caught = false;
    try {
        dynlib_throw(17);
    } catch (const std::runtime_error& error) {
        caught = std::strcmp(error.what(), "17") == 0;
    }
    CHECK(caught);

    std::printf("dyntest: %d failed\n", failed);
    return failed != 0;
}
