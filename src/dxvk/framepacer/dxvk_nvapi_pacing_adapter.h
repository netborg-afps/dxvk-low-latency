#pragma once

#include "dxvk_framepacer.h"
#include "dxvk_nvapi_fps_limit_filter.h"
#include "dxvk_nvapi_frame_id_map.h"
#include "../util/log/log.h"


namespace dxvk {

    class NvApi_PacingAdapter {
        using time_point = dxvk::high_resolution_clock::time_point;

    public:
        NvApi_PacingAdapter( FramePacer* pacer, const DxvkOptions& options ) 
        : m_pacer(pacer), m_ignorePresentMarkers(options.ignorePresentMarkers) { }

        ~NvApi_PacingAdapter() {}
    
        void sleepAndBeginFrame() {
            if (m_pacer->m_reflexMode.load(std::memory_order_relaxed) != FramePacer::CUSTOM)
              return;

            if (!m_pendingSleep.load( std::memory_order_acquire )) {
              // only sleep once before seeing a simulation marker
              uint64_t pacerId = m_mapping.getCurPacerSimulationId();
              _INFO( "sleeping for pacerId ", pacerId );
              m_pacer->sleep(
                pacerId + m_drift.load( std::memory_order_acquire ),
                m_lastEndSleep.load( std::memory_order_acquire ));
              m_pendingSleep.store( true, std::memory_order_release );
              _INFO( "sleeping for pacerId ", pacerId, " finished" );
            }

            auto t = dxvk::high_resolution_clock::now();
            m_lastEndSleep.store( t, std::memory_order_release );
        }

        void setLatencyMarker( uint64_t nvId, VkLatencyMarkerNV marker ) {
    
            if (m_pacer->m_reflexMode.load(std::memory_order_acquire) != FramePacer::CUSTOM)
              return;

            using namespace std::chrono;
            switch (marker) {

                case VK_LATENCY_MARKER_SIMULATION_START_NV: {
                    // commiting a frame start to the pacer here, which means the last sleep
                    // gets connected to the simulation marker here, and the sleep is
                    // connected to the internal pacer frames.
                    // the pacer might have different internal ids which we need to know
                    // when we perform the sleep, which is accounted for with the "drift" variable
                    _INFO( "VK_LATENCY_MARKER_SIMULATION_START_NV ", nvId );

                    auto t = m_lastEndSleep.load( std::memory_order_acquire );
                    uint64_t pacerId = m_mapping.registerNvId( nvId, t );

                    if (pacerId == NvApi_FrameIdMap::INVALID_PACER_ID) {
                        // we've seen this id already before, so ignore it
                        // some games like Hitman WOA have multiple parallel simulation threads
                        break;
                    }

                    if (unlikely( !m_pendingSleep.load( std::memory_order_acquire ) ))
                        _WARN( "Simulation marker without prior sleep. Game doesn't want to get paced? \n" );

                    _INFO( "timestamp stored for pacerId ", pacerId );
                    m_pendingSleep.store( false, std::memory_order_release );
                    break;
                }

                case VK_LATENCY_MARKER_SIMULATION_END_NV:
                    _INFO( "VK_LATENCY_MARKER_SIMULATION_END_NV ", nvId );
                    m_mapping.updateTimestamp<&NvApi_FrameIdMap::PacerFrame::simulationEnd>( nvId );
                    break;

                case VK_LATENCY_MARKER_RENDERSUBMIT_START_NV:
                    _INFO( "VK_LATENCY_MARKER_RENDERSUBMIT_START_NV ", nvId );
                    // note: this currently fails in Deadlock because the renderSubmitStart is ordered prior to simulationStart
                    m_mapping.updateTimestamp<&NvApi_FrameIdMap::PacerFrame::renderSubmitStart>( nvId );
                    break;

                case VK_LATENCY_MARKER_RENDERSUBMIT_END_NV:
                    _INFO( "VK_LATENCY_MARKER_RENDERSUBMIT_END_NV ", nvId );
                    m_mapping.updateTimestamp<&NvApi_FrameIdMap::PacerFrame::renderSubmitEnd>( nvId );
                    // Unity games have trouble to use present markers
                    if (m_ignorePresentMarkers)
                      mapToInternalPacerFrame( nvId );
                    break;

                case VK_LATENCY_MARKER_PRESENT_START_NV:
                    _INFO( "VK_LATENCY_MARKER_PRESENT_START_NV ", nvId );
                    m_mapping.updateTimestamp<&NvApi_FrameIdMap::PacerFrame::presentStart>( nvId );
                    if (!m_ignorePresentMarkers)
                      mapToInternalPacerFrame( nvId );
                    break;

                case VK_LATENCY_MARKER_PRESENT_END_NV: {
                    _INFO( "VK_LATENCY_MARKER_PRESENT_END_NV ", nvId );
                    m_mapping.updateTimestamp<&NvApi_FrameIdMap::PacerFrame::presentEnd>( nvId );

                    // Adjust the drift if we find out the application didn't actually call dxgi.present
                    // which happens in Quake Champions when using teleporters or when respawning.
                    // Note we aren't processing the nvId here because this game doesn't correctly track ids.
                    // Simulation start and present start marker ids seem to be correct during gameplay.
                    uint64_t internalPacerId = m_pacer->getCurAppId();
                    if (!m_ignorePresentMarkers && m_lastInternalPacerId && internalPacerId != m_lastInternalPacerId+1)
                        --m_drift;
                    break;
                }
                default:
                    _INFO( "unhandled VK_LATENCY_MARKER ", marker, " for nv-id ", nvId );
                    break;
            }
        }

        void setLatencySleepMode( bool lowLatencyEnable, bool lowLatencyBoost, uint32_t minIntervalUs) {
          m_enabled.store( lowLatencyEnable, std::memory_order_release );
          
          FramePacer::ReflexMode mode = lowLatencyEnable ? FramePacer::CUSTOM : FramePacer::OFF;          
          m_pacer->m_reflexMode.store( mode, std::memory_order_release );
          _INFO( "Set Reflex mode to ", mode );
          
          // games (UE5!) seem to spam garbage which we need to filter
          m_fpsLimitFilter.push(minIntervalUs);
          uint32_t minInterval = m_fpsLimitFilter.getMinInterval();
          m_pacer->setFpsLimit(minInterval);
        }

    private:

        void mapToInternalPacerFrame( uint64_t nvId ) {
            FramePacer::FrameInfo frameInfo = m_mapping.getFrameInfo( nvId );
            uint64_t& pacerId = frameInfo.externalId;
            if (pacerId != NvApi_FrameIdMap::INVALID_PACER_ID) {
                auto [drift, internalPacerId] = m_pacer->registerExternalId( pacerId, frameInfo );
                m_lastInternalPacerId = internalPacerId;
                _INFO( " present resolve: \n",
                       "   pacerId = ", pacerId, "\n",
                       "   drift = ", drift, " \n",
                       "   projected cpuId = ", pacerId + drift
                );
                if (drift != std::numeric_limits<int64_t>::max())
                    m_drift.store( drift, std::memory_order_release );
            }
        }
    
        FramePacer* m_pacer;

        std::atomic<bool> m_pendingSleep = { false };
        std::atomic<time_point> m_lastEndSleep = { };

        std::atomic<int64_t> m_drift = { 0 };
        uint64_t m_lastInternalPacerId = { 0 };
        
        NvApi_FrameIdMap m_mapping;
        NvApi_FpsLimitFilter m_fpsLimitFilter;

        std::atomic< bool > m_enabled = { false };
        const bool m_ignorePresentMarkers;

    };

}
