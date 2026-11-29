#include "ee_host_audio.h"

#include "mips/pcm_output.h"
#include "mips/pcm_queue.h"
#include "iop_hw.h"

#include <cstdio>

namespace ee
{
struct c_ee_host_audio::s_impl
{
    // 85 ms capacity, 43 ms startup/recovery target at 48 kHz.
    mips::c_pcm_queue<4096u, 2048u> m_queue;
    iop::c_hw* m_hardware = nullptr;
    mips::c_pcm_output m_output;
    bool m_profile_enabled = false;
    iop::s_audio_profile_counter m_callback_profile{};
    bool m_ready = false;
    bool m_paused = false;
    uint32_t m_paused_depth = 0u;

    static void sink(void* user, const int16_t* pcm, uint32_t frames)
    {
        static_cast<s_impl*>(user)->m_queue.push(pcm, frames);
    }

    static void read_pcm(void* user, int16_t* samples, uint32_t frames)
    {
        auto* impl = static_cast<s_impl*>(user);
        iop::c_audio_profile_scope profile(impl->m_profile_enabled,
            impl->m_callback_profile);
        impl->m_queue.pop(samples, frames);
    }
};

c_ee_host_audio::c_ee_host_audio() = default;

c_ee_host_audio::~c_ee_host_audio()
{
    shutdown();
}

void c_ee_host_audio::start(iop::c_hw* hardware, bool profile)
{
    if (m_impl != nullptr)
    {
        return;
    }
    if (hardware == nullptr)
    {
        m_status = "no_iop";
        return;
    }
    m_impl = std::make_unique<s_impl>();
    m_impl->m_profile_enabled = profile;
    if (!m_impl->m_output.start(48000u, m_impl.get(), &s_impl::read_pcm))
    {
        m_status = m_impl->m_output.status();
        return;
    }
    m_impl->m_hardware = hardware;
    hardware->bind_spu2_pcm_sink(m_impl.get(), &s_impl::sink);
    m_impl->m_ready = true;
    m_status = "ready";
}

void c_ee_host_audio::pause()
{
    if (m_impl != nullptr && m_impl->m_ready && !m_impl->m_paused)
    {
        m_impl->m_hardware->bind_spu2_pcm_sink(nullptr, nullptr);
        // The raylib stream control synchronizes with the mixing thread.
        // No queue storage is touched until any in-flight callback finishes.
        m_impl->m_output.pause();
        m_impl->m_paused = true;
        m_impl->m_paused_depth = m_impl->m_queue.stats().depth;
        m_impl->m_queue.discard_pending();
    }
}

void c_ee_host_audio::resume()
{
    if (m_impl != nullptr && m_impl->m_ready && m_impl->m_paused)
    {
        m_impl->m_hardware->bind_spu2_pcm_sink(m_impl.get(), &s_impl::sink);
        m_impl->m_output.resume();
        m_impl->m_paused = false;
    }
}

void c_ee_host_audio::shutdown()
{
    if (m_impl != nullptr && m_impl->m_ready)
    {
        pause();
        m_impl->m_output.shutdown();
        m_impl->m_ready = false;
    }
}

void c_ee_host_audio::report() const
{
    // Caller has shut down the device, so all queue counters are quiescent.
    if (m_impl != nullptr && m_impl->m_profile_enabled)
    {
        m_impl->m_callback_profile.report("host_pcm_callback");
    }
    const mips::s_pcm_queue_stats stats = m_impl != nullptr
        ? m_impl->m_queue.stats() : mips::s_pcm_queue_stats{};
    std::printf(
        "IOP host audio: status=%s produced=%llu queued=%llu consumed=%llu "
        "dropped=%llu underrun=%llu discarded=%llu callbacks=%llu depth=%u "
        "max_depth=%u shutdown_depth=%u prebuffer_silence=%llu rebuffer_events=%llu "
        "prebuffer_target=2048 stream_rate=48000 stream_channels=2 "
        "stream_bits=16 device_rate=%u device_channels=%u\n",
        m_status,
        static_cast<unsigned long long>(stats.produced),
        static_cast<unsigned long long>(stats.queued),
        static_cast<unsigned long long>(stats.consumed),
        static_cast<unsigned long long>(stats.dropped),
        static_cast<unsigned long long>(stats.underrun),
        static_cast<unsigned long long>(stats.discarded),
        static_cast<unsigned long long>(stats.callbacks),
        stats.depth, stats.max_depth,
        m_impl != nullptr ? m_impl->m_paused_depth : 0u,
        static_cast<unsigned long long>(stats.prebuffer_silence),
        static_cast<unsigned long long>(stats.rebuffer_events),
        m_impl != nullptr ? m_impl->m_output.device_rate() : 0u,
        m_impl != nullptr ? m_impl->m_output.device_channels() : 0u);
}
}
