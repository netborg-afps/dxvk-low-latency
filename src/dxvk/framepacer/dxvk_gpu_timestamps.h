#pragma once

#include "../../util/sync/sync_ringbuffer_allocator.h"
#include "../../util/util_time.h"
#include <queue>

namespace dxvk {

    class DxvkDevice;

    struct PacerQueryPool {
        VkQueryPool     pool;
        VkCommandBuffer buffer;
    };
    
    struct PacerQueryPools {
        PacerQueryPool* topOfPipe    = nullptr;
        PacerQueryPool* bottomOfPipe = nullptr;
    };

    class GpuTimestamps {
    public:
        
        GpuTimestamps( DxvkDevice* device );
        
        ~GpuTimestamps() 
          { if (m_enabled) destroyVulkanObjects(); }
        
        PacerQueryPools allocQueryPools() {
          if (!m_enabled)
            return PacerQueryPools{};
            
          PacerQueryPools res;
          res.topOfPipe = allocQueryPoolTopOfPipe();
          res.bottomOfPipe = m_queryPoolsBottomOfPipe.alloc();
          return res;
        }

        // holding the elements in a lockfree ringbuffer lets us
        // check if we truely cycle through the pools in order

        sync::RingbufferAllocator<PacerQueryPool, 256> m_queryPoolsTopOfPipe;
        sync::RingbufferAllocator<PacerQueryPool, 256> m_queryPoolsBottomOfPipe;

    private:

        void initVulkanObjects();
        void destroyVulkanObjects();
        PacerQueryPool* allocQueryPoolTopOfPipe();

        DxvkDevice* m_device;
        const bool m_enabled;
        VkCommandPool m_commandPool = { VK_NULL_HANDLE };

    };
}
