#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>
namespace demo { struct Sorter { __attribute__((noinline)) void run(std::vector<int>& v) { std::sort(v.begin(), v.end()); } }; }
int main() { std::vector<int> v(8000000); std::mt19937 g(1); for (auto& x : v) x = g(); demo::Sorter s; s.run(v); std::printf("%d\n", v[0] < v[1]); }
