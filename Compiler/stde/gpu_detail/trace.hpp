// <gpu>, internal: records the body of a loop as a Program.
//
// cxxe writes the body of a `gpu for` a second time, with its control flow as
// calls (`if (a) b;` becomes `if_(a, [&] { b; })`). That version is run once,
// on values that compute nothing: they note what is done to them.
//
//   Value<T>   the result of an expression
//   Place<T>   something that can be assigned: variable, element, member
//   Range<T>   a container of the program
//
// The C++ compiler thus gives every type and conversion, as in ordinary code.

#ifndef CXXE_STDE_GPU_TRACE
#define CXXE_STDE_GPU_TRACE

#include "program.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <tuple>
#include <type_traits>
#include <utility>

namespace stde::detail::gpu {

/// What the technology in use can do.
struct Target {
    bool int64 = false;
    bool float64 = false;
    bool c_math = false; // pow and round behave as in C++
};

/// Where something is: in units of the buffer or variable that holds it.
struct Position {
    bool in_buffer = false;
    std::uint32_t target = none;
    Type unit = Type::U32;
    NodeId index = none;      // units
    NodeId sub = none;        // bytes, when a step is smaller than a unit
    std::uint32_t bytes = 0;  // constant part
};

/// Records statements and expressions. One loop at a time in each thread.
class Tracer {
    struct Turn { std::function<void()> next; bool returned; };
    struct Frame { bool early, native; std::uint32_t done; std::size_t loops; };
    std::vector<char> dead_{0};   // for each open block: nothing after a jump is recorded
    bool returned_ = false;       // some turns may already be over
    std::vector<Turn> loops_;
    std::vector<Frame> frames_;
    Tracer* previous_;

    static Tracer*& instance() {
        static thread_local Tracer* current = nullptr;
        return current;
    }

public:
    Program program;
    Target target;
    std::vector<std::uint32_t> values{0}; // buffer 0; the first one is the number of turns
    std::vector<char> covered;         // buffers whose element `Index` is always written

    explicit Tracer(Target t) : previous_(instance()), target(t), covered(1) { instance() = this; }
    ~Tracer() { instance() = previous_; }
    Tracer(const Tracer&) = delete;
    Tracer& operator=(const Tracer&) = delete;

    static Tracer& current() {
        if (!instance()) throw std::logic_error("CXXE: a value of a gpu for is used outside of it");
        return *instance();
    }

    // ---- statements ----

    bool dead() const { return dead_.back() != 0; }
    void emit(const Statement& s) {
        if (dead()) return;
        program.statements.push_back(s);
        if (s.kind == Statement::Return) returned_ = true;
        if (s.kind == Statement::Store && dead_.size() == 1 && !returned_ && s.index != none && program[s.index].op == Op::Index) covered[s.target] = 1;
        if (s.kind == Statement::Break || s.kind == Statement::Continue || s.kind == Statement::Return) dead_.back() = 1;
    }
    void open(Statement::Kind kind, NodeId condition = none) {
        emit({kind, Op::Add, none, none, condition, none});
        dead_.push_back(dead_.back());
    }
    void close(Statement::Kind kind) {
        dead_.pop_back();
        emit({kind});
    }
    std::uint32_t buffer(Type type) {
        program.buffers.push_back({type});
        covered.push_back(0);
        return static_cast<std::uint32_t>(program.buffers.size() - 1);
    }
    std::uint32_t variable(Type type, std::uint32_t count = 0) {
        program.variables.push_back({type, count});
        return static_cast<std::uint32_t>(program.variables.size() - 1);
    }
    void set(std::uint32_t variable, NodeId value, NodeId index = none) { emit({Statement::Set, Op::Add, variable, index, value, none}); }

    template <class Then, class Else>
    void branch(NodeId condition, Then&& then, Else&& otherwise) {
        open(Statement::If, condition);
        then();
        const bool first = dead();
        dead_.pop_back();
        emit({Statement::Else});
        dead_.push_back(dead_.back());
        otherwise();
        const bool second = dead();
        close(Statement::EndIf);
        if (first && second) dead_.back() = 1;
    }
    template <class Then>
    void branch(NodeId condition, Then&& then) {
        open(Statement::If, condition);
        then();
        close(Statement::EndIf);
    }

    /// a && b, a || b. When b records statements, they must not run for nothing:
    /// it becomes an `if`.
    template <class F>
    NodeId short_circuit(Op op, NodeId a, F&& b) {
        const std::size_t mark = program.statements.size();
        open(Statement::If, op == Op::Both ? a : node(Op::Not, Type::Bool, a));
        const NodeId right = b();
        if (program.statements.size() <= mark + 1) {
            cancel(mark);
            return node(op, Type::Bool, a, right);
        }
        const std::uint32_t result = variable(Type::Bool);
        set(result, right);
        close(Statement::EndIf);
        program.statements.insert(program.statements.begin() + static_cast<std::ptrdiff_t>(mark), {Statement::Set, Op::Add, result, none, a, none});
        return load_variable(result);
    }
    /// condition ? a : b, of type t
    template <class F, class G>
    NodeId select(Type t, NodeId condition, F&& a, G&& b) {
        const std::size_t mark = program.statements.size();
        const std::uint32_t result = variable(t);
        open(Statement::If, condition);
        const NodeId x = a();
        std::size_t recorded = program.statements.size();
        bool simple = recorded <= mark + 1;
        set(result, x);
        dead_.pop_back();
        emit({Statement::Else});
        dead_.push_back(dead_.back());
        recorded = program.statements.size();
        const NodeId y = b();
        simple = simple && program.statements.size() == recorded;
        if (simple) {
            cancel(mark);
            program.variables.pop_back();
            return node(Op::Select, t, condition, x, y);
        }
        set(result, y);
        close(Statement::EndIf);
        return load_variable(result);
    }

    /// `next` is what happens between two turns; it is written again in front
    /// of each `continue`.
    template <class Body>
    void loop(std::function<void()> next, Body&& body) {
        open(Statement::Loop);
        loops_.push_back({std::move(next), false});
        body();
        if (!dead()) {
            const auto step = loops_.back().next; // a copy: it may open loops
            step();
        }
        const bool returned = loops_.back().returned;
        loops_.pop_back();
        close(Statement::EndLoop);
        if (returned) branch(load_variable(frames_.back().done), [this] { jump_out(); });
    }
    void break_() { emit({Statement::Break}); }
    void continue_() {
        if (frames_.empty() || loops_.size() == frames_.back().loops) { leave(); return; } // next turn of the gpu for
        if (dead()) return;
        const auto next = loops_.back().next;
        next();
        emit({Statement::Continue});
    }

    /// A function, or the body of the loop. `early`: it can end before its last
    /// statement. It then sits in a loop that turns once, so that `break` ends
    /// it. native: it is the whole program, which has a real `return`.
    void enter(bool early, bool native = false) {
        if (frames_.size() > 64) throw Unsupported("a function calls itself");
        Frame frame{early && !native, native, none, loops_.size()};
        if (frame.early) {
            frame.done = variable(Type::Bool);
            set(frame.done, constant(Type::Bool, 0));
            open(Statement::Loop);
        }
        frames_.push_back(frame);
    }
    void leave() {
        if (frames_.back().native) emit({Statement::Return});
        else if (frames_.back().early) {
            if (loops_.size() > frames_.back().loops) set(frames_.back().done, constant(Type::Bool, 1));
            jump_out();
        }
    }
    void exit() {
        const bool early = frames_.back().early;
        frames_.pop_back();
        if (!early) return;
        emit({Statement::Break});
        close(Statement::EndLoop);
    }

private:
    /// Forgets the block opened when there were `mark` statements.
    void cancel(std::size_t mark) {
        dead_.pop_back();
        program.statements.resize(mark);
    }
    void jump_out() {
        if (loops_.size() > frames_.back().loops) loops_.back().returned = true;
        emit({Statement::Break});
    }

public:
    // ---- expressions ----

    NodeId add(const Node& n) {
        program.nodes.push_back(n);
        return static_cast<NodeId>(program.nodes.size() - 1);
    }
    NodeId constant(Type type, std::uint64_t bits) {
        Node n{Op::Const, type};
        n.bits = bits;
        return add(n);
    }
    NodeId node(Op op, Type type, NodeId a = none, NodeId b = none, NodeId c = none) {
        Node n{op, type};
        n.a = a, n.b = b, n.c = c;
        return add(n);
    }
    NodeId math(Math f, Type type, NodeId a, NodeId b = none, NodeId c = none) {
        const NodeId id = node(Op::Call, type, a, b, c);
        program.nodes[id].math = f;
        return id;
    }
    NodeId load_variable(std::uint32_t variable, NodeId index = none) {
        const NodeId id = node(Op::Local, program.variables[variable].type, index);
        program.nodes[id].target = variable;
        return id;
    }
    NodeId load_buffer(std::uint32_t buffer, NodeId index) {
        const NodeId id = node(Op::Load, program.buffers[buffer].type, index);
        program.nodes[id].target = buffer;
        return id;
    }
    bool is(NodeId id, Op op) const { return id != none && program[id].op == op; }
    bool is_constant(NodeId id, std::uint64_t bits) const { return is(id, Op::Const) && program[id].bits == bits; }

    /// static_cast<to>(id)
    NodeId cast(Type to, NodeId id) {
        const Node n = program[id];
        if (n.type == to) return id;
        if (n.op == Op::Const) return constant(to, convert_bits(n.type, to, n.bits));
        if (to == Type::Bool) return node(Op::NotEqual, Type::Bool, id, constant(n.type, 0));
        if (to == Type::F32) {
            // `x * 0.5` is computed as double, then rounded: float gives the
            // same result, and not every GPU has double
            const NodeId exact = as_float(id);
            if (exact != none) return exact;
        }
        if (size_of(n.type) == 8 && size_of(to) <= 4 && !is_float(n.type) && !is_float(to)) { // the high bits are lost
            const NodeId kept = low(id);
            return to == Type::U32 ? kept : cast(to, kept);
        }
        // int -> unsigned -> int
        if (n.op == Op::Cast && size_of(to) == 4 && size_of(n.type) == 4 && !is_float(to) && !is_float(n.type) && program[n.a].type == to) return n.a;
        return node(Op::Cast, to, id);
    }

    NodeId binary(Op op, Type type, NodeId a, NodeId b) {
        if (type == Type::Bool && program[a].type == Type::F64) { // a comparison
            const NodeId x = plain_float(a), y = plain_float(b);
            if (x != none && y != none) return node(op, type, x, y);
        }
        if (type == Type::Bool && size_of(program[a].type) == 8 && !is_float(program[a].type)) { // i < v.size()
            const NodeId x = plain_unsigned(a), y = plain_unsigned(b);
            if (x != none && y != none) return node(op, type, x, y);
        }
        return node(op, type, a, b);
    }

    /// The low 32 bits of an integer. The position of an element fits in them,
    /// and most GPUs are slow with 64 bits, or cannot use them.
    NodeId low(NodeId id) {
        const Node n = program[id];
        if (n.type == Type::U32) return id;
        if (n.op == Op::Const) return constant(Type::U32, n.bits & 0xffffffffu);
        if (size_of(n.type) == 8 && !is_float(n.type)) {
            switch (n.op) {
            case Op::Join: return n.a;
            case Op::Cast: if (!is_float(program[n.a].type) && program[n.a].type != Type::Bool) return low(n.a); break;
            case Op::Neg: case Op::Invert: return node(n.op, Type::U32, low(n.a));
            case Op::Add: return sum(low(n.a), low(n.b));
            case Op::Mul: return product(low(n.a), low(n.b));
            case Op::Sub: case Op::And: case Op::Or: case Op::Xor: return node(n.op, Type::U32, low(n.a), low(n.b));
            case Op::Shl: if (is(n.b, Op::Const) && program[n.b].bits < 32) return node(n.op, Type::U32, low(n.a), n.b); break;
            case Op::Select: return node(n.op, Type::U32, n.a, low(n.b), low(n.c));
            default: break;
            }
            return node(Op::Cast, Type::U32, id);
        }
        return cast(Type::U32, id);
    }
    NodeId sum(NodeId a, NodeId b) { // U32
        if (a == none || is_constant(a, 0)) return b;
        if (b == none || is_constant(b, 0)) return a;
        if (is(a, Op::Const) && is(b, Op::Const)) return constant(Type::U32, (program[a].bits + program[b].bits) & 0xffffffffu);
        return node(Op::Add, Type::U32, a, b);
    }
    NodeId product(NodeId a, NodeId b) {
        if (is_constant(a, 1)) return b;
        if (is_constant(b, 1)) return a;
        if (is(a, Op::Const) && is(b, Op::Const)) return constant(Type::U32, (program[a].bits * program[b].bits) & 0xffffffffu);
        return node(Op::Mul, Type::U32, a, b);
    }
    NodeId u32(std::uint64_t v) { return constant(Type::U32, v & 0xffffffffu); }

    /// Kept in a variable, unless it is as simple as one.
    NodeId snapshot(NodeId id) {
        if (id == none || is(id, Op::Const) || is(id, Op::Index)) return id;
        const std::uint32_t v = variable(program[id].type);
        set(v, id);
        return load_variable(v);
    }

    // ---- memory ----

    /// A number of type t at p.
    NodeId load(const Position& p, Type t) {
        const unsigned unit = size_of(p.unit), size = size_of(t);
        if (size == unit && p.sub == none) {
            const NodeId raw = element(p, 0);
            return same_size(t, raw);
        }
        if (size > unit) {
            if (unit != 4 || p.sub != none) throw Unsupported("a member is not aligned");
            return join(t, element(p, 0), element(p, 1));
        }
        NodeId at, shift;
        inside_unit(p, at, shift);
        const Type small = size == 1 ? Type::U8 : Type::U16;
        const NodeId moved = node(Op::Shr, Type::U32, cast(Type::U32, get(p, at)), shift);
        return size == 4 ? same_size(t, get(p, at)) : same_size(t, cast(small, moved));
    }
    void store(const Position& p, Type t, NodeId value) {
        const unsigned unit = size_of(p.unit), size = size_of(t);
        if (size == unit && p.sub == none) { put(p, unit_index(p, 0), same_size(p.unit, value)); return; }
        if (size > unit) {
            if (unit != 4 || p.sub != none) throw Unsupported("a member is not aligned");
            const NodeId bits = snapshot(same_size(Type::U64, value));
            put(p, unit_index(p, 0), cast(Type::U32, bits));
            put(p, unit_index(p, 1), cast(Type::U32, node(Op::Shr, Type::U64, bits, constant(Type::I32, 32))));
            return;
        }
        // part of a unit; two turns may write in the same word
        NodeId at, shift;
        inside_unit(p, at, shift);
        if (size == 4) { put(p, at, same_size(Type::U32, value)); return; }
        const NodeId mask = node(Op::Shl, Type::U32, u32(size == 1 ? 0xff : 0xffff), shift);
        const NodeId small = same_size(size == 1 ? Type::U8 : Type::U16, value);
        const NodeId bits = node(Op::Shl, Type::U32, cast(Type::U32, small), shift);
        if (p.in_buffer && unit == 4) emit({Statement::Merge, Op::Add, p.target, at, bits, mask});
        else put(p, at, node(Op::Or, Type::U32, node(Op::And, Type::U32, get(p, at), node(Op::Invert, Type::U32, mask)), bits));
    }
    /// Copies `size` bytes between two places of the same type.
    void copy(Position from, Position to, std::size_t size) {
        freeze(from);
        freeze(to);
        const unsigned unit = size_of(from.unit);
        for (std::uint32_t k = 0; k < size / unit; ++k) put(to, unit_index(to, k), element(from, k));
    }
    void fill(Position to, const void* bytes, std::size_t size) {
        freeze(to);
        const unsigned unit = size_of(to.unit);
        for (std::uint32_t k = 0; k < size / unit; ++k) {
            std::uint32_t v = 0;
            if (unit == 4) std::memcpy(&v, static_cast<const char*>(bytes) + k * 4, 4);
            else if (unit == 2) { std::uint16_t s; std::memcpy(&s, static_cast<const char*>(bytes) + k * 2, 2); v = s; }
            else v = static_cast<const unsigned char*>(bytes)[k];
            put(to, unit_index(to, k), constant(to.unit, v));
        }
    }
    /// The place no longer follows the variables used in its index.
    void freeze(Position& p) {
        p.index = snapshot(p.index);
        p.sub = snapshot(p.sub);
    }
    /// Moves p by index * size bytes.
    void advance(Position& p, NodeId index, std::size_t size) {
        const unsigned unit = size_of(p.unit);
        if (is(index, Op::Const)) p.bytes += static_cast<std::uint32_t>(program[index].bits * size);
        else if (size % unit == 0) p.index = sum(p.index, product(index, u32(size / unit)));
        else p.sub = sum(p.sub, product(index, u32(size)));
    }

    /// Copies a value of the program to buffer 0. Returns its first word.
    std::uint32_t pass(const void* bytes, std::size_t size) {
        const std::size_t at = values.size();
        values.resize(at + (size + 3) / 4);
        std::memcpy(values.data() + at, bytes, size);
        return static_cast<std::uint32_t>(at);
    }
    Position passed(std::uint32_t word) {
        Position p;
        p.in_buffer = true;
        p.target = 0;
        p.bytes = word * 4;
        return p;
    }

private:
    NodeId unit_index(const Position& p, std::uint32_t k) { return sum(p.index, u32(p.bytes / size_of(p.unit) + k)); }
    bool is_array(const Position& p) const { return p.in_buffer || program.variables[p.target].count != 0; }
    NodeId get(const Position& p, NodeId index) { return p.in_buffer ? load_buffer(p.target, index) : load_variable(p.target, is_array(p) ? index : none); }
    void put(const Position& p, NodeId index, NodeId value) {
        if (p.in_buffer) emit({Statement::Store, Op::Add, p.target, index, value, none});
        else set(p.target, value, is_array(p) ? index : none);
    }
    NodeId element(const Position& p, std::uint32_t k) { return get(p, unit_index(p, k)); }

    /// The unit that holds p, and the position in bits of p in it.
    void inside_unit(const Position& p, NodeId& at, NodeId& shift) {
        const unsigned unit = size_of(p.unit);
        if (p.sub == none) {
            at = unit_index(p, 0);
            shift = u32(p.bytes % unit * 8);
            return;
        }
        const NodeId byte = snapshot(sum(p.sub, u32(p.bytes)));
        at = snapshot(sum(p.index, node(Op::Div, Type::U32, byte, u32(unit))));
        shift = node(Op::Mul, Type::U32, node(Op::Rem, Type::U32, byte, u32(unit)), u32(8));
    }
    /// The bits of id as a t of the same size.
    NodeId same_size(Type t, NodeId id) {
        const Type from = program[id].type;
        if (from == t) return id;
        if (from == Type::Bool || t == Type::Bool || (!is_float(from) && !is_float(t))) return cast(t, id);
        return node(Op::Bits, t, id);
    }
    NodeId join(Type t, NodeId lo, NodeId hi) { return same_size(t, node(Op::Join, Type::U64, lo, hi)); }

    static std::uint64_t convert_bits(Type from, Type to, std::uint64_t bits) {
        const auto store = [to](auto v) -> std::uint64_t {
            switch (to) {
            case Type::Bool: return v != 0;
            case Type::I8: return bits_of(static_cast<std::int8_t>(v));
            case Type::U8: return bits_of(static_cast<std::uint8_t>(v));
            case Type::I16: return bits_of(static_cast<std::int16_t>(v));
            case Type::U16: return bits_of(static_cast<std::uint16_t>(v));
            case Type::I32: return bits_of(static_cast<std::int32_t>(v));
            case Type::U32: return bits_of(static_cast<std::uint32_t>(v));
            case Type::I64: return bits_of(static_cast<std::int64_t>(v));
            case Type::U64: return static_cast<std::uint64_t>(v);
            case Type::F32: return bits_of(static_cast<float>(v));
            default: return bits_of(static_cast<double>(v));
            }
        };
        if (from == Type::F32) return store(float_of(bits));
        if (from == Type::F64) return store(double_of(bits));
        if (from == Type::U64 || from == Type::Bool) return store(bits);
        return store(static_cast<std::int64_t>(bits));
    }

    /// A F64 node that is a float converted: that float, or none.
    NodeId plain_float(NodeId id) {
        const Node n = program[id];
        if (n.type != Type::F64) return none;
        if (n.op == Op::Cast && program[n.a].type == Type::F32) return n.a;
        if (n.op != Op::Const) return none;
        const double d = double_of(n.bits);
        if (!(d >= -3.4028234663852886e38 && d <= 3.4028234663852886e38) || static_cast<double>(static_cast<float>(d)) != d) return none;
        return constant(Type::F32, bits_of(static_cast<float>(d)));
    }
    /// An integer of 64 bits known to fit in U32: that number, or none.
    NodeId plain_unsigned(NodeId id) {
        const Node n = program[id];
        if (n.op == Op::Const) return n.bits <= 0xffffffffu ? constant(Type::U32, n.bits) : none;
        if (n.op != Op::Cast) return none;
        const Node& from = program[n.a];
        if (from.type == Type::U32) return n.a;
        // the turn of a loop on int
        return from.op == Op::Cast && from.type == Type::I32 && program[from.a].op == Op::Index ? from.a : none;
    }
    /// static_cast<float>(id) without double, when rounding twice changes
    /// nothing: one + - * / or sqrt on floats.
    NodeId as_float(NodeId id) {
        const Node n = program[id];
        if (n.type != Type::F64) return none;
        if (n.op == Op::Neg) {
            const NodeId a = as_float(n.a);
            return a == none ? none : node(Op::Neg, Type::F32, a);
        }
        if (n.op == Op::Select) {
            const NodeId b = as_float(n.b), c = as_float(n.c);
            return b == none || c == none ? none : node(Op::Select, Type::F32, n.a, b, c);
        }
        if (n.op == Op::Add || n.op == Op::Sub || n.op == Op::Mul || n.op == Op::Div) {
            const NodeId a = plain_float(n.a), b = plain_float(n.b);
            return a == none || b == none ? none : node(n.op, Type::F32, a, b);
        }
        if (n.op == Op::Call && (n.math == Math::Sqrt || n.math == Math::Abs)) {
            const NodeId a = plain_float(n.a);
            return a == none ? none : math(n.math, Type::F32, a);
        }
        return plain_float(id);
    }
};

inline Tracer& tracer() { return Tracer::current(); }

// ---------------------------------------------------------------------------
// Values and places
// ---------------------------------------------------------------------------

template <class T> class Value;
template <class T> class Place;
template <class T> class Range;

template <class A, class = void> struct Raw { using type = void; };
template <class A> struct Raw<A, std::enable_if_t<std::is_arithmetic_v<A> || std::is_enum_v<A>>> { using type = A; };
template <class T> struct Raw<Value<T>> { using type = T; };
template <class T> struct Raw<Place<T>> { using type = std::remove_const_t<T>; };
/// The C++ type that an operand stands for; void for anything else.
template <class A> using raw_t = typename Raw<std::decay_t<A>>::type;

template <class A> struct Traced : std::false_type {};
template <class T> struct Traced<Value<T>> : std::true_type {};
template <class T> struct Traced<Place<T>> : std::true_type {};
template <class A> constexpr bool is_traced = Traced<std::decay_t<A>>::value;
template <class A> constexpr bool is_number = std::is_arithmetic_v<raw_t<A>>;
template <class A> constexpr bool is_scalar = is_number<A> || std::is_enum_v<raw_t<A>>;
/// Numbers, one of which at least belongs to the loop.
template <class... A> constexpr bool are_operands = (is_number<A> && ...) && (is_traced<A> || ...);

/// Unit in which a type is stored: itself for a number, words for a struct.
template <class T>
constexpr Type unit_of() {
    using E = std::remove_all_extents_t<std::remove_const_t<T>>;
    if constexpr (std::is_same_v<E, bool>) return Type::U8;
    else if constexpr (std::is_arithmetic_v<E> || std::is_enum_v<E>) return type_of<E>();
    else {
        static_assert(std::is_trivially_copyable_v<E> && !std::is_pointer_v<E>, "only numbers, and structs made of numbers, can be used on a GPU");
        return alignof(E) == 1 ? Type::U8 : alignof(E) == 2 ? Type::U16 : Type::U32;
    }
}

template <class T>
class Value {
    static_assert(std::is_arithmetic_v<T> || std::is_enum_v<T>, "expected a number");

public:
    NodeId id;
    struct Id { NodeId id; };
    Value(Id node) : id(node.id) {}
    const Value& get() const { return *this; }
    template <class A, std::enable_if_t<is_scalar<A> && !std::is_same_v<A, Value>, int> = 0>
    Value(const A& a); // converts, like T x = a
};

template <class A>
NodeId node_of(const A& a) {
    if constexpr (is_traced<A>) return a.get().id;
    else return tracer().constant(type_of<A>(), bits_of(static_cast<std::conditional_t<std::is_enum_v<A>, long long, A>>(a)));
}
/// a converted to R.
template <class R, class A>
NodeId node_as(const A& a) {
    return tracer().cast(type_of<R>(), node_of(a));
}
template <class T>
template <class A, std::enable_if_t<is_scalar<A> && !std::is_same_v<A, Value<T>>, int>>
Value<T>::Value(const A& a) : id(node_as<T>(a)) {}

template <class T>
Value<T> value(NodeId id) { return Value<T>(typename Value<T>::Id{id}); }

/// Where a new variable of type T is.
template <class T>
Position new_variable() {
    using E = std::remove_all_extents_t<T>;
    Position p;
    p.unit = std::is_arithmetic_v<T> || std::is_enum_v<T> ? type_of<std::conditional_t<std::is_arithmetic_v<T> || std::is_enum_v<T>, T, int>>() : unit_of<T>();
    p.target = tracer().variable(p.unit, std::is_arithmetic_v<T> || std::is_enum_v<T> ? 0u : static_cast<std::uint32_t>(sizeof(T) / size_of(p.unit)));
    static_assert(std::is_trivially_copyable_v<E>, "only numbers, and structs made of numbers, can be used on a GPU");
    return p;
}

template <class T> struct Array { static constexpr std::size_t size = 0; using element = void; };
template <class T, std::size_t N> struct Array<T[N]> { static constexpr std::size_t size = N; using element = T; };
template <class T, std::size_t N> struct Array<const T[N]> { static constexpr std::size_t size = N; using element = const T; };
template <class T, std::size_t N> struct Array<std::array<T, N>> { static constexpr std::size_t size = N; using element = T; };
template <class T, std::size_t N> struct Array<const std::array<T, N>> { static constexpr std::size_t size = N; using element = const T; };

template <class T>
class Place {
    using Plain = std::remove_const_t<T>;
    static constexpr bool scalar = std::is_arithmetic_v<Plain> || std::is_enum_v<Plain>;

    template <class A>
    void assign(const A& a) const {
        static_assert(!std::is_const_v<T>, "this cannot be modified: it is const, or declared outside of the gpu for (only the elements of a container are given back)");
        if constexpr (scalar) {
            static_assert(is_scalar<A>, "this value cannot be assigned here");
            tracer().store(at, type_of<Plain>(), node_as<Plain>(a));
        } else if constexpr (std::is_same_v<std::decay_t<A>, Place<Plain>> || std::is_same_v<std::decay_t<A>, Place<const Plain>>) tracer().copy(a.at, at, sizeof(T));
        else {
            const Plain& plain = a;
            tracer().fill(at, &plain, sizeof(T));
        }
    }

public:
    Position at;

    explicit Place(const Position& p) : at(p) {}
    Place(const Place&) = default;
    template <class U, std::enable_if_t<std::is_same_v<const U, T>, int> = 0>
    Place(const Place<U>& other) : at(other.at) {}
    /// A struct of the program, as an argument of a function.
    template <class U, std::enable_if_t<std::is_same_v<U, Plain> && std::is_class_v<U>, int> = 0>
    Place(const U& plain) : at(new_variable<U>()) { tracer().fill(at, &plain, sizeof(U)); }

    auto get() const {
        static_assert(scalar, "a struct is used as a number");
        return value<Plain>(tracer().load(at, type_of<Plain>()));
    }

    const Place& operator=(const Place& other) const { assign(other); return *this; }
    Place& operator=(const Place& other) { assign(other); return *this; }
    template <class A>
    const Place& operator=(const A& a) const { assign(a); return *this; }

    template <class I>
    auto operator[](const I& index) const {
        static_assert(is_number<I>, "the index must be an integer");
        using E = typename Array<T>::element;
        static_assert(!std::is_void_v<E>, "this is not an array");
        Position p = at;
        if constexpr (!std::is_void_v<E>) tracer().advance(p, tracer().low(node_of(index)), sizeof(E));
        return Place<E>(p);
    }
    constexpr std::size_t size() const { return Array<T>::size; }
};

/// The elements of a container.
template <class T>
class Range {
public:
    std::uint32_t buffer;
    std::uint32_t count; // word of buffer 0, U32

    Range(std::uint32_t b, std::uint32_t c) : buffer(b), count(c) {}
    template <class U, std::enable_if_t<std::is_same_v<const U, T>, int> = 0>
    Range(const Range<U>& other) : buffer(other.buffer), count(other.count) {}

    template <class I>
    Place<T> operator[](const I& index) const {
        static_assert(is_number<I> && std::is_integral_v<raw_t<I>>, "the index must be an integer");
        Position p;
        p.in_buffer = true;
        p.target = buffer;
        p.unit = tracer().program.buffers[buffer].type;
        tracer().advance(p, tracer().low(node_of(index)), sizeof(T));
        return Place<T>(p);
    }
    Value<std::size_t> size() const { return value<std::size_t>(tracer().cast(type_of<std::size_t>(), tracer().load(tracer().passed(count), Type::U32))); }
    Value<bool> empty() const { return value<bool>(tracer().binary(Op::Equal, Type::Bool, size().id, node_as<std::size_t>(0))); }
};

// ---- operators ----

template <class R, class A, class B>
Value<R> compute(Op op, const A& a, const B& b) { return value<R>(tracer().binary(op, type_of<R>(), node_as<R>(a), node_as<R>(b))); }
template <class A, class B>
Value<bool> compare(Op op, const A& a, const B& b) {
    using C = std::common_type_t<raw_t<A>, raw_t<B>>;
    using R = std::conditional_t<std::is_same_v<C, bool>, int, C>;
    return value<bool>(tracer().binary(op, Type::Bool, node_as<R>(a), node_as<R>(b)));
}

#define CXXE_GPU_BINARY(symbol, op)                                                                                  \
    template <class A, class B, std::enable_if_t<are_operands<A, B>, int> = 0>                                       \
    auto operator symbol(const A& a, const B& b) {                                                                   \
        return compute<decltype(std::declval<raw_t<A>>() symbol std::declval<raw_t<B>>())>(op, a, b);                \
    }                                                                                                                \
    template <class T, class B, std::enable_if_t<std::is_arithmetic_v<T> && is_number<B>, int> = 0>                  \
    const Place<T>& operator symbol##=(const Place<T>& a, const B& b) {                                              \
        return a = compute<decltype(std::declval<T>() symbol std::declval<raw_t<B>>())>(op, a, b);                   \
    }
CXXE_GPU_BINARY(+, Op::Add)
CXXE_GPU_BINARY(-, Op::Sub)
CXXE_GPU_BINARY(*, Op::Mul)
CXXE_GPU_BINARY(/, Op::Div)
CXXE_GPU_BINARY(%, Op::Rem)
CXXE_GPU_BINARY(&, Op::And)
CXXE_GPU_BINARY(|, Op::Or)
CXXE_GPU_BINARY(^, Op::Xor)
#undef CXXE_GPU_BINARY

// the type of a shift is the one of its left operand
#define CXXE_GPU_SHIFT(symbol, op)                                                                                   \
    template <class A, class B, std::enable_if_t<are_operands<A, B>, int> = 0>                                       \
    auto operator symbol(const A& a, const B& b) {                                                                   \
        using R = decltype(std::declval<raw_t<A>>() symbol std::declval<raw_t<B>>());                                \
        return value<R>(tracer().node(op, type_of<R>(), node_as<R>(a), tracer().cast(Type::U32, node_of(b))));       \
    }                                                                                                                \
    template <class T, class B, std::enable_if_t<std::is_integral_v<T> && is_number<B>, int> = 0>                    \
    const Place<T>& operator symbol##=(const Place<T>& a, const B& b) { return a = value<T>(a.get().id) symbol b; }
CXXE_GPU_SHIFT(<<, Op::Shl)
CXXE_GPU_SHIFT(>>, Op::Shr)
#undef CXXE_GPU_SHIFT

template <class A, class B>
constexpr bool are_comparable = (is_traced<A> || is_traced<B>) && ((is_number<A> && is_number<B>) || (std::is_enum_v<raw_t<A>> && std::is_same_v<raw_t<A>, raw_t<B>>));
#define CXXE_GPU_COMPARE(symbol, ...)                                                                                \
    template <class A, class B, std::enable_if_t<are_comparable<A, B>, int> = 0>                                     \
    Value<bool> operator symbol(const A& a, const B& b) { return __VA_ARGS__; }
CXXE_GPU_COMPARE(==, compare(Op::Equal, a, b))
CXXE_GPU_COMPARE(!=, compare(Op::NotEqual, a, b))
CXXE_GPU_COMPARE(<, compare(Op::Less, a, b))
CXXE_GPU_COMPARE(<=, compare(Op::LessEqual, a, b))
CXXE_GPU_COMPARE(>, compare(Op::Less, b, a))
CXXE_GPU_COMPARE(>=, compare(Op::LessEqual, b, a))
#undef CXXE_GPU_COMPARE

template <class A, std::enable_if_t<are_operands<A>, int> = 0>
auto operator-(const A& a) { using R = decltype(-std::declval<raw_t<A>>()); return value<R>(tracer().node(Op::Neg, type_of<R>(), node_as<R>(a))); }
template <class A, std::enable_if_t<are_operands<A>, int> = 0>
auto operator+(const A& a) { using R = decltype(+std::declval<raw_t<A>>()); return value<R>(node_as<R>(a)); }
template <class A, std::enable_if_t<are_operands<A>, int> = 0>
auto operator~(const A& a) { using R = decltype(~std::declval<raw_t<A>>()); return value<R>(tracer().node(Op::Invert, type_of<R>(), node_as<R>(a))); }
template <class A, std::enable_if_t<are_operands<A>, int> = 0>
Value<bool> operator!(const A& a) { return value<bool>(tracer().node(Op::Not, Type::Bool, node_as<bool>(a))); }

template <class T, std::enable_if_t<std::is_arithmetic_v<T>, int> = 0>
const Place<T>& operator++(const Place<T>& a) { return a += 1; }
template <class T, std::enable_if_t<std::is_arithmetic_v<T>, int> = 0>
const Place<T>& operator--(const Place<T>& a) { return a -= 1; }
template <class T, std::enable_if_t<std::is_arithmetic_v<T>, int> = 0>
Value<T> operator++(const Place<T>& a, int) { const auto old = value<T>(tracer().snapshot(a.get().id)); a += 1; return old; }
template <class T, std::enable_if_t<std::is_arithmetic_v<T>, int> = 0>
Value<T> operator--(const Place<T>& a, int) { const auto old = value<T>(tracer().snapshot(a.get().id)); a -= 1; return old; }

// ---------------------------------------------------------------------------
// What cxxe writes
// ---------------------------------------------------------------------------

/// Calls set(place) for each field of an aggregate, in order: T{a, b, c}.
struct AnyField { template <class T> operator T() const; };
template <class T, class Seq, class = void> struct Fits : std::false_type {};
template <class T, std::size_t... I>
struct Fits<T, std::index_sequence<I...>, std::void_t<decltype(T{((void)I, std::declval<AnyField>())...})>> : std::true_type {};
template <class T, std::size_t N = 16>
constexpr std::size_t field_count() {
    if constexpr (N == 0) return 0;
    else if constexpr (Fits<T, std::make_index_sequence<N>>::value) return N;
    else return field_count<T, N - 1>();
}
template <class T, class F>
void with_fields(T& o, F&& f) {
    constexpr std::size_t n = field_count<T>();
    if constexpr (n == 1) { auto& [a] = o; f(a); }
    else if constexpr (n == 2) { auto& [a, b] = o; f(a, b); }
    else if constexpr (n == 3) { auto& [a, b, c] = o; f(a, b, c); }
    else if constexpr (n == 4) { auto& [a, b, c, d] = o; f(a, b, c, d); }
    else if constexpr (n == 5) { auto& [a, b, c, d, e] = o; f(a, b, c, d, e); }
    else if constexpr (n == 6) { auto& [a, b, c, d, e, g] = o; f(a, b, c, d, e, g); }
    else if constexpr (n == 7) { auto& [a, b, c, d, e, g, h] = o; f(a, b, c, d, e, g, h); }
    else if constexpr (n == 8) { auto& [a, b, c, d, e, g, h, i] = o; f(a, b, c, d, e, g, h, i); }
    else if constexpr (n == 9) { auto& [a, b, c, d, e, g, h, i, j] = o; f(a, b, c, d, e, g, h, i, j); }
    else if constexpr (n == 10) { auto& [a, b, c, d, e, g, h, i, j, k] = o; f(a, b, c, d, e, g, h, i, j, k); }
    else if constexpr (n == 11) { auto& [a, b, c, d, e, g, h, i, j, k, l] = o; f(a, b, c, d, e, g, h, i, j, k, l); }
    else if constexpr (n == 12) { auto& [a, b, c, d, e, g, h, i, j, k, l, m] = o; f(a, b, c, d, e, g, h, i, j, k, l, m); }
    else static_assert(n == 0, "a struct built with braces on a GPU can have 12 members");
}
/// The member of p that is at `field` in the object `object`.
template <class U, class T>
Place<std::conditional_t<std::is_const_v<T>, const U, U>> member_place(const Place<T>& p, const void* object, const U* field) {
    const auto offset = reinterpret_cast<const char*>(field) - static_cast<const char*>(object);
    if (offset < 0 || offset + sizeof(U) > sizeof(T)) throw Unsupported("a static member is used");
    Position at = p.at;
    at.bytes += static_cast<std::uint32_t>(offset);
    return Place<std::conditional_t<std::is_const_v<T>, const U, U>>(at);
}

/// object.member: `member` tells which one.
template <class A, class F>
decltype(auto) field(A&& object, F&& member) {
    if constexpr (is_traced<A>) {
        using T = raw_t<A>;
        alignas(T) static unsigned char memory[sizeof(T)] = {};
        auto& o = *reinterpret_cast<T*>(memory);
        return member_place(object, &o, &member(o));
    } else return member(object);
}

template <class Targets, class Sources, std::size_t... I>
void assign_each(const Targets& targets, const Sources& sources, std::index_sequence<I...>) { ((std::get<I>(targets) = std::get<I>(sources)), ...); }

/// T name(args...)
template <class T, class... A>
Place<std::remove_const_t<T>> var(const A&... args) {
    using P = std::remove_const_t<T>;
    using Element = typename Array<P>::element;
    const Place<P> place(new_variable<P>());
    if constexpr (std::is_arithmetic_v<P> || std::is_enum_v<P>) {
        static_assert(sizeof...(A) <= 1, "a number has one value");
        ((place = args), ...);
    } else if constexpr (!std::is_void_v<Element>) {
        if constexpr (sizeof...(A) == 1 && (std::is_same_v<raw_t<A>, P> && ...)) ((place = args), ...);
        else {
            // like C++: the elements without a value have the default one, and
            // keep any value when they are numbers and none is given
            using E = std::remove_all_extents_t<P>;
            if constexpr (std::is_class_v<E> || sizeof...(A) > 0) {
                const E empty{};
                Position p = place.at;
                for (std::size_t done = 0; done < sizeof(P); done += sizeof(E), p.bytes += sizeof(E)) tracer().fill(p, &empty, sizeof(E));
            }
            [[maybe_unused]] std::size_t i = 0;
            ((place[i++] = args), ...);
        }
    } else if constexpr (sizeof...(A) == 1 && ((std::is_same_v<raw_t<A>, P> || std::is_same_v<A, P>) && ...)) ((place = args), ...);
    else {
        static_assert(std::is_default_constructible_v<P>, "a struct used on a GPU needs a default value");
        const P empty{};
        tracer().fill(place.at, &empty, sizeof(P));
        if constexpr (sizeof...(A) > 0) {
            static_assert(std::is_aggregate_v<P>, "only a struct without constructor can be built on a GPU: T{a, b}");
            alignas(P) static unsigned char memory[sizeof(P)] = {};
            auto& object = *reinterpret_cast<P*>(memory);
            with_fields(object, [&](auto&... fields) {
                const auto targets = std::make_tuple(member_place(place, &object, &fields)...);
                const auto sources = std::tie(args...);
                static_assert(sizeof...(A) <= sizeof...(fields), "too many values for this struct");
                assign_each(targets, sources, std::index_sequence_for<A...>());
            });
        }
    }
    return place;
}
/// auto name = a
template <class A>
auto copy(const A& a) {
    if constexpr (is_traced<A>) return var<raw_t<A>>(a);
    else return var<std::decay_t<A>>(a);
}
/// auto& name = a
template <class A>
auto refer(const A& a) {
    if constexpr (is_traced<A> && !std::is_same_v<A, Value<raw_t<A>>>) {
        A place(a);
        tracer().freeze(place.at);
        return place;
    } else return copy(a);
}
template <class T>
Range<T> refer(const Range<T>& range) { return range; }

/// T(a), T{a, b}, static_cast<T>(a)
template <class T, class... A>
auto make(const A&... args) {
    if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) {
        static_assert(sizeof...(A) <= 1, "a number has one value");
        if constexpr ((is_traced<A> || ...)) return (value<T>(node_as<T>(args)), ...);
        else return T(args...);
    } else if constexpr (std::is_void_v<T>) return;
    else return var<T>(args...);
}

// ---- control flow ----

template <class C, class Then, class Else>
void if_(const C& condition, Then&& then, Else&& otherwise) {
    if constexpr (is_traced<C>) tracer().branch(node_as<bool>(condition), then, otherwise);
    else if (condition) then();
    else otherwise();
}
template <class C, class Then>
void if_(const C& condition, Then&& then) {
    if constexpr (is_traced<C>) tracer().branch(node_as<bool>(condition), then);
    else if (condition) then();
}
/// Leaves the loop unless `condition` holds.
template <class C>
void go_on(const C& condition) {
    if constexpr (is_traced<C>) tracer().branch(tracer().node(Op::Not, Type::Bool, node_as<bool>(condition)), [] { tracer().break_(); });
    else if (!condition) tracer().break_();
}
/// for (; condition(); next()) body();
template <class C, class Next, class Body>
void loop(C&& condition, Next&& next, Body&& body) {
    tracer().loop([&next] { next(); }, [&] {
        go_on(condition());
        body();
    });
}
/// do body(); while (condition());
template <class Body, class C>
void loop_once(Body&& body, C&& condition) {
    tracer().loop([&condition] { go_on(condition()); }, body);
}
/// for (auto& x : range) body(x);
template <class R, class Body>
void each(const R& range, Body&& body) {
    const auto i = var<std::uint32_t>(0u);
    const auto count = make<std::uint32_t>(range.size());
    loop([&] { return i < count; }, [&] { ++i; }, [&] { body(refer(range[i])); });
}
inline void break_() { tracer().break_(); }
inline void continue_() { tracer().continue_(); }

/// a && b
template <class A, class F>
auto both(const A& a, F&& b) {
    if constexpr (is_traced<A>) return value<bool>(tracer().short_circuit(Op::Both, node_as<bool>(a), [&] { return node_as<bool>(b()); }));
    else if constexpr (is_traced<decltype(b())>) return a ? Value<bool>(b() != false) : Value<bool>(false);
    else return a && b();
}
/// a || b
template <class A, class F>
auto either(const A& a, F&& b) {
    if constexpr (is_traced<A>) return value<bool>(tracer().short_circuit(Op::Either, node_as<bool>(a), [&] { return node_as<bool>(b()); }));
    else if constexpr (is_traced<decltype(b())>) return a ? Value<bool>(true) : Value<bool>(b() != false);
    else return a || b();
}
/// condition ? a : b
template <class C, class F, class G>
auto select(const C& condition, F&& a, G&& b) {
    using A = decltype(a());
    using B = decltype(b());
    if constexpr (is_scalar<A> && is_scalar<B>) {
        using R = std::common_type_t<raw_t<A>, raw_t<B>>;
        if constexpr (is_traced<C>)
            return value<R>(tracer().select(type_of<R>(), node_as<bool>(condition), [&] { return node_as<R>(a()); }, [&] { return node_as<R>(b()); }));
        else if constexpr (is_traced<A> || is_traced<B>) return condition ? Value<R>(value<R>(node_as<R>(a()))) : Value<R>(value<R>(node_as<R>(b())));
        else return condition ? static_cast<R>(a()) : static_cast<R>(b());
    } else {
        using R = std::conditional_t<is_traced<A>, raw_t<A>, std::decay_t<A>>;
        const auto result = var<R>();
        if_(condition, [&] { result = a(); }, [&] { result = b(); });
        return result;
    }
}

// ---- functions marked @gpu ----

/// How a parameter of type T is received.
template <class T, class = void>
struct Parameter { // numbers
    using type = std::conditional_t<std::is_lvalue_reference_v<T> && !std::is_const_v<std::remove_reference_t<T>>, Place<std::remove_reference_t<T>>, Value<std::decay_t<T>>>;
};
template <class T>
struct Parameter<T, std::enable_if_t<std::is_class_v<std::remove_reference_t<T>> || std::is_array_v<std::remove_reference_t<T>>>> {
    using Plain = std::remove_reference_t<T>;
    template <class U> static auto kind(U& u, int) -> std::enable_if_t<!std::is_array_v<U> && (Array<U>::size == 0), Range<std::remove_pointer_t<decltype(std::data(u))>>>;
    template <class U> static auto kind(U&, long) -> Place<std::conditional_t<std::is_reference_v<T>, U, const U>>;
    using type = decltype(kind(std::declval<Plain&>(), 0));
};
template <class T>
struct Parameter<T, std::enable_if_t<std::is_pointer_v<std::remove_reference_t<T>>>> {
    static_assert(!std::is_pointer_v<std::remove_reference_t<T>>, "a pointer cannot be used on a GPU, which has its own memory: use a reference to a container, or std::span");
    using type = T;
};
template <class T> using Param = typename Parameter<T>::type;

/// The parameter itself: a copy, or what the reference designates.
template <class T, class P>
auto received(const P& parameter) {
    if constexpr (std::is_reference_v<T> || !is_traced<P>) return parameter;
    else return copy(parameter);
}

/// Runs the body of a function returning R in the current loop. `early`: it
/// has a return before its end.
template <class R, class Body>
auto call(bool early, Body&& body) {
    Tracer& t = tracer();
    t.enter(early);
    if constexpr (std::is_void_v<R>) {
        body([&t] { t.leave(); });
        t.exit();
    } else {
        const Place<std::remove_const_t<R>> result(new_variable<std::remove_const_t<R>>());
        body([&](const auto& v) {
            result = v;
            t.leave();
        });
        t.exit();
        if constexpr (std::is_class_v<R>) return result;
        else return Value<R>(result);
    }
}

// ---------------------------------------------------------------------------
// Mathematics: the functions of <cmath> and <algorithm>
// ---------------------------------------------------------------------------

/// Type of f(a...) in <cmath>: float for floats, else double.
template <class... A>
using Real = std::conditional_t<(std::is_same_v<raw_t<A>, float> && ...), float, double>;

#define CXXE_GPU_MATH1(name, function)                                                                               \
    template <class A, std::enable_if_t<is_number<A>, int> = 0>                                                      \
    auto name(const A& a) {                                                                                          \
        if constexpr (is_traced<A>) return value<Real<A>>(tracer().math(function, type_of<Real<A>>(), node_as<Real<A>>(a))); \
        else return std::name(a);                                                                                    \
    }
CXXE_GPU_MATH1(sqrt, Math::Sqrt)
CXXE_GPU_MATH1(sin, Math::Sin)
CXXE_GPU_MATH1(cos, Math::Cos)
CXXE_GPU_MATH1(tan, Math::Tan)
CXXE_GPU_MATH1(asin, Math::Asin)
CXXE_GPU_MATH1(acos, Math::Acos)
CXXE_GPU_MATH1(atan, Math::Atan)
CXXE_GPU_MATH1(sinh, Math::Sinh)
CXXE_GPU_MATH1(cosh, Math::Cosh)
CXXE_GPU_MATH1(tanh, Math::Tanh)
CXXE_GPU_MATH1(exp, Math::Exp)
CXXE_GPU_MATH1(exp2, Math::Exp2)
CXXE_GPU_MATH1(log, Math::Log)
CXXE_GPU_MATH1(log2, Math::Log2)
CXXE_GPU_MATH1(log10, Math::Log10)
CXXE_GPU_MATH1(floor, Math::Floor)
CXXE_GPU_MATH1(ceil, Math::Ceil)
CXXE_GPU_MATH1(trunc, Math::Trunc)
CXXE_GPU_MATH1(fabs, Math::Abs)
#undef CXXE_GPU_MATH1

#define CXXE_GPU_MATH2(name, function)                                                                               \
    template <class A, class B, std::enable_if_t<is_number<A> && is_number<B>, int> = 0>                             \
    auto name(const A& a, const B& b) {                                                                              \
        using R = Real<A, B>;                                                                                        \
        if constexpr (are_operands<A, B>) return value<R>(tracer().math(function, type_of<R>(), node_as<R>(a), node_as<R>(b))); \
        else return std::name(a, b);                                                                                 \
    }
CXXE_GPU_MATH2(atan2, Math::Atan2)
CXXE_GPU_MATH2(fmod, Math::Fmod)
CXXE_GPU_MATH2(fmin, Math::Fmin)
CXXE_GPU_MATH2(fmax, Math::Fmax)
#undef CXXE_GPU_MATH2

/// Kept in a variable when it is used several times.
template <class T>
Value<T> once(const Value<T>& v) { return value<T>(tracer().snapshot(v.id)); }

template <class A, std::enable_if_t<is_number<A>, int> = 0>
Value<bool> isnan(const A& a) { return value<bool>(tracer().math(Math::IsNan, Type::Bool, node_as<Real<A>>(a))); }
template <class A, std::enable_if_t<is_number<A>, int> = 0>
Value<bool> isinf(const A& a) { return value<bool>(tracer().math(Math::IsInf, Type::Bool, node_as<Real<A>>(a))); }
template <class A, std::enable_if_t<is_number<A>, int> = 0>
Value<bool> isfinite(const A& a) {
    const auto x = once(value<Real<A>>(node_as<Real<A>>(a)));
    return !either(isnan(x), [&] { return isinf(x); });
}

/// Halves are rounded away from zero.
template <class A, std::enable_if_t<is_number<A>, int> = 0>
auto round(const A& a) {
    using R = Real<A>;
    if constexpr (!is_traced<A>) return std::round(a);
    else {
        if (tracer().target.c_math) return value<R>(tracer().math(Math::Round, type_of<R>(), node_as<R>(a)));
        const auto x = once(value<R>(node_as<R>(a)));
        const auto whole = once(trunc(x));
        const auto away = select(x < R(0), [&] { return whole - R(1); }, [&] { return whole + R(1); });
        return select(fabs(x - whole) >= R(0.5), [&] { return away; }, [&] { return whole; });
    }
}

template <class A, class B, std::enable_if_t<is_number<A> && is_number<B>, int> = 0>
auto pow(const A& a, const B& b) {
    using R = Real<A, B>;
    if constexpr (!are_operands<A, B>) return std::pow(a, b);
    else {
        Tracer& t = tracer();
        const auto y = value<R>(node_as<R>(b));
        if (t.is_constant(y.id, bits_of(R(2)))) {
            // the conversion to double stays visible: see Tracer::as_float
            const auto base = once(value<raw_t<A>>(node_as<raw_t<A>>(a)));
            return value<R>(t.node(Op::Mul, type_of<R>(), node_as<R>(base), node_as<R>(base)));
        }
        const auto x = value<R>(node_as<R>(a));
        if (t.target.c_math) return value<R>(t.math(Math::Pow, type_of<R>(), x.id, y.id));
        // graphics languages only know positive numbers
        const auto base = once(x), e = once(y);
        const auto size = once(value<R>(t.math(Math::Pow, type_of<R>(), fabs(base).id, e.id)));
        const auto at_zero = select(e > R(0), [&] { return R(0); }, [&] { return std::numeric_limits<R>::infinity(); });
        const auto not_zero = select(base == R(0), [&] { return at_zero; }, [&] { return size; });
        const auto power = select(e == R(0), [&] { return R(1); }, [&] { return not_zero; });
        const auto odd = fabs(fmod(e, R(2))) == R(1);
        const auto negative = select(floor(e) == e, [&] { return select(odd, [&] { return -size; }, [&] { return size; }); }, [&] { return std::numeric_limits<R>::quiet_NaN(); });
        return select(both(base < R(0), [&] { return e != R(0); }), [&] { return negative; }, [&] { return power; });
    }
}

template <class A, std::enable_if_t<is_number<A>, int> = 0>
auto abs(const A& a) {
    if constexpr (!is_traced<A>) return std::abs(a);
    else if constexpr (std::is_floating_point_v<raw_t<A>>) return fabs(a);
    else {
        const auto x = once(+a);
        return select(x < 0, [&] { return -x; }, [&] { return x; });
    }
}
/// std::min and std::max take two values of the same type; so does the version
/// for the processor, which checks it.
template <class A, class B, std::enable_if_t<is_number<A> && is_number<B>, int> = 0>
auto min(const A& a, const B& b) {
    using R = std::conditional_t<is_traced<A>, raw_t<A>, raw_t<B>>;
    if constexpr (!are_operands<A, B>) return (std::min)(a, b);
    else {
        const auto x = once(value<R>(node_as<R>(a))), y = once(value<R>(node_as<R>(b)));
        return select(y < x, [&] { return y; }, [&] { return x; });
    }
}
template <class A, class B, std::enable_if_t<is_number<A> && is_number<B>, int> = 0>
auto max(const A& a, const B& b) {
    using R = std::conditional_t<is_traced<A>, raw_t<A>, raw_t<B>>;
    if constexpr (!are_operands<A, B>) return (std::max)(a, b);
    else {
        const auto x = once(value<R>(node_as<R>(a))), y = once(value<R>(node_as<R>(b)));
        return select(x < y, [&] { return y; }, [&] { return x; });
    }
}
template <class A, class B, class C>
auto clamp(const A& v, const B& low, const C& high) { return min(max(v, low), high); }

template <class A, class B, class C, std::enable_if_t<is_number<A> && is_number<B> && is_number<C>, int> = 0>
auto fma(const A& a, const B& b, const C& c) {
    using R = Real<A, B, C>;
    if constexpr (!are_operands<A, B, C>) return std::fma(a, b, c);
    else return value<R>(tracer().math(Math::Fma, type_of<R>(), node_as<R>(a), node_as<R>(b), node_as<R>(c)));
}
template <class A, class B, std::enable_if_t<is_number<A> && is_number<B>, int> = 0>
auto hypot(const A& a, const B& b) {
    using R = Real<A, B>;
    if constexpr (!are_operands<A, B>) return std::hypot(a, b);
    else {
        // divided by the largest, so that the squares do not overflow
        const auto x = once(fabs(value<R>(node_as<R>(a)))), y = once(fabs(value<R>(node_as<R>(b))));
        const auto high = once(max(x, y)), low = once(min(x, y));
        const auto ratio = once(select(high == R(0), [&] { return R(0); }, [&] { return low / high; }));
        return high * sqrt(R(1) + ratio * ratio);
    }
}
template <class A, std::enable_if_t<is_number<A>, int> = 0>
auto cbrt(const A& a) {
    using R = Real<A>;
    if constexpr (!is_traced<A>) return std::cbrt(a);
    else {
        const auto x = once(value<R>(node_as<R>(a)));
        const auto root = once(select(x == R(0), [&] { return R(0); }, [&] { return exp2(log2(fabs(x)) / R(3)); }));
        return select(x < R(0), [&] { return -root; }, [&] { return root; });
    }
}
template <class A, class B, class C, std::enable_if_t<is_number<A> && is_number<B> && is_number<C>, int> = 0>
auto lerp(const A& a, const B& b, const C& t) {
    using R = Real<A, B, C>;
    const auto from = value<R>(node_as<R>(a));
    return from + value<R>(node_as<R>(t)) * (value<R>(node_as<R>(b)) - from);
}
template <class T>
void swap(const Place<T>& a, const Place<T>& b) {
    const auto old = copy(a);
    a = b;
    b = old;
}

/// Combines an element with v in one step, whatever the other turns do.
template <class T, class V>
Value<T> atomic(Op op, const Place<T>& place, const V& v) {
    static_assert(std::is_integral_v<T> && sizeof(T) == 4, "the atomic operations of a GPU work on int and unsigned");
    Tracer& t = tracer();
    const Position& p = place.at;
    if (!p.in_buffer || p.sub != none || p.bytes % 4) throw Unsupported("an atomic operation on something else than an element of a container");
    if (p.unit != type_of<T>() && op != Op::Add) throw Unsupported("an atomic minimum or maximum in a struct");
    const std::uint32_t old = t.variable(p.unit);
    t.emit({Statement::Atomic, op, p.target, t.sum(p.index, t.u32(p.bytes / 4)), t.cast(p.unit, node_as<T>(v)), old});
    return value<T>(t.cast(type_of<T>(), t.load_variable(old)));
}

} // namespace stde::detail::gpu

#endif // CXXE_STDE_GPU_TRACE
