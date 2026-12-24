// <gpu>, internal: OpenCL, for the cards of every vendor.

#ifndef CXXE_STDE_GPU_OPENCL
#define CXXE_STDE_GPU_OPENCL

#include "device.hpp"
#include "source.hpp"

namespace stde::detail::gpu {

class OpenCl {
public:
    using Handle = void*;
    using Int = std::int32_t;
    using Uint = std::uint32_t;
    using Flags = std::uint64_t;
    template <class R, class... A> using Function = R(CXXE_GPU_CALL*)(A...);

    Library library{
#ifdef _WIN32
        "OpenCL.dll"
#else
        "libOpenCL.so.1", "libOpenCL.so"
#endif
    };
    Function<Int, Uint, Handle*, Uint*> platforms;
    Function<Int, Handle, Flags, Uint, Handle*, Uint*> devices;
    Function<Int, Handle, Uint, std::size_t, void*, std::size_t*> device_info;
    Function<Handle, const std::intptr_t*, Uint, const Handle*, void*, void*, Int*> create_context;
    Function<Handle, Handle, Handle, Flags, Int*> create_queue;
    Function<Handle, Handle, Flags, std::size_t, void*, Int*> create_buffer;
    Function<Int, Handle, Handle, Uint, std::size_t, std::size_t, const void*, Uint, const Handle*, Handle*> write;
    Function<Int, Handle, Handle, Uint, std::size_t, std::size_t, void*, Uint, const Handle*, Handle*> read;
    Function<Handle, Handle, Uint, const char**, const std::size_t*, Int*> create_program;
    Function<Int, Handle, Uint, const Handle*, const char*, void*, void*> build;
    Function<Int, Handle, Handle, Uint, std::size_t, void*, std::size_t*> build_info;
    Function<Handle, Handle, const char*, Int*> create_kernel;
    Function<Int, Handle, Uint, std::size_t, const void*> set_argument;
    Function<Int, Handle, Handle, Uint, const std::size_t*, const std::size_t*, const std::size_t*, Uint, const Handle*, Handle*> launch;
    Function<Int, Handle> finish, release_buffer, release_program, release_kernel;
    bool ready;

    OpenCl() {
        ready = library.get(platforms, "clGetPlatformIDs") && library.get(devices, "clGetDeviceIDs") && library.get(device_info, "clGetDeviceInfo") &&
                library.get(create_context, "clCreateContext") && library.get(create_queue, "clCreateCommandQueue") && library.get(create_buffer, "clCreateBuffer") &&
                library.get(write, "clEnqueueWriteBuffer") && library.get(read, "clEnqueueReadBuffer") && library.get(create_program, "clCreateProgramWithSource") &&
                library.get(build, "clBuildProgram") && library.get(build_info, "clGetProgramBuildInfo") && library.get(create_kernel, "clCreateKernel") &&
                library.get(set_argument, "clSetKernelArg") && library.get(launch, "clEnqueueNDRangeKernel") && library.get(finish, "clFinish") &&
                library.get(release_buffer, "clReleaseMemObject") && library.get(release_program, "clReleaseProgram") && library.get(release_kernel, "clReleaseKernel");
    }
    static const OpenCl& instance() {
        static const OpenCl& cl = *new OpenCl; // never closed: used until the last object is destroyed
        return cl;
    }
    static void check(Int error, const char* what) {
        if (error) throw GpuError(std::string("OpenCL: ") + what + " failed (error " + std::to_string(error) + ")");
    }
};

class OpenClDevice final : public Device {
    struct Buffer final : Memory {
        void* handle = nullptr;
        ~Buffer() override { if (handle) OpenCl::instance().release_buffer(handle); }
    };
    struct Kernel final : Pipeline {
        void *program = nullptr, *kernel = nullptr;
        ~Kernel() override {
            if (kernel) OpenCl::instance().release_kernel(kernel);
            if (program) OpenCl::instance().release_program(program);
        }
    };
    const OpenCl& cl_ = OpenCl::instance();
    void *device_, *context_ = nullptr, *queue_ = nullptr;
    std::size_t group_ = group_size;

    template <class T>
    T info(std::uint32_t what) const {
        T value{};
        cl_.device_info(device_, what, sizeof value, &value, nullptr);
        return value;
    }

public:
    explicit OpenClDevice(void* device) : device_(device) {
        char text[256] = {};
        cl_.device_info(device, 0x102B, sizeof text - 1, text, nullptr);
        name = text;
        technology = "OpenCL";
        const auto type = info<std::uint64_t>(0x1000);
        kind = type & 2 ? Processor : info<std::uint32_t>(0x1035) ? Integrated : Discrete; // 2: CL_DEVICE_TYPE_CPU
        target = {true, info<std::uint64_t>(0x1032) != 0, true};
        max_size = static_cast<std::size_t>(info<std::uint64_t>(0x1010));
        group_ = std::min<std::size_t>(group_size, info<std::size_t>(0x1004));
        std::int32_t error = 0;
        context_ = cl_.create_context(nullptr, 1, &device_, nullptr, nullptr, &error);
        OpenCl::check(error, "clCreateContext");
        queue_ = cl_.create_queue(context_, device_, 0, &error);
        OpenCl::check(error, "clCreateCommandQueue");
    }

    std::unique_ptr<Memory> allocate(std::size_t size) override {
        auto buffer = std::make_unique<Buffer>();
        std::int32_t error = 0;
        buffer->size = size;
        buffer->handle = cl_.create_buffer(context_, 1, size, nullptr, &error); // CL_MEM_READ_WRITE
        OpenCl::check(error, "clCreateBuffer");
        return buffer;
    }
    void upload(Memory& to, const void* from, std::size_t size) override {
        OpenCl::check(cl_.write(queue_, static_cast<Buffer&>(to).handle, 1, 0, size, from, 0, nullptr, nullptr), "clEnqueueWriteBuffer");
    }
    void download(Memory& from, void* to, std::size_t size) override {
        OpenCl::check(cl_.read(queue_, static_cast<Buffer&>(from).handle, 1, 0, size, to, 0, nullptr, nullptr), "clEnqueueReadBuffer");
    }
    std::unique_ptr<Pipeline> compile(const Program& program) override {
        auto kernel = std::make_unique<Kernel>();
        const std::string source = write_source(program, Language::OpenCl);
        const char* text = source.c_str();
        std::int32_t error = 0;
        kernel->program = cl_.create_program(context_, 1, &text, nullptr, &error);
        OpenCl::check(error, "clCreateProgramWithSource");
        if (cl_.build(kernel->program, 1, &device_, "-w", nullptr, nullptr)) {
            std::string log(4096, '\0');
            cl_.build_info(kernel->program, device_, 0x1183, log.size() - 1, &log[0], nullptr);
            throw Unsupported("OpenCL refused the program: " + std::string(log.c_str()));
        }
        kernel->kernel = cl_.create_kernel(kernel->program, "cxxe_kernel", &error);
        OpenCl::check(error, "clCreateKernel");
        return kernel;
    }
    void run(Pipeline& pipeline, const std::vector<Memory*>& memory, std::uint32_t turns) override {
        void* const kernel = static_cast<Kernel&>(pipeline).kernel;
        std::uint32_t argument = 0;
        for (Memory* m : memory)
            if (m) OpenCl::check(cl_.set_argument(kernel, argument++, sizeof(void*), &static_cast<Buffer*>(m)->handle), "clSetKernelArg");
        const std::size_t all = std::size_t(group_count(turns, static_cast<std::uint32_t>(group_))) * group_;
        OpenCl::check(cl_.launch(queue_, kernel, 1, nullptr, &all, &group_, 0, nullptr, nullptr), "clEnqueueNDRangeKernel");
        OpenCl::check(cl_.finish(queue_), "clFinish");
    }

    static void find(std::vector<std::unique_ptr<Device>>& found) {
        const OpenCl& cl = OpenCl::instance();
        std::uint32_t count = 0;
        if (!cl.ready || cl.platforms(0, nullptr, &count) || !count) return;
        std::vector<void*> platforms(count);
        cl.platforms(count, platforms.data(), nullptr);
        for (void* platform : platforms) {
            if (cl.devices(platform, 0xFFFFFFFF, 0, nullptr, &count) || !count) continue; // CL_DEVICE_TYPE_ALL
            std::vector<void*> devices(count);
            cl.devices(platform, 0xFFFFFFFF, count, devices.data(), nullptr);
            for (void* device : devices) {
                try { found.push_back(std::make_unique<OpenClDevice>(device)); } catch (const GpuError&) {}
            }
        }
    }
};

} // namespace stde::detail::gpu

#endif // CXXE_STDE_GPU_OPENCL
