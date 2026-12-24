// <gpu>, internal: writes a Program in OpenCL C, CUDA (also read by HIP), Metal
// or HLSL. These languages are close to C: one generator is enough, with their
// differences in the functions of the class below.

#ifndef CXXE_STDE_GPU_SOURCE
#define CXXE_STDE_GPU_SOURCE

#include "program.hpp"

#include <cstdio>
#include <string>

namespace stde::detail::gpu {

enum class Language { OpenCl, Cuda, Metal, Hlsl };

/// Turns that a group runs together, and groups in a row of a dispatch: the
/// graphics interfaces do not accept more.
constexpr std::uint32_t group_size = 64, groups_per_row = 65535;

class SourceWriter {
    const Program& program_;
    const Language language_;
    std::string out_;
    int depth_ = 1;

    static std::string number(std::uint64_t v) { return std::to_string(v); }
    static std::string name(const char* prefix, std::uint32_t i) { return prefix + std::to_string(i); }

    /// HLSL only has integers of 32 bits.
    bool packs(Type t) const { return language_ == Language::Hlsl && is_narrow(t); }

    const char* type(Type t) const {
        static constexpr const char* opencl[] = {"bool", "char", "uchar", "short", "ushort", "int", "uint", "long", "ulong", "float", "double"};
        static constexpr const char* cuda[] = {"bool", "signed char", "unsigned char", "short", "unsigned short", "int", "unsigned", "long long", "unsigned long long", "float", "double"};
        static constexpr const char* hlsl[] = {"bool", "int", "uint", "int", "uint", "int", "uint", "", "", "float", ""};
        const auto i = static_cast<int>(t);
        return language_ == Language::Cuda ? cuda[i] : language_ == Language::Hlsl ? hlsl[i] : opencl[i];
    }

    std::string bits_as(Type t, const std::string& x) const {
        switch (language_) {
        case Language::OpenCl: return "as_" + std::string(type(t)) + "(" + x + ")";
        case Language::Cuda: return "cxxe_bits<" + std::string(type(t)) + ">(" + x + ")";
        case Language::Metal: return "as_type<" + std::string(type(t)) + ">(" + x + ")";
        default: return "as" + std::string(type(t)) + "(" + x + ")";
        }
    }

    std::string literal(Type t, std::uint64_t bits) const {
        char text[64];
        const auto low = static_cast<std::uint32_t>(bits);
        switch (t) {
        case Type::Bool: return bits ? "true" : "false";
        case Type::I8: case Type::I16: case Type::I32: {
            const auto v = static_cast<std::int32_t>(low);
            if (v == INT32_MIN) return "(-2147483647 - 1)";
            return v < 0 ? "(" + std::to_string(v) + ")" : std::to_string(v);
        }
        case Type::U8: case Type::U16: case Type::U32: return number(low) + "u";
        case Type::I64: case Type::U64: {
            const std::string unsigned_text = number(bits) + (language_ == Language::Cuda ? "ull" : "ul");
            return t == Type::U64 ? unsigned_text : "((" + std::string(type(t)) + ")" + unsigned_text + ")";
        }
        case Type::F32: {
            const float f = float_of(bits);
            if (language_ == Language::Hlsl || f != f || f - f != 0) return bits_as(t, number(low) + "u");
            std::snprintf(text, sizeof text, "%.9g", static_cast<double>(f));
            break;
        }
        default: {
            const double d = double_of(bits);
            if (d != d || d - d != 0) return bits_as(t, literal(Type::U64, bits));
            std::snprintf(text, sizeof text, "%.17g", d);
        }
        }
        std::string s = text;
        for (char& c : s) if (c == ',') c = '.'; // locale
        if (s.find_first_of(".e") == std::string::npos) s += ".0";
        if (t == Type::F32) s += 'f';
        return s[0] == '-' ? "(" + s + ")" : s;
    }

    std::string cast(Type to, const std::string& x) const {
        if (packs(to)) {
            const int bits = size_of(to) == 1 ? 8 : 16;
            if (!is_signed(to)) return "((uint)(" + x + ") & " + (bits == 8 ? "255u" : "65535u") + ")";
            return "((int)((uint)(int)(" + x + ") << " + std::to_string(32 - bits) + ") >> " + std::to_string(32 - bits) + ")";
        }
        return "((" + std::string(type(to)) + ")(" + x + "))";
    }

    std::string function(Math f, Type t) const {
        static constexpr const char* names[] = {"sqrt", "sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh", "exp", "exp2", "log", "log2", "log10",
            "fabs", "floor", "ceil", "trunc", "round", "isnan", "isinf", "atan2", "pow", "fmod", "fmin", "fmax", "fma"};
        std::string s = names[static_cast<int>(f)];
        if (f == Math::IsNan || f == Math::IsInf) return s;
        if (language_ == Language::Cuda && t == Type::F32) return s + 'f';
        if (language_ == Language::Hlsl) {
            if (f == Math::Abs) return "abs";
            if (f == Math::Fmin) return "min";
            if (f == Math::Fmax) return "max";
            if (f == Math::Fma) return "mad";
        }
        return s;
    }

    static const char* symbol(Op op) {
        switch (op) {
        case Op::Add: return " + ";
        case Op::Sub: return " - ";
        case Op::Mul: return " * ";
        case Op::Div: return " / ";
        case Op::Rem: return " % ";
        case Op::And: return " & ";
        case Op::Or: return " | ";
        case Op::Xor: return " ^ ";
        case Op::Shl: return " << ";
        case Op::Shr: return " >> ";
        case Op::Less: return " < ";
        case Op::LessEqual: return " <= ";
        case Op::Equal: return " == ";
        case Op::NotEqual: return " != ";
        case Op::Both: return " && ";
        default: return " || ";
        }
    }

    std::string expression(NodeId id) const {
        const Node& n = program_[id];
        switch (n.op) {
        case Op::Const: return literal(n.type, n.bits);
        case Op::Index: return "index";
        case Op::Local: return name("v", n.target) + (n.a == none ? "" : "[" + expression(n.a) + "]");
        case Op::Load: return load(n);
        case Op::Cast: return cast(n.type, expression(n.a));
        case Op::Bits: return bits_as(n.type, expression(n.a));
        case Op::Join: return "((" + cast(Type::U64, expression(n.b)) + " << 32) | " + cast(Type::U64, expression(n.a)) + ")";
        case Op::Neg: return "(-" + expression(n.a) + ")";
        case Op::Invert: return "(~" + expression(n.a) + ")";
        case Op::Not: return "(!" + expression(n.a) + ")";
        case Op::Select: return "(" + expression(n.a) + " ? " + expression(n.b) + " : " + expression(n.c) + ")";
        case Op::Call: {
            std::string s = function(n.math, program_[n.a].type) + "(" + expression(n.a);
            if (n.b != none) s += ", " + expression(n.b);
            if (n.c != none) s += ", " + expression(n.c);
            return s + ")";
        }
        default: return "(" + expression(n.a) + symbol(n.op) + expression(n.b) + ")";
        }
    }

    std::string load(const Node& n) const {
        const std::string b = name("b", n.target), i = expression(n.a);
        if (!packs(n.type)) return b + "[" + i + "]";
        const bool byte = size_of(n.type) == 1; // several elements in each word
        return cast(n.type, b + "[" + i + (byte ? " >> 2] >> ((" : " >> 1] >> ((") + i + (byte ? " & 3u) * 8u)" : " & 1u) * 16u)"));
    }

    void line(const std::string& text) {
        out_.append(static_cast<std::size_t>(depth_) * 4, ' ');
        out_ += text;
        out_ += '\n';
    }

    /// Replaces the bits `mask` of a word, whatever happens to the others. The
    /// new ones may depend on the old ones: they are computed first.
    void merge(const std::string& buffer, const std::string& index, const std::string& mask, const std::string& bits) {
        const std::string u = type(Type::U32), word = buffer + "[at]";
        std::string s = "{ const " + u + " at = " + index + ", mask = " + mask + ", bits = " + bits + "; ";
        switch (language_) {
        case Language::OpenCl: s += "atomic_and((volatile __global uint*)&" + word + ", ~mask); atomic_or((volatile __global uint*)&" + word + ", bits); }"; break;
        case Language::Cuda: s += "atomicAnd(&" + word + ", ~mask); atomicOr(&" + word + ", bits); }"; break;
        case Language::Metal:
            s += "atomic_fetch_and_explicit((device atomic_uint*)&" + word + ", ~mask, memory_order_relaxed); atomic_fetch_or_explicit((device atomic_uint*)&" + word + ", bits, memory_order_relaxed); }";
            break;
        case Language::Hlsl: s += "InterlockedAnd(" + word + ", ~mask); InterlockedOr(" + word + ", bits); }";
        }
        line(s);
    }

    void atomic(const Statement& s) {
        const Type t = program_.buffers[s.target].type;
        const std::string place = name("b", s.target) + "[" + expression(s.index) + "]", v = expression(s.value), old = name("v", s.extra);
        const int which = s.op == Op::Add ? 0 : s.op == Op::Less ? 1 : 2;
        static constexpr const char* opencl[] = {"atomic_add", "atomic_min", "atomic_max"};
        static constexpr const char* cuda[] = {"atomicAdd", "atomicMin", "atomicMax"};
        static constexpr const char* metal[] = {"add", "min", "max"};
        static constexpr const char* hlsl[] = {"InterlockedAdd", "InterlockedMin", "InterlockedMax"};
        switch (language_) {
        case Language::OpenCl: line(old + " = " + opencl[which] + "((volatile __global " + type(t) + "*)&" + place + ", " + v + ");"); break;
        case Language::Cuda: line(old + " = " + cuda[which] + "(&" + place + ", " + v + ");"); break;
        case Language::Metal:
            line(old + " = atomic_fetch_" + metal[which] + "_explicit((device atomic_" + type(t) + "*)&" + place + ", " + v + ", memory_order_relaxed);");
            break;
        case Language::Hlsl: line(std::string(hlsl[which]) + "(" + place + ", " + v + ", " + old + ");");
        }
    }

    void statement(const Statement& s) {
        switch (s.kind) {
        case Statement::Set: line(name("v", s.target) + (s.index == none ? "" : "[" + expression(s.index) + "]") + " = " + expression(s.value) + ";"); break;
        case Statement::Store: {
            const Type t = program_.buffers[s.target].type;
            const std::string b = name("b", s.target), i = expression(s.index);
            if (!packs(t)) { line(b + "[" + i + "] = " + expression(s.value) + ";"); break; }
            const bool byte = size_of(t) == 1;
            const std::string shift = "((" + i + (byte ? " & 3u) * 8u)" : " & 1u) * 16u)"), all = byte ? "255u" : "65535u";
            merge(b, i + (byte ? " >> 2" : " >> 1"), "(" + all + " << " + shift + ")", "(((uint)" + expression(s.value) + " & " + all + ") << " + shift + ")");
            break;
        }
        case Statement::Merge: merge(name("b", s.target), expression(s.index), expression(s.extra), expression(s.value)); break;
        case Statement::Atomic: atomic(s); break;
        case Statement::If: line("if (" + expression(s.value) + ") {"); ++depth_; break;
        case Statement::Else: --depth_; line("} else {"); ++depth_; break;
        case Statement::Loop: line(language_ == Language::Hlsl ? "[loop] while (true) {" : "for (;;) {"); ++depth_; break;
        case Statement::EndIf: case Statement::EndLoop: --depth_; line("}"); break;
        case Statement::Break: line("break;"); break;
        case Statement::Continue: line("continue;"); break;
        case Statement::Return: line("return;"); break;
        }
    }

    bool bound(std::size_t b) const { return b == 0 || program_.buffers[b].read || program_.buffers[b].written; }

    /// Everything before the first statement of the body.
    void header() {
        const auto& buffers = program_.buffers;
        std::string parameters;
        for (std::uint32_t b = 0; b < buffers.size(); ++b) {
            if (!bound(b)) continue;
            const std::string constant = buffers[b].written ? "" : "const ", t = type(buffers[b].type);
            if (!parameters.empty()) parameters += ", ";
            switch (language_) {
            case Language::OpenCl: parameters += "__global " + constant + t + "* " + name("b", b); break;
            case Language::Cuda: parameters += constant + t + "* " + name("b", b); break;
            case Language::Metal: parameters += "device " + constant + t + "* " + name("b", b) + " [[buffer(" + number(b) + ")]]"; break;
            case Language::Hlsl:
                out_ += (buffers[b].written ? "RWStructuredBuffer<" : "StructuredBuffer<") + (packs(buffers[b].type) ? std::string("uint") : t) + "> " + name("b", b) +
                        " : register(" + (buffers[b].written ? "u" : "t") + number(hlsl_slot(program_, b)) + ");\n";
            }
        }
        switch (language_) {
        case Language::OpenCl:
            if (program_.uses_double()) out_ += "#pragma OPENCL EXTENSION cl_khr_fp64 : enable\n";
            out_ += "__kernel void cxxe_kernel(" + parameters + ") {\n    const uint index = (uint)get_global_id(0);\n";
            break;
        case Language::Cuda:
            out_ += "template <class T, class U> __device__ inline T cxxe_bits(U u) { union { U from; T to; } bits; bits.from = u; return bits.to; }\n"
                    "extern \"C\" __global__ void cxxe_kernel(" + parameters + ") {\n    const unsigned index = blockIdx.x * blockDim.x + threadIdx.x;\n";
            break;
        case Language::Metal:
            out_ += "#include <metal_stdlib>\nusing namespace metal;\nkernel void cxxe_kernel(" + parameters + ", uint index [[thread_position_in_grid]]) {\n";
            break;
        case Language::Hlsl:
            out_ += "[numthreads(" + number(group_size) + ", 1, 1)] void cxxe_kernel(uint3 cxxe_id : SV_DispatchThreadID) {\n    const uint index = cxxe_id.x + cxxe_id.y * " +
                    number(std::uint64_t(group_size) * groups_per_row) + "u;\n";
        }
        line("if (index >= b0[0]) return;"); // the last group is not full
        for (std::uint32_t v = 0; v < program_.variables.size(); ++v) {
            const Variable& variable = program_.variables[v];
            std::string s = std::string(type(variable.type)) + " " + name("v", v);
            if (variable.count) s += "[" + number(variable.count) + "]";
            else if (language_ == Language::Hlsl) s += " = (" + std::string(type(variable.type)) + ")0";
            line(s + ";");
        }
    }

public:
    SourceWriter(const Program& program, Language language) : program_(program), language_(language) {}

    std::string write() {
        header();
        for (const auto& s : program_.statements) statement(s);
        return out_ + "}\n";
    }

    /// Direct3D numbers the buffers that are written apart from the others.
    static std::uint32_t hlsl_slot(const Program& program, std::size_t buffer) {
        std::uint32_t slot = 0;
        for (std::size_t b = 0; b < buffer; ++b)
            if ((b == 0 || program.buffers[b].read || program.buffers[b].written) && program.buffers[b].written == program.buffers[buffer].written) ++slot;
        return slot;
    }
};

inline std::string write_source(const Program& program, Language language) { return SourceWriter(program, language).write(); }

} // namespace stde::detail::gpu

#endif // CXXE_STDE_GPU_SOURCE
