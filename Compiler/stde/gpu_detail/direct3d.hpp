// <gpu>, internal: Direct3D 11, which every Windows has.
//
// Its objects are called by the position of their methods, which is fixed for
// ever: <d3d11.h> would bring <windows.h> and its macros in every program.

#ifndef CXXE_STDE_GPU_DIRECT3D
#define CXXE_STDE_GPU_DIRECT3D

#include "device.hpp"
#include "source.hpp"

namespace stde::detail::gpu {

/// Reference to a COM object.
class Com {
    void* object_ = nullptr;

public:
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() { reset(); }
    void reset() {
        if (object_) call<unsigned long>(2); // Release
        object_ = nullptr;
    }
    void* get() const { return object_; }
    void** out() { reset(); return &object_; }
    explicit operator bool() const { return object_ != nullptr; }

    template <class R = long, class... A>
    R call(int method, A... arguments) const {
        void** const table = *static_cast<void***>(object_);
        return reinterpret_cast<R(CXXE_GPU_CALL*)(void*, A...)>(table[method])(object_, arguments...);
    }
};

class Direct3D {
public:
    Library d3d11{"d3d11.dll"}, dxgi{"dxgi.dll"}, compiler{"d3dcompiler_47.dll", "d3dcompiler_46.dll", "d3dcompiler_43.dll"};
    long(CXXE_GPU_CALL* create_device)(void* adapter, int type, void*, unsigned flags, const int* levels, unsigned level_count, unsigned sdk, void** device, int* level, void** context);
    long(CXXE_GPU_CALL* create_factory)(const void* id, void** factory);
    long(CXXE_GPU_CALL* compile)(const void* source, std::size_t size, const char* name, const void* macros, void* include, const char* entry, const char* target, unsigned flags, unsigned, void** code, void** errors);
    bool ready;

    Direct3D() { ready = d3d11.get(create_device, "D3D11CreateDevice") && dxgi.get(create_factory, "CreateDXGIFactory1") && compiler.get(compile, "D3DCompile"); }
    static const Direct3D& instance() {
        static const Direct3D& d3d = *new Direct3D;
        return d3d;
    }
    static void check(long error, const char* what) {
        if (error < 0) throw GpuError(std::string("Direct3D 11: ") + what + " failed (error " + std::to_string(static_cast<unsigned long>(error)) + ")");
    }
};

class Direct3DDevice final : public Device {
    enum DeviceMethod { CreateBuffer = 3, CreateShaderResourceView = 7, CreateUnorderedAccessView = 8, CreateComputeShader = 18, GetDeviceRemovedReason = 39 };
    enum ContextMethod { Map = 14, Unmap = 15, Dispatch = 41, CopySubresourceRegion = 46, UpdateSubresource = 48, SetShaderResources = 67, SetUnorderedAccessViews = 68, SetShader = 69 };
    struct BufferDescription { unsigned size, usage, bind, access, flags, stride; };
    struct Box { unsigned left, top, front, right, bottom, back; };
    struct Mapped { void* data; unsigned row, depth; };

    struct Buffer final : Memory { Com buffer, reader, writer; };
    struct Kernel final : Pipeline {
        Com shader;
        std::vector<std::pair<std::uint32_t, bool>> slots; // of each buffer, and whether it is written
    };
    const Direct3D& d3d_ = Direct3D::instance();
    Com device_, context_;

    static unsigned words(std::size_t size) { return static_cast<unsigned>((size + 3) / 4 * 4); }

public:
    Direct3DDevice(void* adapter, std::string adapter_name, Kind adapter_kind) {
        const int level = 0xb000; // 11.0
        name = std::move(adapter_name);
        technology = "Direct3D 11";
        kind = adapter_kind;
        target = {false, false, false};
        max_size = 0x7ffffffc;
        max_buffers = 64;
        Direct3D::check(d3d_.create_device(adapter, 0, nullptr, 0, &level, 1, 7, device_.out(), nullptr, context_.out()), "D3D11CreateDevice");
    }

    std::unique_ptr<Memory> allocate(std::size_t size) override {
        auto memory = std::make_unique<Buffer>();
        const BufferDescription description{words(size), 0, 0x88, 0, 0x40, 4}; // read and written by programs, elements of 4 bytes
        Direct3D::check(device_.call(CreateBuffer, &description, static_cast<const void*>(nullptr), memory->buffer.out()), "CreateBuffer");
        Direct3D::check(device_.call(CreateShaderResourceView, memory->buffer.get(), static_cast<const void*>(nullptr), memory->reader.out()), "CreateShaderResourceView");
        Direct3D::check(device_.call(CreateUnorderedAccessView, memory->buffer.get(), static_cast<const void*>(nullptr), memory->writer.out()), "CreateUnorderedAccessView");
        memory->size = description.size;
        return memory;
    }
    void upload(Memory& to, const void* from, std::size_t size) override {
        const auto send = [&](const void* data, std::size_t at, std::size_t count) {
            const Box box{static_cast<unsigned>(at), 0, 0, static_cast<unsigned>(at + count), 1, 1};
            context_.call<void>(UpdateSubresource, static_cast<Buffer&>(to).buffer.get(), 0u, &box, data, 0u, 0u);
        };
        const std::size_t whole = size / 4 * 4;
        if (whole) send(from, 0, whole);
        if (whole == size) return;
        unsigned char last[4] = {}; // only whole elements can be sent
        std::memcpy(last, static_cast<const char*>(from) + whole, size - whole);
        send(last, whole, 4);
    }
    void download(Memory& from, void* to, std::size_t size) override {
        Com staging;
        Mapped mapped{};
        const BufferDescription description{words(size), 3, 0, 0x20000, 0, 0}; // read by the processor
        const Box box{0, 0, 0, description.size, 1, 1};
        Direct3D::check(device_.call(CreateBuffer, &description, static_cast<const void*>(nullptr), staging.out()), "CreateBuffer");
        context_.call<void>(CopySubresourceRegion, staging.get(), 0u, 0u, 0u, 0u, static_cast<Buffer&>(from).buffer.get(), 0u, &box);
        Direct3D::check(context_.call(Map, staging.get(), 0u, 1, 0u, &mapped), "Map");
        std::memcpy(to, mapped.data, size);
        context_.call<void>(Unmap, staging.get(), 0u);
    }
    std::unique_ptr<Pipeline> compile(const Program& program) override {
        auto kernel = std::make_unique<Kernel>();
        unsigned written = 0;
        for (std::size_t b = 0; b < program.buffers.size(); ++b) {
            kernel->slots.emplace_back(SourceWriter::hlsl_slot(program, b), program.buffers[b].written);
            written += program.buffers[b].written;
        }
        if (written > 8) throw Unsupported("Direct3D 11 can write in 8 containers at most");
        Com code, errors;
        const std::string source = write_source(program, Language::Hlsl);
        constexpr unsigned flags = 0x2000 | 0x8000; // strict numbers, optimised
        if (d3d_.compile(source.data(), source.size(), nullptr, nullptr, nullptr, "cxxe_kernel", "cs_5_0", flags, 0, code.out(), errors.out()) < 0)
            throw Unsupported("Direct3D refused the program: " + std::string(errors ? errors.call<const char*>(3) : "unknown error"));
        Direct3D::check(device_.call(CreateComputeShader, code.call<const void*>(3), code.call<std::size_t>(4), static_cast<void*>(nullptr), kernel->shader.out()), "CreateComputeShader");
        return kernel;
    }
    void run(Pipeline& pipeline, const std::vector<Memory*>& memory, std::uint32_t turns) override {
        const Kernel& kernel = static_cast<Kernel&>(pipeline);
        const std::uint32_t groups = group_count(turns, group_size);
        void* const nothing = nullptr;
        context_.call<void>(SetShader, kernel.shader.get(), static_cast<void* const*>(nullptr), 0u);
        const auto bind = [&](bool attach) {
            for (std::size_t b = 0; b < memory.size(); ++b) {
                if (!memory[b]) continue;
                const Buffer& buffer = static_cast<Buffer&>(*memory[b]);
                void* const view = kernel.slots[b].second ? buffer.writer.get() : buffer.reader.get();
                void* const* const views = attach ? &view : &nothing;
                if (kernel.slots[b].second) context_.call<void>(SetUnorderedAccessViews, kernel.slots[b].first, 1u, views, static_cast<const unsigned*>(nullptr));
                else context_.call<void>(SetShaderResources, kernel.slots[b].first, 1u, views);
            }
        };
        bind(true);
        // rows of groups; the turns after the end return at once
        context_.call<void>(Dispatch, std::min(groups, groups_per_row), group_count(groups, groups_per_row), 1u);
        bind(false); // a buffer cannot stay bound to be read and written
        Direct3D::check(device_.call(GetDeviceRemovedReason), "the loop");
    }

    static void find(std::vector<std::unique_ptr<Device>>& found) {
        const Direct3D& d3d = Direct3D::instance();
        if (!d3d.ready) return;
        struct Id { std::uint32_t a; std::uint16_t b, c; std::uint8_t d[8]; };
        const Id factory_id{0x770aae78, 0xf26f, 0x4dba, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}}; // IDXGIFactory1
        struct Description { char16_t name[128]; std::uint32_t vendor, device, subsystem, revision; std::size_t video, system, shared; std::uint32_t luid[2], flags; };
        Com factory;
        if (d3d.create_factory(&factory_id, factory.out()) < 0) return;
        for (unsigned i = 0;; ++i) {
            Com adapter;
            Description description{};
            if (factory.call(12, i, adapter.out()) < 0) return; // EnumAdapters1
            if (adapter.call(10, &description) < 0) continue;   // GetDesc1
            std::string name;
            for (char16_t c : description.name) { if (!c) break; name += c < 128 ? static_cast<char>(c) : '?'; }
            const Kind kind = description.flags & 2 ? Processor : description.video > (std::size_t(512) << 20) ? Discrete : Integrated;
            try { found.push_back(std::make_unique<Direct3DDevice>(adapter.get(), name, kind)); } catch (const GpuError&) {}
        }
    }
};

} // namespace stde::detail::gpu

#endif // CXXE_STDE_GPU_DIRECT3D
