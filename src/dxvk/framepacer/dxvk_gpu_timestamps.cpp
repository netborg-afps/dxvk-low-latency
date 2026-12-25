#include "dxvk_gpu_timestamps.h"
#include "../dxvk_device.h"

namespace dxvk {

  GpuTimestamps::GpuTimestamps( DxvkDevice* device ) 
  : m_device(device),
    m_enabled(m_device->features().khrCalibratedTimestamps || m_device->features().extCalibratedTimestamps) {
    if (m_enabled) {
      initVulkanObjects();
    }
  }  


  PacerQueryPool* GpuTimestamps::allocQueryPoolTopOfPipe() {

    auto vk_procs = m_device->vkd();
    PacerQueryPool* res = m_queryPoolsTopOfPipe.alloc();
    // top of pipe seemingly cannot be reset reliably inside command buffer
    vk_procs->vkResetQueryPool( m_device->handle(), res->pool, 0, 1);
    return res;

  }


  void GpuTimestamps::initVulkanObjects() {
    
    auto vk_procs = m_device->vkd();
    VkDevice device = m_device->handle();
    
    VkQueryPoolCreateInfo queryPoolInfo = {};
    queryPoolInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    queryPoolInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    queryPoolInfo.queryCount = 1;

    // query pools for submit-start

    PacerQueryPool* queryPools = m_queryPoolsTopOfPipe.getDataUnsafe();
    for (int i=0; i<256; ++i) {
        VkResult res = vk_procs->vkCreateQueryPool(device, &queryPoolInfo, nullptr, &queryPools[i].pool);

        if (res != VK_SUCCESS) {
            Logger::err("FramePacer: Failed to create submit query pool");
            exit(-1);
        }
    }

    // query pools for submit-end

    queryPools = m_queryPoolsBottomOfPipe.getDataUnsafe();
    for (int i=0; i<256; ++i) {
        VkResult res = vk_procs->vkCreateQueryPool(device, &queryPoolInfo, nullptr, &queryPools[i].pool);

        if (res != VK_SUCCESS) {
            Logger::err("FramePacer: Failed to create submit query pool");
            exit(-1);
        }
    }

    // command pool

    VkCommandPoolCreateInfo commandPoolInfo = {};
    commandPoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    commandPoolInfo.queueFamilyIndex = m_device->adapter()->getGraphicsQueueFamilyIndex();

    if (vk_procs->vkCreateCommandPool(device, &commandPoolInfo, nullptr, &m_commandPool) != VK_SUCCESS) {
        Logger::err("FramePacer: Failed to create command pool");
        exit(-1);
    }

    VkCommandBufferAllocateInfo allocInfo = {};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = m_commandPool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    
    VkCommandBufferBeginInfo beginInfo = {};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = 0;

    // command buffers for submit-start

    queryPools = m_queryPoolsTopOfPipe.getDataUnsafe();

    for (int i=0; i<256; ++i) {
        VkResult res = vk_procs->vkAllocateCommandBuffers(
            device, &allocInfo, &queryPools[i].buffer);

        if (res != VK_SUCCESS) {
            Logger::err("FramePacer: Failed to create submit query pool");
            exit(-1);
        }

        vk_procs->vkBeginCommandBuffer(queryPools[i].buffer, &beginInfo);
        // we couldn't bake the reset in like that for the beginning timestamp
        // because we would get validation error messages that we tried to access a pool
        // that wasn't reset. wondering though why this is working for the other one
//                vk_procs->vkCmdResetQueryPool(queryPools[i].buffer, queryPools[i].pool, 0, 1);
        vk_procs->vkCmdWriteTimestamp2(queryPools[i].buffer,
        VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
        queryPools[i].pool, 0);
        vk_procs->vkEndCommandBuffer(queryPools[i].buffer);
    }

    // command buffers for submit-end

    queryPools = m_queryPoolsBottomOfPipe.getDataUnsafe();

    for (int i=0; i<256; ++i) {
        VkResult res = vk_procs->vkAllocateCommandBuffers(
            device, &allocInfo, &queryPools[i].buffer);

        if (res != VK_SUCCESS) {
            Logger::err("FramePacer: Failed to create submit query pool");
            exit(-1);
        }

        vk_procs->vkBeginCommandBuffer(queryPools[i].buffer, &beginInfo);
        vk_procs->vkCmdResetQueryPool(queryPools[i].buffer, queryPools[i].pool, 0, 1);
        vk_procs->vkCmdWriteTimestamp2(queryPools[i].buffer,
        VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
        queryPools[i].pool, 0);
        vk_procs->vkEndCommandBuffer(queryPools[i].buffer);
    }
  }
  
  void GpuTimestamps::destroyVulkanObjects() {

    auto vk_procs = m_device->vkd();
    VkDevice device = m_device->handle();

    PacerQueryPool* queryPools = m_queryPoolsTopOfPipe.getDataUnsafe();
    for (int i=0; i<256; ++i) {
        vk_procs->vkFreeCommandBuffers(device, m_commandPool, 1, &queryPools[i].buffer);
    }

    queryPools = m_queryPoolsBottomOfPipe.getDataUnsafe();
    for (int i=0; i<256; ++i) {
        vk_procs->vkFreeCommandBuffers(device, m_commandPool, 1, &queryPools[i].buffer);
    }

    vk_procs->vkDestroyCommandPool(device, m_commandPool, nullptr);

    queryPools = m_queryPoolsTopOfPipe.getDataUnsafe();
    for (int i=0; i<256; ++i) {
        vk_procs->vkDestroyQueryPool(device, queryPools[i].pool, nullptr );
    }

    queryPools = m_queryPoolsBottomOfPipe.getDataUnsafe();
    for (int i=0; i<256; ++i) {
        vk_procs->vkDestroyQueryPool(device, queryPools[i].pool, nullptr );
    }

  }

}
  
