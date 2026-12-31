// c++ primes.cpp -o primes && ./primes 50
#include <cstdlib>
#include <iostream>
#include <vector>

// the primes up to n, by the sieve of Eratosthenes
static std::vector<int> primes(int n) {
    std::vector<bool> composite(n + 1, false);
    std::vector<int> out;
    for (int i = 2; i <= n; i++) {
        if (composite[i]) continue;
        out.push_back(i);
        for (int j = i * i; j <= n; j += i) composite[j] = true;
    }
    return out;
}

int main(int argc, char **argv) {
    int n = argc > 1 ? std::atoi(argv[1]) : 50;
    std::vector<int> ps = primes(n);
    for (size_t i = 0; i < ps.size(); i++) std::cout << (i ? " " : "") << ps[i];
    std::cout << "\n";
    return 0;
}
