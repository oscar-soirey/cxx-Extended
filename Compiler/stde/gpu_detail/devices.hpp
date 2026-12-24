// <gpu>, internal: the devices of the machine, and the one in use.

#ifndef CXXE_STDE_GPU_DEVICES
#define CXXE_STDE_GPU_DEVICES

#include "cuda.hpp"
#include "device.hpp"
#ifdef _WIN32
#include "direct3d.hpp"
#endif
#include "metal.hpp"
#include "opencl.hpp"
#include "vulkan.hpp"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace stde::detail::gpu {

inline std::string environment(const char* name) {
#ifdef _MSC_VER
#pragma warning(suppress : 4996)
#endif
    const char* value = std::getenv(name);
    return value ? value : "";
}

/// Opened the first time that a loop needs it, never closed: objects of the
/// program may use it until the very end.
class Devices {
    using List = std::vector<std::unique_ptr<Device>>;
    // the most direct access to the card first
    static constexpr int technologies = 6;
    List found_[technologies];
    bool searched_[technologies] = {};
    bool chosen_ = false;
    std::atomic<bool> refused_{false}; // the processor was asked for
    std::mutex mutex_;
    std::atomic<Device*> current_{nullptr};

    List& search(int technology) {
        List& list = found_[technology];
        if (searched_[technology]) return list;
        searched_[technology] = true;
        switch (technology) {
        case 0: CudaDevice::find(list, false); break;
        case 1: CudaDevice::find(list, true); break;
        case 2: MetalDevice::find(list); break;
        case 3: VulkanDevice::find(list); break;
        case 4: OpenClDevice::find(list); break;
        default:
#ifdef _WIN32
            Direct3DDevice::find(list);
#endif
            break;
        }
        return list;
    }

    /// A real card. The programs that imitate one are slower than our threads.
    Device* best() {
        for (int t = 0; t < technologies; ++t)
            for (const auto kind : {Device::Discrete, Device::Integrated})
                for (const auto& device : search(t)) if (device->kind == kind) return device.get();
        return nullptr;
    }
    static bool contains(const std::string& text, std::string_view word) {
        const auto same = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };
        return std::search(text.begin(), text.end(), word.begin(), word.end(), same) != text.end();
    }
    bool choose(std::string_view wish) {
        chosen_ = true;
        refused_ = false;
        if (wish.empty()) { current_ = best(); return current_ != nullptr; }
        if (contains("processor cpu none", wish)) { current_ = nullptr; refused_ = true; return true; }
        for (int t = 0; t < technologies; ++t)
            for (const auto kind : {Device::Discrete, Device::Integrated, Device::Processor})
                for (const auto& device : search(t))
                    if (device->kind == kind && (contains(device->technology, wish) || contains(device->name, wish))) { current_ = device.get(); return true; }
        return false;
    }

public:
    static Devices& instance() {
        static Devices& devices = *new Devices;
        return devices;
    }
    /// The device that runs the loops, null for the processor.
    Device* current() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!chosen_) {
            const std::string wish = environment("CXXE_GPU");
            if (!choose(wish) && !wish.empty()) {
                std::fprintf(stderr, "CXXE: no GPU matches CXXE_GPU=%s\n", wish.c_str());
                choose("");
            }
        }
        return current_;
    }
    /// Why there is no current device.
    const char* absence() const { return refused_ ? "it was chosen" : "no GPU was found"; }
    bool use(std::string_view wish) {
        std::lock_guard<std::mutex> lock(mutex_);
        return choose(wish);
    }
    std::vector<const Device*> all() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<const Device*> list;
        for (int t = 0; t < technologies; ++t) for (const auto& device : search(t)) list.push_back(device.get());
        return list;
    }
};

} // namespace stde::detail::gpu

#endif // CXXE_STDE_GPU_DEVICES
