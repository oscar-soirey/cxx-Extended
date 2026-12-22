#include <vector>
#include <map>
#include <string>
// digits, raw strings, attributes, etc.
struct [[nodiscard]] S { int x; };
template <class T, int N = (3 > 2)> struct Q { T d[N]; };
template <> struct Q<bool, 7> { int y = 1; };
int get = 3; int set = 4; int property = 5; int value = 6; int func = 2; 
int safe = 1; int unsafe = 2; int spawn = 3; int parallel = 4; int lock = 5; int as = 6;
struct safe_ { int safe; int lock() { return safe; } int spawn(int x) { return x; } };
int parallels(std::vector<int>& safe) { safe_ unsafe{1}; return unsafe.lock() + unsafe.spawn(2) + safe[0] + ::parallel; }
int defer = 9; int match = 3; int signal = 4;
namespace a::b { inline namespace v1 { int f(int x) { return x; } } }
int operator""_z(unsigned long long v) { return (int)v; }
auto tr(int a) -> int { return a; }
int fnptr(int (*f)(int), int v) { return f(v); }
#if 1
int cond() { return 1; }
#else
int cond() { return 2;
#endif
const char* rs = R"x(@register } " ) match defer { )x"; 
const char* u8s = "a\"b"; char ch = '"'; long sep = 1'000'000; wchar_t w = L'x';
struct Bf { int a : 3; int b : 5; };
enum Old { A1 = 1 << 3, B1 }; enum class U : unsigned char { X };
int main() { int a=1,b=2; bool c = a < b && b > a; goto end; end: ; std::map<int, std::vector<std::vector<int>>> m; m[1] = {{1,2},{3}};
 int r = property + match; r = defer; match = 4; defer = 3; 
 auto l = []<class T>(T t) mutable noexcept -> T { return t; }; 
 extern int zz; return fnptr(tr, 0) + (c ? 0 : 1) + (int)(sep - 1'000'000) + ((r >>= 0), 0); }
