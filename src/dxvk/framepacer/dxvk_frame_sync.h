#pragma once

#include "../util/sync/sync_signal.h"
#include <atomic>

namespace dxvk {

  class FrameSync {

  public:

    void waitRenderFinished( uint64_t frameId ) {
      if (m_waitIsActive) gpuFinished.wait(frameId-m_waitLatency); }

    bool waitRenderFinished( uint64_t frameId, DWORD timeout ) {
      if (m_waitIsActive) {
        bool res = gpuFinished.wait(frameId-m_waitLatency, timeout);
        if (!res) _INFO( frameId, " waitRenderFinished failed (timeout ", timeout, " ms)" );
        return res;
      }
      return false; 
    }

    void signalRenderFinished( uint64_t frameId ) {
      gpuFinished.signal(frameId); }

    void signalFrameFinished( uint64_t frameId ) {
      frameFinished.signal(frameId); }

    void signalAppFinished( uint64_t frameId ) {
      appFinished.signal(frameId); }

    void signalGpuStart( uint64_t frameId ) {
      gpuStart.signal(frameId); }

    void signalCpuFinished( uint64_t frameId ) {
      cpuFinished.signal(frameId); }

    sync::Fence appStarted    = { sync::Fence(0) };
    sync::Fence appFinished   = { sync::Fence(0) };
    sync::Fence cpuFinished   = { sync::Fence(0) };
    sync::Fence queueFinished = { sync::Fence(0) };
    sync::Fence gpuStart      = { sync::Fence(0) };
    sync::Fence gpuFinished   = { sync::Fence(0) };
    sync::Fence frameFinished = { sync::Fence(0) };

    std::atomic< bool > m_waitIsActive   = { true };
    int32_t m_waitLatency = { 2 };

  };


}