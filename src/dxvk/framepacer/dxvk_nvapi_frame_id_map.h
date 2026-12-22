    
namespace dxvk {
    
    /*
     * Synchronization philosophy:
     * Use a buffer of sufficient size to store all marker timestamps,
     * such that well-behaving games can operate at maximum performance.
     *
     * The buffer size will act as a safety net for wild use of nv ids,
     * but there may be games out there falling through. Teared data is
     * possible in extreme cases.
     *
     * Microbenchmarks showed a setLatencyMarker call takes less than
     * 0.2 microseconds on average and almost never over 2 microseconds,
     * which makes it fulfill the role of not contributing to jitter.
     */

    class NvApi_FrameIdMap {
        using time_point = dxvk::high_resolution_clock::time_point;
        using microseconds = std::chrono::microseconds;
    public:

        struct alignas(64) PacerFrame {
            std::atomic<uint64_t> pacerId;
            std::atomic<time_point> start_t;
            std::atomic<time_point> simulationStart;
            std::atomic<time_point> simulationEnd;
            std::atomic<time_point> renderSubmitStart;
            std::atomic<time_point> renderSubmitEnd;
            std::atomic<time_point> presentStart;
            std::atomic<time_point> presentEnd;
        };

         /* Seqlock, and memory orderings based on:
            * Wait-Free Thread Synchronisation With the SeqLock - Timur Doumler - ADC 2024
            * https://www.youtube.com/watch?v=uiBMczcm69A
            * Can Seqlocks Get Along with Programming Language Memory Models? - Hans-J. Boehm
            * https://dl.acm.org/doi/epdf/10.1145/2247684.2247688
          */

        PacerFrame* getFrame( uint64_t nvId ) {
            size_t seq1, seq2;
            PacerFrame* res;

            do {
                res = nullptr;
                seq1 = m_seq.load( std::memory_order_acquire );
                for (size_t i=0; i<NUM_FRAMES; ++i) {
                    if (m_nvIds[i].load( std::memory_order_relaxed ) == nvId) {
                        res = &m_frames[i];
                        break;
                    }
                }
                std::atomic_thread_fence( std::memory_order_acquire );
                seq2 = m_seq.load( std::memory_order_relaxed );
            } while (seq1 & 1 || seq1 != seq2);

            return res;
        }

        uint64_t registerNvId( uint64_t nvId, time_point t ) {
            // we can only have one writer simultaneously
            std::lock_guard<dxvk::mutex> lock(m_nvIdsMutex);
            // check if the id really isn't registered yet
            for (size_t i=0; i<NUM_FRAMES; ++i) {
                if (m_nvIds[i].load( std::memory_order_relaxed ) == nvId)
                    return INVALID_PACER_ID;
            }

            // making seq odd: preventing reads
            size_t oldSeq = m_seq.load( std::memory_order_relaxed );
            m_seq.store( oldSeq + 1, std::memory_order_relaxed );
            std::atomic_thread_fence( std::memory_order_release );

            uint16_t index = m_curIndex++ % NUM_FRAMES;
            uint64_t pacerId = m_pacerSimulationId.load( std::memory_order_relaxed );
            m_pacerSimulationId.store( pacerId + 1, std::memory_order_release );

            m_frames[index].pacerId.store( pacerId, std::memory_order_relaxed );
            m_frames[index].start_t.store( t, std::memory_order_relaxed );
            m_frames[index].simulationStart.store( high_resolution_clock::now(), std::memory_order_relaxed );
            m_frames[index].simulationEnd.store( time_point{}, std::memory_order_relaxed );
            m_frames[index].renderSubmitStart.store( time_point{}, std::memory_order_relaxed );
            m_frames[index].renderSubmitEnd.store( time_point{}, std::memory_order_relaxed );
            m_frames[index].presentStart.store( time_point{}, std::memory_order_relaxed );
            m_frames[index].presentEnd.store( time_point{}, std::memory_order_relaxed );

            m_nvIds[index].store( nvId, std::memory_order_relaxed );

            // make seq even again: allowing reads
            m_seq.store( oldSeq + 2, std::memory_order_release );

            return pacerId;
        }


        FramePacer::FrameInfo getFrameInfo( uint64_t nvId ) {
            PacerFrame* frame = getFrame(nvId);
            if (!frame)
                return FramePacer::FrameInfo{};

            FramePacer::FrameInfo res;
            res.externalId = frame->pacerId.load( std::memory_order_relaxed );
            res.start_t = frame->start_t.load( std::memory_order_relaxed );
            res.nvApi.simulationStart = frame->simulationStart.load( std::memory_order_relaxed );
            res.nvApi.simulationEnd = frame->simulationEnd.load( std::memory_order_relaxed );
            res.nvApi.renderSubmitStart = frame->renderSubmitStart.load( std::memory_order_relaxed );
            res.nvApi.renderSubmitEnd =  frame->renderSubmitEnd.load( std::memory_order_relaxed );
            res.nvApi.presentStart = frame->presentStart.load( std::memory_order_relaxed );
            res.nvApi.presentEnd = frame->presentEnd.load( std::memory_order_relaxed );

            return res;
        }


        template <auto Timestamp>
        bool updateTimestamp( uint64_t nvId ) {
            auto now = dxvk::high_resolution_clock::now();
            PacerFrame* frame = getFrame(nvId);
            if (!frame) {
              _WARN( "frame not found for updateTimestamp" );
              return false;
            }

            time_point old = (frame->*Timestamp).load( std::memory_order_relaxed );

            // we aren't using compare-exchange here because of performance,
            // still this should give us the same data in 99.99% of cases
            if (old == time_point{} || now < old)
                (frame->*Timestamp).store( now, std::memory_order_relaxed );

            return true;
        }

        uint64_t getCurPacerSimulationId() const {
            return m_pacerSimulationId.load(std::memory_order_acquire);
        }

        constexpr static uint64_t INVALID_PACER_ID = 0;

    private:

        static constexpr size_t NUM_FRAMES = 16;

        // nv id lookup protected by a seq lock, mutex is used to serialize the writers.
        // seq lock guarantees maximum performance on reader paths

        alignas(64) dxvk::mutex m_nvIdsMutex;
        alignas(64) std::array< std::atomic<uint64_t>, NUM_FRAMES > m_nvIds = { };
        alignas(64) std::atomic< size_t > m_seq = { 0 };

        // once the pacer-frame is found for nvId, we access this data without any lock

        std::array< PacerFrame, NUM_FRAMES > m_frames = { };
        size_t m_curIndex = { 0 };
        std::atomic<uint64_t> m_pacerSimulationId = { 2 };

    };

}