// <gpu>, internal: Vulkan, for every recent card on Linux, Windows and Android.
//
// The structures are those of vulkan.h, reduced to what is used here, under
// shorter names. Their layout never changes.

#ifndef CXXE_STDE_GPU_VULKAN
#define CXXE_STDE_GPU_VULKAN

#include "device.hpp"
#include "spirv.hpp"

namespace stde::detail::gpu {

class Vulkan {
public:
    using Handle = void*;           // instance, device, queue, command buffer
    using Object = std::uint64_t;   // the others
    using Size = std::uint64_t;
    using Uint = std::uint32_t;
    using Chain = const void*;

    struct Application { Uint type = 0; Chain next = nullptr; const char* name = nullptr; Uint version = 0; const char* engine = nullptr; Uint engine_version = 0, api = 1u << 22; };
    struct InstanceInfo { Uint type = 1; Chain next = nullptr; Uint flags = 0; const Application* application = nullptr; Uint layer_count = 0; const char* const* layers = nullptr; Uint extension_count = 0; const char* const* extensions = nullptr; };
    struct QueueFamily { Uint flags, count, timestamp_bits, granularity[3]; };
    struct QueueInfo { Uint type = 2; Chain next = nullptr; Uint flags = 0, family = 0, count = 1; const float* priorities = nullptr; };
    struct DeviceInfo { Uint type = 3; Chain next = nullptr; Uint flags = 0, queue_count = 1; const QueueInfo* queues = nullptr; Uint layer_count = 0; const char* const* layers = nullptr; Uint extension_count = 0; const char* const* extensions = nullptr; const void* features = nullptr; };
    struct MemoryType { Uint flags, heap; };
    struct MemoryHeap { Size size; Uint flags; };
    struct MemoryProperties { Uint type_count; MemoryType types[32]; Uint heap_count; MemoryHeap heaps[16]; };
    struct Submit { Uint type = 4; Chain next = nullptr; Uint wait_count = 0; const Object* waits = nullptr; const Uint* stages = nullptr; Uint command_count = 1; const Handle* commands = nullptr; Uint signal_count = 0; const Object* signals = nullptr; };
    struct AllocateInfo { Uint type = 5; Chain next = nullptr; Size size = 0; Uint memory_type = 0; };
    struct FenceInfo { Uint type = 8; Chain next = nullptr; Uint flags = 0; };
    struct BufferInfo { Uint type = 12; Chain next = nullptr; Uint flags = 0; Size size = 0; Uint usage = 0, sharing = 0, family_count = 0; const Uint* families = nullptr; };
    struct Requirements { Size size, alignment; Uint types; };
    struct ShaderInfo { Uint type = 16; Chain next = nullptr; Uint flags = 0; std::size_t size = 0; const Uint* code = nullptr; };
    struct Stage { Uint type = 18; Chain next = nullptr; Uint flags = 0, stage = 0x20; Object module = 0; const char* name = "main"; const void* constants = nullptr; };
    struct PipelineInfo { Uint type = 29; Chain next = nullptr; Uint flags = 0; Stage stage; Object layout = 0, base = 0; std::int32_t base_index = -1; };
    struct LayoutInfo { Uint type = 30; Chain next = nullptr; Uint flags = 0, set_count = 1; const Object* sets = nullptr; Uint range_count = 0; const void* ranges = nullptr; };
    struct Binding { Uint binding = 0, type = 7, count = 1, stages = 0x20; const Object* samplers = nullptr; };
    struct SetLayoutInfo { Uint type = 32; Chain next = nullptr; Uint flags = 0, count = 0; const Binding* bindings = nullptr; };
    struct PoolSize { Uint type = 7, count = 0; };
    struct DescriptorPoolInfo { Uint type = 33; Chain next = nullptr; Uint flags = 0, max_sets = 1, size_count = 1; const PoolSize* sizes = nullptr; };
    struct SetInfo { Uint type = 34; Chain next = nullptr; Object pool = 0; Uint count = 1; const Object* layouts = nullptr; };
    struct BufferRange { Object buffer = 0; Size offset = 0, range = ~Size(0); };
    struct Write { Uint type = 35; Chain next = nullptr; Object set = 0; Uint binding = 0, element = 0, count = 1, descriptor = 7; const void* image = nullptr; const BufferRange* buffer = nullptr; const Object* view = nullptr; };
    struct CommandPoolInfo { Uint type = 39; Chain next = nullptr; Uint flags = 2, family = 0; }; // buffers can be recorded again
    struct CommandInfo { Uint type = 40; Chain next = nullptr; Object pool = 0; Uint level = 0, count = 1; };
    struct BeginInfo { Uint type = 42; Chain next = nullptr; Uint flags = 1; const void* inheritance = nullptr; };
    struct Barrier { Uint type = 46; Chain next = nullptr; Uint from = 0, to = 0; };
    struct Copy { Size from = 0, to = 0, size = 0; };

    template <class... A> using Function = std::int32_t(CXXE_GPU_CALL*)(A...);
    template <class... A> using Procedure = void(CXXE_GPU_CALL*)(A...);

    Library library{
#ifdef _WIN32
        "vulkan-1.dll"
#elif !defined(__APPLE__)
        "libvulkan.so.1", "libvulkan.so"
#endif
    };
    Function<const InstanceInfo*, const void*, Handle*> create_instance;
    Function<Handle, Uint*, Handle*> devices;
    Procedure<Handle, void*> properties, features;
    Procedure<Handle, MemoryProperties*> memory_properties;
    Procedure<Handle, Uint*, QueueFamily*> queue_families;
    Function<Handle, const DeviceInfo*, const void*, Handle*> create_device;
    Procedure<Handle, Uint, Uint, Handle*> get_queue;
    Function<Handle, const AllocateInfo*, const void*, Object*> allocate_memory;
    Procedure<Handle, Object, const void*> free_memory, destroy_buffer, destroy_shader, destroy_pipeline, destroy_layout, destroy_set_layout, destroy_descriptor_pool;
    Function<Handle, Object, Size, Size, Uint, void**> map;
    Function<Handle, const BufferInfo*, const void*, Object*> create_buffer;
    Procedure<Handle, Object, Requirements*> requirements;
    Function<Handle, Object, Object, Size> bind_memory;
    Function<Handle, const FenceInfo*, const void*, Object*> create_fence;
    Function<Handle, Uint, const Object*> reset_fences;
    Function<Handle, Uint, const Object*, Uint, Size> wait_fences;
    Function<Handle, const ShaderInfo*, const void*, Object*> create_shader;
    Function<Handle, Object, Uint, const PipelineInfo*, const void*, Object*> create_pipelines;
    Function<Handle, const LayoutInfo*, const void*, Object*> create_layout;
    Function<Handle, const SetLayoutInfo*, const void*, Object*> create_set_layout;
    Function<Handle, const DescriptorPoolInfo*, const void*, Object*> create_descriptor_pool;
    Function<Handle, const SetInfo*, Object*> allocate_sets;
    Procedure<Handle, Uint, const Write*, Uint, const void*> update_sets;
    Function<Handle, const CommandPoolInfo*, const void*, Object*> create_command_pool;
    Function<Handle, const CommandInfo*, Handle*> allocate_commands;
    Function<Handle, const BeginInfo*> begin;
    Function<Handle> end;
    Function<Handle, Uint, const Submit*, Object> submit;
    Procedure<Handle, Uint, Object> bind_pipeline;
    Procedure<Handle, Uint, Object, Uint, Uint, const Object*, Uint, const Uint*> bind_sets;
    Procedure<Handle, Uint, Uint, Uint> dispatch;
    Procedure<Handle, Object, Object, Uint, const Copy*> copy_buffer;
    Procedure<Handle, Uint, Uint, Uint, Uint, const Barrier*, Uint, const void*, Uint, const void*> barrier;
    Handle instance_ = nullptr;
    bool ready;

    Vulkan() {
        const auto get = [this](auto& function, const char* name) { return library.get(function, name); };
        ready = get(create_instance, "vkCreateInstance") && get(devices, "vkEnumeratePhysicalDevices") && get(properties, "vkGetPhysicalDeviceProperties") && get(features, "vkGetPhysicalDeviceFeatures") &&
                get(memory_properties, "vkGetPhysicalDeviceMemoryProperties") && get(queue_families, "vkGetPhysicalDeviceQueueFamilyProperties") && get(create_device, "vkCreateDevice") &&
                get(get_queue, "vkGetDeviceQueue") && get(allocate_memory, "vkAllocateMemory") && get(free_memory, "vkFreeMemory") && get(map, "vkMapMemory") && get(create_buffer, "vkCreateBuffer") &&
                get(destroy_buffer, "vkDestroyBuffer") && get(requirements, "vkGetBufferMemoryRequirements") && get(bind_memory, "vkBindBufferMemory") && get(create_fence, "vkCreateFence") &&
                get(reset_fences, "vkResetFences") && get(wait_fences, "vkWaitForFences") && get(create_shader, "vkCreateShaderModule") && get(destroy_shader, "vkDestroyShaderModule") &&
                get(create_pipelines, "vkCreateComputePipelines") && get(destroy_pipeline, "vkDestroyPipeline") && get(create_layout, "vkCreatePipelineLayout") && get(destroy_layout, "vkDestroyPipelineLayout") &&
                get(create_set_layout, "vkCreateDescriptorSetLayout") && get(destroy_set_layout, "vkDestroyDescriptorSetLayout") && get(create_descriptor_pool, "vkCreateDescriptorPool") &&
                get(destroy_descriptor_pool, "vkDestroyDescriptorPool") && get(allocate_sets, "vkAllocateDescriptorSets") && get(update_sets, "vkUpdateDescriptorSets") &&
                get(create_command_pool, "vkCreateCommandPool") && get(allocate_commands, "vkAllocateCommandBuffers") && get(begin, "vkBeginCommandBuffer") && get(end, "vkEndCommandBuffer") &&
                get(submit, "vkQueueSubmit") && get(bind_pipeline, "vkCmdBindPipeline") && get(bind_sets, "vkCmdBindDescriptorSets") && get(dispatch, "vkCmdDispatch") &&
                get(copy_buffer, "vkCmdCopyBuffer") && get(barrier, "vkCmdPipelineBarrier");
        if (!ready) return;
        const Application application;
        InstanceInfo info;
        info.application = &application;
        ready = create_instance(&info, nullptr, &instance_) == 0;
    }
    static const Vulkan& instance() {
        static const Vulkan& vk = *new Vulkan;
        return vk;
    }
    static void check(std::int32_t error, const char* what) {
        if (error < 0) throw GpuError(std::string("Vulkan: ") + what + " failed (error " + std::to_string(error) + ")");
    }
};

class VulkanDevice final : public Device {
    using Object = Vulkan::Object;
    const Vulkan& vk_ = Vulkan::instance();
    void *device_ = nullptr, *queue_ = nullptr, *commands_ = nullptr;
    Object fence_ = 0;
    Vulkan::MemoryProperties memory_{};

    struct Buffer final : Memory {
        const VulkanDevice& owner;
        Object buffer = 0, memory = 0;
        void* content = nullptr; // when the processor can reach it
        explicit Buffer(const VulkanDevice& d) : owner(d) {}
        ~Buffer() override {
            if (buffer) owner.vk_.destroy_buffer(owner.device_, buffer, nullptr);
            if (memory) owner.vk_.free_memory(owner.device_, memory, nullptr);
        }
    };
    struct Kernel final : Pipeline {
        const VulkanDevice& owner;
        Object shader = 0, set_layout = 0, layout = 0, pipeline = 0, pool = 0, set = 0;
        explicit Kernel(const VulkanDevice& d) : owner(d) {}
        ~Kernel() override {
            const Vulkan& vk = owner.vk_;
            void* const device = owner.device_;
            if (pool) vk.destroy_descriptor_pool(device, pool, nullptr);
            if (pipeline) vk.destroy_pipeline(device, pipeline, nullptr);
            if (layout) vk.destroy_layout(device, layout, nullptr);
            if (set_layout) vk.destroy_set_layout(device, set_layout, nullptr);
            if (shader) vk.destroy_shader(device, shader, nullptr);
        }
    };
    std::unique_ptr<Buffer> staging_;

    /// 1: memory of the card, 2: reachable, 4: without cache to flush, 8: fast to read.
    std::uint32_t find_type(std::uint32_t allowed, std::initializer_list<std::uint32_t> wishes) const {
        for (const std::uint32_t flags : wishes)
            for (std::uint32_t i = 0; i < memory_.type_count; ++i)
                if ((allowed >> i & 1) && (memory_.types[i].flags & flags) == flags) return i;
        throw GpuError("Vulkan: no suitable memory");
    }
    std::unique_ptr<Buffer> make_buffer(std::size_t size, bool reachable) {
        auto buffer = std::make_unique<Buffer>(*this);
        Vulkan::BufferInfo info;
        info.size = (size + 3) / 4 * 4;
        info.usage = 0x23; // copied from and to, read and written by programs
        Vulkan::check(vk_.create_buffer(device_, &info, nullptr, &buffer->buffer), "vkCreateBuffer");
        Vulkan::Requirements needs{};
        vk_.requirements(device_, buffer->buffer, &needs);
        Vulkan::AllocateInfo allocation;
        allocation.size = needs.size;
        allocation.memory_type = reachable ? find_type(needs.types, {2 | 4 | 8, 2 | 4}) : kind == Discrete ? find_type(needs.types, {1, 0}) : find_type(needs.types, {1 | 2 | 4 | 8, 1 | 2 | 4, 1, 0});
        Vulkan::check(vk_.allocate_memory(device_, &allocation, nullptr, &buffer->memory), "vkAllocateMemory");
        Vulkan::check(vk_.bind_memory(device_, buffer->buffer, buffer->memory, 0), "vkBindBufferMemory");
        if (reachable || (kind != Discrete && (memory_.types[allocation.memory_type].flags & 6) == 6))
            Vulkan::check(vk_.map(device_, buffer->memory, 0, ~Vulkan::Size(0), 0, &buffer->content), "vkMapMemory");
        buffer->size = size;
        return buffer;
    }

    /// Runs what `record` writes in the command buffer, and waits for its end.
    template <class F>
    void execute(F&& record) {
        const Vulkan::BeginInfo info;
        Vulkan::check(vk_.begin(commands_, &info), "vkBeginCommandBuffer");
        record();
        // the results become visible to the next commands and to the processor
        Vulkan::Barrier barrier;
        barrier.from = 0x40 | 0x1000;                  // written by a program or a copy
        barrier.to = 0x20 | 0x40 | 0x800 | 0x1000 | 0x2000; // then used by either, or read by the processor
        vk_.barrier(commands_, 0x800 | 0x1000, 0x800 | 0x1000 | 0x4000, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        Vulkan::check(vk_.end(commands_), "vkEndCommandBuffer");
        Vulkan::Submit submit;
        submit.commands = &commands_;
        Vulkan::check(vk_.submit(queue_, 1, &submit, fence_), "vkQueueSubmit");
        Vulkan::check(vk_.wait_fences(device_, 1, &fence_, 1, ~Vulkan::Size(0)), "vkWaitForFences");
        Vulkan::check(vk_.reset_fences(device_, 1, &fence_), "vkResetFences");
    }

    /// The memory of a card is reached through a smaller buffer.
    template <class F>
    void in_parts(std::size_t size, F&& f) {
        constexpr std::size_t most = std::size_t(64) << 20;
        const std::size_t part = std::min(most, (size + 65535) / 65536 * 65536);
        if (!staging_ || staging_->size < part) { staging_.reset(); staging_ = make_buffer(part, true); }
        for (std::size_t at = 0; at < size; at += part) f(at, std::min(part, size - at));
    }
    void copy(Object from, Object to, std::size_t from_offset, std::size_t to_offset, std::size_t size) {
        Vulkan::Copy region;
        region.from = from_offset, region.to = to_offset, region.size = (size + 3) / 4 * 4;
        execute([&] { vk_.copy_buffer(commands_, from, to, 1, &region); });
    }

public:
    explicit VulkanDevice(void* physical) {
        alignas(8) unsigned char properties[2048] = {}; // VkPhysicalDeviceProperties
        const auto word = [&](std::size_t at) { std::uint32_t v; std::memcpy(&v, properties + at, 4); return v; };
        vk_.properties(physical, properties);
        name = reinterpret_cast<const char*>(properties + 20);
        technology = "Vulkan";
        kind = word(16) == 1 ? Integrated : word(16) == 4 ? Processor : Discrete; // deviceType
        constexpr std::size_t limits = 296;
        max_size = word(limits + 28);
        max_buffers = std::min(word(limits + 76), word(limits + 92));
        std::uint32_t supported[55] = {}, wanted[55] = {}; // VkPhysicalDeviceFeatures
        vk_.features(physical, supported);
        constexpr int float64 = 39, int64 = 40;
        wanted[float64] = supported[float64], wanted[int64] = supported[int64];
        target = {supported[int64] != 0, supported[float64] != 0, false};
        vk_.memory_properties(physical, &memory_);

        std::uint32_t count = 0, family = 0;
        vk_.queue_families(physical, &count, nullptr);
        std::vector<Vulkan::QueueFamily> families(count);
        vk_.queue_families(physical, &count, families.data());
        while (family < count && !(families[family].flags & 2)) ++family;
        if (family == count) throw GpuError("Vulkan: this device cannot compute");
        const float priority = 1;
        Vulkan::QueueInfo queue;
        queue.family = family;
        queue.priorities = &priority;
        Vulkan::DeviceInfo info;
        info.queues = &queue;
        info.features = wanted;
        Vulkan::check(vk_.create_device(physical, &info, nullptr, &device_), "vkCreateDevice");
        vk_.get_queue(device_, family, 0, &queue_);
        Vulkan::CommandPoolInfo pool;
        pool.family = family;
        Vulkan::CommandInfo commands;
        Vulkan::check(vk_.create_command_pool(device_, &pool, nullptr, &commands.pool), "vkCreateCommandPool");
        Vulkan::check(vk_.allocate_commands(device_, &commands, &commands_), "vkAllocateCommandBuffers");
        const Vulkan::FenceInfo fence;
        Vulkan::check(vk_.create_fence(device_, &fence, nullptr, &fence_), "vkCreateFence");
    }

    std::unique_ptr<Memory> allocate(std::size_t size) override { return make_buffer(size, false); }
    void upload(Memory& to, const void* from, std::size_t size) override {
        const Buffer& buffer = static_cast<Buffer&>(to);
        if (buffer.content) { std::memcpy(buffer.content, from, size); return; }
        in_parts(size, [&](std::size_t at, std::size_t count) {
            std::memcpy(staging_->content, static_cast<const char*>(from) + at, count);
            copy(staging_->buffer, buffer.buffer, 0, at, count);
        });
    }
    void download(Memory& from, void* to, std::size_t size) override {
        const Buffer& buffer = static_cast<Buffer&>(from);
        if (buffer.content) { std::memcpy(to, buffer.content, size); return; }
        in_parts(size, [&](std::size_t at, std::size_t count) {
            copy(buffer.buffer, staging_->buffer, at, 0, count);
            std::memcpy(static_cast<char*>(to) + at, staging_->content, count);
        });
    }

    std::unique_ptr<Pipeline> compile(const Program& program) override {
        const std::vector<std::uint32_t> code = write_spirv(program);
        auto kernel = std::make_unique<Kernel>(*this);
        Vulkan::ShaderInfo shader;
        shader.size = code.size() * 4;
        shader.code = code.data();
        Vulkan::check(vk_.create_shader(device_, &shader, nullptr, &kernel->shader), "vkCreateShaderModule");
        std::vector<Vulkan::Binding> bindings;
        for (std::uint32_t b = 0; b < program.buffers.size(); ++b) {
            if (b && !program.buffers[b].read && !program.buffers[b].written) continue;
            bindings.emplace_back();
            bindings.back().binding = b;
        }
        Vulkan::SetLayoutInfo sets;
        sets.count = static_cast<std::uint32_t>(bindings.size());
        sets.bindings = bindings.data();
        Vulkan::check(vk_.create_set_layout(device_, &sets, nullptr, &kernel->set_layout), "vkCreateDescriptorSetLayout");
        Vulkan::LayoutInfo layout;
        layout.sets = &kernel->set_layout;
        Vulkan::check(vk_.create_layout(device_, &layout, nullptr, &kernel->layout), "vkCreatePipelineLayout");
        Vulkan::PoolSize size;
        size.count = sets.count;
        Vulkan::DescriptorPoolInfo pool;
        pool.sizes = &size;
        Vulkan::check(vk_.create_descriptor_pool(device_, &pool, nullptr, &kernel->pool), "vkCreateDescriptorPool");
        Vulkan::SetInfo set;
        set.pool = kernel->pool;
        set.layouts = &kernel->set_layout;
        Vulkan::check(vk_.allocate_sets(device_, &set, &kernel->set), "vkAllocateDescriptorSets");
        Vulkan::PipelineInfo pipeline;
        pipeline.stage.module = kernel->shader;
        pipeline.layout = kernel->layout;
        if (vk_.create_pipelines(device_, 0, 1, &pipeline, nullptr, &kernel->pipeline) < 0) throw Unsupported("the Vulkan driver refused the program");
        return kernel;
    }
    void run(Pipeline& pipeline, const std::vector<Memory*>& memory, std::uint32_t turns) override {
        const Kernel& kernel = static_cast<Kernel&>(pipeline);
        std::vector<Vulkan::BufferRange> ranges(memory.size());
        std::vector<Vulkan::Write> writes;
        for (std::uint32_t b = 0; b < memory.size(); ++b) {
            if (!memory[b]) continue;
            ranges[b].buffer = static_cast<Buffer*>(memory[b])->buffer;
            writes.emplace_back();
            writes.back().set = kernel.set;
            writes.back().binding = b;
            writes.back().buffer = &ranges[b];
        }
        vk_.update_sets(device_, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
        const std::uint32_t groups = group_count(turns, group_size);
        execute([&] {
            vk_.bind_pipeline(commands_, 1, kernel.pipeline);
            vk_.bind_sets(commands_, 1, kernel.layout, 0, 1, &kernel.set, 0, nullptr);
            // rows of groups; the turns after the end return at once
            vk_.dispatch(commands_, std::min(groups, groups_per_row), group_count(groups, groups_per_row), 1);
        });
    }

    static void find(std::vector<std::unique_ptr<Device>>& found) {
        const Vulkan& vk = Vulkan::instance();
        std::uint32_t count = 0;
        if (!vk.ready || vk.devices(vk.instance_, &count, nullptr) < 0) return;
        std::vector<void*> devices(count);
        vk.devices(vk.instance_, &count, devices.data());
        for (void* device : devices) {
            try { found.push_back(std::make_unique<VulkanDevice>(device)); } catch (const GpuError&) {}
        }
    }
};

} // namespace stde::detail::gpu

#endif // CXXE_STDE_GPU_VULKAN
