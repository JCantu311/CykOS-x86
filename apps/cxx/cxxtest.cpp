// C++ runtime on CykOS, built with the i686-cykos cross toolchain: exceptions,
// RTTI, std::format, aligned new, thread_local, static destructors, wstring.
// Prints "cxxtest: N failed".
#include <iostream>
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <stdexcept>
#include <algorithm>
#include <format>
#include <cmath>
#include <sstream>
#include <typeinfo>
#include <functional>
#include <optional>
#include <variant>
#include <chrono>
#include <cstdlib>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::cout << "FAIL line " << __LINE__ << ": " #cond "\n"; failures++; } } while (0)

struct Global {
    int value = 0;
    Global() { value = 42; }
    ~Global() { std::printf("cxxtest: static destructor ran\n"); }
};
static Global g_global;

struct Base { virtual ~Base() = default; virtual std::string name() const { return "Base"; } };
struct Derived : Base { std::string name() const override { return "Derived"; } };

struct alignas(64) Wide { double v[8]; };
thread_local int tls_value = 7;

static int thrower(int depth) {
    if (depth == 0) throw std::runtime_error("deep error");
    std::string keep = "frame " + std::to_string(depth);   // destructor must run while unwinding
    return thrower(depth - 1) + (int)keep.size();
}

int main() {
    CHECK(g_global.value == 42);

    try { thrower(10); CHECK(false); }
    catch (const std::runtime_error& e) { CHECK(std::string(e.what()) == "deep error"); }

    try { throw 123; } catch (int v) { CHECK(v == 123); }
    try { std::vector<int> v; (void)v.at(5); CHECK(false); } catch (const std::out_of_range&) {}

    std::unique_ptr<Base> b = std::make_unique<Derived>();
    CHECK(b->name() == "Derived");
    CHECK(dynamic_cast<Derived*>(b.get()) != nullptr);
    CHECK(typeid(*b) == typeid(Derived));

    std::map<std::string, int> m{{"one", 1}, {"two", 2}, {"three", 3}};
    CHECK(m["two"] == 2 && m.size() == 3);
    std::vector<int> v{5, 3, 9, 1};
    std::sort(v.begin(), v.end());
    CHECK(v.front() == 1 && v.back() == 9);

    CHECK(std::format("{:>6}|{:.3f}|{}", "hi", 3.14159, 42) == "    hi|3.142|42");
    std::ostringstream os; os << std::hex << 255 << ' ' << 1.5;
    CHECK(os.str() == "ff 1.5");
    CHECK(std::round(2.5) == 3.0 && std::trunc(-2.7) == -2.0 && std::lgamma(1.0) == 0.0);
    CHECK(std::fabs(std::tgamma(5.0) - 24.0) < 1e-12 && std::cbrt(27.0) == 3.0);

    auto w = std::make_unique<Wide>();
    CHECK(reinterpret_cast<std::uintptr_t>(w.get()) % 64 == 0);
    CHECK(++tls_value == 8);

    std::optional<int> o = 5; std::variant<int, std::string> var = std::string("x");
    CHECK(o.value() == 5 && std::get<std::string>(var) == "x");
    std::function<int(int)> sq = [](int x) { return x * x; };
    CHECK(sq(9) == 81);
    auto t0 = std::chrono::steady_clock::now();
    CHECK(std::chrono::steady_clock::now() >= t0);
    CHECK(std::stod("1e3") == 1000.0 && std::stoi("-17") == -17);

    std::wstring ws = L"wide";
    std::wostringstream wos; wos << ws << L' ' << 12;
    CHECK(wos.str() == L"wide 12");

    std::cout << "cxxtest: " << failures << " failed" << std::endl;
    return failures ? 1 : 0;
}
