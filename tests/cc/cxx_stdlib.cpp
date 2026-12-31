#include <iostream>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <memory>
#include <numeric>
using namespace std;

struct Animal {
    string name;
    Animal(const string &n) : name(n) {}
    virtual ~Animal() {}
    virtual string speak() const { return "..."; }
};
struct Dog : Animal {
    Dog(const string &n) : Animal(n) {}
    string speak() const override { return "Woof"; }
};
struct Cat : Animal {
    Cat(const string &n) : Animal(n) {}
    string speak() const override { return "Meow"; }
};

int main() {
    string s = "hello";
    s += ", world";
    cout << s << " (" << s.size() << ")" << endl;
    vector<int> v = {5, 3, 9, 1, 7};
    sort(v.begin(), v.end());
    for (int x : v) cout << x << ' ';
    cout << endl;
    sort(v.begin(), v.end(), [](int a, int b) { return a > b; });
    for (auto x : v) cout << x << ' ';
    cout << "\nsum " << accumulate(v.begin(), v.end(), 0) << endl;
    map<string, int> m;
    m["apple"] = 3;
    m["banana"] += 2;
    m["apple"]++;
    for (auto &p : m) cout << p.first << "=" << p.second << endl;
    vector<unique_ptr<Animal>> zoo;
    zoo.push_back(make_unique<Dog>("rex"));
    zoo.push_back(make_unique<Cat>("tom"));
    for (auto &a : zoo) cout << a->name << " says " << a->speak() << endl;
    vector<string> words;
    for (int i = 0; i < 3; i++) words.push_back("w" + to_string(i));
    cout << words[0] + words[2] << endl;
    int total = 0;
    for_each(v.begin(), v.end(), [&](int x) { total += x; });
    cout << "total " << total << endl;
    return 0;
}
