// The Metal build collects every src/gpu/*.cpp. Keep the Windows SDKs
// outside that translation unit, including their preprocessor includes.
#if defined(_WIN32) && defined(SPK_OFX_CUDA)
#include "vulkan_cuda.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#include <cstring>

namespace spk::gpu {
namespace {
constexpr unsigned from_cuda = 0, to_cuda = 1;

bool check(CUresult rc, const char* operation, std::string& error) {
    if (rc == CUDA_SUCCESS) return true;
    const char* name = nullptr;
    cuGetErrorName(rc, &name);
    error = std::string(operation) + ": " + (name ? name : std::to_string(int(rc)));
    return false;
}
bool check(VkResult rc, const char* operation, std::string& error) {
    if (rc == VK_SUCCESS) return true;
    error = std::string(operation) + ": VkResult " + std::to_string(int(rc));
    return false;
}

// CUDA does not take ownership of an exported Win32 NT handle.
struct Export {
    HANDLE value = nullptr;
    ~Export() { if (value) CloseHandle(value); }
};

bool wait_for_vulkan(CUexternalSemaphore* semaphore, CUstream stream, std::string& error) {
    CUDA_EXTERNAL_SEMAPHORE_WAIT_PARAMS args{};
    return check(cuWaitExternalSemaphoresAsync(semaphore, &args, 1, stream), "CUDA wait", error);
}
}

bool CudaExchange::supports(VkPhysicalDevice physical) {
    if (!vkGetPhysicalDeviceExternalBufferPropertiesKHR ||
        !vkGetPhysicalDeviceExternalSemaphorePropertiesKHR || !vkGetPhysicalDeviceProperties2KHR) return false;
    VkPhysicalDeviceExternalBufferInfo query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
    query.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                  VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    query.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    VkExternalBufferProperties buffer{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
    vkGetPhysicalDeviceExternalBufferPropertiesKHR(physical, &query, &buffer);
    VkPhysicalDeviceExternalSemaphoreInfo sem{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
    sem.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    VkExternalSemaphoreProperties props{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    vkGetPhysicalDeviceExternalSemaphorePropertiesKHR(physical, &sem, &props);
    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(physical, &features);
    return features.shaderFloat64 &&
        (buffer.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) &&
        (props.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT);
}

bool CudaExchange::current() const {
    CUcontext active = nullptr;
    return context_ && cuCtxGetCurrent(&active) == CUDA_SUCCESS && active == context_;
}

bool CudaExchange::bind(VkPhysicalDevice physical, VkDevice device, VkQueue queue, uint32_t family,
                        VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize allocation, std::string& error) {
    CUdevice gpu;
    CUuuid uuid{};
    if (!check(cuCtxGetCurrent(&context_), "current CUDA context", error) ||
        !check(cuCtxGetDevice(&gpu), "CUDA device", error) ||
        !check(cuDeviceGetUuid(&uuid, gpu), "CUDA UUID", error)) return false;
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    vkGetPhysicalDeviceProperties2KHR(physical, &info);
    if (std::memcmp(uuid.bytes, id.deviceUUID, VK_UUID_SIZE) != 0) {
        error = "Resolve CUDA and Vulkan selected different physical devices";
        return false;
    }
    device_ = device;
    queue_ = queue;
    auto get_memory = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(
        vkGetDeviceProcAddr(device, "vkGetMemoryWin32HandleKHR"));
    auto get_semaphore = reinterpret_cast<PFN_vkGetSemaphoreWin32HandleKHR>(
        vkGetDeviceProcAddr(device, "vkGetSemaphoreWin32HandleKHR"));
    if (!get_memory || !get_semaphore) {
        error = "Vulkan Win32 handle export unavailable";
        return false;
    }
    Export mem;
    VkMemoryGetWin32HandleInfoKHR get{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
    get.memory = memory;
    get.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    if (!check(get_memory(device, &get, &mem.value), "export memory", error)) return false;
    CUDA_EXTERNAL_MEMORY_HANDLE_DESC desc{};
    desc.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32;
    desc.handle.win32.handle = mem.value;
    desc.size = allocation;
    desc.flags = CUDA_EXTERNAL_MEMORY_DEDICATED;
    if (!check(cuImportExternalMemory(&memory_, &desc), "import memory", error)) return false;
    CUDA_EXTERNAL_MEMORY_BUFFER_DESC map{};
    map.size = allocation;
    if (!check(cuExternalMemoryGetMappedBuffer(&ptr_, memory_, &map), "map memory", error) ||
        !check(cuEventCreate(&copied_, CU_EVENT_DISABLE_TIMING), "create event", error)) return false;

    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex = family;
    if (!check(vkCreateCommandPool(device, &pool, nullptr, &pool_), "create pool", error)) return false;
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = pool_;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 2;
    if (!check(vkAllocateCommandBuffers(device, &alloc, commands_), "allocate commands", error)) return false;
    for (unsigned i : {from_cuda, to_cuda}) {
        VkExportSemaphoreCreateInfo exp{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
        exp.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
        VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &exp};
        if (!check(vkCreateSemaphore(device, &create, nullptr, &semaphores_[i]), "create semaphore", error))
            return false;
        VkSemaphoreGetWin32HandleInfoKHR sh{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
        sh.semaphore = semaphores_[i];
        sh.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
        Export handle;
        if (!check(get_semaphore(device, &sh, &handle.value), "export semaphore", error)) return false;
        CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC sd{};
        sd.type = CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32;
        sd.handle.win32.handle = handle.value;
        if (!check(cuImportExternalSemaphore(&imports_[i], &sd), "import semaphore", error)) return false;

        // Queue-family ownership is separate from execution synchronization.
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if (!check(vkBeginCommandBuffer(commands_[i], &begin), "begin transfer", error)) return false;
        VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        barrier.buffer = buffer;
        barrier.size = VK_WHOLE_SIZE;
        barrier.srcQueueFamilyIndex = i == to_cuda ? family : VK_QUEUE_FAMILY_EXTERNAL;
        barrier.dstQueueFamilyIndex = i == to_cuda ? VK_QUEUE_FAMILY_EXTERNAL : family;
        const auto rw = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
        barrier.srcAccessMask = i == to_cuda ? rw : 0;
        barrier.dstAccessMask = i == to_cuda ? 0 : rw;
        vkCmdPipelineBarrier(commands_[i], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 1, &barrier, 0, nullptr);
        if (!check(vkEndCommandBuffer(commands_[i]), "end transfer", error)) return false;
    }
    return submit(true, error); // Give CUDA ownership for the first input.
}

bool CudaExchange::submit(bool outbound, std::string& error) {
    const auto stage = VkPipelineStageFlags(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands_[outbound ? to_cuda : from_cuda];
    if (outbound) {
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &semaphores_[to_cuda];
    } else {
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &semaphores_[from_cuda];
        submit.pWaitDstStageMask = &stage;
    }
    return check(vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE), "queue ownership transfer", error);
}

bool CudaExchange::transfer(const ofx::DeviceFrame& frame, bool outbound, std::string& error) {
    CUDA_MEMCPY2D copy{};
    copy.srcMemoryType = copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.WidthInBytes = size_t(frame.width) * 16;
    copy.Height = frame.height;
    // Negative stride means the lowest physical address is the top row.
    const int pitch = outbound ? frame.output_pitch : frame.input_pitch;
    const auto base = reinterpret_cast<CUdeviceptr>(outbound ? frame.output : frame.input);
    const auto low = pitch < 0 ? base - uint64_t(-int64_t(pitch)) * (frame.height - 1) : base;
    const auto host_pitch = size_t(std::abs(int64_t(pitch)));
    copy.srcDevice = outbound ? ptr_ : low;
    copy.dstDevice = outbound ? low : ptr_;
    copy.srcPitch = outbound ? copy.WidthInBytes : host_pitch;
    copy.dstPitch = outbound ? host_pitch : copy.WidthInBytes;
    return check(cuMemcpy2DAsync(&copy, static_cast<CUstream>(frame.stream)), "CUDA device copy", error);
}

bool CudaExchange::acquire(const ofx::DeviceFrame& frame, std::string& error) {
    auto stream = static_cast<CUstream>(frame.stream);
    // Later frames can arrive on different streams. Wait for our previous
    // device copy only, never synchronize unrelated work on the device.
    if (copy_pending_) {
        if (!check(cuEventSynchronize(copied_), "prior output", error)) return false;
        copy_pending_ = false;
    } else if (!wait_for_vulkan(&imports_[to_cuda], stream, error)) return false;
    if (!transfer(frame, false, error)) return false;
    CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS signal{};
    return check(cuSignalExternalSemaphoresAsync(&imports_[from_cuda], &signal, 1, stream),
                 "CUDA signal", error) && submit(false, error);
}

bool CudaExchange::release(const ofx::DeviceFrame& frame, std::string& error) {
    auto stream = static_cast<CUstream>(frame.stream);
    if (!submit(true, error) || !wait_for_vulkan(&imports_[to_cuda], stream, error) ||
        !transfer(frame, true, error) || !check(cuEventRecord(copied_, stream), "output event", error))
        return false;
    copy_pending_ = true;
    return stream || check(cuEventSynchronize(copied_), "finish synchronous output", error);
}

void CudaExchange::reset() noexcept {
    if (!device_) { context_ = nullptr; return; }
    const bool active = current();
    if (active || cuCtxPushCurrent(context_) == CUDA_SUCCESS) {
        if (copy_pending_) cuEventSynchronize(copied_);
        if (copied_) cuEventDestroy(copied_);
        if (ptr_) cuMemFree(ptr_);
        if (memory_) cuDestroyExternalMemory(memory_);
        for (auto s : imports_) if (s) cuDestroyExternalSemaphore(s);
        if (!active) { CUcontext popped; cuCtxPopCurrent(&popped); }
    }
    if (pool_) vkDestroyCommandPool(device_, pool_, nullptr);
    for (auto s : semaphores_) if (s) vkDestroySemaphore(device_, s, nullptr);
    for (unsigned i : {from_cuda, to_cuda}) { imports_[i] = nullptr; semaphores_[i] = VK_NULL_HANDLE; }
    pool_ = VK_NULL_HANDLE;
    memory_ = nullptr;
    ptr_ = 0;
    context_ = nullptr;
    copied_ = nullptr;
    copy_pending_ = false;
    device_ = VK_NULL_HANDLE;
}
CudaExchange::~CudaExchange() { reset(); }

} // namespace spk::gpu
#endif  // _WIN32 && SPK_OFX_CUDA
