// A dynamically linked C++ program, built on the host with g++ and run
// unmodified on exs with the host's libstdc++, libgcc_s, libm and libc:
// static constructors, exceptions (unwinding through libgcc_s), the
// standard containers and algorithms, iostreams, std::thread with a mutex,
// virtual calls and RTTI. Prints one line per check and "cxx: all passed".
#include <algorithm>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <typeinfo>
#include <vector>

static int failures;

static void check(bool ok, const char *what) {
    std::cout << (ok ? "ok: " : "FAILED: ") << what << std::endl;
    if (!ok) failures++;
}

struct Init {
    int value = 0;
    Init() { value = 42; }
};
static Init init; // runs before main

struct Shape {
    virtual ~Shape() = default;
    virtual double area() const = 0;
};
struct Square : Shape {
    double s;
    explicit Square(double s) : s(s) {}
    double area() const override { return s * s; }
};

static int thrower(int depth) {
    if (depth == 0) throw std::runtime_error("deep");
    return thrower(depth - 1) + 1;
}

int main() {
    check(init.value == 42, "static constructors run before main");

    bool caught = false;
    try {
        thrower(10);
    } catch (const std::runtime_error &e) {
        caught = std::string(e.what()) == "deep";
    }
    check(caught, "an exception unwinds ten frames");

    std::vector<int> v{5, 3, 9, 1, 7};
    std::sort(v.begin(), v.end());
    check(v == std::vector<int>({1, 3, 5, 7, 9}), "std::vector and std::sort");

    std::map<std::string, int> words;
    std::istringstream in("war thunder war tanks war planes");
    for (std::string w; in >> w;) words[w]++;
    check(words["war"] == 3 && words.size() == 4, "std::map and std::istringstream");

    std::unique_ptr<Shape> sh = std::make_unique<Square>(3.0);
    check(sh->area() == 9.0 && typeid(*sh) == typeid(Square), "virtual calls and RTTI");
    check(dynamic_cast<Square *>(sh.get()) != nullptr, "dynamic_cast");

    std::mutex mu;
    long total = 0;
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; t++)
        threads.emplace_back([&] {
            for (int i = 0; i < 1000; i++) {
                std::lock_guard<std::mutex> g(mu);
                total++;
            }
        });
    for (auto &t : threads) t.join();
    check(total == 4000, "std::thread and std::mutex");

    std::ostringstream os;
    os.precision(3);
    os << std::fixed << 2.5 << " " << std::hex << 255;
    check(os.str() == "2.500 ff", "iostream formatting");

    std::cout << (failures ? "cxx: FAILED" : "cxx: all passed") << std::endl;
    return failures != 0;
}
