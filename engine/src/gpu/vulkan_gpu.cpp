// vulkan_gpu.cpp -- synchronous Vulkan compute with explicit host transfers.
//
// Compute planes remain device-local; independent reusable host buffers stage
// uploads and readbacks. Commands accumulate until flush/read/end_frame.
// Ordered device scratch may be reused behind barriers; host slices and
// descriptor sets remain distinct until the submitted batch completes.
//
// Built everywhere but Apple (Windows and Linux). The Vulkan loader is not
// linked: volk (engine/third_party/volk) opens libvulkan.so.1 / vulkan-1.dll
// at run time, so the binary needs no SDK import library and a machine with
// no Vulkan driver gets an error message rather than a loader failure.
#ifndef __APPLE__
#include "gpu.hpp"
#include "file_path.hpp"

#include "volk.h"
#ifdef SPK_OFX_CUDA
#include "ofx_exchange.hpp"
#include "vulkan_cuda.hpp"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <iomanip>
#include <locale>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

namespace spk::gpu {

struct Buffer {
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    size_t bytes = 0;
    VkDeviceSize allocation_bytes = 0;
    uint32_t memory_type = UINT32_MAX;
    VkMemoryPropertyFlags memory_flags = 0;
    int refs = 1;
    bool persistent = false;
    bool cached_plane = false;
    bool preview_plane = false; // Created for a small retained plane, even when idle.
    bool queued = false; // Physical storage must survive recorded commands.
};

namespace {

constexpr uint32_t kWorkgroup = 256;
constexpr VkDeviceSize kMiB = 1024 * 1024;

// Only split large frame transfers. All slices must finish before Vulkan
// can consume an upload or the caller can reuse the readback buffer.
void copy_frame_bytes(void* dst, const void* src, size_t bytes) {
    if (bytes < 32 * kMiB) {
        std::memcpy(dst, src, bytes);
        return;
    }
    constexpr size_t chunks = 4;
    const size_t stride = (bytes / chunks) & ~size_t(63);
    auto copy = [=](size_t offset, size_t length) {
        std::memcpy(static_cast<char*>(dst) + offset,
                    static_cast<const char*>(src) + offset, length);
    };
    std::array<std::future<void>, chunks - 1> tasks;
    for (size_t i = 0; i < tasks.size(); ++i)
        tasks[i] = std::async(copy, i * stride, stride);
    const size_t last = tasks.size() * stride;
    copy(last, bytes - last);
    for (auto& task : tasks) task.get();
}

template <typename Enumerate>
bool has_extension(Enumerate enumerate, const char* name) {
    uint32_t count = 0;
    if (enumerate(&count, nullptr) != VK_SUCCESS || count == 0) return false;
    std::vector<VkExtensionProperties> extensions(count);
    if (enumerate(&count, extensions.data()) != VK_SUCCESS) return false;
    return std::any_of(extensions.begin(), extensions.end(), [name](const auto& extension) {
        return std::strcmp(extension.extensionName, name) == 0;
    });
}

std::mutex& profile_log_mutex() { static std::mutex value; return value; }

class HostResultPool;
struct alignas(std::max_align_t) HostResultHeader {
    std::shared_ptr<HostResultPool> owner;
    size_t capacity = 0;
};

// CPU result ownership is independent of VkDevice. Active results hold the
// pool alive after engine destruction. Only released storage may be reused;
// cached headers have an empty owner, so there is no shared_ptr cycle.
class HostResultPool {
public:
    explicit HostResultPool(bool enabled) : enabled_(enabled) {}
    ~HostResultPool() { for (auto* h : free_) if (h) destroy(h); }

    void* acquire(size_t bytes, const std::shared_ptr<HostResultPool>& owner) {
        std::lock_guard<std::mutex> lock(mutex_);
        HostResultHeader* h = nullptr;
        size_t best = free_.size();
        for (size_t i = 0; i < free_.size(); ++i)
            if (free_[i] && free_[i]->capacity >= bytes &&
                (best == free_.size() || free_[i]->capacity < free_[best]->capacity)) best = i;
        if (enabled_ && best != free_.size()) {
            h = free_[best]; free_[best] = nullptr;
            cached_bytes_ -= h->capacity;
            ++reuses_;
        } else {
            if (bytes > SIZE_MAX - sizeof(HostResultHeader)) return nullptr;
            void* raw = std::malloc(sizeof(HostResultHeader) + bytes);
            if (!raw) return nullptr;
            h = new (raw) HostResultHeader();
            h->capacity = bytes;
            ++allocations_;
        }
        h->owner = owner;
        live_bytes_ += h->capacity;
        return h + 1;
    }

    void recycle(HostResultHeader* h) {
        std::lock_guard<std::mutex> lock(mutex_);
        live_bytes_ -= h->capacity;
        constexpr size_t budget = size_t(256) * 1024 * 1024;
        if (enabled_ && h->capacity <= budget - cached_bytes_)
            for (auto& slot : free_) if (!slot) { slot = h; cached_bytes_ += h->capacity; return; }
        destroy(h);
    }

    void diagnostic() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::fprintf(stderr,
            "{\"host_result_pool\":true,\"cached_bytes\":%zu,\"live_bytes\":%zu,"
            "\"allocations\":%llu,\"reuses\":%llu}\n", cached_bytes_, live_bytes_,
            static_cast<unsigned long long>(allocations_), static_cast<unsigned long long>(reuses_));
    }
    void stats(PoolStats& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        out.cpu_result_cached_bytes = cached_bytes_;
        out.cpu_result_live_bytes = live_bytes_;
        out.cpu_result_allocations = allocations_;
        out.cpu_result_reuses = reuses_;
    }
private:
    static void destroy(HostResultHeader* h) { h->~HostResultHeader(); std::free(h); }
    bool enabled_;
    std::mutex mutex_;
    std::array<HostResultHeader*, 2> free_{};
    size_t cached_bytes_ = 0, live_bytes_ = 0;
    uint64_t allocations_ = 0, reuses_ = 0;
};

void release_host_result(void* pixels) {
    if (!pixels) return;
    auto* header = static_cast<HostResultHeader*>(pixels) - 1;
    auto owner = std::move(header->owner);
    owner->recycle(header);
}

std::string vk_error(const char* operation, VkResult result) {
    return std::string(operation) + " failed (VkResult " + std::to_string(int(result)) + ")";
}

struct KernelSpec { const char* name; uint32_t bindings; uint32_t workgroup; };
constexpr KernelSpec kKernels[] = {
    {"spk_math_probe", 2, 1},
    {"spk_take_rgb", 3, kWorkgroup},
    {"spk_take_rgb_bottom_up", 3, kWorkgroup},
#ifdef SPK_OFX_CUDA
    {"spk_ofx_input", 4, kWorkgroup},
    {"spk_ofx_present", 4, kWorkgroup},
    {"spk_iir_df_lines", 7, 32},
    {"spk_fir_tile", 6, kWorkgroup},
    {"spk_spectral_tile", 7, kWorkgroup},
#endif
    {"spk_matmul3", 4, kWorkgroup},
    {"spk_stride_sample", 3, kWorkgroup},
    {"spk_affine3", 5, kWorkgroup},
    {"spk_tc_b", 5, kWorkgroup},
    {"spk_lut2d_cubic", 5, kWorkgroup},
    {"spk_sep_fir_acc", 6, kWorkgroup},
    {"spk_iir_df_acc", 7, kWorkgroup},
    {"spk_lincomb3", 6, kWorkgroup},
    {"spk_log10_guarded", 4, kWorkgroup},
    {"spk_curves", 6, kWorkgroup},
    {"spk_couplers_correction", 7, kWorkgroup},
    {"spk_spectral_epilogue", 7, kWorkgroup},
    {"spk_print_exposure", 4, kWorkgroup},
    {"spk_cam16ucs_compress", 7, kWorkgroup},
    {"spk_cctf_encode_matrix", 4, kWorkgroup},
    {"spk_to_rgba16", 3, kWorkgroup},
    {"spk_grain_layers", 8, kWorkgroup},
    {"spk_grain_layer_one", 8, kWorkgroup},
    {"spk_grain_simple", 5, kWorkgroup},
    {"spk_lognormal_field", 3, kWorkgroup},
    {"spk_rng_probe", 4, kWorkgroup},
    {"spk_mul", 4, kWorkgroup},
    {"spk_glare_add", 5, kWorkgroup},
    {"spk_reduce_max", 3, kWorkgroup},
    {"spk_boost", 4, kWorkgroup},
    {"spk_bw_correct", 4, kWorkgroup},
    {"spk_edr", 5, kWorkgroup},
    {"spk_print_highlights", 4, kWorkgroup},
    {"spk_cctf_decode", 3, kWorkgroup},
    {"spk_zoom_bilinear_mirror", 3, kWorkgroup},
    {"spk_tier_downscale", 4, kWorkgroup},
    {"spk_geometry_resample_df", 4, kWorkgroup},
    {"spk_lut3d_trilinear", 6, kWorkgroup},
    {"spk_di_normalise", 5, kWorkgroup},
};

const KernelSpec* find_kernel(const char* name) {
    if (!name) return nullptr;
    for (const auto& spec : kKernels) if (std::strcmp(spec.name, name) == 0) return &spec;
    return nullptr;
}

struct ComputePipeline {
    VkDescriptorSetLayout descriptors = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    struct Slot { VkDescriptorPool pool; VkDescriptorSet set; };
    std::vector<Slot> batch_sets;
    size_t batch_used = 0;
};

class VulkanGpu final : public Gpu {
public:
    explicit VulkanGpu(std::string shader_dir) : shader_dir_(std::move(shader_dir)) {
        const char* timing = std::getenv("SPEKTRAFILM_TRANSFER_TIMINGS");
        transfer_timings_ = timing && *timing && std::strcmp(timing, "0") != 0;
        const char* inline_host = std::getenv("SPEKTRAFILM_VULKAN_INLINE_HOST");
        inline_host_ = !inline_host || std::strcmp(inline_host, "0") != 0;
        const char* reuse = std::getenv("SPEKTRAFILM_VULKAN_REUSE_DISPATCH");
        reuse_dispatch_ = !reuse || std::strcmp(reuse, "0") != 0;
        const char* batch = std::getenv("SPEKTRAFILM_VULKAN_BATCH");
        batch_enabled_ = reuse_dispatch_ && (!batch || std::strcmp(batch, "0") != 0);
        if (const char* path = std::getenv("SPEKTRAFILM_VULKAN_PROFILE_LOG")) profile_path_ = path;
        const char* host_pool = std::getenv("SPEKTRAFILM_VULKAN_HOST_RESULT_POOL");
        host_results_ = std::make_shared<HostResultPool>(!host_pool || std::strcmp(host_pool, "0") != 0);
    }

    ~VulkanGpu() override {
        if (device_) {
            std::string ignored;
            flush_batch(ignored);
            vkDeviceWaitIdle(device_);
#ifdef SPK_OFX_CUDA
            exchange_.reset();
            destroy_buffer(&shared_);
            codes_.reset();
#endif
            if (timestamp_pool_) vkDestroyQueryPool(device_, timestamp_pool_, nullptr);
            destroy_buffer(&upload_staging_);
            destroy_buffer(&read_staging_);
            for (auto& b : inline_parameters_) if (b) destroy_buffer(b.get());
            for (auto& page : host_pages_) destroy_buffer(page.buffer.get());
            for (Buffer* b : buffers_) { destroy_buffer(b); delete b; }
            for (const auto& [name, p] : pipelines_) {
                (void)name;
                if (p.descriptor_pool) vkDestroyDescriptorPool(device_, p.descriptor_pool, nullptr);
                for (const auto& slot : p.batch_sets) vkDestroyDescriptorPool(device_, slot.pool, nullptr);
                if (p.pipeline) vkDestroyPipeline(device_, p.pipeline, nullptr);
                if (p.layout) vkDestroyPipelineLayout(device_, p.layout, nullptr);
                if (p.descriptors) vkDestroyDescriptorSetLayout(device_, p.descriptors, nullptr);
            }
            if (command_pool_) vkDestroyCommandPool(device_, command_pool_, nullptr);
            vkDestroyDevice(device_, nullptr);
        }
        if (instance_) vkDestroyInstance(instance_, nullptr);
    }

    bool initialize(std::string& error) {
        // volkInitialize is idempotent; it only resolves the loader's entry.
        VkResult loader = volkInitialize();
        if (loader != VK_SUCCESS) {
            error = "no Vulkan loader found (libvulkan.so.1 / vulkan-1.dll); install a GPU driver "
                    "with Vulkan support, or Mesa's lavapipe for a CPU fallback";
            return false;
        }
        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName = "SpektraLab headless";
        app.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo create{};
        create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        create.pApplicationInfo = &app;
        const char* properties2 = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
        const bool has_properties2 = has_extension([](uint32_t* count, VkExtensionProperties* out) {
            return vkEnumerateInstanceExtensionProperties(nullptr, count, out);
        }, properties2);
        std::vector<const char*> instance_extensions;
        if (has_properties2) instance_extensions.push_back(properties2);
#ifdef SPK_OFX_CUDA
        for (const char* extension : {VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
                                      VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME}) {
            if (has_properties2 && has_extension([](uint32_t* count, VkExtensionProperties* out) {
                    return vkEnumerateInstanceExtensionProperties(nullptr, count, out);
                }, extension)) instance_extensions.push_back(extension);
        }
#endif
        create.enabledExtensionCount = uint32_t(instance_extensions.size());
        create.ppEnabledExtensionNames = instance_extensions.data();
        VkResult result = vkCreateInstance(&create, nullptr, &instance_);
        if (result != VK_SUCCESS) { error = vk_error("vkCreateInstance", result); return false; }
        // Instance-level loading only: every device function then goes through
        // the loader's trampolines, which dispatch on the handle. That keeps
        // two engines (two VkDevices) in one process correct, which
        // volkLoadDevice's process-global table would not.
        volkLoadInstance(instance_);

        uint32_t count = 0;
        result = vkEnumeratePhysicalDevices(instance_, &count, nullptr);
        if (result != VK_SUCCESS || count == 0) {
            error = result == VK_SUCCESS ? "no Vulkan physical device" :
                                           vk_error("vkEnumeratePhysicalDevices", result);
            return false;
        }
        std::vector<VkPhysicalDevice> devices(count);
        result = vkEnumeratePhysicalDevices(instance_, &count, devices.data());
        if (result != VK_SUCCESS) { error = vk_error("vkEnumeratePhysicalDevices", result); return false; }

        // SPEKTRAFILM_VULKAN_DEVICE=<index> pins one physical device (the
        // host's --device flag sets it); otherwise a discrete GPU wins.
        int forced = -1;
        if (const char* pick = std::getenv("SPEKTRAFILM_VULKAN_DEVICE"); pick && *pick) {
            char* end = nullptr;
            const long v = std::strtol(pick, &end, 10);
            if (end == pick || *end || v < 0 || v >= long(devices.size())) {
                error = std::string("SPEKTRAFILM_VULKAN_DEVICE=") + pick + " is not a device index (0.." +
                        std::to_string(devices.size() - 1) + ")";
                return false;
            }
            forced = int(v);
        }
        int best_score = -1;
        for (size_t index = 0; index < devices.size(); ++index) {
            if (forced >= 0 && int(index) != forced) continue;
            VkPhysicalDevice candidate = devices[index];
            uint32_t families_count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families_count, nullptr);
            std::vector<VkQueueFamilyProperties> families(families_count);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families_count, families.data());
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(candidate, &properties);
            for (uint32_t i = 0; i < families_count; ++i) {
                if (!(families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) || !families[i].queueCount) continue;
                const int score = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
                if (score > best_score) {
                    best_score = score;
                    physical_ = candidate;
                    queue_family_ = i;
                    properties_ = properties;
                    timestamp_bits_ = families[i].timestampValidBits;
                }
                break;
            }
        }
        if (!physical_) { error = "no Vulkan compute queue"; return false; }
        storage_range_limit_ = properties_.limits.maxStorageBufferRange;
        if (properties_.limits.maxComputeWorkGroupInvocations < kWorkgroup ||
            properties_.limits.maxComputeWorkGroupSize[0] < kWorkgroup ||
            properties_.limits.maxPerStageDescriptorStorageBuffers < 8 ||
            properties_.limits.maxDescriptorSetStorageBuffers < 8) {
            error = "Vulkan device limits are below the current shader layout";
            return false;
        }
        vkGetPhysicalDeviceMemoryProperties(physical_, &memory_properties_);
        if (const char* limit = std::getenv("SPEKTRALAB_VULKAN_VRAM_LIMIT_MIB")) {
            VkDeviceSize mib = 0;
            const auto* end = limit + std::strlen(limit);
            auto parsed = std::from_chars(limit, end, mib);
            if (parsed.ec != std::errc{} || parsed.ptr != end || mib > UINT64_MAX / kMiB) {
                error = "SPEKTRALAB_VULKAN_VRAM_LIMIT_MIB must be a nonnegative integer in MiB";
                return false;
            }
            local_limit_ = mib * kMiB;
        }
        const char* budget_extension = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
        use_driver_budget_ = has_properties2 && vkGetPhysicalDeviceMemoryProperties2KHR &&
            has_extension([this](uint32_t* count, VkExtensionProperties* out) {
                return vkEnumerateDeviceExtensionProperties(physical_, nullptr, count, out);
            }, budget_extension);

        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queue_create{};
        queue_create.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_create.queueFamilyIndex = queue_family_;
        queue_create.queueCount = 1;
        queue_create.pQueuePriorities = &priority;
        VkDeviceCreateInfo device_create{};
        device_create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        device_create.queueCreateInfoCount = 1;
        device_create.pQueueCreateInfos = &queue_create;
        std::vector<const char*> device_extensions;
        if (use_driver_budget_) device_extensions.push_back(budget_extension);
#ifdef SPK_OFX_CUDA
        VkPhysicalDeviceFeatures features{};
        const char* external[] = {VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
            "VK_KHR_external_memory_win32", VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME,
            "VK_KHR_external_semaphore_win32", VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
            VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME};
        interop_ = properties_.vendorID == 0x10de && instance_extensions.size() == 3 &&
                   CudaExchange::supports(physical_);
        for (const char* extension : external)
            interop_ = interop_ && has_extension([this](uint32_t* count, VkExtensionProperties* out) {
                return vkEnumerateDeviceExtensionProperties(physical_, nullptr, count, out);
            }, extension);
        if (interop_) {
            features.shaderFloat64 = VK_TRUE;
            device_create.pEnabledFeatures = &features;
            for (const char* extension : external) device_extensions.push_back(extension);
        }
#endif
        device_create.enabledExtensionCount = uint32_t(device_extensions.size());
        device_create.ppEnabledExtensionNames = device_extensions.data();
        result = vkCreateDevice(physical_, &device_create, nullptr, &device_);
#ifdef SPK_OFX_CUDA
        // A driver may advertise sharing but reject its feature/extension
        // combination. Retry the normal Vulkan device for staged/CPU frames.
        if (result != VK_SUCCESS && interop_) {
            interop_ = false;
            device_create.enabledExtensionCount = use_driver_budget_ ? 1u : 0u;
            device_create.pEnabledFeatures = nullptr;
            device_ = VK_NULL_HANDLE;
            result = vkCreateDevice(physical_, &device_create, nullptr, &device_);
        }
        const char* prefetch = std::getenv("SPEKTRALAB_OFX_IIR_PREFETCH");
        prefetch_iir_ = interop_ && (!prefetch || std::strcmp(prefetch, "0") != 0);
        const char* tiled = std::getenv("SPEKTRALAB_OFX_TILED_FIR");
        tiled_fir_ = interop_ && (!tiled || std::strcmp(tiled, "0") != 0);
        const char* spectral = std::getenv("SPEKTRALAB_OFX_TILED_SPECTRAL");
        tiled_spectral_ = interop_ && (!spectral || std::strcmp(spectral, "0") != 0);
        const char* pool = std::getenv("SPEKTRALAB_OFX_PREVIEW_POOL");
        preview_pool_ = interop_ && (!pool || std::strcmp(pool, "0") != 0);
#endif
        if (result != VK_SUCCESS) { error = vk_error("vkCreateDevice", result); return false; }
        vkGetDeviceQueue(device_, queue_family_, 0, &queue_);

        VkCommandPoolCreateInfo pool_create{};
        pool_create.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_create.queueFamilyIndex = queue_family_;
        pool_create.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        result = vkCreateCommandPool(device_, &pool_create, nullptr, &command_pool_);
        if (result != VK_SUCCESS) { error = vk_error("vkCreateCommandPool", result); return false; }
        if (!profile_path_.empty()) {
            if (!timestamp_bits_) { error = "Vulkan profiling requested on a queue without timestamps"; return false; }
            VkQueryPoolCreateInfo query{};
            query.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            query.queryType = VK_QUERY_TYPE_TIMESTAMP;
            query.queryCount = 2;
            result = vkCreateQueryPool(device_, &query, nullptr, &timestamp_pool_);
            if (result != VK_SUCCESS) { error = vk_error("vkCreateQueryPool", result); return false; }
            std::lock_guard<std::mutex> profile_lock(profile_log_mutex());
            profile_.open(file_path(profile_path_), std::ios::app);
            if (!profile_) { error = "Cannot open Vulkan profiling CSV: " + profile_path_; return false; }
            profile_.imbue(std::locale::classic());
            // app guarantees append on writes, not an initial end position.
            // Publish the header under the shared lock before another engine
            // opens the same CSV, including an engine created before any work.
            profile_.seekp(0, std::ios::end);
            if (profile_.tellp() == 0)
                profile_ << "engine,sequence,frame,operation,kernel,record_ms,submit_ms,wait_ms,gpu_ms,submit_scope_ms\n";
            profile_.flush();
            if (!profile_) { error = "Cannot initialize Vulkan profiling CSV: " + profile_path_; return false; }
        }
        return true;
    }

    std::string device_name() const override { return properties_.deviceName; }

    bool check_math_mode(std::string& detail) override {
        constexpr size_t n = 64;
        float input[2 * n];
        for (size_t i = 0; i < n; ++i) {
            input[2 * i] = 0.1f + 0.37f * float(i);
            input[2 * i + 1] = input[2 * i] * 0.5f + 1.0f;
        }
        std::string error;
        BufferRef src = upload(input, sizeof input, error);
        BufferRef dst = alloc(n * sizeof(float), error);
        if (!src || !dst ||
            !dispatch("spk_math_probe", {Arg::buf(src), Arg::buf(dst)}, n, error)) {
            detail = "Vulkan math probe failed: " + error;
            return false;
        }
        float got[n];
        if (!read(dst.get(), 0, got, sizeof got, error)) {
            detail = "Vulkan math probe readback failed: " + error;
            return false;
        }
        // Two acceptable outcomes, and nothing in between:
        //   fused    -- every residual is the exact one (NVIDIA, AMD, Intel and
        //               every GPU the Windows port was accepted on);
        //   unfused  -- every residual is exactly 0 *and* the device is a CPU
        //               implementation. Mesa's lavapipe lowers fma() to a
        //               multiply and an add even under `precise` (measured
        //               2026-10-05, llvmpipe LLVM 20, Mesa 25.2). That is one
        //               rounding per fma different from a fused device -- far
        //               inside the 3e-5 render bar -- and it is reported in
        //               `capabilities.backend.math_mode`, never silently.
        // Anything else (some residuals right, some wrong; zeroes on a real
        // GPU) still refuses to start, as it always did.
        size_t exact = 0, zero = 0;
        for (size_t i = 0; i < n; ++i) {
            // These bounded, positive binary32 inputs have an exact binary64
            // product (at most 48 significant bits). Subtracting its binary32
            // rounding is exact by Sterbenz's lemma. This is the exact FMA
            // residual for this probe, not a general-purpose FMA replacement.
            // Some MinGW/MSVCRT fmaf implementations give an incorrect answer
            // here; neither their result nor a tolerance is a valid GPU gate.
            static_assert(std::numeric_limits<float>::digits == 24);
            static_assert(std::numeric_limits<double>::digits >= 48);
            const float a = input[2 * i], b = input[2 * i + 1];
            const float rounded = a * b;
            const float want = float(double(a) * double(b) - double(rounded));
            if (want == 0.0f) continue;   // carries no information either way
            if (got[i] == want) ++exact;
            else if (got[i] == 0.0f) ++zero;
            else {
                char got_want[96];
                std::snprintf(got_want, sizeof got_want, " (got %.9g, want %.9g)", double(got[i]), double(want));
                detail = "Vulkan math probe differs from exact product residual at index " + std::to_string(i) + got_want;
                return false;
            }
        }
        if (exact && !zero) {
            fused_fma_ = 1;
            detail = "Vulkan probe passed (precise product + fused fma; full shader parity pending)";
            return true;
        }
        if (zero && !exact && properties_.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
            // The double-float kernels then take an exact Dekker product
            // instead of fma (specialization constant 0; see two_prod in
            // spk_iir_df_acc.comp): without it the IIR blur's low word is lost
            // and the recursion amplifies it -- 0.4 % on a 257-px constant row.
            fused_fma_ = 0;
            detail = "Vulkan probe passed on a CPU device with unfused fma (double-float kernels use an "
                     "exact Dekker product; full shader parity pending)";
            probe_cpu_storage_range(detail);
            return true;
        }
        if (!exact && !zero) { detail = "Vulkan math probe produced no informative residuals"; return false; }
        detail = zero && exact ? "Vulkan math probe: fma is fused for some lanes and not others"
                               : "Vulkan math probe: fma is not fused on a GPU device (fast or contracted math?)";
        return false;
    }

    // lavapipe advertises maxStorageBufferRange = 128 MiB, which refuses any
    // frame above ~11 MP (a 3-channel float plane of 4284 x 2844 is 146 MB),
    // and the CPU device is the fallback for a machine with no GPU at all.
    // llvmpipe addresses an SSBO with 32-bit offsets, so on a CPU device only
    // the range is *measured* rather than trusted: a dispatch over a buffer
    // 16 MiB past the advertised limit must read and write distinct values on
    // both sides of it. Only then is the limit raised to 4 GiB - 4, and the
    // math_mode string says so. Any GPU keeps its advertised limit, and
    // SPEKTRAFILM_VULKAN_STRICT_LIMITS=1 keeps it here too.
    void probe_cpu_storage_range(std::string& detail) {
        if (const char* strict = std::getenv("SPEKTRAFILM_VULKAN_STRICT_LIMITS"); strict && *strict == '1') return;
        const VkDeviceSize advertised = properties_.limits.maxStorageBufferRange;
        if (advertised >= 0xFFFFFFF0ull) return;
        // spk_take_rgb over n RGBA pixels: it reads 16n bytes and writes 12n,
        // both past the advertised range, with one thread per pixel (n stays
        // under the 65535-workgroup dispatch limit).
        const size_t n = size_t(advertised / 12) + (size_t(1) << 20);
        if ((n + 255) / 256 > properties_.limits.maxComputeWorkGroupCount[0]) return;
        std::vector<float> input(n * 4);
        auto pattern = [](size_t i) { return float(uint32_t(i * 2654435761u) >> 8); };
        for (size_t i = 0; i < input.size(); ++i) input[i] = pattern(i);
        std::string error;
        bool ok = false;
        {
            BufferRef in = upload(input.data(), input.size() * 4, error);
            BufferRef out = alloc(n * 12, error);
            const uint32_t meta[2] = {uint32_t(n), 4u};
            if (in && out) {
                storage_range_limit_ = VkDeviceSize(n) * 16;   // this one dispatch only
                const bool ran = dispatch("spk_take_rgb", {Arg::buf(in), Arg::inline_bytes(meta, 2), Arg::buf(out)},
                                          n, error);
                storage_range_limit_ = advertised;
                std::vector<float> got(n * 3);
                if (ran && read(out.get(), 0, got.data(), n * 12, error)) {
                    ok = true;
                    for (size_t i = 0; ok && i < n; ++i)
                        for (size_t c = 0; c < 3; ++c)
                            if (got[3 * i + c] != pattern(4 * i + c)) { ok = false; break; }
                }
            }
        }
        // The probe's buffers would otherwise sit in the pool and be handed,
        // at their full size, to the next small allocation.
        trim_pool(0);
        if (!ok) return;
        storage_range_limit_ = 0xFFFFFFFCull;
        detail += "; storage buffers past the advertised " + std::to_string(advertised >> 20) +
                  " MiB maxStorageBufferRange verified by probe on this CPU device";
    }

    void begin_frame() override {
        std::lock_guard<std::mutex> queue_lock(dispatch_mutex_);
        std::string ignored;
        flush_batch(ignored);
        ++profile_frame_;
        std::lock_guard<std::mutex> lock(buffers_mutex_);
        frame_high_water_ = 0;
        if (use_driver_budget_) {
            const auto budget = query_budget();
            for (uint32_t heap = 0; heap < memory_properties_.memoryHeapCount; ++heap) {
                if (!is_local(heap) || budget.heapUsage[heap] <= budget.heapBudget[heap]) continue;
                auto excess = budget.heapUsage[heap] - budget.heapBudget[heap];
                while (excess) {
                    const auto freed = reclaim_idle_local(heap);
                    if (!freed) break;
                    excess = space_left(excess, freed);
                }
            }
        }
    }
    void end_frame() override {
        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        std::string ignored;
        flush_batch(ignored);
    }

    BufferRef alloc(size_t bytes, std::string& error) override { return allocate(bytes, false, error); }
    BufferRef alloc_zeroed(size_t bytes, std::string& error) override {
        if (bytes % 4) { error = "Vulkan zero-fill size must be 4-byte aligned"; return {}; }
        BufferRef out = alloc(bytes, error);
        if (!out) return {};
        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        if (!prepare_batch(error)) return {};
        const auto start = diagnostic_start();
        if (!record_work([&](VkCommandBuffer command) {
                device_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
                vkCmdFillBuffer(command, out.get()->handle, 0, VkDeviceSize(bytes), 0);
                transfer_written(command);
            }, "Vulkan zero fill", error, "", {out.get()})) return {};
        transfer_timing("fill", bytes, start);
        return out;
    }
    BufferRef upload(const void* data, size_t bytes, std::string& error) override {
        return upload_bytes(data, bytes, false, error);
    }
    bool write(Buffer* dst, const void* data, size_t bytes, std::string& error) override {
        if (!dst || !data || !bytes || bytes > dst->bytes || bytes % 4 != 0) {
            error = "invalid Vulkan buffer write";
            return false;
        }
        return upload_to_buffer(dst, data, nullptr, bytes, error);
    }
    BufferRef upload_f32(const double* data, size_t count, std::string& error) override {
        return upload_narrowed(data, count, false, error);
    }
    BufferRef upload_u32(const uint32_t* data, size_t count, std::string& error) override {
        if (count > std::numeric_limits<size_t>::max() / sizeof(uint32_t)) {
            error = "Vulkan upload count overflows byte size"; return {};
        }
        return upload(data, count * sizeof(uint32_t), error);
    }

    BufferRef alloc_persistent(size_t bytes, std::string& error) override {
        return allocate(bytes, true, error);
    }
    BufferRef upload_persistent(const void* data, size_t bytes, std::string& error) override {
        return upload_bytes(data, bytes, true, error);
    }
    BufferRef upload_persistent_f32(const double* data, size_t count, std::string& error) override {
        return upload_narrowed(data, count, true, error);
    }
    BufferRef upload_persistent_u32(const uint32_t* data, size_t count, std::string& error) override {
        if (count > std::numeric_limits<size_t>::max() / sizeof(uint32_t)) {
            error = "Vulkan upload count overflows byte size"; return {};
        }
        return upload_persistent(data, count * sizeof(uint32_t), error);
    }
    // File-backed host pages are a Metal-specific optimisation. This first
    // Vulkan path preserves ownership with ordinary persistent buffers.
    BufferRef alloc_file_backed(size_t bytes, std::string& error) override {
        return alloc_persistent(bytes, error);
    }
    BufferRef upload_file_backed(const void* data, size_t bytes, std::string& error) override {
        return upload_persistent(data, bytes, error);
    }
    bool retain_cached_plane(Buffer* b, size_t bytes) override {
        std::lock_guard<std::mutex> lock(buffers_mutex_);
        if (!b || b->refs <= 0 || b->bytes != bytes) return false;
        if (!b->persistent) b->cached_plane = true;
        return true;
    }
    BufferRef borrow(void*, size_t, std::string& error) override {
        error = "Vulkan device-buffer input is not implemented; use spk_open with host pixels";
        return {};
    }

    void retain(Buffer* b) override {
        std::lock_guard<std::mutex> lock(buffers_mutex_);
        if (b) ++b->refs;
    }
    void release(Buffer* b) override {
        if (!b) return;
        std::lock_guard<std::mutex> lock(buffers_mutex_);
        if (b->refs <= 0) { ++audit_.over_releases; return; }
        if (--b->refs != 0) return;
        b->cached_plane = false;
        if (b->persistent && !b->queued) {
            buffers_.erase(std::remove(buffers_.begin(), buffers_.end(), b), buffers_.end());
            destroy_buffer(b);
            delete b;
        }
    }
    void* contents(Buffer* b) override { return b ? b->mapped : nullptr; }
    size_t size_bytes(Buffer* b) const override { return b ? b->bytes : 0; }

    bool copy(Buffer* dst, size_t dst_offset, Buffer* src, size_t src_offset,
              size_t bytes, std::string& error) override {
        if (!validate_copy(dst, dst_offset, src, src_offset, bytes, error)) return false;
        if (!bytes || (dst == src && dst_offset == src_offset)) return true;
        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        if (!prepare_batch(error)) return false;
        const auto start = diagnostic_start();
        if (!record_work([&](VkCommandBuffer command) {
                device_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
                VkBufferCopy range{VkDeviceSize(src_offset), VkDeviceSize(dst_offset), VkDeviceSize(bytes)};
                vkCmdCopyBuffer(command, src->handle, dst->handle, 1, &range);
                transfer_written(command);
            }, "Vulkan device copy", error, "", {src, dst})) return false;
        transfer_timing("copy", bytes, start);
        return true;
    }

    bool read(Buffer* src, size_t src_offset, void* dst, size_t bytes,
              std::string& error) override {
        if (!validate_read(src, src_offset, dst, bytes, error)) return false;
        if (!bytes) return true;
        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        if (!prepare_batch(error)) return false;
        const auto start = diagnostic_start();
        if (!ensure_staging(read_staging_, bytes, true, error)) return false;
        // The staging buffer belongs to this locked, synchronous read. Its
        // copy can follow pending compute in the same command buffer.
        if (!record_work([&](VkCommandBuffer command) {
                device_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
                VkBufferCopy range{VkDeviceSize(src_offset), 0, VkDeviceSize(bytes)};
                vkCmdCopyBuffer(command, src->handle, read_staging_.handle, 1, &range);
                VkBufferMemoryBarrier barrier{};
                barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.buffer = read_staging_.handle;
                barrier.offset = 0;
                barrier.size = VkDeviceSize(bytes);
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &barrier, 0, nullptr);
            }, "Vulkan host readback", error, "", {src}) || !flush_batch(error) ||
            !mapped_range(read_staging_, bytes, false, error)) return false;
        const auto copied = timestamp_pool_ ? Clock::now() : Clock::time_point{};
        copy_frame_bytes(dst, read_staging_.mapped, bytes);
        profile_host_copy("Vulkan readback CPU copy", copied);
        transfer_timing("read", bytes, start);
        return true;
    }

    bool dispatch(const char* kernel, const std::vector<Arg>& args,
                  size_t n_threads, std::string& error) override {
        if (n_threads == 0) return true;
        // The specialization the double-float kernels are built with depends
        // on whether this device fuses fma; learn it before the first one.
        if (fused_fma_ < 0 && kernel && std::strcmp(kernel, "spk_math_probe") != 0) {
            std::string detail;
            if (!check_math_mode(detail)) fused_fma_ = 1;
        }
#ifdef SPK_OFX_CUDA
        if (prefetch_iir_ && kernel && std::strcmp(kernel, "spk_iir_df_acc") == 0)
            kernel = "spk_iir_df_lines";
#endif
        const KernelSpec* spec = find_kernel(kernel);
        if (!spec) { error = std::string("Vulkan kernel not ported: ") + (kernel ? kernel : "(null)"); return false; }
        if (args.size() != spec->bindings) {
            error = std::string(kernel) + ": wrong argument count";
            return false;
        }
        // One workgroup row while it fits (bit-identical to a plain 1D
        // dispatch); past maxComputeWorkGroupCount[0] -- 65535 on lavapipe and
        // Intel, the spec minimum, i.e. 16.7 M threads, less than a 24 MP
        // frame -- the groups fold into rows, and every kernel recovers the 1D
        // index with spk_global_index(). The surplus threads of the last row
        // fail the same bounds check the last partial workgroup always did.
        const size_t groups = (n_threads + spec->workgroup - 1) / spec->workgroup;
        const size_t max_x = properties_.limits.maxComputeWorkGroupCount[0];
        const size_t groups_x = std::min(groups, max_x);
        const size_t groups_y = (groups + groups_x - 1) / groups_x;
        if (groups_y > properties_.limits.maxComputeWorkGroupCount[1]) {
            error = "Vulkan dispatch exceeds maxComputeWorkGroupCount";
            return false;
        }
        // Resolve fallback uploads before taking the non-recursive queue lock.
        // Recorded uses protect their physical storage after these refs drop.
        std::vector<BufferRef> inline_buffers;
        std::vector<Buffer*> touched;
        std::vector<VkDescriptorBufferInfo> infos(args.size());
        for (size_t i = 0; i < args.size(); ++i) {
            Buffer* b = args[i].buffer;
            if (!b && args[i].bytes && args[i].size &&
                !(inline_host_ && args[i].size <= 4096)) {
                inline_buffers.push_back(upload(args[i].bytes, args[i].size, error));
                if (!inline_buffers.back()) return false;
                b = inline_buffers.back().get();
            }
            if (!b && inline_host_ && args[i].bytes && args[i].size <= 4096 && args[i].size)
                continue; // Filled under dispatch_mutex_ below.
            if (!b) { error = std::string(kernel) + ": empty argument " + std::to_string(i); return false; }
            if (b->bytes > storage_range_limit_) {
                error = std::string(kernel) + ": buffer exceeds maxStorageBufferRange";
                return false;
            }
            infos[i] = {b->handle, 0, VkDeviceSize(b->bytes)};
            touched.push_back(b);
        }

        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        if (!prepare_batch(error)) return false;
        // Tiny per-dispatch constants are read once by the shader. Uploading
        // each through staging used to submit and wait for a separate transfer.
        // Batches use distinct aligned slices. The legacy per-slot buffers
        // below are overwritten only on the synchronous diagnostic path.
        if (inline_parameters_.size() < args.size()) inline_parameters_.resize(args.size());
        bool host_parameters = false;
        for (size_t i = 0; i < args.size(); ++i) {
            if (infos[i].buffer) continue;
            if (batch_enabled_) {
                HostSlice slice;
                if (!host_slice(args[i].size, slice, error)) return false;
                std::memcpy(static_cast<char*>(slice.buffer->mapped) + slice.offset, args[i].bytes, args[i].size);
                if (!mapped_range(*slice.buffer, slice.offset + args[i].size, true, error)) return false;
                infos[i] = {slice.buffer->handle, VkDeviceSize(slice.offset), VkDeviceSize(args[i].size)};
                host_parameters = true;
                continue;
            }
            auto& parameter = inline_parameters_[i];
            if (!parameter || parameter->bytes < args[i].size) {
                if (parameter) destroy_buffer(parameter.get());
                parameter.reset(new Buffer());
                parameter->bytes = (args[i].size + 255) & ~size_t(255);
                if (!create_buffer(*parameter, error, false, false, true)) {
                    parameter.reset();
                    return false;
                }
            }
            std::memcpy(parameter->mapped, args[i].bytes, args[i].size);
            if (!mapped_range(*parameter, args[i].size, true, error)) return false;
            infos[i] = {parameter->handle, 0, VkDeviceSize(parameter->bytes)};
            host_parameters = true;
        }
        ComputePipeline* pipeline = get_pipeline(*spec, error);
        if (!pipeline) return false;

        VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, spec->bindings};
        VkDescriptorPoolCreateInfo pool_create{};
        pool_create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool_create.maxSets = 1;
        pool_create.poolSizeCount = 1;
        pool_create.pPoolSizes = &pool_size;
        VkDescriptorPool descriptor_pool = reuse_dispatch_ && !batch_enabled_ ? pipeline->descriptor_pool : VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo set_alloc{};
        set_alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        set_alloc.descriptorSetCount = 1;
        set_alloc.pSetLayouts = &pipeline->descriptors;
        VkDescriptorSet set = reuse_dispatch_ && !batch_enabled_ ? pipeline->set : VK_NULL_HANDLE;
        if (batch_enabled_ && pipeline->batch_used < pipeline->batch_sets.size()) {
            const auto& slot = pipeline->batch_sets[pipeline->batch_used];
            descriptor_pool = slot.pool;
            set = slot.set;
        }
        if (!set) {
            VkResult result = vkCreateDescriptorPool(device_, &pool_create, nullptr, &descriptor_pool);
            if (result != VK_SUCCESS) { error = vk_error("vkCreateDescriptorPool", result); return false; }
            set_alloc.descriptorPool = descriptor_pool;
            result = vkAllocateDescriptorSets(device_, &set_alloc, &set);
            if (result != VK_SUCCESS) {
                error = vk_error("vkAllocateDescriptorSets", result);
                vkDestroyDescriptorPool(device_, descriptor_pool, nullptr);
                return false;
            }
            if (batch_enabled_) pipeline->batch_sets.push_back({descriptor_pool, set});
            else if (reuse_dispatch_) {
                pipeline->descriptor_pool = descriptor_pool;
                pipeline->set = set;
            }
        }
        if (batch_enabled_) ++pipeline->batch_used;
        std::vector<VkWriteDescriptorSet> writes(args.size());
        for (uint32_t i = 0; i < args.size(); ++i) {
            writes[i] = {};
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &infos[i];
        }
        vkUpdateDescriptorSets(device_, uint32_t(writes.size()), writes.data(), 0, nullptr);

        const bool submitted = record_work([&](VkCommandBuffer command) {
                if (host_parameters) {
                    VkMemoryBarrier host{};
                    host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                    host.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
                    host.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT,
                                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                         0, 1, &host, 0, nullptr, 0, nullptr);
                }
                device_barrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
                vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->pipeline);
                vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->layout,
                                        0, 1, &set, 0, nullptr);
                vkCmdDispatch(command, uint32_t(groups_x), uint32_t(groups_y), 1);
            }, "Vulkan compute dispatch", error, kernel, touched);
        if (!reuse_dispatch_ && !batch_enabled_) vkDestroyDescriptorPool(device_, descriptor_pool, nullptr);
        return submitted;
    }

    bool flush(std::string& error) override {
        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        return flush_batch(error);
    }
    bool finish_node(std::string& error) override {
        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        return prepare_batch(error);
    }
    void* texture(Buffer* buffer, uint32_t width, uint32_t height,
                  uint32_t row_stride_px, std::string& error) override {
        if (!buffer || width == 0 || height == 0 || row_stride_px < width ||
            size_t(row_stride_px) * height * 4u * sizeof(uint16_t) > buffer->bytes) {
            error = "invalid Vulkan result buffer";
            return nullptr;
        }
        // A headless result is an independent CPU-owned RGBA16 copy. It remains
        // valid after the engine and VkDevice are destroyed, just as a Metal
        // texture keeps its own result alive after the render's buffers go.
        // Only storage returned through spk_result_free may enter the bounded
        // host pool; a still-owned result can never be overwritten.
        return host_result(buffer, size_t(row_stride_px) * height * 4u * sizeof(uint16_t), error);
    }
    void* host_result(Buffer* buffer, size_t bytes, std::string& error) override {
        void* pixels = host_results_->acquire(bytes, host_results_);
        if (!pixels) { error = "cannot allocate Vulkan result pixels"; return nullptr; }
        if (!read(buffer, 0, pixels, bytes, error)) {
            release_host_result(pixels);
            return nullptr;
        }
        if (transfer_timings_) host_results_->diagnostic();
        return pixels;
    }
    void release_texture(void* pixels) override { release_host_result(pixels); }
    uint32_t texture_row_alignment_px() const override { return 1; }
    uint32_t max_texture_dimension_2d() const override {
        return properties_.limits.maxImageDimension2D;
    }

    PoolStats pool_stats() const override {
        std::lock_guard<std::mutex> lock(buffers_mutex_);
        PoolStats out;
        host_results_->stats(out);
        out.audit = audit_;
        out.vulkan_submissions = submissions_.load();
        out.vulkan_recorded_ops = recorded_ops_.load();
        out.vulkan_batch_pending_ops = pending_ops_.load();
        out.vulkan_host_scratch_bytes = host_scratch_bytes_.load();
        out.vulkan_local_limit_bytes = local_limit_;
        out.vulkan_local_allocated_bytes = local_allocated();
        out.vulkan_budget_reclaims = budget_reclaims_;
        out.vulkan_driver_budget = use_driver_budget_;
        const auto budget = query_budget();
        for (uint32_t heap = 0; heap < memory_properties_.memoryHeapCount; ++heap) {
            if (!is_local(heap)) continue;
            out.vulkan_local_capacity_bytes += memory_properties_.memoryHeaps[heap].size;
            out.vulkan_local_budget_bytes += budget.heapBudget[heap];
            out.vulkan_local_usage_bytes += budget.heapUsage[heap];
        }
        out.frame_high_water_bytes = frame_high_water_;
        for (const Buffer* b : buffers_) {
            if (b->persistent || b->cached_plane) {
                out.persistent_bytes += b->bytes;
                ++out.persistent_buffers;
            } else {
                out.total_bytes += b->bytes;
                ++out.buffers;
                if (b->refs) { out.live_bytes += b->bytes; ++out.live_buffers; }
                else { out.free_bytes += b->bytes; ++out.free_buffers; }
            }
        }
        return out;
    }
    size_t trim_pool(size_t keep_bytes) override {
        std::lock_guard<std::mutex> queue_lock(dispatch_mutex_);
        std::string ignored;
        if (!flush_batch(ignored)) return 0;
        std::lock_guard<std::mutex> lock(buffers_mutex_);
        size_t total = 0, freed = 0;
        for (const Buffer* b : buffers_) if (!b->persistent && !b->cached_plane) total += b->bytes;
        std::vector<Buffer*> free;
        for (Buffer* b : buffers_) if (!b->persistent && b->refs == 0) free.push_back(b);
        std::sort(free.begin(), free.end(), [](Buffer* a, Buffer* b) { return a->bytes > b->bytes; });
        for (Buffer* b : free) {
            if (total <= keep_bytes) break;
            total -= b->bytes;
            freed += b->bytes;
            buffers_.erase(std::remove(buffers_.begin(), buffers_.end(), b), buffers_.end());
            destroy_buffer(b);
            delete b;
        }
        return freed;
    }
    bool take_critical_pressure() override { return false; }

private:
    using Clock = std::chrono::steady_clock;

    struct HostPage { std::unique_ptr<Buffer> buffer; size_t used = 0; };
    struct HostSlice { Buffer* buffer = nullptr; size_t offset = 0; };

    bool host_slice(size_t bytes, HostSlice& slice, std::string& error) {
        const size_t alignment = size_t(std::max<VkDeviceSize>(256,
            std::max(properties_.limits.minStorageBufferOffsetAlignment, properties_.limits.nonCoherentAtomSize)));
        if (bytes > SIZE_MAX - alignment) { error = "Vulkan host slice size overflow"; return false; }
        const size_t capacity = (bytes + alignment - 1) / alignment * alignment;
        HostPage* selected = nullptr;
        for (auto& page : host_pages_)
            if (page.buffer->bytes - page.used >= capacity &&
                (!selected || page.buffer->bytes < selected->buffer->bytes)) selected = &page;
        if (!selected) {
            auto buffer = std::make_unique<Buffer>();
            buffer->bytes = std::max<size_t>(256 * 1024, capacity);
            if (!create_buffer(*buffer, error, false, false, true)) return false;
            host_scratch_bytes_ += buffer->bytes;
            host_pages_.push_back({std::move(buffer), 0});
            selected = &host_pages_.back();
        }
        slice = {selected->buffer.get(), selected->used};
        selected->used += capacity;
        pending_host_bytes_ += capacity;
        return true;
    }

    bool prepare_batch(std::string& error) {
        if (!queue_error_.empty()) { error = queue_error_; return false; }
        // Bound recording even for callers that never explicitly flush. One
        // oversized image is allowed, as on the previous staging-buffer path.
        if (pending_ops_ >= 128 || pending_host_bytes_ >= size_t(128)*1024*1024)
            return flush_batch(error);
        return true;
    }

    void complete_batch_resources() {
        {
            std::lock_guard<std::mutex> lock(buffers_mutex_);
            for (Buffer* b : queued_buffers_) b->queued = false;
            queued_buffers_.clear();
            auto it = buffers_.begin();
            while (it != buffers_.end()) {
                Buffer* b = *it;
                if (b->persistent && b->refs == 0) {
                    destroy_buffer(b); delete b; it = buffers_.erase(it);
                } else ++it;
            }
        }
        for (auto& [name, pipeline] : pipelines_) { (void)name; pipeline.batch_used = 0; }
        // Retain at most 128 MiB idle host pages, or one oversized image page
        // plus a small parameter page. Never grow with the number of frames.
        std::sort(host_pages_.begin(), host_pages_.end(), [](const auto& a, const auto& b) {
            return a.buffer->bytes > b.buffer->bytes;
        });
        size_t kept = 0;
        auto it = host_pages_.begin();
        while (it != host_pages_.end()) {
            const size_t limit = std::max<size_t>(128*1024*1024,
                host_pages_.front().buffer->bytes + 256*1024);
            if (kept + it->buffer->bytes > limit) {
                host_scratch_bytes_ -= it->buffer->bytes;
                destroy_buffer(it->buffer.get()); it = host_pages_.erase(it);
            } else { kept += it->buffer->bytes; it->used = 0; ++it; }
        }
        pending_host_bytes_ = 0;
        pending_ops_ = 0;
    }

    template <typename Record>
    bool record_work(Record&& record, const char* operation, std::string& error,
                     const char* kernel, const std::vector<Buffer*>& touched) {
        if (!batch_enabled_) return submit_sync(std::forward<Record>(record), operation, error, kernel);
        if (!queue_error_.empty()) { error = queue_error_; return false; }
        if (!pending_ops_) {
            batch_begin_ = Clock::now();
            VkResult result = VK_SUCCESS;
            if (!reusable_command_) {
                VkCommandBufferAllocateInfo allocate{};
                allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
                allocate.commandPool = command_pool_; allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
                allocate.commandBufferCount = 1;
                result = vkAllocateCommandBuffers(device_, &allocate, &reusable_command_);
            } else result = vkResetCommandBuffer(reusable_command_, 0);
            if (result == VK_SUCCESS) {
                VkCommandBufferBeginInfo begin{};
                begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
                begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                result = vkBeginCommandBuffer(reusable_command_, &begin);
            }
            if (result != VK_SUCCESS) { queue_error_ = error = vk_error("Vulkan begin batch", result); return false; }
            if (timestamp_pool_) {
                vkCmdResetQueryPool(reusable_command_, timestamp_pool_, 0, 2);
                vkCmdWriteTimestamp(reusable_command_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamp_pool_, 0);
            }
        }
        {
            std::lock_guard<std::mutex> lock(buffers_mutex_);
            for (Buffer* b : touched) if (b && !b->queued) {
                b->queued = true; queued_buffers_.push_back(b);
            }
        }
        record(reusable_command_);
        ++pending_ops_; ++recorded_ops_;
        return true;
    }

    bool flush_batch(std::string& error) {
        if (!queue_error_.empty()) { error = queue_error_; return false; }
        if (!pending_ops_) {
            // A rejected shader/descriptor setup may have reserved host slices
            // without recording work. Empty flush must reclaim them as well.
            if (pending_host_bytes_ || !queued_buffers_.empty()) complete_batch_resources();
            return true;
        }
        if (timestamp_pool_)
            vkCmdWriteTimestamp(reusable_command_, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamp_pool_, 1);
        VkResult result = vkEndCommandBuffer(reusable_command_);
        const auto before_submit = Clock::now();
        if (result == VK_SUCCESS) {
            VkSubmitInfo submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.commandBufferCount = 1; submit.pCommandBuffers = &reusable_command_;
            result = vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE);
            if (result == VK_SUCCESS) ++submissions_;
        }
        const auto before_wait = Clock::now();
        if (result == VK_SUCCESS) result = vkQueueWaitIdle(queue_);
        const auto completed = Clock::now();
        if (result != VK_SUCCESS) { queue_error_ = error = vk_error("Vulkan flush batch", result); return false; }
        double gpu_ms = 0;
        if (timestamp_pool_) {
            uint64_t ticks[2]{};
            result = vkGetQueryPoolResults(device_, timestamp_pool_, 0, 2, sizeof(ticks), ticks,
                sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
            if (result != VK_SUCCESS) { queue_error_ = error = vk_error("Vulkan batch timestamps", result); return false; }
            const uint64_t mask = timestamp_bits_ == 64 ? UINT64_MAX : ((uint64_t(1) << timestamp_bits_) - 1);
            gpu_ms = double((ticks[1]-ticks[0]) & mask)*properties_.limits.timestampPeriod*1e-6;
            std::lock_guard<std::mutex> lock(profile_log_mutex());
            profile_ << reinterpret_cast<uintptr_t>(this) << ',' << ++profile_sequence_ << ','
                << profile_frame_.load() << ",Vulkan batch,," << std::fixed << std::setprecision(6)
                << std::chrono::duration<double,std::milli>(before_submit-batch_begin_).count() << ','
                << std::chrono::duration<double,std::milli>(before_wait-before_submit).count() << ','
                << std::chrono::duration<double,std::milli>(completed-before_wait).count() << ',' << gpu_ms << ','
                << std::chrono::duration<double,std::milli>(completed-batch_begin_).count() << '\n';
            profile_.flush();
        }
        complete_batch_resources();
        return true;
    }

    void profile_host_copy(const char* operation, Clock::time_point start) {
        if (!timestamp_pool_) return;
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        std::lock_guard<std::mutex> profile_lock(profile_log_mutex());
        profile_ << reinterpret_cast<uintptr_t>(this) << ',' << ++profile_sequence_ << ','
                 << profile_frame_.load() << ',' << operation << ",," << std::fixed
                 << std::setprecision(6) << ms << ",0,0,0," << ms << '\n';
        profile_.flush();
    }

    Clock::time_point diagnostic_start() const {
        return transfer_timings_ ? Clock::now() : Clock::time_point{};
    }

    void transfer_timing(const char* operation, size_t bytes, Clock::time_point start) const {
        if (!transfer_timings_) return;
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        // Staging is owned by this backend, outside the existing compute-pool
        // ledger. Record its actual allocations separately rather than making
        // that public ledger silently double-count host and device storage.
        std::fprintf(stderr,
            "{\"vulkan_transfer\":\"%s\",\"bytes\":%zu,\"elapsed_ms\":%.6f,"
            "\"upload_staging_bytes\":%llu,\"read_staging_bytes\":%llu}\n",
            operation, bytes, ms,
            static_cast<unsigned long long>(upload_staging_.allocation_bytes),
            static_cast<unsigned long long>(read_staging_.allocation_bytes));
    }

    // Caller holds dispatch_mutex_: one queue and command pool, and synchronous
    // completion before any staging allocation or pooled buffer can be reused.
    template <typename Record>
    bool submit_sync(Record&& record, const char* operation, std::string& error,
                     const char* kernel = "") {
        ++recorded_ops_;
        const auto profile_begin = timestamp_pool_ ? Clock::now() : Clock::time_point{};
        double record_ms = 0.0, submit_ms = 0.0, wait_ms = 0.0;
        VkCommandBufferAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate_info.commandPool = command_pool_;
        allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate_info.commandBufferCount = 1;
        VkCommandBuffer command = reuse_dispatch_ ? reusable_command_ : VK_NULL_HANDLE;
        VkResult result = command ? vkResetCommandBuffer(command, 0)
                                 : vkAllocateCommandBuffers(device_, &allocate_info, &command);
        if (result == VK_SUCCESS && reuse_dispatch_) reusable_command_ = command;
        if (result == VK_SUCCESS) {
            VkCommandBufferBeginInfo begin{};
            begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            result = vkBeginCommandBuffer(command, &begin);
            if (result == VK_SUCCESS) {
                if (timestamp_pool_) {
                    vkCmdResetQueryPool(command, timestamp_pool_, 0, 2);
                    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamp_pool_, 0);
                }
                record(command);
                if (timestamp_pool_)
                    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamp_pool_, 1);
                result = vkEndCommandBuffer(command);
            }
            if (result == VK_SUCCESS) {
                VkSubmitInfo submit{};
                submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                submit.commandBufferCount = 1;
                submit.pCommandBuffers = &command;
                auto before_submit = timestamp_pool_ ? Clock::now() : Clock::time_point{};
                if (timestamp_pool_) record_ms = std::chrono::duration<double, std::milli>(before_submit - profile_begin).count();
                result = vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE);
                if (result == VK_SUCCESS) ++submissions_;
                auto before_wait = timestamp_pool_ ? Clock::now() : Clock::time_point{};
                if (timestamp_pool_) submit_ms = std::chrono::duration<double, std::milli>(before_wait - before_submit).count();
                if (result == VK_SUCCESS) result = vkQueueWaitIdle(queue_);
                if (timestamp_pool_) wait_ms = std::chrono::duration<double, std::milli>(Clock::now() - before_wait).count();
            }
            if (!reuse_dispatch_) vkFreeCommandBuffers(device_, command_pool_, 1, &command);
        }
        if (result != VK_SUCCESS) { error = vk_error(operation, result); return false; }
        if (timestamp_pool_) {
            uint64_t ticks[2]{};
            result = vkGetQueryPoolResults(device_, timestamp_pool_, 0, 2, sizeof(ticks), ticks,
                                           sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
            if (result != VK_SUCCESS) { error = vk_error("vkGetQueryPoolResults", result); return false; }
            const uint64_t mask = timestamp_bits_ == 64 ? UINT64_MAX : ((uint64_t(1) << timestamp_bits_) - 1);
            const double gpu_ms = double((ticks[1] - ticks[0]) & mask) * properties_.limits.timestampPeriod * 1e-6;
            const double scope_ms = std::chrono::duration<double, std::milli>(Clock::now() - profile_begin).count();
            std::lock_guard<std::mutex> profile_lock(profile_log_mutex());
            profile_ << reinterpret_cast<uintptr_t>(this) << ',' << ++profile_sequence_ << ','
                     << profile_frame_.load() << ',' << operation << ',' << kernel << ',' << std::fixed
                     << std::setprecision(6) << record_ms << ',' << submit_ms << ',' << wait_ms << ','
                     << gpu_ms << ',' << scope_ms << '\n';
            profile_.flush(); // Diagnostic mode only; never used for production timing conclusions.
        }
        return true;
    }

    static void device_barrier(VkCommandBuffer command, VkPipelineStageFlags destination_stage,
                               VkAccessFlags destination_access) {
        VkMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.dstAccessMask = destination_access;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, destination_stage,
                             0, 1, &barrier, 0, nullptr, 0, nullptr);
    }

    static void transfer_written(VkCommandBuffer command) {
        VkMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    }

    bool ensure_staging(Buffer& staging, size_t bytes, bool readback, std::string& error) {
        if (staging.handle && staging.bytes >= bytes) return true;
        Buffer replacement;
        replacement.bytes = bytes;
        if (!create_buffer(replacement, error, true, readback)) return false;
        destroy_buffer(&staging);
        staging = replacement;
        return true;
    }

    bool mapped_range(const Buffer& staging, size_t bytes, bool flush, std::string& error) {
        if (staging.memory_flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) return true;
        // The entire allocation is mapped at offset zero. Extend the range to
        // nonCoherentAtomSize, or to the allocation end (the allowed exception
        // to the size multiple). This also covers allocations shorter than one
        // atom without flushing or invalidating unmapped memory.
        const VkDeviceSize atom = properties_.limits.nonCoherentAtomSize;
        VkDeviceSize size = VkDeviceSize(bytes);
        const VkDeviceSize remainder = size % atom;
        if (remainder) size += std::min(atom - remainder, staging.allocation_bytes - size);
        VkMappedMemoryRange range{};
        range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        range.memory = staging.memory;
        range.offset = 0;
        range.size = size;
        const VkResult result = flush ? vkFlushMappedMemoryRanges(device_, 1, &range)
                                      : vkInvalidateMappedMemoryRanges(device_, 1, &range);
        if (result != VK_SUCCESS) {
            error = vk_error(flush ? "vkFlushMappedMemoryRanges" : "vkInvalidateMappedMemoryRanges", result);
            return false;
        }
        return true;
    }

    BufferRef upload_bytes(const void* data, size_t bytes, bool persistent, std::string& error) {
        if (!data) { error = "Vulkan upload data is null"; return {}; }
        return upload_data(data, nullptr, bytes, persistent, error);
    }

    BufferRef upload_narrowed(const double* data, size_t count, bool persistent, std::string& error) {
        if (!data) { error = "Vulkan f32 upload data is null"; return {}; }
        if (count > std::numeric_limits<size_t>::max() / sizeof(float)) {
            error = "Vulkan upload count overflows byte size"; return {};
        }
        return upload_data(nullptr, data, count * sizeof(float), persistent, error);
    }

    BufferRef upload_data(const void* raw, const double* narrow, size_t bytes,
                          bool persistent, std::string& error) {
        if (bytes % 4) { error = "Vulkan upload size must be 4-byte aligned"; return {}; }
        BufferRef out = allocate(bytes, persistent, error);
        if (!out || !upload_to_buffer(out.get(), raw, narrow, bytes, error)) return {};
        return out;
    }

    bool upload_to_buffer(Buffer* dst, const void* raw, const double* narrow,
                          size_t bytes, std::string& error) {
        const auto start = diagnostic_start();
        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        if (!prepare_batch(error)) return false;
        if (batch_enabled_) {
            HostSlice slice;
            if (!host_slice(bytes, slice, error)) return false;
            const auto copied = timestamp_pool_ ? Clock::now() : Clock::time_point{};
            void* destination = static_cast<char*>(slice.buffer->mapped) + slice.offset;
            if (narrow) {
                float* dst = static_cast<float*>(destination);
                for (size_t i=0; i<bytes/sizeof(float); ++i) dst[i] = float(narrow[i]);
            } else copy_frame_bytes(destination, raw, bytes);
            profile_host_copy("Vulkan upload CPU copy", copied);
            if (!mapped_range(*slice.buffer, slice.offset+bytes, true, error)) return false;
            if (!record_work([&](VkCommandBuffer command) {
                device_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
                VkBufferMemoryBarrier host{};
                host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
                host.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
                host.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                host.buffer = slice.buffer->handle;
                host.offset = VkDeviceSize(slice.offset); host.size = VkDeviceSize(bytes);
                vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                    0,0,nullptr,1,&host,0,nullptr);
                VkBufferCopy range{VkDeviceSize(slice.offset),0,VkDeviceSize(bytes)};
                vkCmdCopyBuffer(command,slice.buffer->handle,dst->handle,1,&range);
                transfer_written(command);
            },"Vulkan upload",error,"",{dst})) return false;
            transfer_timing("upload",bytes,start);
            return true;
        }
        if (!ensure_staging(upload_staging_, bytes, false, error)) return false;
        const auto copied = timestamp_pool_ ? Clock::now() : Clock::time_point{};
        if (narrow) {
            float* dst = static_cast<float*>(upload_staging_.mapped);
            for (size_t i = 0; i < bytes / sizeof(float); ++i) dst[i] = float(narrow[i]);
        } else {
            copy_frame_bytes(upload_staging_.mapped, raw, bytes);
        }
        profile_host_copy("Vulkan upload CPU copy", copied);
        if (!mapped_range(upload_staging_, bytes, true, error)) return false;
        if (!submit_sync([&](VkCommandBuffer command) {
                device_barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
                VkBufferMemoryBarrier host{};
                host.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
                host.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
                host.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                host.buffer = upload_staging_.handle;
                host.offset = 0;
                host.size = VkDeviceSize(bytes);
                vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT,
                                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &host, 0, nullptr);
                VkBufferCopy range{0, 0, VkDeviceSize(bytes)};
                vkCmdCopyBuffer(command, upload_staging_.handle, dst->handle, 1, &range);
                transfer_written(command);
            }, "Vulkan upload", error)) return false;
        transfer_timing("upload", bytes, start);
        return true;
    }

    // Under buffers_mutex_. Keep at most two extra source/negative pairs
    // across all sessions, evicting only idle storage of a previous size.
    // If all slots are in use, the ordinary persistent allocation is freed
    // when its last reference and queued commands have both finished.
    bool reserve_preview_slot() {
        size_t slots = 0;
        auto idle = buffers_.end();
        for (auto it = buffers_.begin(); it != buffers_.end(); ++it) {
            const Buffer* b = *it;
            if (!b->preview_plane) continue;
            ++slots;
            if (!b->refs && !b->queued && idle == buffers_.end()) idle = it;
        }
        if (slots < 4) return true;
        if (idle == buffers_.end()) return false;
        destroy_buffer(*idle);
        delete *idle;
        buffers_.erase(idle);
        return true;
    }

    BufferRef allocate(size_t bytes, bool persistent, std::string& error, bool preview = false) {
        if (bytes == 0 || bytes > std::numeric_limits<VkDeviceSize>::max()) {
            error = "invalid Vulkan buffer size";
            return {};
        }
        std::lock_guard<std::mutex> lock(buffers_mutex_);
        if (!persistent) {
            Buffer* best = nullptr;
            for (Buffer* b : buffers_)
                if (!b->persistent && b->refs == 0 && b->bytes >= bytes &&
                    (!preview || b->bytes == bytes) &&
                    (!best || b->bytes < best->bytes)) best = b;
            if (best) {
                best->refs = 1;
                best->cached_plane = preview;
                ++audit_.reuses;
                audit_.reuse_bytes_requested += bytes;
                audit_.reuse_bytes_taken += best->bytes;
                if (best->bytes > audit_.reuse_max_taken) {
                    audit_.reuse_max_taken = best->bytes;
                    audit_.reuse_max_taken_for_request = bytes;
                }
                update_high_water();
                return BufferRef(this, best);
            }
        }
        if (preview && !reserve_preview_slot()) persistent = true;
        auto b = std::make_unique<Buffer>();
        b->preview_plane = preview && !persistent;
        b->cached_plane = preview;
        b->bytes = bytes;
        b->persistent = persistent;
        if (!create_buffer(*b, error)) return {};
        Buffer* raw = b.release();
        buffers_.push_back(raw);
        if (persistent) ++audit_.persistent_allocations;
        else ++audit_.allocations;
        update_high_water();
        return BufferRef(this, raw);
    }

    void update_high_water() {
        size_t live = 0;
        for (const Buffer* b : buffers_)
            if (!b->persistent && !b->cached_plane && b->refs) live += b->bytes;
        frame_high_water_ = std::max(frame_high_water_, live);
    }

    bool is_local(uint32_t heap) const {
        return (memory_properties_.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
    }

    VkDeviceSize local_allocated() const {
        VkDeviceSize bytes = 0;
        for (uint32_t heap = 0; heap < memory_properties_.memoryHeapCount; ++heap)
            if (is_local(heap)) bytes += allocated_[heap].load();
        return bytes;
    }

    VkPhysicalDeviceMemoryBudgetPropertiesEXT query_budget() const {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{};
        budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
        if (use_driver_budget_) {
            VkPhysicalDeviceMemoryProperties2 props{};
            props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
            props.pNext = &budget;
            vkGetPhysicalDeviceMemoryProperties2KHR(physical_, &props);
        }
        for (uint32_t heap = 0; heap < memory_properties_.memoryHeapCount; ++heap) {
            const auto size = memory_properties_.memoryHeaps[heap].size;
            budget.heapBudget[heap] = use_driver_budget_ ? std::min(size, budget.heapBudget[heap]) : size;
            budget.heapUsage[heap] = std::max(allocated_[heap].load(), budget.heapUsage[heap]);
        }
        return budget;
    }

    static VkDeviceSize space_left(VkDeviceSize limit, VkDeviceSize used) {
        return limit > used ? limit - used : 0;
    }

    // The caller holds buffers_mutex_. Never reclaim a live or recorded
    // plane. Outstanding commands can reuse their ordered scratch normally.
    VkDeviceSize reclaim_idle_local(uint32_t heap) {
        auto best = buffers_.end();
        for (auto it = buffers_.begin(); it != buffers_.end(); ++it) {
            const auto* buffer = *it;
            if (buffer->refs || buffer->queued || buffer->persistent) continue;
            const uint32_t candidate = memory_properties_.memoryTypes[buffer->memory_type].heapIndex;
            if (!is_local(candidate) || (heap != UINT32_MAX && candidate != heap)) continue;
            if (best == buffers_.end() || (*best)->allocation_bytes < buffer->allocation_bytes) best = it;
        }
        if (best == buffers_.end()) return 0;
        const auto bytes = (*best)->allocation_bytes;
        destroy_buffer(*best);
        delete *best;
        buffers_.erase(best);
        ++budget_reclaims_;
        return bytes;
    }

    bool make_local_room(uint32_t heap, VkDeviceSize bytes, std::string& error) {
        for (;;) {
            const auto budget = query_budget();
            const auto heap_room = space_left(budget.heapBudget[heap], budget.heapUsage[heap]);
            const auto limit_room = local_limit_ ? space_left(local_limit_, local_allocated()) : UINT64_MAX;
            if (bytes <= std::min(heap_room, limit_room)) return true;
            if (!reclaim_idle_local(bytes > heap_room ? heap : UINT32_MAX)) {
                error = "Vulkan device-local memory budget exceeded: requested " +
                    std::to_string(bytes) + " bytes with " + std::to_string(std::min(heap_room, limit_room)) +
                    " bytes available";
                return false;
            }
        }
    }

    bool create_buffer(Buffer& b, std::string& error, bool staging = false, bool readback = false,
                       bool host_storage = false, bool share = false) {
        VkBufferCreateInfo create{};
#ifdef SPK_OFX_CUDA
        VkExternalMemoryBufferCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
        external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
        if (share) create.pNext = &external;
#else
        (void)share;
#endif
        create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        create.size = VkDeviceSize(b.bytes);
        create.usage = staging ? (readback ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : VK_BUFFER_USAGE_TRANSFER_SRC_BIT)
                               : (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                  VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VkResult result = vkCreateBuffer(device_, &create, nullptr, &b.handle);
        if (result != VK_SUCCESS) { error = vk_error("vkCreateBuffer", result); return false; }
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device_, b.handle, &requirements);
        uint32_t memory_index = UINT32_MAX;
        int best_score = -1;
        for (uint32_t i = 0; i < memory_properties_.memoryTypeCount; ++i) {
            const auto flags = memory_properties_.memoryTypes[i].propertyFlags;
            const auto required = (staging || host_storage) ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                                          : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
            if (!(requirements.memoryTypeBits & (1u << i)) || !(flags & required)) continue;
            // Compute planes stay on the device. Staging is chosen separately:
            // CPU readback needs cached host memory, not a CPU mapping of VRAM.
            int score = 0;
            if (staging || host_storage) {
                if (readback && (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) score += 8;
                if (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) score += 4;
                if (!(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) score += 2;
            } else if (!(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
                score += 1;
            }
            if (score > best_score) {
                memory_index = i;
                best_score = score;
            }
        }
        if (memory_index == UINT32_MAX) {
            error = staging ? "no host-visible Vulkan staging memory type" : "no device-local Vulkan compute memory type";
            destroy_buffer(&b);
            return false;
        }
        VkMemoryAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocate_info.allocationSize = requirements.size;
#ifdef SPK_OFX_CUDA
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.buffer = b.handle;
        VkExportMemoryAllocateInfo exported{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &dedicated};
        exported.handleTypes = external.handleTypes;
        if (share) allocate_info.pNext = &exported;
#endif
        allocate_info.memoryTypeIndex = memory_index;
        b.memory_type = memory_index;
        b.memory_flags = memory_properties_.memoryTypes[memory_index].propertyFlags;
        b.allocation_bytes = requirements.size;
        const auto heap = memory_properties_.memoryTypes[memory_index].heapIndex;
        // Compute allocations arrive under buffers_mutex_. Host staging
        // usually uses a different heap, but can share it on integrated GPUs.
        std::unique_lock<std::mutex> memory_lock(buffers_mutex_, std::defer_lock);
        if (staging || host_storage) memory_lock.lock();
        if (is_local(heap) && !make_local_room(heap, requirements.size, error)) {
            destroy_buffer(&b);
            return false;
        }
        result = vkAllocateMemory(device_, &allocate_info, nullptr, &b.memory);
        if (result == VK_SUCCESS) {
            allocated_[heap] += requirements.size;
            result = vkBindBufferMemory(device_, b.handle, b.memory, 0);
        }
        if (result == VK_SUCCESS && (staging || host_storage))
            result = vkMapMemory(device_, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped);
        if (result != VK_SUCCESS) {
            error = vk_error("Vulkan buffer memory", result);
            destroy_buffer(&b);
            return false;
        }
        if (transfer_timings_) {
            std::fprintf(stderr,
                "{\"vulkan_allocation\":\"%s\",\"bytes\":%zu,\"allocation_bytes\":%llu,"
                "\"memory_type\":%u,\"memory_flags\":%u,\"heap\":%u}\n",
                host_storage ? "inline_parameter" :
                    (staging ? (readback ? "read_staging" : "upload_staging") : "compute"),
                b.bytes, static_cast<unsigned long long>(b.allocation_bytes), b.memory_type,
                uint32_t(b.memory_flags), memory_properties_.memoryTypes[memory_index].heapIndex);
        }
        return true;
    }

    void destroy_buffer(Buffer* b) {
        if (b->mapped) vkUnmapMemory(device_, b->memory);
        if (b->handle) vkDestroyBuffer(device_, b->handle, nullptr);
        if (b->memory) {
            vkFreeMemory(device_, b->memory, nullptr);
            allocated_[memory_properties_.memoryTypes[b->memory_type].heapIndex] -= b->allocation_bytes;
        }
        b->mapped = nullptr;
        b->handle = VK_NULL_HANDLE;
        b->memory = VK_NULL_HANDLE;
        b->allocation_bytes = 0;
        b->memory_type = UINT32_MAX;
        b->memory_flags = 0;
    }

    ComputePipeline* get_pipeline(const KernelSpec& spec, std::string& error) {
        auto found = pipelines_.find(spec.name);
        if (found != pipelines_.end()) return &found->second;
        const std::string path = shader_dir_ + "/" + spec.name + ".spv";
        std::ifstream in(file_path(path), std::ios::binary | std::ios::ate);
        if (!in) { error = "cannot open Vulkan shader " + path; return nullptr; }
        const std::streamsize size = in.tellg();
        if (size <= 0 || size % 4) { error = "invalid SPIR-V file " + path; return nullptr; }
        std::vector<uint32_t> code(size_t(size) / 4);
        in.seekg(0);
        if (!in.read(reinterpret_cast<char*>(code.data()), size)) {
            error = "cannot read Vulkan shader " + path;
            return nullptr;
        }
        VkShaderModuleCreateInfo shader_create{};
        shader_create.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        shader_create.codeSize = size_t(size);
        shader_create.pCode = code.data();
        VkShaderModule shader = VK_NULL_HANDLE;
        VkResult result = vkCreateShaderModule(device_, &shader_create, nullptr, &shader);
        if (result != VK_SUCCESS) { error = vk_error("vkCreateShaderModule", result); return nullptr; }

        ComputePipeline p;
        std::vector<VkDescriptorSetLayoutBinding> bindings(spec.bindings);
        for (uint32_t i = 0; i < spec.bindings; ++i) {
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo desc_create{};
        desc_create.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        desc_create.bindingCount = spec.bindings;
        desc_create.pBindings = bindings.data();
        result = vkCreateDescriptorSetLayout(device_, &desc_create, nullptr, &p.descriptors);
        if (result == VK_SUCCESS) {
            VkPipelineLayoutCreateInfo layout_create{};
            layout_create.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            layout_create.setLayoutCount = 1;
            layout_create.pSetLayouts = &p.descriptors;
            result = vkCreatePipelineLayout(device_, &layout_create, nullptr, &p.layout);
        }
        if (result == VK_SUCCESS) {
            VkPipelineShaderStageCreateInfo stage{};
            stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            stage.module = shader;
            stage.pName = "main";
            // constant_id 0: SPK_FUSED_FMA. Kernels that do not declare it
            // ignore the entry (Vulkan spec, VkSpecializationMapEntry).
            const VkBool32 fused = fused_fma_ != 0;
            const VkSpecializationMapEntry entry{0, 0, sizeof(VkBool32)};
            VkSpecializationInfo special{1, &entry, sizeof fused, &fused};
            stage.pSpecializationInfo = &special;
            VkComputePipelineCreateInfo pipeline_create{};
            pipeline_create.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            pipeline_create.stage = stage;
            pipeline_create.layout = p.layout;
            result = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline_create,
                                              nullptr, &p.pipeline);
        }
        vkDestroyShaderModule(device_, shader, nullptr);
        if (result != VK_SUCCESS) {
            error = vk_error("Vulkan compute pipeline", result);
            if (p.pipeline) vkDestroyPipeline(device_, p.pipeline, nullptr);
            if (p.layout) vkDestroyPipelineLayout(device_, p.layout, nullptr);
            if (p.descriptors) vkDestroyDescriptorSetLayout(device_, p.descriptors, nullptr);
            return nullptr;
        }
        return &pipelines_.emplace(spec.name, p).first->second;
    }

    std::string shader_dir_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties_{};
    // maxStorageBufferRange, unless probe_cpu_storage_range measured more.
    VkDeviceSize storage_range_limit_ = 0;
    // -1 not yet probed, 1 fused fma, 0 unfused (accepted on a CPU device only).
    int fused_fma_ = -1;
    VkPhysicalDeviceMemoryProperties memory_properties_{};
    std::array<std::atomic<VkDeviceSize>, VK_MAX_MEMORY_HEAPS> allocated_{};
    VkDeviceSize local_limit_ = 0;
    uint64_t budget_reclaims_ = 0;
    bool use_driver_budget_ = false;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    VkCommandPool command_pool_ = VK_NULL_HANDLE;
    std::unordered_map<std::string, ComputePipeline> pipelines_;
    mutable std::mutex buffers_mutex_;
    std::mutex dispatch_mutex_;
    Buffer upload_staging_;
    Buffer read_staging_;
    std::vector<std::unique_ptr<Buffer>> inline_parameters_;
    bool inline_host_ = true;
    bool reuse_dispatch_ = true;
    VkCommandBuffer reusable_command_ = VK_NULL_HANDLE;
    bool batch_enabled_ = true;
    std::atomic<size_t> pending_ops_{0};
    std::atomic<uint64_t> submissions_{0}, recorded_ops_{0};
    std::atomic<size_t> host_scratch_bytes_{0};
    size_t pending_host_bytes_ = 0;
    Clock::time_point batch_begin_{};
    std::string queue_error_;
    std::vector<Buffer*> queued_buffers_;
    std::vector<HostPage> host_pages_;
    bool transfer_timings_ = false;
    std::shared_ptr<HostResultPool> host_results_;
    std::string profile_path_;
    std::ofstream profile_;
    VkQueryPool timestamp_pool_ = VK_NULL_HANDLE;
    uint32_t timestamp_bits_ = 0;
    uint64_t profile_sequence_ = 0;
    std::atomic<uint64_t> profile_frame_{0};
    std::vector<Buffer*> buffers_;
    PoolAudit audit_;
    size_t frame_high_water_ = 0;
#ifdef SPK_OFX_CUDA
    bool interop_ = false;
    bool prefetch_iir_ = false;
    bool tiled_fir_ = false;
    bool tiled_spectral_ = false;
    bool preview_pool_ = false;
    CudaExchange exchange_;
    Buffer shared_;
    BufferRef codes_;

    void reset_exchange() noexcept {
        vkQueueWaitIdle(queue_);
        exchange_.reset();
        destroy_buffer(&shared_);
    }
public:
    bool tiled_fir() const { return tiled_fir_; }
    bool tiled_spectral() const { return tiled_spectral_; }
    BufferRef cached_plane(size_t bytes, std::string& error) {
        // The OFX live tier fits within a 960 x 960 float RGB image.
        if (!preview_pool_ || bytes > 960u * 960u * 3u * sizeof(float))
            return alloc_persistent(bytes, error);
        return allocate(bytes, false, error, true);
    }
    Buffer* acquire(const ofx::DeviceFrame& frame, std::string& error) {
        const auto bytes = size_t(frame.width) * frame.height * 16;
        if (!interop_ || bytes > storage_range_limit_) {
            error = "Win32 external buffer unsupported or over device range";
            return nullptr;
        }
        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        if (!flush_batch(error)) return nullptr;
        if (!exchange_.current() || shared_.bytes != bytes || !shared_.handle) {
            reset_exchange();
            shared_.bytes = bytes;
            {
                std::lock_guard<std::mutex> memory_lock(buffers_mutex_);
                if (!create_buffer(shared_, error, false, false, false, true)) return nullptr;
            }
            if (!exchange_.bind(physical_, device_, queue_, queue_family_, shared_.handle,
                                shared_.memory, shared_.allocation_bytes, error)) return nullptr;
        }
        return exchange_.acquire(frame, error) ? &shared_ : nullptr;
    }
    bool present(const ofx::DeviceFrame& frame, std::string& error) {
        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        return flush_batch(error) && exchange_.release(frame, error);
    }
    void abort_transfer(const ofx::DeviceFrame& frame) noexcept {
        std::lock_guard<std::mutex> lock(dispatch_mutex_);
        std::string ignored;
        flush_batch(ignored);
        if (exchange_.current()) cuStreamSynchronize(static_cast<CUstream>(frame.stream));
        reset_exchange();
    }
    Buffer* code_table(std::string& error) {
        if (!codes_) {
            // Vulkan float division may be approximate. Use the exact host
            // RGBA16 normalization for every possible legacy code instead.
            std::vector<float> values(65536);
            for (size_t i = 0; i < values.size(); ++i) values[i] = float(i) / 65535.0f;
            codes_ = upload_persistent(values.data(), values.size() * sizeof(float), error);
        }
        return codes_.get();
    }
#endif
};

}  // namespace

Gpu* Gpu::create_vulkan(const std::string& shader_dir, std::string& error) {
    auto gpu = std::make_unique<VulkanGpu>(shader_dir);
    if (!gpu->initialize(error)) return nullptr;
    return gpu.release();
}

#ifdef SPK_OFX_CUDA
bool ofx_tiled_fir(Gpu* gpu) {
    return static_cast<VulkanGpu*>(gpu)->tiled_fir();
}
bool ofx_tiled_spectral(Gpu* gpu) {
    return static_cast<VulkanGpu*>(gpu)->tiled_spectral();
}
BufferRef ofx_cached_plane(Gpu* gpu, size_t bytes, std::string& error) {
    return static_cast<VulkanGpu*>(gpu)->cached_plane(bytes, error);
}
Buffer* acquire_ofx(Gpu* gpu, const ofx::DeviceFrame& frame, std::string& error) {
    return static_cast<VulkanGpu*>(gpu)->acquire(frame, error);
}
Buffer* ofx_code_table(Gpu* gpu, std::string& error) {
    return static_cast<VulkanGpu*>(gpu)->code_table(error);
}
bool release_ofx(Gpu* gpu, const ofx::DeviceFrame& frame, std::string& error) {
    return static_cast<VulkanGpu*>(gpu)->present(frame, error);
}
void abort_ofx(Gpu* gpu, const ofx::DeviceFrame& frame) noexcept {
    static_cast<VulkanGpu*>(gpu)->abort_transfer(frame);
}
#endif

void Gpu::release_texture_static(void* pixels) { release_host_result(pixels); }
void Gpu::release_host_result_static(void* pixels) { release_host_result(pixels); }

}  // namespace spk::gpu
#endif  // !__APPLE__
