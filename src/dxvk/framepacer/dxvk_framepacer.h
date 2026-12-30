#pragma once

#include "dxvk_framepacer_mode.h"
#include "dxvk_frame_sync.h"
#include "dxvk_frame_mapping.h"
#include "dxvk_latency_markers.h"
#include "dxvk_latency_stats.h"
#include "dxvk_jitter_stats.h"
#include "dxvk_gpu_timestamps.h"
#include "dxvk_calibrated_device_timestamps.h"
#include "dxvk_calibrated_swapchain_timestamps.h"
#include "../../util/util_time.h"
#include "../../util/sync/sync_ringbuffer_allocator.h"


namespace dxvk {

  struct DxvkOptions;
  class DxvkDevice;

  /* \brief Frame pacer interface managing the CPU - GPU synchronization.
   *
   * GPUs render frames asynchronously to the game's and dxvk's CPU-side work
   * in order to improve fps-throughput. Aligning the cpu work to chosen time-
   * points allows to tune certain characteristics of the video presentation,
   * like smoothness and latency.
   */

  class FramePacer {
    using microseconds = std::chrono::microseconds;
    using time_point   = high_resolution_clock::time_point;
  public:

    struct FrameInfo {
      uint64_t externalId;
      time_point start_t;
      NvApiMarkers nvApi;
    };

    FramePacer( DxvkDevice* device, const DxvkOptions& options, uint64_t firstFrameId );
    ~FramePacer();

    void sleepAndBeginFrame() {
      if (m_reflexMode.load( std::memory_order_acquire ))
        return;

      uint64_t frameId = m_frameSync.appFinished.value() + 1;
      LatencyMarkers* m = m_latencyMarkers.getMarkers(frameId);
      LatencyMarkers* m_prev = m_latencyMarkers.getMarkers(frameId-1);

      sleep( frameId, m_prev->start );
      m->start = high_resolution_clock::now();
    }

    void sleep( uint64_t frameId, time_point lastFrameStart ) {
      _INFO( "sleep for frameId ", frameId );
      // wait for finished rendering of a previous frame, typically the one before last
      if (m_frameSync.waitRenderFinished(frameId, 200)) {
        // potentially wait some more if the cpu gets too much ahead
        m_mode->startFrame(frameId, lastFrameStart);
      }
    }

    void notifyAppPresent() {
      uint64_t frameId = m_frameSync.appFinished.value() + 1;
      _INFO( frameId, " app present" );
      LatencyMarkers* m = m_latencyMarkers.getMarkers(frameId);
      LatencyMarkers* m_next = m_latencyMarkers.getMarkers(frameId+1);

      auto now = high_resolution_clock::now();
      m->appFinished = now;
      m_next->start = time_point {};
      m_next->gpuStart_.clear();
      m_next->isDirty = false;
      m_next->gpuProgressStart = now;
      m_frameSync.signalAppFinished( frameId );
    }

    // the frame has been displayed to the screen
    void notifyGpuPresentEnd( uint64_t presentId ) {
      notifyGpuPresentEnd(presentId, high_resolution_clock::now());
    }

    void notifyGpuPresentEnd( uint64_t presentId, time_point t ) {
      // map the presentId to the respective frameId
      uint64_t frameId = 0;
      uint64_t cpuFinished = m_frameSync.cpuFinished.value();
      uint64_t minValue = cpuFinished > 4 ? cpuFinished - 4 : 0;
      for (uint64_t cpuId = cpuFinished; cpuId > 0 && cpuId > minValue; --cpuId ) {
        const LatencyMarkers* m = m_latencyMarkers.getConstMarkers(cpuId);
        if (m->presentId == presentId) {
          frameId = cpuId;
          break;
        }
      }

      if (frameId == 0) {
        _WARN( "frameId not found for presentId ", presentId );
        return;
      }

      if (m_frameSync.frameFinished.value() >= frameId) {
        _WARN( "frame for presentId ", presentId, " arrived too late (out of order)" );
        return;
      }

      _INFO( frameId, " display present (frame complete)" );
      m_latencyMarkers.registerFrameEnd(frameId, t);
      m_mode->endFrame(frameId);
      m_frameSync.signalFrameFinished(frameId);
      trackStats(frameId);
    }

    void notifyGpuPresentEnd( uint64_t presentId, uint64_t swapchainTimestamp, VkPresentStageFlagsEXT stageFlags, VkTimeDomainKHR timeDomain, uint64_t timeDomainId, uint64_t reportTimeQpc ) {
      time_point t = high_resolution_clock::get_time_from_counter(reportTimeQpc);
      if (!reportTimeQpc) {
        m_calibratedSwapchainTimestamps.calibrate(stageFlags, timeDomain, timeDomainId);
        t = (swapchainTimestamp == 0)
          ? high_resolution_clock::now()
          : m_calibratedSwapchainTimestamps.getHostTimestamp(swapchainTimestamp);
      }
      notifyGpuPresentEnd(presentId, t);
    }

    void notifySubmit() {
      uint64_t frameId = m_frameSync.cpuFinished.value() + 1;
      LatencyMarkers* m = m_latencyMarkers.getMarkers(frameId);
      m->gpuSubmit.push_back(high_resolution_clock::now());
    }

    void notifyPresent( uint64_t presentId ) {
      // dx to vk translation is finished
      uint64_t frameId = m_frameSync.cpuFinished.value() + 1;
      _INFO( frameId, " cs present" );
      LatencyMarkers* m = m_latencyMarkers.getMarkers(frameId);
      LatencyMarkers* next = m_latencyMarkers.getMarkers(frameId+1);
      m->csFinished = high_resolution_clock::now();
      m->presentId = presentId;
      next->gpuSubmit.clear();

      m_frameSync.signalCpuFinished(frameId);
      m_latencyMarkers.m_timeline.cpuFinished.store(frameId);
    }

    void notifyQueueSubmit() {
      uint64_t frameId = m_frameSync.queueFinished.value() + 1;
      auto now = high_resolution_clock::now();
      LatencyMarkers* m = m_latencyMarkers.getMarkers(frameId);
      m->gpuQueueSubmit.push_back(now);
    }

    void notifyQueuePresent() {
      uint64_t frameId = m_frameSync.queueFinished.value() + 1;
      _INFO( frameId, " vulkan present" );
      auto now = high_resolution_clock::now();
      LatencyMarkers* m = m_latencyMarkers.getMarkers(frameId);
      LatencyMarkers* next = m_latencyMarkers.getMarkers(frameId+1);
      next->gpuQueueSubmit.clear();
      queueSubmitCheckGpuStart(frameId, m, now);
      m_frameSync.queueFinished.signal(frameId);
    }
    
    void notifyGpuExecutionStart( PacerQueryPool* topOfPipeQueryPool ) {
      uint64_t frameId = m_frameSync.gpuFinished.value() + 1;
      LatencyMarkers* m = m_latencyMarkers.getMarkers(frameId);

      if (topOfPipeQueryPool == nullptr) {
        auto now = high_resolution_clock::now();
        m->gpuStart_.push_back(now);
        m_mode->notifyQueueSubmit(frameId, now);
        queueSubmitCheckGpuStart(frameId, m, now);
        return;
      }
      
      uint64_t timestamp;
      VkResult res = getSubmitQueryPoolResult( &topOfPipeQueryPool->pool, &timestamp );
      if (unlikely(res != VK_SUCCESS)) {
        auto now = high_resolution_clock::now();
        m->gpuStart_.push_back(now);
        m_mode->notifyQueueSubmit(frameId, now);
        queueSubmitCheckGpuStart(frameId, m, now);
        m_gpuTimestamps.m_queryPoolsTopOfPipe.free(topOfPipeQueryPool);
        return;
      }
      
      auto t = m_calibratedDeviceTimestamps.getHostTimestamp(timestamp);
      m->gpuStart_.push_back(t);
      m_mode->notifyQueueSubmit(frameId, t);
      queueSubmitCheckGpuStart(frameId, m, t);
      m_gpuTimestamps.m_queryPoolsTopOfPipe.free(topOfPipeQueryPool);
    }

    void notifyGpuExecutionEnd( PacerQueryPool* bottomOfPipeQueryPool ) {
      uint64_t frameId = m_frameSync.gpuFinished.value() + 1;
      LatencyMarkers* m = m_latencyMarkers.getMarkers(frameId);

      if (bottomOfPipeQueryPool == nullptr) {
        auto now = high_resolution_clock::now();
        m->gpuReady.push_back(now);
        m_mode->notifyGpuReady(frameId, now);
        return;
      }
      
      uint64_t timestamp;
      VkResult res = getSubmitQueryPoolResult( &bottomOfPipeQueryPool->pool, &timestamp );

      if (unlikely(res != VK_SUCCESS)) {
        auto now = high_resolution_clock::now();
        m->gpuReady.push_back(now);
        m_mode->notifyGpuReady(frameId, now);
        m_gpuTimestamps.m_queryPoolsBottomOfPipe.free(bottomOfPipeQueryPool);
        return;
      }

      auto t = m_calibratedDeviceTimestamps.getHostTimestamp(timestamp);
      m->gpuReady.push_back(t);
      m_mode->notifyGpuReady(frameId, t);
      m_gpuTimestamps.m_queryPoolsBottomOfPipe.free(bottomOfPipeQueryPool);
    }

    void notifyGpuPresentBegin() {
      uint64_t frameId = m_frameSync.gpuFinished.value() + 1;
      _INFO( frameId, " gpu frame complete" );
      LatencyMarkers* m = m_latencyMarkers.getMarkers(frameId);
      LatencyMarkers* next = m_latencyMarkers.getMarkers(frameId+1);
      assert( !m->gpuReady.empty() );
      auto t = m->gpuReady.back();
      m->gpuFinished = t;
      next->gpuReady.clear();
      next->gpuReady.push_back(t);
      m_mode->notifyGpuReady(frameId+1, t);
      m_calibratedDeviceTimestamps.calibrate();

      gpuExecutionCheckGpuStart(frameId+1, next, t);
      
      m_latencyMarkers.m_timeline.gpuFinished.store(frameId);
      m_frameSync.signalRenderFinished(frameId);
      finishRender(frameId);
      m_gpuStarts[ (frameId-1) % m_gpuStarts.size() ].store(0);
    }

    void finishRender( uint64_t frameId ) {
//      Logger::info( str::format( frameId, " GPU finished" ));
      finishRenderDebugCheck(frameId);
      if (m_reflexMode.load( std::memory_order_acquire )) {
        uint64_t id = m_frameMapping.getFrameId( frameId );
        if (id == 0) {
          _WARN( frameId, " frame not tracked correctly, ignoring. Missing marker? " );
          return;
        }
      }
      LatencyMarkers* m = m_latencyMarkers.getMarkers(frameId);
      if (m->start == time_point{}) {
        _WARN( frameId, " m->start not set, skipping frame analysis \n" );
        return;
      }
      if (m->start > m->gpuFinished) {
        _WARN( frameId, " m->start > m->gpuFinished, skipping frame analysis (likely game issue with Reflex markers) \n" );
        return;
      }
      if (m->isDirty) {
        _WARN( frameId, " is dirty, skipping frame analysis \n" );
        return;
      }
      
      m_latencyAverage.push( LatencyMarkers::diff(m->gpuFinished, m->start) );
      m_mode->finishRender(frameId);
      _INFO( frameId, " finished render " );
    }
    
    void finishRenderDebugCheck( uint64_t frameId ) {
      #ifdef PACER_DEBUG
      LatencyMarkers* m = m_latencyMarkers.getMarkers(frameId);
      if (m->gpuReady.size() != m->gpuSubmit.size()+1) {
        Logger::err( str::format( "m->gpuReady.size() != m->gpuSubmit.size()+1 : ",
          m->gpuReady.size(), ", ", m->gpuSubmit.size() )); 
        while (true) {}
      }
      if (m->gpuSubmit.size() != m->gpuQueueSubmit.size()) {
        Logger::err( str::format( "m->gpuSubmit.size() != m->gpuQueueSubmit.size() ", 
          m->gpuSubmit.size(), ", ", m->gpuQueueSubmit.size() )); 
        while (true) {}
      }
      #endif
    }

    std::pair<int64_t, uint64_t> registerExternalId( uint64_t externalId, const FrameInfo& frameInfo ) {
      uint64_t cpuId = m_frameSync.appFinished.value() + 1;

      uint64_t id = m_frameMapping.getFrameId(cpuId);
      if (id && id != externalId && id != externalId-1) {
        _WARN("Application reports different external-ids mapped to the same internal id ", cpuId );
        _WARN("  new: ", externalId, ", previous: ", id );
        return std::make_pair(std::numeric_limits<int64_t>::max(), 0);
      }
      
      LatencyMarkers* m = m_latencyMarkers.getMarkers(cpuId);
      
      if (id == externalId-1) {
        _WARN("Application skipped a dxgi.present(), but is using present reflex markers ");
        id = 0;
        m->isDirty = true;
      }

      if (!id) {
        m_frameMapping.registerMapping( cpuId, externalId );
        m->start = frameInfo.start_t;
        m->nvApi = frameInfo.nvApi;
      }

      return std::make_pair(cpuId - externalId, cpuId);
    }
    
    uint64_t getCurAppId() {
      return m_frameSync.appFinished.value() + 1;
    }
    
    PacerQueryPools allocQueryPools() {
      if (!m_calibratedDeviceTimestamps.isEnabled())
        return PacerQueryPools{};
      
      switch (m_mode->m_mode) {
        case FramePacerMode::MAX_FRAME_LATENCY:
        case FramePacerMode::MIN_LATENCY: {
          // reading top of pipe timestamps in realtime isn't free although 
          // we optimized this quite a bit. A slight CPU-usage increase is still
          // present in the dxvk-queue thread.
          PacerQueryPools res;
          res.topOfPipe = nullptr;
          res.bottomOfPipe = m_gpuTimestamps.m_queryPoolsBottomOfPipe.alloc();
          return res;
        }

        default: {
          PacerQueryPools res;
          res.topOfPipe = m_gpuTimestamps.m_queryPoolsTopOfPipe.alloc();
          res.bottomOfPipe = m_gpuTimestamps.m_queryPoolsBottomOfPipe.alloc();
          return res;
        }
      }
    }

    FramePacerMode::Mode getMode() const {
      return m_mode->m_mode;
    }

    FramePacerMode* getFramePacerMode() {
      return m_mode.get();
    }

    void setTargetFrameRate( double frameRate ) {
      m_mode->setTargetFrameRate(frameRate);
    }

    void registerSwapchain( VkSwapchainKHR swapchain ) {
      m_calibratedSwapchainTimestamps.registerSwapchain( swapchain );
    }

    VkResult getSubmitQueryPoolResult( VkQueryPool* queryPool, uint64_t* timestamp );

    void setFpsLimit( uint32_t minInterval )
      { m_mode->setFpsLimit(minInterval); }

    int32_t getLatencyAverage() const
      { return m_latencyAverage.getAverage(); }

    JitterTotal getJitterStats() const
      { return m_jitterStats.getJitterTotal(); }

    const LatencyStats* getGpuBufferStats() const
      { return m_gpuBufferStats.load(); }

    const LatencyStats* getPresentStats() const
      { return m_presentationStats.load(); }

    std::atomic< bool > m_enabledGpuBufferTracking = { false };
    std::atomic< bool > m_enabledVSyncBufferTracking = { false };
    std::atomic< bool > m_enabledJitterTracking = { false };

    DxvkDevice* m_device;
    GpuTimestamps m_gpuTimestamps;
    
    enum ReflexMode : uint16_t {
      OFF = 0,
      CUSTOM = 1,
      NVIDIA = 2      
    };
    
    std::atomic< ReflexMode > m_reflexMode = { OFF };
    

  private:

    void signalGpuStart( uint64_t frameId, LatencyMarkers* m, const time_point& t ) {
      m->gpuStart = t;
      m_latencyMarkers.m_timeline.gpuStart.store(frameId);
      m_frameSync.signalGpuStart(frameId);
    }

    // todo: initially we called this on queueSubmit, can be renamed etc.
    void queueSubmitCheckGpuStart( uint64_t frameId, LatencyMarkers* m, const time_point& t ) {
      auto& gpuStart = m_gpuStarts[ frameId % m_gpuStarts.size() ];
      uint16_t val = gpuStart.fetch_or(queueSubmitBit);
      if (val == gpuReadyBit)
        signalGpuStart( frameId, m, t );
    }

    void gpuExecutionCheckGpuStart( uint64_t frameId, LatencyMarkers* m, const time_point& t ) {
      auto& gpuStart = m_gpuStarts[ frameId % m_gpuStarts.size() ];
      uint16_t val = gpuStart.fetch_or(gpuReadyBit);
      if (val == queueSubmitBit)
        signalGpuStart( frameId, m, t );
    }

    void trackStats( uint64_t frameId ) {
      using std::chrono::duration_cast;
      const LatencyMarkers* m_prev2 = m_latencyMarkers.getConstMarkers(frameId-2);
      const LatencyMarkers* m_prev = m_latencyMarkers.getConstMarkers(frameId-1);
      const LatencyMarkers* m = m_latencyMarkers.getConstMarkers(frameId);

      if (m->start == time_point{}) {
        _WARN( str::format(frameId, " m->start not set, skipping trackStats()") );
        return;
      }

      if (m_enabledJitterTracking && frameId > m_mode->getFirstFrameId()+2) {
        JitterEntry e;
        e.t = m->start;
        e.frametime  = std::abs( LatencyMarkers::diff( m->start, m_prev->start )
                               - LatencyMarkers::diff( m_prev->start, m_prev2->start ) );
        e.frametime += std::abs( LatencyMarkers::diff( m->end, m_prev->end )
                               - LatencyMarkers::diff( m_prev->end, m_prev2->end ) );
        e.frametime >>= 1;

        e.latency = std::abs( LatencyMarkers::diff( m->gpuFinished, m->start )
                            - LatencyMarkers::diff( m_prev->gpuFinished, m_prev->start ) );
        e.appLatency = std::abs( LatencyMarkers::diff( m->appFinished, m->start )
                               - LatencyMarkers::diff( m_prev->appFinished, m_prev->start ) );

        m_jitterStats.push( e );
      }

      if (m_enabledVSyncBufferTracking) {
        if (!m_presentationStats)
          m_presentationStats.store( new LatencyStats(3000) );
        m_presentationStats.load()->push( m->end, m->getPresentationLatency() );
      }

      if (m_enabledGpuBufferTracking) {
        if (!m_gpuBufferStats)
          m_gpuBufferStats.store( new LatencyStats(3000) );

        int64_t minDiff = std::numeric_limits<int64_t>::max();
        size_t i = 0;
        while (m->gpuSubmit.size() > i && m->gpuReady.size() > i) {
          int64_t diff = std::chrono::duration_cast<microseconds>(
            m->gpuReady[i] - m->gpuSubmit[i]).count();
          diff = std::max( (int64_t) 0, diff );
          minDiff = std::min( minDiff, diff );
          ++i;
        }

        if (minDiff != std::numeric_limits<int64_t>::max())
          m_gpuBufferStats.load()->push( m->end, minDiff );
      }
    }

    std::unique_ptr<FramePacerMode> m_mode;
    LatencyMarkersStorage m_latencyMarkers;
    FrameMapping m_frameMapping;
    FrameSync m_frameSync;

    std::array< std::atomic< uint16_t >, 8 > m_gpuStarts = { };
    static constexpr uint16_t queueSubmitBit = 1;
    static constexpr uint16_t gpuReadyBit    = 2;

    std::atomic<LatencyStats*> m_gpuBufferStats = { nullptr };
    std::atomic<LatencyStats*> m_presentationStats = { nullptr };
    LatencyAverage m_latencyAverage;
    JitterStats m_jitterStats;

    CalibratedSwapchainTimestamps m_calibratedSwapchainTimestamps;
    CalibratedDeviceTimestamps m_calibratedDeviceTimestamps;

  };

}
