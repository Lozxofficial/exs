extern "C" int printf(const char *, ...);

struct Point {
    int x, y;
    Point(int a, int b) : x(a), y(b) {}
    int sum() const { return x + y; }
    Point operator+(const Point &o) const { return Point(x + o.x, y + o.y); }
};

class Shape {
public:
    virtual ~Shape() { printf("~Shape\n"); }
    virtual int area() const = 0;
    virtual const char *name() const { return "shape"; }
};

class Rect : public Shape {
    int w, h;
public:
    Rect(int w, int h) : w(w), h(h) {}
    ~Rect() { printf("~Rect\n"); }
    int area() const override { return w * h; }
    const char *name() const override { return "rect"; }
};

namespace geo {
int twice(int x) { return 2 * x; }
double twice(double x) { return 2 * x; }
}

template <class T> T maxof(T a, T b) { return a > b ? a : b; }

template <class T> struct Box {
    T v;
    Box(T v) : v(v) {}
    T get() const { return v; }
};

int add(int a, int b = 10) { return a + b; }

void inc(int &r) { r++; }

int main() {
    Point p(1, 2), q(3, 4);
    Point r = p + q;
    printf("%d %d %d\n", r.x, r.y, r.sum());
    Shape *s = new Rect(3, 4);
    printf("%s %d\n", s->name(), s->area());
    delete s;
    printf("%d %g\n", geo::twice(4), geo::twice(1.5));
    printf("%d %g\n", maxof(3, 7), maxof(2.5, 1.5));
    Box<int> b(42);
    printf("%d\n", b.get());
    printf("%d %d\n", add(1), add(1, 2));
    int n = 5;
    inc(n);
    printf("%d\n", n);
    {
        Rect local(2, 5);
        printf("local %d\n", local.area());
    }
    auto z = maxof<long>(3, 9);
    printf("%ld\n", z);
    return 0;
}
