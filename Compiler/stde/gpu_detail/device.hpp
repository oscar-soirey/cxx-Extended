// <gpu>, internal: what every technology provides.
//
// Nothing is linked: the libraries installed with the driver of the card are
// opened when the program runs. The same executable therefore works on any
// machine, with or without a GPU, and building it needs no SDK.

#ifndef CXXE_STDE_GPU_DEVICE
#define CXXE_STDE_GPU_DEVICE

#include "program.hpp"
#include "trace.hpp"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
// The two functions needed, as <windows.h> declares them: including it would
// bring its macros in every program.
struct HINSTANCE__;
#ifdef _WIN64
using cxxe_gpu_farproc = long long(__stdcall*)();
#else
using cxxe_gpu_farproc = int(__stdcall*)();
#endif
extern "C" __declspec(dllimport) HINSTANCE__* __stdcall LoadLibraryA(const char*);
extern "C" __declspec(dllimport) cxxe_gpu_farproc __stdcall GetProcAddress(HINSTANCE__*, const char*);
#define CXXE_GPU_CALL __stdcall
#else
#include <dlfcn.h>
#define CXXE_GPU_CALL
#endif

namespace stde {

/// The graphics card or its driver failed.
class GpuError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

namespace detail::gpu {

/// A library of the driver. It stays open until the end of the program.
class Library {
    void* handle_ = nullptr;

public:
    Library() = default;
    /// The first of these names that can be opened.
    Library(std::initializer_list<const char*> names) {
        for (const char* name : names) {
            if (handle_) break;
#ifdef _WIN32
            handle_ = LoadLibraryA(name);
#else
            handle_ = dlopen(name, RTLD_NOW | RTLD_LOCAL);
#endif
        }
    }
    explicit operator bool() const { return handle_ != nullptr; }

    void* find(const char* name) const {
        if (!handle_) return nullptr;
#ifdef _WIN32
        return reinterpret_cast<void*>(GetProcAddress(static_cast<HINSTANCE__*>(handle_), name));
#else
        return dlsym(handle_, name);
#endif
    }
    /// Sets `function`. An old driver may not have it: returns false.
    template <class F>
    bool get(F& function, const char* name) const {
        function = reinterpret_cast<F>(find(name));
        return function != nullptr;
    }
};

struct Memory {
    std::size_t size = 0;
    virtual ~Memory() = default;
};
struct Pipeline {
    virtual ~Pipeline() = default;
};

/// A graphics card seen through one technology. Its functions are called by one
/// thread at a time, and wait for the end of the work.
class Device {
public:
    enum Kind { Discrete, Integrated, Processor };

    std::string name, technology;
    Kind kind = Discrete;
    Target target;
    std::size_t max_buffers = 31;            // in one loop
    std::size_t max_size = std::size_t(-1);  // of a buffer
    std::mutex mutex;

    virtual ~Device() = default;
    virtual std::unique_ptr<Memory> allocate(std::size_t size) = 0;
    virtual void upload(Memory& to, const void* from, std::size_t size) = 0;
    virtual void download(Memory& from, void* to, std::size_t size) = 0;
    virtual std::unique_ptr<Pipeline> compile(const Program& program) = 0;
    /// memory[b] is null when the program does not use buffer b.
    virtual void run(Pipeline& pipeline, const std::vector<Memory*>& memory, std::uint32_t turns) = 0;

    /// The compiled program, made the first time that it is needed. Throws
    /// Unsupported if this device cannot run it.
    Pipeline& pipeline(const Program& program) {
        auto& entry = pipelines_[program.key()];
        if (!entry.pipeline && entry.error.empty()) {
            try {
                check(program);
                entry.pipeline = compile(program);
            } catch (const Unsupported& e) { entry.error = e.what(); }
        }
        if (!entry.pipeline) throw Unsupported(entry.error);
        return *entry.pipeline;
    }

    /// Memory for the time of a loop. It is kept for the next ones: allocating
    /// is slow.
    std::unique_ptr<Memory> borrow(std::size_t size) {
        const auto found = free_.lower_bound(size);
        if (found != free_.end() && found->first <= size * 2 + 65536) {
            auto memory = std::move(found->second);
            free_size_ -= found->first;
            free_.erase(found);
            return memory;
        }
        if (size > max_size) throw Unsupported("a container is too large for this GPU");
        // sizes are rounded so that they are found again
        const std::size_t rounded = std::min(max_size, size < 65536 ? (size + 255) / 256 * 256 : (size + 65535) / 65536 * 65536);
        try { return allocate(rounded); } catch (const std::exception&) {
            if (free_.empty()) throw;
            free_.clear();
            free_size_ = 0;
            return allocate(rounded);
        }
    }
    void give_back(std::unique_ptr<Memory> memory) {
        const std::size_t size = memory->size;
        free_size_ += size;
        free_.emplace(size, std::move(memory));
        while (free_.size() > 64 || (free_size_ > (std::size_t(1) << 30) && free_.size() > 1)) {
            free_size_ -= free_.begin()->first;
            free_.erase(free_.begin());
        }
    }

private:
    struct Entry { std::unique_ptr<Pipeline> pipeline; std::string error; };
    std::map<std::string, Entry> pipelines_;
    std::multimap<std::size_t, std::unique_ptr<Memory>> free_;
    std::size_t free_size_ = 0;

    void check(const Program& program) const {
        if (!target.float64 && program.uses_double()) throw Unsupported("this GPU has no double: use float, and 0.1f instead of 0.1");
        if (!target.int64 && program.uses_int64()) throw Unsupported("this GPU has no 64-bit integers: use int or unsigned");
        std::size_t used = 1;
        for (std::size_t b = 1; b < program.buffers.size(); ++b) used += program.buffers[b].read || program.buffers[b].written;
        if (used > max_buffers) throw Unsupported("the loop uses more containers than this GPU accepts");
    }
};

/// Groups of `group_size` turns that cover all of them.
inline std::uint32_t group_count(std::uint32_t turns, std::uint32_t size) { return turns / size + (turns % size != 0); }

} // namespace detail::gpu
} // namespace stde

#endif // CXXE_STDE_GPU_DEVICE
