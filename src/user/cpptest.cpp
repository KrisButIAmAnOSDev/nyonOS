#include <cstdio>
#include <string>
#include <vector>
#include <memory>

struct Base { virtual const char* who() const { return "Base"; } virtual ~Base() {} };
struct Derived : Base { const char* who() const override { return "Derived"; } };

int main() {
    std::string s = "hello";
    s += " cpp";
    std::vector<int> v = {1, 2, 3};
    int sum = 0;
    for (int x : v) sum += x;
    std::unique_ptr<Base> p(new Derived());
    try { throw 42; } catch (int e) { std::printf("caught=%d\n", e); }
    std::printf("CPP: str=%s sum=%d virt=%s\n", s.c_str(), sum, p->who());
    return 0;
}
