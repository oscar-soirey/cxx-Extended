// <gpu>, internal: CUDA for NVIDIA cards, and HIP (ROCm) for AMD ones.
//
// HIP is the interface of CUDA under other names: one class serves both. The
// programs are compiled by NVRTC and HIPRTC, which come with the CUDA toolkit
// and ROCm. Without them the card is used through Vulkan or OpenCL.

#ifndef CXXE_STDE_GPU_CUDA
#define CXXE_STDE_GPU_CUDA

#include "device.hpp"
#include "source.hpp"

namespace stde::detail::gpu {

/// The runtime compiler.
class CudaCompiler {
    using Handle = void*;
    int (*create_)(Handle*, const char*, const char*, int, const char* const*, const char* const*);
    int (*compile_)(Handle, int, const char* const*);
    int (*code_size_)(Handle, std::size_t*);
    int (*code_)(Handle, char*);
    int (*log_size_)(Handle, std::size_t*);
    int (*log_)(Handle, char*);
    int (*destroy_)(Handle*);
    bool ready_;

public:
    CudaCompiler(const Library& library, bool hip) {
        const std::string prefix = hip ? "hiprtc" : "nvrtc";
        const auto get = [&](auto& function, const char* name) { return library.get(function, (prefix + name).c_str()); };
        ready_ = get(create_, "CreateProgram") && get(compile_, "CompileProgram") && get(code_size_, hip ? "GetCodeSize" : "GetPTXSize") && get(code_, hip ? "GetCode" : "GetPTX") &&
                 get(log_size_, "GetProgramLogSize") && get(log_, "GetProgramLog") && get(destroy_, "DestroyProgram");
    }
    explicit operator bool() const { return ready_; }

    std::string compile(const std::string& source) const {
        Handle program = nullptr;
        if (create_(&program, source.c_str(), "loop.cu", 0, nullptr, nullptr)) throw Unsupported("the CUDA compiler does not start");
        std::string text;
        std::size_t size = 0;
        const bool failed = compile_(program, 0, nullptr) != 0;
        if (!(failed ? log_size_ : code_size_)(program, &size) && size) {
            text.resize(size);
            (failed ? log_ : code_)(program, &text[0]);
        }
        destroy_(&program);
        if (failed) throw Unsupported("the CUDA compiler refused the program: " + text);
        return text;
    }

    static Library open(bool hip) {
#ifdef _WIN32
        if (hip) return Library{"hiprtc0700.dll", "hiprtc0605.dll", "hiprtc0604.dll", "hiprtc0602.dll", "hiprtc0507.dll", "hiprtc.dll"};
        return Library{"nvrtc64_130_0.dll", "nvrtc64_120_0.dll", "nvrtc64_112_0.dll", "nvrtc64_111_0.dll", "nvrtc64_110_0.dll"};
#else
        if (hip) return Library{"libhiprtc.so", "libhiprtc.so.7", "libhiprtc.so.6", "/opt/rocm/lib/libhiprtc.so", "libamdhip64.so"};
        return Library{"libnvrtc.so", "libnvrtc.so.13", "libnvrtc.so.12", "libnvrtc.so.11.2", "/usr/local/cuda/lib64/libnvrtc.so", "/opt/cuda/lib64/libnvrtc.so"};
#endif
    }
};

class Cuda {
public:
    template <class... A> using Function = int(CXXE_GPU_CALL*)(A...);
    using Pointer = std::uintptr_t; // address in the memory of the card

    const bool hip;
    Library library, compiler_library;
    CudaCompiler compiler;
    Function<unsigned> init;
    Function<int*> device_count;
    Function<int*, int> device_get;
    Function<char*, int, int> device_name;
    Function<void**, int> retain_context; // CUDA only
    Function<void*> set_context;          // CUDA only
    Function<int> set_device;             // HIP only
    Function<Pointer*, std::size_t> allocate;
    Function<Pointer> free;
    Function<Pointer, const void*, std::size_t> upload;
    Function<void*, Pointer, std::size_t> download;
    Function<void**, const void*> load_module;
    Function<void*> unload_module;
    Function<void**, void*, const char*> get_function;
    Function<void*, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, void*, void**, void**> launch;
    Function<> synchronize;
    bool ready;

    explicit Cuda(bool is_hip)
        : hip(is_hip),
#ifdef _WIN32
          library(is_hip ? Library{"amdhip64_7.dll", "amdhip64_6.dll", "amdhip64.dll"} : Library{"nvcuda.dll"}),
#else
          library(is_hip ? Library{"libamdhip64.so", "libamdhip64.so.7", "libamdhip64.so.6", "/opt/rocm/lib/libamdhip64.so"} : Library{"libcuda.so.1", "libcuda.so"}),
#endif
          compiler_library(library ? CudaCompiler::open(is_hip) : Library()), compiler(compiler_library, is_hip) {
        const auto get = [&](auto& function, const char* cuda, const char* hip_name) { return library.get(function, hip ? hip_name : cuda); };
        ready = compiler && get(init, "cuInit", "hipInit") && get(device_count, "cuDeviceGetCount", "hipGetDeviceCount") && get(device_get, "cuDeviceGet", "hipDeviceGet") &&
                get(device_name, "cuDeviceGetName", "hipDeviceGetName") && get(allocate, "cuMemAlloc_v2", "hipMalloc") && get(free, "cuMemFree_v2", "hipFree") &&
                get(upload, "cuMemcpyHtoD_v2", "hipMemcpyHtoD") && get(download, "cuMemcpyDtoH_v2", "hipMemcpyDtoH") && get(load_module, "cuModuleLoadData", "hipModuleLoadData") &&
                get(unload_module, "cuModuleUnload", "hipModuleUnload") && get(get_function, "cuModuleGetFunction", "hipModuleGetFunction") &&
                get(launch, "cuLaunchKernel", "hipModuleLaunchKernel") && get(synchronize, "cuCtxSynchronize", "hipDeviceSynchronize") &&
                (hip ? library.get(set_device, "hipSetDevice") : library.get(retain_context, "cuDevicePrimaryCtxRetain") && library.get(set_context, "cuCtxSetCurrent"));
    }
    static const Cuda& instance(bool hip) {
        static const Cuda& cuda = *new Cuda(false);
        static const Cuda& rocm = *new Cuda(true);
        return hip ? rocm : cuda;
    }
    void check(int error, const char* what) const {
        if (error) throw GpuError(std::string(hip ? "HIP: " : "CUDA: ") + what + " failed (error " + std::to_string(error) + ")");
    }
};

class CudaDevice final : public Device {
    const Cuda& cuda_;
    int index_, device_ = 0;
    void* context_ = nullptr;

    struct Buffer final : Memory {
        const CudaDevice& owner;
        Cuda::Pointer address = 0;
        explicit Buffer(const CudaDevice& d) : owner(d) {}
        ~Buffer() override {
            if (!address) return;
            owner.select();
            owner.cuda_.free(address);
        }
    };
    struct Kernel final : Pipeline {
        const CudaDevice& owner;
        void *module = nullptr, *function = nullptr;
        explicit Kernel(const CudaDevice& d) : owner(d) {}
        ~Kernel() override {
            if (!module) return;
            owner.select();
            owner.cuda_.unload_module(module);
        }
    };

    /// The device is chosen for each thread.
    int select() const { return cuda_.hip ? cuda_.set_device(index_) : cuda_.set_context(context_); }

public:
    CudaDevice(const Cuda& cuda, int index) : cuda_(cuda), index_(index) {
        char text[256] = {};
        cuda.check(cuda.device_get(&device_, index), "device");
        cuda.device_name(text, sizeof text - 1, device_);
        name = text;
        technology = cuda.hip ? "HIP" : "CUDA";
        target = {true, true, true};
        if (!cuda.hip) cuda.check(cuda.retain_context(&context_, device_), "context");
        cuda.check(select(), "context");
    }

    std::unique_ptr<Memory> allocate(std::size_t size) override {
        auto buffer = std::make_unique<Buffer>(*this);
        cuda_.check(select(), "context");
        cuda_.check(cuda_.allocate(&buffer->address, size), "memory allocation");
        buffer->size = size;
        return buffer;
    }
    void upload(Memory& to, const void* from, std::size_t size) override {
        cuda_.check(select(), "context");
        cuda_.check(cuda_.upload(static_cast<Buffer&>(to).address, from, size), "copy to the GPU");
    }
    void download(Memory& from, void* to, std::size_t size) override {
        cuda_.check(select(), "context");
        cuda_.check(cuda_.download(to, static_cast<Buffer&>(from).address, size), "copy from the GPU");
    }
    std::unique_ptr<Pipeline> compile(const Program& program) override {
        cuda_.check(select(), "context"); // HIPRTC compiles for the current device
        const std::string code = cuda_.compiler.compile(write_source(program, Language::Cuda));
        auto kernel = std::make_unique<Kernel>(*this);
        cuda_.check(cuda_.load_module(&kernel->module, code.data()), "module");
        cuda_.check(cuda_.get_function(&kernel->function, kernel->module, "cxxe_kernel"), "function");
        return kernel;
    }
    void run(Pipeline& pipeline, const std::vector<Memory*>& memory, std::uint32_t turns) override {
        std::vector<void*> arguments;
        for (Memory* m : memory) if (m) arguments.push_back(&static_cast<Buffer*>(m)->address);
        cuda_.check(select(), "context");
        cuda_.check(cuda_.launch(static_cast<Kernel&>(pipeline).function, group_count(turns, 256), 1, 1, 256, 1, 1, 0, nullptr, arguments.data(), nullptr), "launch");
        cuda_.check(cuda_.synchronize(), "loop");
    }

    static void find(std::vector<std::unique_ptr<Device>>& found, bool hip) {
        const Cuda& cuda = Cuda::instance(hip);
        int count = 0;
        if (!cuda.ready || cuda.init(0) || cuda.device_count(&count)) return;
        for (int i = 0; i < count; ++i) {
            try { found.push_back(std::make_unique<CudaDevice>(cuda, i)); } catch (const GpuError&) {}
        }
    }
};

} // namespace stde::detail::gpu

#endif // CXXE_STDE_GPU_CUDA
