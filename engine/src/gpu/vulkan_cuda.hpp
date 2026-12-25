#pragma once

#include "spektrafilm/spk_ofx_transfer.hpp"
#include <volk.h>
#include <cuda.h>

namespace spk::gpu {

// One exportable allocation per serialized engine, independent of the
// number of clips. The allocation belongs to VulkanGpu's memory budget.
class CudaExchange {
public:
    CudaExchange() = default;
    CudaExchange(const CudaExchange&) = delete;
    CudaExchange& operator=(const CudaExchange&) = delete;
    ~CudaExchange();

    static bool supports(VkPhysicalDevice physical);
    bool bind(VkPhysicalDevice physical, VkDevice device, VkQueue queue, uint32_t family,
              VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize allocation, std::string& error);
    bool acquire(const ofx::DeviceFrame&, std::string&);
    bool release(const ofx::DeviceFrame&, std::string&);
    bool current() const;
    void reset() noexcept;

private:
    bool submit(bool to_cuda, std::string&);
    bool transfer(const ofx::DeviceFrame&, bool to_cuda, std::string&);

    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer commands_[2]{};
    VkSemaphore semaphores_[2]{};
    CUcontext context_ = nullptr;
    CUexternalSemaphore imports_[2]{};
    CUexternalMemory memory_ = nullptr;
    CUdeviceptr ptr_ = 0;
    CUevent copied_ = nullptr;
    bool copy_pending_ = false;
};
}
