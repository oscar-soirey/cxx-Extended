// <gpu>, internal: writes a Program in SPIR-V, the binary language of Vulkan.
//
// Vulkan has no compiler: the driver reads this. SPIR-V 1.0 only needs what
// every Vulkan driver has. The numbers are those of the specification.

#ifndef CXXE_STDE_GPU_SPIRV
#define CXXE_STDE_GPU_SPIRV

#include "program.hpp"
#include "source.hpp"

#include <map>
#include <utility>
#include <vector>

namespace stde::detail::gpu {

class SpirvWriter {
    using Id = std::uint32_t;
    using Words = std::vector<std::uint32_t>;
    enum Code : std::uint32_t {
        ExtInstImport = 11, ExtInst = 12, MemoryModel = 14, EntryPoint = 15, ExecutionMode = 16, Capability = 17,
        TypeVoid = 19, TypeBool = 20, TypeInt = 21, TypeFloat = 22, TypeVector = 23, TypeArray = 28, TypeRuntimeArray = 29, TypeStruct = 30, TypePointer = 32, TypeFunction = 33,
        ConstantTrue = 41, ConstantFalse = 42, Constant = 43, Function = 54, FunctionEnd = 56, VariableOp = 59, Load = 61, Store = 62, AccessChain = 65,
        Decorate = 71, MemberDecorate = 72, CompositeExtract = 81,
        ConvertFToU = 109, ConvertFToS = 110, ConvertSToF = 111, ConvertUToF = 112, UConvert = 113, SConvert = 114, FConvert = 115, Bitcast = 124,
        SNegate = 126, FNegate = 127, IAdd = 128, FAdd = 129, ISub = 130, FSub = 131, IMul = 132, FMul = 133, UDiv = 134, SDiv = 135, FDiv = 136, UMod = 137, SRem = 138, FRem = 140,
        IsNanOp = 156, IsInfOp = 157, LogicalEqual = 164, LogicalNotEqual = 165, LogicalOr = 166, LogicalAnd = 167, LogicalNot = 168, SelectOp = 169,
        IEqual = 170, INotEqual = 171, UGreaterThanEqual = 174, ULessThan = 176, SLessThan = 177, ULessThanEqual = 178, SLessThanEqual = 179,
        FOrdEqual = 180, FUnordNotEqual = 183, FOrdLessThan = 184, FOrdLessThanEqual = 188,
        ShiftRightLogical = 194, ShiftRightArithmetic = 195, ShiftLeftLogical = 196, BitwiseOr = 197, BitwiseXor = 198, BitwiseAnd = 199, NotOp = 200,
        AtomicIAdd = 234, AtomicSMin = 236, AtomicUMin = 237, AtomicSMax = 238, AtomicUMax = 239, AtomicAnd = 240, AtomicOr = 241,
        LoopMerge = 246, SelectionMerge = 247, Label = 248, Branch = 249, BranchConditional = 250, ReturnOp = 253
    };
    enum Storage : std::uint32_t { Input = 1, Uniform = 2, FunctionStorage = 7 };

    const Program& program_;
    Id next_ = 1;
    Words decorations_, declarations_, locals_, code_;
    std::map<Words, Id> known_; // types and constants, which must be unique
    std::vector<Id> variables_, buffers_;
    Id glsl_ = 0, index_ = 0;

    /// An open If or Loop.
    struct Block { Id merge, other; bool loop; };
    std::vector<Block> blocks_;
    bool ended_ = false; // the current block has its final jump

    Id fresh() { return next_++; }
    static void put(Words& to, std::uint32_t code, const Words& operands) {
        to.push_back(static_cast<std::uint32_t>(operands.size() + 1) << 16 | code);
        to.insert(to.end(), operands.begin(), operands.end());
    }
    static Words with(Words w, const Words& more) { w.insert(w.end(), more.begin(), more.end()); return w; }
    static Words text(const char* s) {
        Words w(std::strlen(s) / 4 + 1);
        std::memcpy(w.data(), s, std::strlen(s));
        return w;
    }

    /// A type; its result id is the first operand.
    Id declare(std::uint32_t code, const Words& operands) {
        const Words key = with({code}, operands);
        const auto found = known_.find(key);
        if (found != known_.end()) return found->second;
        const Id id = fresh();
        put(declarations_, code, with({id}, operands));
        known_[key] = id;
        return id;
    }
    Id declare_constant(std::uint32_t code, Id type, const Words& operands) {
        const Words key = with({code, type}, operands);
        const auto found = known_.find(key);
        if (found != known_.end()) return found->second;
        const Id id = fresh();
        put(declarations_, code, with({type, id}, operands));
        known_[key] = id;
        return id;
    }

    /// Integers of 8 and 16 bits are kept in 32.
    static Type wide(Type t) { return is_narrow(t) ? (is_signed(t) ? Type::I32 : Type::U32) : t; }
    Id type(Type t) {
        t = wide(t);
        if (t == Type::Bool) return declare(TypeBool, {});
        if (is_float(t)) return declare(TypeFloat, {size_of(t) * 8});
        return declare(TypeInt, {size_of(t) * 8, is_signed(t) ? 1u : 0u});
    }
    Id pointer(Storage storage, Id to) { return declare(TypePointer, {storage, to}); }
    Id constant(Type t, std::uint64_t bits) {
        if (t == Type::Bool) return declare_constant(bits ? ConstantTrue : ConstantFalse, type(t), {});
        Words w{static_cast<std::uint32_t>(bits)};
        if (size_of(t) == 8) w.push_back(static_cast<std::uint32_t>(bits >> 32));
        return declare_constant(Constant, type(t), w);
    }
    Id u32(std::uint32_t v) { return constant(Type::U32, v); }

    Id op(std::uint32_t code, Type result, const Words& operands) {
        const Id id = fresh();
        put(code_, code, with({type(result), id}, operands));
        return id;
    }
    Id glsl(std::uint32_t function, Type result, const Words& operands) { return op(ExtInst, result, with({glsl_, function}, operands)); }

    void label(Id id) { put(code_, Label, {id}); ended_ = false; }
    void jump(Id to) {
        if (!ended_) put(code_, Branch, {to});
        ended_ = true;
    }
    Id local(Type t) {
        const Id id = fresh();
        put(locals_, VariableOp, {pointer(FunctionStorage, type(t)), id, FunctionStorage});
        return id;
    }

    // ---- expressions ----

    Id keep_low(Type t, Id id) { // the value of a narrow type in 32 bits
        if (!is_narrow(t)) return id;
        const unsigned bits = size_of(t) * 8;
        if (!is_signed(t)) return op(BitwiseAnd, Type::U32, {id, u32((1u << bits) - 1)});
        return op(ShiftRightArithmetic, Type::I32, {op(ShiftLeftLogical, Type::I32, {id, u32(32 - bits)}), u32(32 - bits)});
    }
    Id cast(Type from, Type to, Id id) {
        if (from == Type::Bool) return op(SelectOp, to, {id, constant(to, is_float(to) ? (to == Type::F32 ? bits_of(1.0f) : bits_of(1.0)) : 1), constant(to, 0)});
        if (is_float(from) && is_float(to)) return op(FConvert, to, {id});
        if (is_float(from)) return keep_low(to, op(is_signed(to) ? ConvertFToS : ConvertFToU, wide(to), {id}));
        if (is_float(to)) return op(is_signed(from) ? ConvertSToF : ConvertUToF, to, {id});
        const Type a = wide(from), b = wide(to);
        if (size_of(a) != size_of(b)) {
            if (is_signed(a) && size_of(b) > size_of(a)) id = op(SConvert, b, {id});
            else {
                const Type u = size_of(b) == 8 ? Type::U64 : Type::U32;
                id = op(UConvert, u, {id});
                if (u != b) id = op(Bitcast, b, {id});
            }
        } else if (a != b) id = op(Bitcast, b, {id});
        return keep_low(to, id);
    }

    bool reads_memory(NodeId id) const {
        if (id == none) return false;
        const Node& n = program_[id];
        return n.op == Op::Load || reads_memory(n.a) || reads_memory(n.b) || reads_memory(n.c);
    }

    /// condition ? a : b, where only one side may be computed.
    Id choose(Type t, Id condition, NodeId a, NodeId b, Id otherwise) {
        const Id result = local(t), then = fresh(), other = fresh(), merge = fresh();
        put(code_, SelectionMerge, {merge, 0});
        put(code_, BranchConditional, {condition, then, other});
        label(then);
        put(code_, Store, {result, a == none ? otherwise : expression(a)});
        jump(merge);
        label(other);
        put(code_, Store, {result, b == none ? otherwise : expression(b)});
        jump(merge);
        label(merge);
        return op(Load, t, {result});
    }

    Id call(const Node& n) {
        const Type t = program_[n.a].type;
        const Id a = expression(n.a);
        if (n.math == Math::IsNan) return op(IsNanOp, Type::Bool, {a});
        if (n.math == Math::IsInf) return op(IsInfOp, Type::Bool, {a});
        const auto two = [&](std::uint32_t f) { return glsl(f, t, {a, expression(n.b)}); };
        switch (n.math) { // these exist for double
        case Math::Sqrt: return glsl(31, t, {a});
        case Math::Abs: return glsl(4, t, {a});
        case Math::Floor: return glsl(8, t, {a});
        case Math::Ceil: return glsl(9, t, {a});
        case Math::Trunc: return glsl(3, t, {a});
        case Math::Fmod: return op(FRem, t, {a, expression(n.b)});
        case Math::Fmin: return two(79);
        case Math::Fmax: return two(80);
        case Math::Fma: return glsl(50, t, {a, expression(n.b), expression(n.c)});
        default: break;
        }
        if (t == Type::F64) throw Unsupported("Vulkan has no double version of this mathematical function: use float");
        switch (n.math) {
        case Math::Sin: return glsl(13, t, {a});
        case Math::Cos: return glsl(14, t, {a});
        case Math::Tan: return glsl(15, t, {a});
        case Math::Asin: return glsl(16, t, {a});
        case Math::Acos: return glsl(17, t, {a});
        case Math::Atan: return glsl(18, t, {a});
        case Math::Sinh: return glsl(19, t, {a});
        case Math::Cosh: return glsl(20, t, {a});
        case Math::Tanh: return glsl(21, t, {a});
        case Math::Exp: return glsl(27, t, {a});
        case Math::Exp2: return glsl(29, t, {a});
        case Math::Log: return glsl(28, t, {a});
        case Math::Log2: return glsl(30, t, {a});
        case Math::Log10: return op(FMul, t, {glsl(30, t, {a}), constant(t, bits_of(0.30102999566398120f))});
        case Math::Atan2: return two(25);
        case Math::Pow: return two(26);
        default: throw Unsupported("this mathematical function does not exist in Vulkan");
        }
    }

    Id binary(const Node& n) {
        const Type t = program_[n.a].type;
        const bool f = is_float(t), s = is_signed(t);
        const Id a = expression(n.a), b = expression(n.b);
        const auto as = [&](std::uint32_t code) { return op(code, n.type, {a, b}); };
        switch (n.op) {
        case Op::Add: return as(f ? FAdd : IAdd);
        case Op::Sub: return as(f ? FSub : ISub);
        case Op::Mul: return as(f ? FMul : IMul);
        case Op::Div: return as(f ? FDiv : s ? SDiv : UDiv);
        case Op::Rem: return as(s ? SRem : UMod);
        case Op::And: return as(BitwiseAnd);
        case Op::Or: return as(BitwiseOr);
        case Op::Xor: return as(BitwiseXor);
        case Op::Shl: return as(ShiftLeftLogical);
        case Op::Shr: return as(s ? ShiftRightArithmetic : ShiftRightLogical);
        case Op::Less: return as(f ? FOrdLessThan : s ? SLessThan : ULessThan);
        case Op::LessEqual: return as(f ? FOrdLessThanEqual : s ? SLessThanEqual : ULessThanEqual);
        case Op::Equal: return as(t == Type::Bool ? LogicalEqual : f ? FOrdEqual : IEqual);
        default: return as(t == Type::Bool ? LogicalNotEqual : f ? FUnordNotEqual : INotEqual);
        }
    }

    Id expression(NodeId id) {
        const Node& n = program_[id];
        switch (n.op) {
        case Op::Const: return constant(n.type, n.bits);
        case Op::Index: return index_;
        case Op::Local: return op(Load, n.type, {variable(n.target, n.a)});
        case Op::Load: return load(n);
        case Op::Cast: return cast(program_[n.a].type, n.type, expression(n.a));
        case Op::Bits: return op(Bitcast, n.type, {expression(n.a)});
        case Op::Join: {
            const Id high = op(ShiftLeftLogical, Type::U64, {cast(Type::U32, Type::U64, expression(n.b)), u32(32)});
            return op(BitwiseOr, Type::U64, {high, cast(Type::U32, Type::U64, expression(n.a))});
        }
        case Op::Neg: return op(is_float(n.type) ? FNegate : SNegate, n.type, {expression(n.a)});
        case Op::Invert: return op(NotOp, n.type, {expression(n.a)});
        case Op::Not: return op(LogicalNot, n.type, {expression(n.a)});
        case Op::Both: case Op::Either: {
            const Id a = expression(n.a);
            if (!reads_memory(n.b)) return op(n.op == Op::Both ? LogicalAnd : LogicalOr, Type::Bool, {a, expression(n.b)});
            return n.op == Op::Both ? choose(Type::Bool, a, n.b, none, constant(Type::Bool, 0)) : choose(Type::Bool, a, none, n.b, constant(Type::Bool, 1));
        }
        case Op::Select: {
            const Id condition = expression(n.a);
            if (reads_memory(n.b) || reads_memory(n.c)) return choose(n.type, condition, n.b, n.c, 0);
            const Id b = expression(n.b), c = expression(n.c);
            return op(SelectOp, n.type, {condition, b, c});
        }
        case Op::Call: return call(n);
        default: return binary(n);
        }
    }

    // ---- memory ----

    Id chain(Storage storage, Type t, const Words& path) {
        const Id id = fresh();
        put(code_, AccessChain, with({pointer(storage, type(t)), id}, path));
        return id;
    }
    Id variable(std::uint32_t v, NodeId index) { return index == none ? variables_[v] : chain(FunctionStorage, program_.variables[v].type, {variables_[v], expression(index)}); }
    /// Element types of the buffers: the narrow ones are packed in words.
    static Type element(Type t) { return is_narrow(t) ? Type::U32 : t; }
    Id place(std::uint32_t b, Id index) { return chain(Uniform, element(program_.buffers[b].type), {buffers_[b], u32(0), index}); }

    struct Packed { Id word, shift; std::uint32_t mask; };
    Packed packed(std::uint32_t b, Id index) {
        const bool byte = size_of(program_.buffers[b].type) == 1;
        const Id word = op(ShiftRightLogical, Type::U32, {index, u32(byte ? 2 : 1)});
        const Id part = op(BitwiseAnd, Type::U32, {index, u32(byte ? 3 : 1)});
        return {place(b, word), op(IMul, Type::U32, {part, u32(byte ? 8 : 16)}), byte ? 0xffu : 0xffffu};
    }
    Id load(const Node& n) {
        const Id index = expression(n.a);
        if (!is_narrow(n.type)) return op(Load, n.type, {place(n.target, index)});
        const Packed p = packed(n.target, index);
        return cast(Type::U32, n.type, op(ShiftRightLogical, Type::U32, {op(Load, Type::U32, {p.word}), p.shift}));
    }
    void merge(Id word, Id mask, Id bits) {
        const Id device = u32(1), relaxed = u32(0);
        op(AtomicAnd, Type::U32, {word, device, relaxed, op(NotOp, Type::U32, {mask})});
        op(AtomicOr, Type::U32, {word, device, relaxed, bits});
    }
    void store(const Statement& s) {
        const Type t = program_.buffers[s.target].type;
        const Id index = expression(s.index), v = expression(s.value);
        if (!is_narrow(t)) { put(code_, Store, {place(s.target, index), v}); return; }
        const Packed p = packed(s.target, index);
        const Id low = op(BitwiseAnd, Type::U32, {is_signed(t) ? op(Bitcast, Type::U32, {v}) : v, u32(p.mask)});
        merge(p.word, op(ShiftLeftLogical, Type::U32, {u32(p.mask), p.shift}), op(ShiftLeftLogical, Type::U32, {low, p.shift}));
    }
    void atomic(const Statement& s) {
        const Type t = program_.buffers[s.target].type;
        const bool sign = is_signed(t);
        const Id at = place(s.target, expression(s.index)), v = expression(s.value);
        const std::uint32_t code = s.op == Op::Add ? AtomicIAdd : s.op == Op::Less ? (sign ? AtomicSMin : AtomicUMin) : (sign ? AtomicSMax : AtomicUMax);
        put(code_, Store, {variables_[s.extra], op(code, t, {at, u32(1), u32(0), v})});
    }

    // ---- statements ----

    void statement(const Statement& s) {
        switch (s.kind) {
        case Statement::Set: {
            const Id v = expression(s.value);
            put(code_, Store, {variable(s.target, s.index), v});
            break;
        }
        case Statement::Store: store(s); break;
        case Statement::Merge: {
            const Id word = place(s.target, expression(s.index)), mask = expression(s.extra);
            merge(word, mask, expression(s.value));
            break;
        }
        case Statement::Atomic: atomic(s); break;
        case Statement::If: {
            const Id condition = expression(s.value), then = fresh(), other = fresh(), merge = fresh();
            put(code_, SelectionMerge, {merge, 0});
            put(code_, BranchConditional, {condition, then, other});
            label(then);
            blocks_.push_back({merge, other, false});
            break;
        }
        case Statement::Else:
            jump(blocks_.back().merge);
            label(blocks_.back().other);
            blocks_.back().other = 0;
            break;
        case Statement::EndIf: {
            const Block b = blocks_.back();
            blocks_.pop_back();
            jump(b.merge);
            if (b.other) { label(b.other); jump(b.merge); }
            label(b.merge);
            break;
        }
        case Statement::Loop: {
            const Id head = fresh(), body = fresh(), again = fresh(), merge = fresh();
            jump(head);
            label(head);
            put(code_, LoopMerge, {merge, again, 0});
            jump(body);
            label(body);
            blocks_.push_back({merge, again, true});
            heads_.push_back(head);
            break;
        }
        case Statement::EndLoop: {
            const Block b = blocks_.back();
            blocks_.pop_back();
            jump(b.other);
            label(b.other);
            jump(heads_.back());
            heads_.pop_back();
            label(b.merge);
            break;
        }
        case Statement::Break: jump(innermost_loop().merge); break;
        case Statement::Continue: jump(innermost_loop().other); break;
        case Statement::Return: put(code_, ReturnOp, {}); ended_ = true; break;
        }
    }
    std::vector<Id> heads_;
    const Block& innermost_loop() const {
        std::size_t i = blocks_.size() - 1;
        while (!blocks_[i].loop) --i;
        return blocks_[i];
    }

    void declare_buffers() {
        std::map<Type, Id> structs;
        for (std::uint32_t b = 0; b < program_.buffers.size(); ++b) {
            buffers_.push_back(0);
            if (b && !program_.buffers[b].read && !program_.buffers[b].written) continue;
            const Type t = element(program_.buffers[b].type);
            Id& block = structs[t];
            if (!block) {
                const Id array = declare(TypeRuntimeArray, {type(t)});
                block = declare(TypeStruct, {array});
                put(decorations_, Decorate, {array, 6, size_of(t)}); // ArrayStride
                put(decorations_, MemberDecorate, {block, 0, 35, 0}); // Offset
                put(decorations_, Decorate, {block, 3}); // BufferBlock
            }
            const Id p = pointer(Uniform, block);
            buffers_[b] = fresh();
            put(declarations_, VariableOp, {p, buffers_[b], Uniform});
            put(decorations_, Decorate, {buffers_[b], 34, 0}); // DescriptorSet
            put(decorations_, Decorate, {buffers_[b], 33, b}); // Binding
        }
    }

public:
    explicit SpirvWriter(const Program& program) : program_(program) {}

    std::vector<std::uint32_t> write() {
        glsl_ = fresh();
        const Id main = fresh(), id_input = fresh(), nothing = declare(TypeVoid, {}), signature = declare(TypeFunction, {nothing});
        const Id uvec3 = declare(TypeVector, {type(Type::U32), 3}), input = pointer(Input, uvec3);
        put(declarations_, VariableOp, {input, id_input, Input});
        put(decorations_, Decorate, {id_input, 11, 28}); // BuiltIn GlobalInvocationId
        declare_buffers();
        for (const auto& v : program_.variables) {
            if (!v.count) { variables_.push_back(local(v.type)); continue; }
            const Id array = declare(TypeArray, {type(v.type), u32(v.count)}), p = pointer(FunctionStorage, array), id = fresh();
            put(locals_, VariableOp, {p, id, FunctionStorage});
            variables_.push_back(id);
        }

        // the turn, and the end of the last group
        const Id id = fresh();
        put(code_, Load, {uvec3, id, id_input});
        const Id x = op(CompositeExtract, Type::U32, {id, 0}), y = op(CompositeExtract, Type::U32, {id, 1});
        index_ = op(IAdd, Type::U32, {x, op(IMul, Type::U32, {y, u32(group_size * groups_per_row)})});
        const Id outside = op(UGreaterThanEqual, Type::Bool, {index_, op(Load, Type::U32, {place(0, u32(0))})}), stop = fresh(), start = fresh();
        put(code_, SelectionMerge, {start, 0});
        put(code_, BranchConditional, {outside, stop, start});
        label(stop);
        put(code_, ReturnOp, {});
        label(start);
        for (const auto& s : program_.statements) statement(s);
        if (!ended_) put(code_, ReturnOp, {});

        Words module{0x07230203, 0x00010000, 0, 0, 0};
        put(module, Capability, {1}); // Shader
        if (program_.uses_double()) put(module, Capability, {10});
        if (program_.uses_int64()) put(module, Capability, {11});
        put(module, ExtInstImport, with({glsl_}, text("GLSL.std.450")));
        put(module, MemoryModel, {0, 1}); // Logical, GLSL450
        put(module, EntryPoint, with(with({5, main}, text("main")), {id_input})); // GLCompute
        put(module, ExecutionMode, {main, 17, group_size, 1, 1}); // LocalSize
        const Id entry = fresh();
        for (const auto* part : {&decorations_, &declarations_}) module.insert(module.end(), part->begin(), part->end());
        put(module, Function, {nothing, main, 0, signature});
        put(module, Label, {entry});
        for (const auto* part : {&locals_, &code_}) module.insert(module.end(), part->begin(), part->end());
        put(module, FunctionEnd, {});
        module[3] = next_;
        return module;
    }
};

inline std::vector<std::uint32_t> write_spirv(const Program& program) { return SpirvWriter(program).write(); }

} // namespace stde::detail::gpu

#endif // CXXE_STDE_GPU_SPIRV
