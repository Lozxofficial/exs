// Language features: namespaces, overloading, operators, templates, enums, statics, lambdas.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <functional>

namespace math {
namespace detail {
inline int sq(int x) { return x * x; }
}
struct Vec {
    double x, y;
    Vec(double x = 0, double y = 0) : x(x), y(y) {}
    Vec operator+(const Vec &o) const { return Vec(x + o.x, y + o.y); }
    Vec operator*(double k) const { return Vec(x * k, y * k); }
    Vec &operator+=(const Vec &o) {
        x += o.x;
        y += o.y;
        return *this;
    }
    bool operator==(const Vec &o) const { return x == o.x && y == o.y; }
    double dot(const Vec &o) const { return x * o.x + y * o.y; }
};
Vec operator-(const Vec &a, const Vec &b) { return Vec(a.x - b.x, a.y - b.y); }
}

enum class Color { Red, Green = 5, Blue };
enum Plain { A, B, C };

const char *name(Color c) {
    switch (c) {
    case Color::Red: return "red";
    case Color::Green: return "green";
    case Color::Blue: return "blue";
    }
    return "?";
}

int over(int) { return 1; }
int over(double) { return 2; }
int over(const char *) { return 3; }
int over(const std::string &) { return 4; }
int over(int, int) { return 5; }

template <class T, int N> struct Array {
    T data[N];
    int size() const { return N; }
    T &operator[](int i) { return data[i]; }
};

template <class T> T sum(const std::vector<T> &v) {
    T s = T();
    for (const T &x : v) s += x;
    return s;
}

template <> struct Array<char, 0> {
    int size() const { return -1; }
};

struct Counter {
    static int count;
    static int next() { return ++count; }
    int value = 42;
    int other{7};
};
int Counter::count = 0;

class Stack {
    std::vector<int> items;

public:
    void push(int x) { items.push_back(x); }
    int pop() {
        int x = items.back();
        items.pop_back();
        return x;
    }
    bool empty() const { return items.empty(); }
    size_t size() const { return items.size(); }
};

struct Shape {
    virtual double area() const = 0;
    virtual const char *kind() const { return "shape"; }
    virtual ~Shape() {}
};
struct Sq : Shape {
    double s;
    Sq(double s) : s(s) {}
    double area() const override { return s * s; }
    const char *kind() const override { return "square"; }
};
struct Circle : Shape {
    double r;
    Circle(double r) : r(r) {}
    double area() const override { return 3.0 * r * r; }
};

int apply(int (*f)(int), int x) { return f(x); }
int triple(int x) { return 3 * x; }

int main() {
    math::Vec a(1, 2), b(3, 4);
    math::Vec c = a + b * 2;
    c += a;
    math::Vec d = c - a;
    printf("%g %g %g %d\n", c.x, c.y, a.dot(b), (int)(d == math::Vec(7, 10)));
    printf("%d\n", math::detail::sq(9));
    printf("%s %s %d %d\n", name(Color::Green), name(Color::Blue), (int)Color::Blue, B + C);
    std::string s = "str";
    printf("%d %d %d %d %d\n", over(1), over(1.5), over("x"), over(s), over(1, 2));
    Array<int, 4> arr;
    for (int i = 0; i < arr.size(); i++) arr[i] = i * i;
    printf("%d %d %d\n", arr.size(), arr[3], Array<char, 0>().size());
    std::vector<double> dv = {1.5, 2.5, 3.0};
    std::vector<std::string> sv = {"a", "b", "c"};
    printf("%g %s\n", sum(dv), sum(sv).c_str());
    Counter::next();
    Counter::next();
    Counter k;
    printf("%d %d %d\n", Counter::count, k.value, k.other);
    Stack st;
    for (int i = 0; i < 5; i++) st.push(i * 10);
    printf("%zu", st.size());
    while (!st.empty()) printf(" %d", st.pop());
    printf("\n");
    std::vector<Shape *> shapes;
    shapes.push_back(new Sq(2));
    shapes.push_back(new Circle(1));
    double total = 0;
    for (Shape *p : shapes) {
        printf("%s %g\n", p->kind(), p->area());
        total += p->area();
    }
    for (Shape *p : shapes) delete p;
    printf("total %g\n", total);
    int base = 10;
    auto add = [base](int x) { return x + base; };
    auto bump = [&base]() { base++; };
    bump();
    bump();
    printf("%d %d\n", add(1), base);
    std::vector<int> nums = {4, 8, 15, 16, 23, 42};
    int evens = std::count_if(nums.begin(), nums.end(), [](int n) { return n % 2 == 0; });
    auto it = std::find(nums.begin(), nums.end(), 16);
    printf("%d %d\n", evens, (int)(it - nums.begin()));
    std::sort(nums.begin(), nums.end(), std::greater<int>());
    printf("%d %d\n", nums[0], nums[5]);
    printf("%d\n", apply(triple, 7));
    std::map<std::string, std::vector<int>> groups;
    groups["odd"].push_back(1);
    groups["even"].push_back(2);
    groups["odd"].push_back(3);
    for (auto &g : groups) {
        printf("%s:", g.first.c_str());
        for (int x : g.second) printf(" %d", x);
        printf("\n");
    }
    std::string text = "the quick brown fox";
    size_t pos = text.find("quick");
    std::string word = text.substr(pos, 5);
    std::string up;
    for (char ch : word) up += (char)(ch - 32);
    printf("%zu %s %s %d\n", pos, word.c_str(), up.c_str(), (int)(text < std::string("zebra")));
    int x = 5;
    int &r = x;
    r *= 3;
    const int &cr = x + 1;
    printf("%d %d\n", x, cr);
    auto [p1, p2] = std::pair<int, int>(1, 2);
    printf("%d %d\n", p1, p2);
    return 0;
}
