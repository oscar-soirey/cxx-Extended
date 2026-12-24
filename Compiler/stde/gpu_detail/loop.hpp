// <gpu>, internal: runs a `gpu for`, on the graphics card or on the threads of
// the processor.

#ifndef CXXE_STDE_GPU_LOOP
#define CXXE_STDE_GPU_LOOP

#include "devices.hpp"
#include "trace.hpp"

#include <array>
#include <iterator>
#include <limits>
#include <task>
#include <tuple>

namespace stde {

template <class T> class GpuArray;

namespace detail::gpu {

/// Where the values of a GpuArray are.
class ArrayState {
public:
    enum Newest { OnHost, Same, OnGpu };
    mutable Newest newest = OnHost;
    mutable Device* device = nullptr;
    mutable std::unique_ptr<Memory> memory;

    ArrayState() = default;
    ArrayState(ArrayState&& o) noexcept : newest(std::exchange(o.newest, OnHost)), device(std::exchange(o.device, nullptr)), memory(std::move(o.memory)) {}
    ArrayState& operator=(ArrayState&& o) noexcept {
        if (this == &o) return *this;
        release();
        newest = std::exchange(o.newest, OnHost);
        device = std::exchange(o.device, nullptr);
        memory = std::move(o.memory);
        return *this;
    }
    ~ArrayState() { release(); }

    void download(void* to, std::size_t size) const {
        std::lock_guard<std::mutex> lock(device->mutex);
        if (size) device->download(*memory, to, size);
        newest = Same;
    }
    void release() const noexcept {
        if (memory) {
            std::lock_guard<std::mutex> lock(device->mutex);
            device->give_back(std::move(memory));
        }
        device = nullptr;
        newest = OnHost;
    }
};

/// Counts of the loops, for gpu_report().
struct Report {
    std::mutex mutex;
    std::size_t gpu = 0, processor = 0;
    std::string reason;
    static Report& instance() {
        static Report& report = *new Report;
        return report;
    }
};

struct Source { const char* file; int line; };

/// for (i = first; ...; i += step), `count` times.
struct Axis { std::size_t count; long long first = 0, step = 1; };

/// The turn of one of the loops, while it is recorded.
struct Turn {
    NodeId index;
    long long first, step;
    Value<std::uint32_t> index_value() const { return value<std::uint32_t>(index); }
};

template <class T>
Value<T> turn(const Turn& k) {
    Tracer& t = tracer();
    if (k.first == 0 && k.step == 1) return value<T>(t.cast(type_of<T>(), k.index));
    using U = std::conditional_t<(sizeof(T) > 4), std::uint64_t, std::uint32_t>;
    const U first = static_cast<U>(k.first), step = static_cast<U>(k.step);
    const auto given = [&](U v) { return t.load(t.passed(t.pass(&v, sizeof v)), type_of<U>()); };
    const NodeId moved = k.step == 1 ? t.cast(type_of<U>(), k.index) : t.node(Op::Mul, type_of<U>(), t.cast(type_of<U>(), k.index), given(step));
    return value<T>(t.cast(type_of<T>(), k.first == 0 ? moved : t.node(Op::Add, type_of<U>(), given(first), moved)));
}

// ---- reductions ----

/// A variable that all the turns combine: total += x, best = std::max(best, x).
/// Operation: + * & | ^, < for the minimum, > for the maximum.
template <char Operation, class T>
struct Reduction {
    static_assert(std::is_arithmetic_v<T>, "only a number can be modified by all the turns of a gpu for");
    using Type = T;
    using Stored = std::conditional_t<(sizeof(T) < 4), int, T>;
    T& target;

    static constexpr T identity() {
        using L = std::numeric_limits<T>;
        if constexpr (Operation == '*') return T(1);
        else if constexpr (Operation == '&') return static_cast<T>(~T(0));
        else if constexpr (Operation == '<') return L::has_infinity ? L::infinity() : (L::max)();
        else if constexpr (Operation == '>') return L::has_infinity ? -L::infinity() : L::lowest();
        else return T(0);
    }
    template <class A, class B>
    static auto combine(const A& a, const B& b) {
        if constexpr (Operation == '+') return a + b;
        else if constexpr (Operation == '*') return a * b;
        else if constexpr (Operation == '&') return a & b;
        else if constexpr (Operation == '|') return a | b;
        else if constexpr (Operation == '^') return a ^ b;
        else if constexpr (Operation == '<') return min(a, b);
        else return max(a, b);
    }
    void finish(T value) const { target = static_cast<T>(combine(target, value)); }
};
template <char Operation, class T>
Reduction<Operation, T> reduction(T& target) { return {target}; }

/// Place of a partial result: words `first` + index * size of S, in a buffer
/// that all the reductions share. Some interfaces accept few buffers.
template <class S>
Position partial(std::uint32_t buffer, NodeId first, NodeId index) {
    Tracer& t = tracer();
    Position p;
    p.in_buffer = true;
    p.target = buffer;
    p.index = t.sum(first, t.product(index, t.u32(sizeof(S) / 4)));
    return p;
}

/// Combines the `count` values that start at word `first` of `values`, 64 by 64.
template <class R>
typename R::Type reduce(Device& device, Memory& values, std::uint32_t first, std::uint32_t count) {
    using S = typename R::Stored;
    constexpr std::uint32_t width = 64;
    std::unique_ptr<Memory> from, to;
    do {
        const std::uint32_t parts = group_count(count, width);
        Tracer t(device.target);
        t.values[0] = parts;
        const std::uint32_t read = t.buffer(Type::U32), written = t.buffer(Type::U32);
        const auto given = [&](std::uint32_t v) { return value<std::uint32_t>(t.load(t.passed(t.pass(&v, sizeof v)), Type::U32)); };
        const auto start = given(first), size = given(count);
        const auto at = [&](const Value<std::uint32_t>& i) { return value<S>(t.load(partial<S>(read, start.id, i.id), type_of<S>())); };
        t.enter(false, true);
        const Value<std::uint32_t> part = value<std::uint32_t>(t.node(Op::Index, Type::U32));
        const auto i = copy(part * width);
        const auto last = copy(min(i + width, size));
        const auto all = var<S>(at(i));
        ++i;
        loop([&] { return i < last; }, [&] { ++i; }, [&] { all = R::combine(all, at(i)); });
        t.store(partial<S>(written, none, part.id), type_of<S>(), all.get().id);
        t.exit();
        t.program.finish();
        to = device.borrow(parts * sizeof(S));
        auto passed = device.borrow(t.values.size() * 4);
        device.upload(*passed, t.values.data(), t.values.size() * 4);
        device.run(device.pipeline(t.program), {passed.get(), from ? from.get() : &values, to.get()}, parts);
        device.give_back(std::move(passed));
        if (from) device.give_back(std::move(from));
        from = std::move(to);
        first = 0;
        count = parts;
    } while (count > 1);
    S result;
    device.download(*from, &result, sizeof result);
    device.give_back(std::move(from));
    return static_cast<typename R::Type>(result);
}

// ---- the variables of the program ----

template <class C, class = void> struct IsContiguous : std::false_type {};
template <class C> struct IsContiguous<C, std::void_t<decltype(std::data(std::declval<C&>())), decltype(std::size(std::declval<C&>()))>> : std::true_type {};
template <class C> struct IsGpuArray : std::false_type {};
template <class T> struct IsGpuArray<GpuArray<T>> : std::true_type {};

/// Gives the loop access to the variables it uses.
class Binder {
    struct Bound {
        const void* data;       // in the program
        void* writable;         // the same, or null
        std::size_t size;
        const ArrayState* array;
        std::unique_ptr<Memory> memory;
    };
    Tracer& tracer_;
    Device& device_;
    std::vector<Bound> bound_;
    const std::uint32_t turns_;

public:
    Binder(Tracer& tracer, Device& device, std::uint32_t turns) : tracer_(tracer), device_(device), turns_(turns) { bound_.push_back({nullptr, nullptr, 0, nullptr, nullptr}); }
    ~Binder() {
        std::lock_guard<std::mutex> lock(device_.mutex);
        for (auto& b : bound_) if (b.memory) device_.give_back(std::move(b.memory));
    }
    Binder(const Binder&) = delete;
    Binder& operator=(const Binder&) = delete;

    std::uint32_t add(Type type, const void* data, void* writable, std::size_t size, const ArrayState* array) {
        const auto address = [](const void* p) { return reinterpret_cast<std::uintptr_t>(p); };
        for (std::uint32_t b = 1; b < bound_.size() && data && size; ++b) {
            const Bound& other = bound_[b];
            if (!other.data || address(data) >= address(other.data) + other.size || address(other.data) >= address(data) + size) continue;
            // the same container under two names; const for one of them
            if (other.data != data || other.size != size || tracer_.program.buffers[b].type != type) throw Unsupported("two containers of the loop share a part of their memory");
            if (writable) bound_[b].writable = writable;
            return b;
        }
        bound_.push_back({data, writable, size, array, nullptr});
        return tracer_.buffer(type);
    }

    template <class T>
    Range<T> range(T* data, std::size_t count, const ArrayState* array) {
        using Plain = std::remove_const_t<T>;
        if (count > 0xffffffffu / (sizeof(T) / size_of(unit_of<Plain>()))) throw Unsupported("a container is too large for a GPU");
        const auto size = static_cast<std::uint32_t>(count);
        const std::uint32_t word = tracer_.pass(&size, sizeof size);
        return Range<T>(add(unit_of<Plain>(), data, std::is_const_v<T> ? nullptr : const_cast<Plain*>(data), count * sizeof(T), array), word);
    }

    template <class C>
    auto bind(C& c) {
        using P = std::remove_const_t<C>;
        if constexpr (IsGpuArray<P>::value) {
            c.sync(device_);
            using T = std::conditional_t<std::is_const_v<C>, const typename P::value_type, typename P::value_type>;
            return range<T>(const_cast<T*>(c.host_.data()), c.size(), &c.state_);
        } else if constexpr (std::is_arithmetic_v<P> || std::is_enum_v<P>) return value<P>(tracer_.load(tracer_.passed(tracer_.pass(&c, sizeof(P))), type_of<P>()));
        else if constexpr (IsContiguous<C>::value) return range(std::data(c), std::size(c), nullptr);
        else {
            static_assert(!std::is_pointer_v<P>, "a pointer does not tell how many elements it designates: use a container or std::span in a gpu for");
            static_assert(std::is_pointer_v<P> || (std::is_trivially_copyable_v<P> && std::is_copy_constructible_v<P>),
                          "this variable cannot be used in a gpu for: only numbers, structs made of numbers, and contiguous containers of them can");
            Position p = tracer_.passed(tracer_.pass(&c, sizeof(P)));
            if constexpr (size_of(unit_of<P>()) != 4) { // buffer 0 is made of words
                const Position words = p;
                p = new_variable<P>();
                p.in_buffer = false;
                const auto count = static_cast<std::uint32_t>(sizeof(P) / size_of(p.unit));
                for (std::uint32_t k = 0; k < count; ++k) {
                    Position from = words, to = p;
                    from.bytes += k * size_of(p.unit);
                    to.bytes += k * size_of(p.unit);
                    tracer_.store(to, p.unit, tracer_.load(from, p.unit));
                }
            }
            return Place<const P>(p);
        }
    }

    /// Sends what the program reads, runs it, and brings back what it wrote.
    void run(Pipeline& pipeline) {
        const Program& program = tracer_.program;
        std::vector<Memory*> memory(bound_.size());
        bound_[0].data = tracer_.values.data();
        bound_[0].size = tracer_.values.size() * 4;
        for (std::size_t b = 0; b < bound_.size(); ++b) {
            Bound& x = bound_[b];
            const Buffer& use = program.buffers[b];
            if (b && !use.read && !use.written) continue;
            const std::size_t size = std::max<std::size_t>(x.size, 4);
            if (x.array) {
                if (!x.array->memory) x.array->memory = device_.borrow(size), x.array->device = &device_;
                if (x.array->newest == ArrayState::OnHost && x.size) device_.upload(*x.array->memory, x.data, x.size);
                x.array->newest = use.written ? ArrayState::OnGpu : x.array->newest == ArrayState::OnHost ? ArrayState::Same : x.array->newest;
                memory[b] = x.array->memory.get();
                continue;
            }
            x.memory = device_.borrow(size);
            memory[b] = x.memory.get();
            // no need to send what is entirely replaced
            const bool replaced = b && !use.read && tracer_.covered[b] && std::uint64_t(turns_) * size_of(use.type) >= x.size;
            if (x.data && x.size && !replaced) device_.upload(*x.memory, x.data, x.size);
        }
        device_.run(pipeline, memory, turns_);
        for (std::size_t b = 1; b < bound_.size(); ++b)
            if (program.buffers[b].written && bound_[b].writable && !bound_[b].array && bound_[b].size) device_.download(*bound_[b].memory, bound_[b].writable, bound_[b].size);
    }
    Memory& memory(std::uint32_t buffer) { return *bound_[buffer].memory; }
};

/// Where the version for the processor will read and write.
template <class C>
void use_on_host(C& c) {
    if constexpr (IsGpuArray<std::remove_const_t<C>>::value) (void)c.data();
}

// ---- the loop ----

template <class Body, std::size_t N, std::size_t... I, class... R, std::size_t... J, class... C>
void run_on(Device& device, const std::array<Axis, N>& axes, std::uint32_t total, bool early, Body& body, std::tuple<R...>& reductions, std::index_sequence<I...>, std::index_sequence<J...>, C&... captures) {
    Tracer t(device.target);
    t.values[0] = total;
    Binder binder(t, device, total);
    const auto bound = std::tuple<decltype(binder.bind(captures))...>{binder.bind(captures)...};

    // the turn of each loop, from the last one, which changes the fastest
    Turn turns[N];
    NodeId rest = t.node(Op::Index, Type::U32);
    for (std::size_t a = N; a-- > 0;) {
        turns[a] = {rest, axes[a].first, axes[a].step};
        if (a == 0) break;
        const auto count = static_cast<std::uint32_t>(axes[a].count);
        const NodeId width = t.load(t.passed(t.pass(&count, sizeof count)), Type::U32);
        turns[a].index = t.snapshot(t.node(Op::Rem, Type::U32, rest, width));
        rest = t.snapshot(t.node(Op::Div, Type::U32, rest, width));
    }

    const std::tuple<Place<typename R::Type>...> totals{var<typename R::Type>(R::identity())...};
    // the result of each turn, one reduction after another
    [[maybe_unused]] std::uint32_t starts[sizeof...(R) + 1] = {}, results = 0;
    if constexpr (sizeof...(R) > 0) {
        const std::size_t sizes[] = {sizeof(typename R::Stored) / 4 * std::size_t(total)...};
        std::size_t words = 0;
        for (std::size_t r = 0; r < sizeof...(R); ++r) {
            starts[r] = static_cast<std::uint32_t>(words);
            words += sizes[r];
        }
        if (words > 0x3fffffffu) throw Unsupported("the loop has too many turns for a reduction");
        results = binder.add(Type::U32, nullptr, nullptr, words * 4, nullptr);
    }
    t.enter(early, sizeof...(R) == 0);
    std::apply([&](const auto&... c) { body(turns[I]..., std::get<J>(totals)..., c...); }, bound);
    t.exit();
    (t.store(partial<typename R::Stored>(results, t.load(t.passed(t.pass(&starts[J], 4)), Type::U32), t.node(Op::Index, Type::U32)), type_of<typename R::Stored>(),
             node_as<typename R::Stored>(std::get<J>(totals))), ...);
    t.program.finish();

    std::lock_guard<std::mutex> lock(device.mutex);
    // everything that can be refused is, before anything changes
    Pipeline& pipeline = device.pipeline(t.program);
    binder.run(pipeline);
    (std::get<J>(reductions).finish(reduce<R>(device, binder.memory(results), starts[J], total)), ...);
}

template <class Host, class... R, std::size_t... J>
void run_on_host(std::size_t count, Host& host, std::tuple<R...>& reductions, std::index_sequence<J...>) {
    if constexpr (sizeof...(R) == 0) parallel_chunks(count, host);
    else {
        // each part has its own totals, combined in order
        using Totals = std::tuple<typename R::Type...>;
        std::mutex mutex;
        std::vector<std::pair<std::size_t, Totals>> parts;
        parallel_chunks(count, [&](std::size_t first, std::size_t last) {
            Totals totals{R::identity()...};
            host(first, last, std::get<J>(totals)...);
            std::lock_guard<std::mutex> lock(mutex);
            parts.emplace_back(first, totals);
        });
        std::sort(parts.begin(), parts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& part : parts) (std::get<J>(reductions).finish(std::get<J>(part.second)), ...);
    }
}

/// What `gpu for` becomes. `host` runs a part of the outermost loop in C++;
/// `body` records one turn. `early`: the body has a `continue`.
template <std::size_t N, class... R, class Host, class Body, class... C>
void run(Source source, const std::array<Axis, N>& axes, std::tuple<R...> reductions, bool early, Host&& host, Body&& body, C&&... captures) {
    std::size_t total = 1;
    bool large = false;
    for (const Axis& a : axes) {
        large = large || (a.count && total > 0xfffff000u / a.count);
        total *= a.count;
    }
    for (const Axis& a : axes) if (!a.count) return;
    Device* const device = Devices::instance().current();
    std::string reason = device ? "" : Devices::instance().absence();
    bool done = false;
    if (device) {
        try {
            if (large) throw Unsupported("the loop has more than 4 billion turns");
            run_on(*device, axes, static_cast<std::uint32_t>(total), early, body, reductions, std::make_index_sequence<N>(), std::index_sequence_for<R...>(), captures...);
            done = true;
        } catch (const Unsupported& e) { reason = e.what(); }
    }
    {
        static const bool log = !environment("CXXE_GPU_LOG").empty();
        static int said = 0; // one for each loop of the program
        Report& report = Report::instance();
        std::lock_guard<std::mutex> lock(report.mutex);
        ++(done ? report.gpu : report.processor);
        if (!done) report.reason = reason;
        if (log && said != (done ? 1 : 2)) {
            said = done ? 1 : 2;
            if (done) std::fprintf(stderr, "%s:%d: gpu for on %s (%s)\n", source.file, source.line, device->name.c_str(), device->technology.c_str());
            else std::fprintf(stderr, "%s:%d: gpu for on the processor: %s\n", source.file, source.line, reason.c_str());
        }
    }
    if (done) return;
    (use_on_host(captures), ...);
    run_on_host(axes[0].count, host, reductions, std::index_sequence_for<R...>());
}

} // namespace detail::gpu
} // namespace stde

#endif // CXXE_STDE_GPU_LOOP
