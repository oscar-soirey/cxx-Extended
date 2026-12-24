// <gpu>, internal: Metal, for macOS and iOS.
//
// Metal is an Objective-C interface. Its methods are called through the C
// functions of the Objective-C runtime, so that ordinary C++ files can use it.

#ifndef CXXE_STDE_GPU_METAL
#define CXXE_STDE_GPU_METAL

#include "device.hpp"
#include "source.hpp"

namespace stde::detail::gpu {

class ObjC {
public:
    using Object = void*;
    Library runtime{"/usr/lib/libobjc.A.dylib"}, metal{"/System/Library/Frameworks/Metal.framework/Metal"};
    Object (*get_class)(const char*);
    void* (*selector)(const char*);
    void* message;
    void* (*open_pool)();
    void (*close_pool)(void*);
    bool ready;

    ObjC() {
        ready = metal && runtime.get(get_class, "objc_getClass") && runtime.get(selector, "sel_registerName") && runtime.get(message, "objc_msgSend") &&
                runtime.get(open_pool, "objc_autoreleasePoolPush") && runtime.get(close_pool, "objc_autoreleasePoolPop");
    }
    static const ObjC& instance() {
        static const ObjC& objc = *new ObjC;
        return objc;
    }

    /// [object method: arguments...]
    template <class R = Object, class... A>
    R call(Object object, const char* method, A... arguments) const {
        return reinterpret_cast<R (*)(Object, void*, A...)>(message)(object, selector(method), arguments...);
    }
    Object string(const char* text) const { return call(get_class("NSString"), "stringWithUTF8String:", text); }
    std::string text(Object string) const {
        const char* s = string ? call<const char*>(string, "UTF8String") : nullptr;
        return s ? s : "";
    }
    std::string description(Object error) const { return error ? text(call(error, "localizedDescription")) : "unknown error"; }

    /// Frees the temporary objects at the end of a scope.
    struct Pool {
        void* pool = instance().open_pool();
        Pool() = default;
        Pool(const Pool&) = delete;
        Pool& operator=(const Pool&) = delete;
        ~Pool() { instance().close_pool(pool); }
    };
    /// An object that must be released.
    struct Owned {
        Object object = nullptr;
        Owned() = default;
        explicit Owned(Object o) : object(o) {}
        Owned(const Owned&) = delete;
        Owned& operator=(const Owned&) = delete;
        ~Owned() { if (object) instance().call<void>(object, "release"); }
    };
};

class MetalDevice final : public Device {
    struct Size { unsigned long width, height, depth; }; // MTLSize
    struct Buffer final : Memory {
        ObjC::Owned handle;
        void* content = nullptr;
    };
    struct Kernel final : Pipeline {
        ObjC::Owned state;
        unsigned long group = group_size;
    };
    const ObjC& objc_ = ObjC::instance();
    void *device_, *queue_;

public:
    /// Keeps the reference on `device` that it is given.
    explicit MetalDevice(void* device) : device_(device) {
        const ObjC::Pool pool;
        name = objc_.text(objc_.call(device, "name"));
        technology = "Metal";
        kind = objc_.call<signed char>(device, "hasUnifiedMemory") ? Integrated : Discrete;
        target = {true, false, true};
        max_size = objc_.call<unsigned long>(device, "maxBufferLength");
        queue_ = objc_.call(device, "newCommandQueue");
        if (!queue_) throw GpuError("Metal: newCommandQueue failed");
    }

    std::unique_ptr<Memory> allocate(std::size_t size) override {
        auto buffer = std::make_unique<Buffer>();
        buffer->handle.object = objc_.call(device_, "newBufferWithLength:options:", static_cast<unsigned long>(size), 0ul); // shared with the processor
        if (!buffer->handle.object) throw GpuError("Metal: newBufferWithLength failed");
        buffer->content = objc_.call(buffer->handle.object, "contents");
        buffer->size = size;
        return buffer;
    }
    void upload(Memory& to, const void* from, std::size_t size) override { std::memcpy(static_cast<Buffer&>(to).content, from, size); }
    void download(Memory& from, void* to, std::size_t size) override { std::memcpy(to, static_cast<Buffer&>(from).content, size); }

    std::unique_ptr<Pipeline> compile(const Program& program) override {
        const ObjC::Pool pool;
        void* error = nullptr;
        const ObjC::Owned options(objc_.call(objc_.get_class("MTLCompileOptions"), "new"));
        objc_.call<void>(options.object, "setFastMathEnabled:", static_cast<signed char>(0)); // NaN and infinities as in C++
        const ObjC::Owned library(objc_.call(device_, "newLibraryWithSource:options:error:", objc_.string(write_source(program, Language::Metal).c_str()), options.object, &error));
        if (!library.object) throw Unsupported("Metal refused the program: " + objc_.description(error));
        const ObjC::Owned function(objc_.call(library.object, "newFunctionWithName:", objc_.string("cxxe_kernel")));
        auto kernel = std::make_unique<Kernel>();
        kernel->state.object = objc_.call(device_, "newComputePipelineStateWithFunction:error:", function.object, &error);
        if (!kernel->state.object) throw Unsupported("Metal refused the program: " + objc_.description(error));
        kernel->group = std::min(kernel->group, objc_.call<unsigned long>(kernel->state.object, "maxTotalThreadsPerThreadgroup"));
        return kernel;
    }
    void run(Pipeline& pipeline, const std::vector<Memory*>& memory, std::uint32_t turns) override {
        const ObjC::Pool pool;
        const Kernel& kernel = static_cast<Kernel&>(pipeline);
        void* const commands = objc_.call(queue_, "commandBuffer");
        void* const encoder = objc_.call(commands, "computeCommandEncoder");
        objc_.call<void>(encoder, "setComputePipelineState:", kernel.state.object);
        for (unsigned long b = 0; b < memory.size(); ++b)
            if (memory[b]) objc_.call<void>(encoder, "setBuffer:offset:atIndex:", static_cast<Buffer*>(memory[b])->handle.object, 0ul, b);
        objc_.call<void>(encoder, "dispatchThreadgroups:threadsPerThreadgroup:", Size{group_count(turns, static_cast<std::uint32_t>(kernel.group)), 1, 1}, Size{kernel.group, 1, 1});
        objc_.call<void>(encoder, "endEncoding");
        objc_.call<void>(commands, "commit");
        objc_.call<void>(commands, "waitUntilCompleted");
        if (void* const error = objc_.call(commands, "error")) throw GpuError("Metal: " + objc_.description(error));
    }

    static void find(std::vector<std::unique_ptr<Device>>& found) {
        const ObjC& objc = ObjC::instance();
        if (!objc.ready) return;
        const ObjC::Pool pool;
        void* (*all)() = nullptr;
        void* (*preferred)() = nullptr;
        std::vector<void*> devices;
        if (objc.metal.get(preferred, "MTLCreateSystemDefaultDevice")) if (void* device = preferred()) devices.push_back(device);
        if (objc.metal.get(all, "MTLCopyAllDevices")) { // Macs with several cards
            const ObjC::Owned list(all());
            const auto count = list.object ? objc.call<unsigned long>(list.object, "count") : 0;
            for (unsigned long i = 0; i < count; ++i) {
                void* const device = objc.call(list.object, "objectAtIndex:", i);
                if (std::find(devices.begin(), devices.end(), device) == devices.end()) devices.push_back(objc.call(device, "retain"));
            }
        }
        for (void* device : devices) {
            try { found.push_back(std::make_unique<MetalDevice>(device)); } catch (const GpuError&) {}
        }
    }
};

} // namespace stde::detail::gpu

#endif // CXXE_STDE_GPU_METAL
