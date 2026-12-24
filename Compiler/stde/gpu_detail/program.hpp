// <gpu>, internal: the program of a loop, independent of any graphics card.
//
// A `gpu for` is recorded as a list of statements over typed expressions
// (trace.hpp). Each technology then writes it in its own language: source.hpp
// for OpenCL C, CUDA, HIP, Metal and HLSL, spirv.hpp for Vulkan.
//
// Every conversion is a node of its own: the types were decided by the C++
// compiler, and the generators have no rule of C++ to know.

#ifndef CXXE_STDE_GPU_PROGRAM
#define CXXE_STDE_GPU_PROGRAM

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace stde::detail::gpu {

/// This loop cannot run on this device: the processor takes it.
struct Unsupported : std::runtime_error {
    using std::runtime_error::runtime_error;
};

enum class Type : std::uint8_t { Bool, I8, U8, I16, U16, I32, U32, I64, U64, F32, F64 };

constexpr unsigned size_of(Type t) {
    constexpr unsigned sizes[] = {1, 1, 1, 2, 2, 4, 4, 8, 8, 4, 8};
    return sizes[static_cast<int>(t)];
}
constexpr bool is_float(Type t) { return t == Type::F32 || t == Type::F64; }
constexpr bool is_signed(Type t) { return t == Type::I8 || t == Type::I16 || t == Type::I32 || t == Type::I64; }
constexpr bool is_narrow(Type t) { return size_of(t) < 4 && t != Type::Bool; }

/// The type of a C++ number or enum.
template <class T>
constexpr Type type_of() {
    if constexpr (std::is_enum_v<T>) return type_of<std::underlying_type_t<T>>();
    else if constexpr (std::is_same_v<T, bool>) return Type::Bool;
    else if constexpr (std::is_floating_point_v<T>) {
        static_assert(sizeof(T) <= 8, "long double does not exist on a GPU: use double");
        return sizeof(T) == 4 ? Type::F32 : Type::F64;
    } else {
        static_assert(std::is_integral_v<T> && sizeof(T) <= 8, "this type cannot be used on a GPU");
        constexpr bool s = std::is_signed_v<T>;
        return sizeof(T) == 1 ? (s ? Type::I8 : Type::U8) : sizeof(T) == 2 ? (s ? Type::I16 : Type::U16) : sizeof(T) == 4 ? (s ? Type::I32 : Type::U32) : (s ? Type::I64 : Type::U64);
    }
}

enum class Op : std::uint8_t {
    Const,  // bits: the value
    Index,  // turn of the loop, U32
    Local,  // variable `target`, element a if it is an array
    Load,   // element a of buffer `target`
    Cast,   // a converted like static_cast
    Bits,   // the bits of a as another type of the same size
    Join,   // 64 bits made of a (low) and b (high)
    Neg, Invert, Not,
    Add, Sub, Mul, Div, Rem, And, Or, Xor, Shl, Shr,
    Less, LessEqual, Equal, NotEqual,
    Both, Either, // && and ||: b is only evaluated when it matters
    Select, // a ? b : c
    Call    // math(a, b, c)
};

enum class Math : std::uint8_t {
    Sqrt, Sin, Cos, Tan, Asin, Acos, Atan, Sinh, Cosh, Tanh, Exp, Exp2, Log, Log2, Log10,
    Abs, Floor, Ceil, Trunc, Round, IsNan, IsInf, // one argument
    Atan2, Pow, Fmod, Fmin, Fmax,                 // two
    Fma                                           // three
};

using NodeId = std::uint32_t;
constexpr NodeId none = 0xffffffffu;

struct Node {
    Op op;
    Type type;
    Math math = Math::Sqrt;
    std::uint32_t target = none;
    NodeId a = none, b = none, c = none;
    std::uint64_t bits = 0;
};

/// A variable of the loop body, or an array when count is not 0.
struct Variable {
    Type type;
    std::uint32_t count;
};

/// Memory of the program that the loop uses. Buffer 0 holds the numbers and
/// the small structs, as U32.
struct Buffer {
    Type type;
    bool read = false, written = false, atomic = false;
};

struct Statement {
    enum Kind : std::uint8_t {
        Set,      // variable target[index] = value
        Store,    // buffer target[index] = value
        Merge,    // the bits `extra` of buffer target[index] become those of value
        Atomic,   // buffer target[index] is combined with value; its old value goes to variable extra
        If, Else, EndIf, // value: the condition
        Loop, EndLoop, Break, Continue, Return
    } kind;
    Op op = Op::Add;  // Atomic: Add, Less (min) or LessEqual (max)
    std::uint32_t target = none;
    NodeId index = none, value = none, extra = none;
};

struct Program {
    std::vector<Node> nodes;
    std::vector<Statement> statements;
    std::vector<Variable> variables;
    std::vector<Buffer> buffers{{Type::U32}};
    std::vector<char> used; // nodes that a statement needs

    const Node& operator[](NodeId id) const { return nodes[id]; }

    /// Everything that makes a program different from another one.
    std::string key() const {
        std::string k;
        const auto add = [&k](std::uint64_t v) { do { k += static_cast<char>((v & 127) | (v > 127 ? 128 : 0)); v >>= 7; } while (v); };
        for (const auto& b : buffers) { add(static_cast<int>(b.type)); add((b.read ? 1u : 0u) + (b.written ? 2u : 0u)); }
        k += '|';
        for (const auto& v : variables) { add(static_cast<int>(v.type)); add(v.count); }
        k += '|';
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            const Node& n = nodes[i];
            if (!used[i]) { add(255); continue; }
            add(static_cast<int>(n.op)); add(static_cast<int>(n.type)); add(static_cast<int>(n.math));
            add(n.target + 1u); add(n.a + 1u); add(n.b + 1u); add(n.c + 1u); add(n.bits);
        }
        k += '|';
        for (const auto& s : statements) { add(s.kind); add(static_cast<int>(s.op)); add(s.target + 1u); add(s.index + 1u); add(s.value + 1u); add(s.extra + 1u); }
        return k;
    }

    /// Marks the nodes in use, and what is read. Called once, at the end.
    void finish() {
        used.assign(nodes.size(), 0);
        for (const auto& s : statements) {
            use(s.index);
            use(s.value);
            if (s.kind == Statement::Merge) use(s.extra);
            if (s.kind == Statement::Store || s.kind == Statement::Merge || s.kind == Statement::Atomic) buffers[s.target].written = true;
            if (s.kind == Statement::Atomic || s.kind == Statement::Merge) buffers[s.target].atomic = buffers[s.target].read = true;
        }
    }

    /// Is a type of this size used somewhere? Tells what the device must support.
    template <class Test>
    bool uses(Test&& test) const {
        for (std::size_t i = 0; i < nodes.size(); ++i) if (used[i] && test(nodes[i].type)) return true;
        for (const auto& v : variables) if (test(v.type)) return true;
        for (const auto& b : buffers) if ((b.read || b.written) && test(b.type)) return true;
        return false;
    }
    bool uses_int64() const { return uses([](Type t) { return t == Type::I64 || t == Type::U64; }); }
    bool uses_double() const { return uses([](Type t) { return t == Type::F64; }); }

private:
    void use(NodeId id) {
        if (id == none || used[id]) return;
        used[id] = 1;
        const Node& n = nodes[id];
        if (n.op == Op::Load) buffers[n.target].read = true;
        use(n.a);
        use(n.b);
        use(n.c);
    }
};

/// The bits of a number, as kept in a constant.
template <class T>
std::uint64_t bits_of(T value) {
    if constexpr (std::is_floating_point_v<T>) {
        std::uint64_t bits = 0;
        if constexpr (sizeof(T) == 4) { std::uint32_t b; std::memcpy(&b, &value, 4); bits = b; } else std::memcpy(&bits, &value, 8);
        return bits;
    } else return static_cast<std::uint64_t>(static_cast<std::int64_t>(value)); // the sign is extended
}
inline float float_of(std::uint64_t bits) { float f; const auto b = static_cast<std::uint32_t>(bits); std::memcpy(&f, &b, 4); return f; }
inline double double_of(std::uint64_t bits) { double d; std::memcpy(&d, &bits, 8); return d; }

} // namespace stde::detail::gpu

#endif // CXXE_STDE_GPU_PROGRAM
