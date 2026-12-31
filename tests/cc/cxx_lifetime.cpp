// Object lifetimes: construction and destruction order, temporaries, copies.
#include <stdio.h>
#include <string>
#include <vector>

static int live = 0;

struct Tracer {
    int id;
    Tracer(int i) : id(i) {
        live++;
        printf("ctor %d\n", id);
    }
    Tracer(const Tracer &o) : id(o.id + 100) {
        live++;
        printf("copy %d -> %d\n", o.id, id);
    }
    ~Tracer() {
        live--;
        printf("dtor %d\n", id);
    }
    Tracer &operator=(const Tracer &o) {
        printf("assign %d = %d\n", id, o.id);
        id = o.id;
        return *this;
    }
};

struct Holder {
    Tracer a, b;
    Holder() : a(1), b(2) { printf("holder\n"); }
    ~Holder() { printf("~holder\n"); }
};

struct Base {
    Base() { printf("Base()\n"); }
    virtual ~Base() { printf("~Base()\n"); }
};
struct Derived : Base {
    Tracer t;
    Derived() : t(7) { printf("Derived()\n"); }
    ~Derived() { printf("~Derived()\n"); }
};

Tracer make(int i) { return Tracer(i); }
int byvalue(Tracer t) { return t.id; }
int byref(const Tracer &t) { return t.id; }

Tracer global_tracer(99);

int counter() {
    static Tracer once(50);
    return once.id++;
}

int main() {
    printf("main\n");
    {
        Tracer a(10);
        Tracer b = a;
        b = a;
        printf("byvalue %d\n", byvalue(a));
        printf("byref %d\n", byref(a));
        printf("temp %d\n", make(20).id);
    }
    printf("live %d\n", live);
    {
        Holder h;
    }
    {
        Base *p = new Derived;
        delete p;
    }
    for (int i = 0; i < 3; i++) {
        Tracer loop(30 + i);
        if (i == 1) continue;
        printf("body %d\n", i);
    }
    printf("%d %d\n", counter(), counter());
    {
        std::vector<Tracer> v;
        v.reserve(4);
        v.push_back(Tracer(40));
        v.push_back(Tracer(41));
        printf("size %zu\n", v.size());
    }
    Tracer *arr = new Tracer[0];
    delete[] arr;
    printf("live %d\n", live);
    return 0;
}
