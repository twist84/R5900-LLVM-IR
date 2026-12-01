#include "ee_vu1_worker.h"
#include "ee_graphics_batch.h"
#include "ee_runtime_profile.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <utility>

#if defined(_WIN32) && defined(_MSC_VER)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace ee
{
c_ee_vu1_worker::c_ee_vu1_worker(std::unique_ptr<c_ee_vu1_aot> backend,
    bool detailed_profile)
    : m_backend(std::move(backend)),
      m_detailed_profile(detailed_profile),
      m_thread(&c_ee_vu1_worker::run, this)
{
}

c_ee_vu1_worker::~c_ee_vu1_worker()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = true;
    }
    m_changed.notify_all();
    m_thread.join();
}

bool c_ee_vu1_worker::submit(std::unique_ptr<s_ee_vu1_job>& job,
    uint64_t* submitted_ns)
{
    bool submitted = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_stopping && !m_busy && job != nullptr &&
            (job->m_path1.size() & 15u) == 0u &&
            job->m_path1.size() <= static_cast<size_t>(k_max_graphics_batch_qwc) * 16u)
        {
            m_started_ns.store(0u, std::memory_order_relaxed);
            m_finished_ns.store(0u, std::memory_order_relaxed);
            job->m_submitted_ns = clock_ns();
            if (submitted_ns != nullptr)
            {
                *submitted_ns = job->m_submitted_ns;
            }
            m_pending = std::move(job);
            m_busy = true;
            submitted = true;
        }
    }
    if (submitted)
    {
        m_changed.notify_all();
    }
    return submitted;
}

std::unique_ptr<s_ee_vu1_job> c_ee_vu1_worker::take_locked()
{
    auto result = std::move(m_finished);
    if (result != nullptr)
    {
        m_busy = false;
        m_ready.store(false, std::memory_order_relaxed);
    }
    return result;
}

std::unique_ptr<s_ee_vu1_job> c_ee_vu1_worker::try_take()
{
    if (!m_ready.load(std::memory_order_acquire))
    {
        return {};
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    return take_locked();
}

std::unique_ptr<s_ee_vu1_job> c_ee_vu1_worker::wait_take()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    m_changed.wait(lock, [this]()
    {
        return !m_busy || m_finished != nullptr;
    });
    return take_locked();
}

bool c_ee_vu1_worker::busy() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_busy;
}

void c_ee_vu1_worker::discard()
{
    (void)wait_take();
}

void c_ee_vu1_worker::write_aot_json(FILE* output) const
{
    // A report may sample while a program is active. Serialize only
    // the host-side backend counters; never publish guest state here.
    std::lock_guard<std::mutex> lock(m_backend_mutex);
    if (m_backend != nullptr)
    {
        m_backend->write_json(output);
    }
    else
    {
        std::fputs("{\"enabled\":false}", output);
    }
}

bool c_ee_vu1_worker::set_host_affinity(uint64_t mask)
{
#if defined(_WIN32) && defined(_MSC_VER)
    if (mask == 0u || static_cast<uint64_t>(static_cast<DWORD_PTR>(mask)) != mask)
    {
        return false;
    }
    const HANDLE handle = m_thread.native_handle();
    GROUP_AFFINITY actual{};
    return SetThreadAffinityMask(handle, static_cast<DWORD_PTR>(mask)) != 0u &&
        GetThreadGroupAffinity(handle, &actual) && actual.Group == 0u &&
        actual.Mask == static_cast<DWORD_PTR>(mask);
#else
    (void)mask;
    return false;
#endif
}

bool c_ee_vu1_worker::host_cpu_ticks(uint64_t& ticks)
{
#if defined(_WIN32) && defined(_MSC_VER)
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetThreadTimes(m_thread.native_handle(), &creation, &exit, &kernel, &user))
    {
        return false;
    }
    const auto value = [](const FILETIME& time)
    {
        return (static_cast<uint64_t>(time.dwHighDateTime) << 32u) | time.dwLowDateTime;
    };
    ticks = value(kernel) + value(user);
    return true;
#else
    (void)ticks;
    return false;
#endif
}

void c_ee_vu1_worker::run()
{
    c_vu1_aot_binding binding(m_backend.get());
    runtime_profile_begin(m_detailed_profile);
    for (;;)
    {
        std::unique_ptr<s_ee_vu1_job> job;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_changed.wait(lock, [this]()
            {
                return m_stopping || m_pending != nullptr;
            });
            if (m_stopping)
            {
                break;
            }
            job = std::move(m_pending);
        }

        job->m_issue = {};
        job->m_accepted = false;
        job->m_host_failed = false;
        job->m_first_accepted = false;
        job->m_batch_completed = 0u;
        job->m_extra_launches = 0u;
        job->m_failed_launch_code = 0u;
        job->m_attempted_pairs = 0u;
        {
            // The AOT backend's mutable diagnostics are worker-owned.
            // Only report serialization shares this short ownership lock.
            std::lock_guard<std::mutex> lock(m_backend_mutex);
            const auto& compiled = g_runtime_profile.m_counters[
                static_cast<size_t>(e_runtime_profile_id::vu1_compiled)];
            const auto& kick = g_runtime_profile.m_counters[
                static_cast<size_t>(e_runtime_profile_id::vu1_xgkick)];
            const auto compiled_before = compiled;
            const auto kick_before = kick;
            job->m_started_ns = clock_ns();
            m_started_ns.store(job->m_started_ns, std::memory_order_release);
            try
            {
                auto& resident = *job->m_resident;
                job->m_accepted = c_ee_vu1::run(
                    resident.m_state, resident.m_code, resident.m_data,
                    job->m_address, job->m_top, job->m_itop,
                    job->m_path1, &job->m_issue);
                job->m_first_accepted = job->m_accepted;
                job->m_attempted_pairs = job->m_issue.m_steps;
                for (uint32_t index = 0u; job->m_accepted && index < job->m_batch_count; ++index)
                {
                    const auto& step = job->m_batch_steps[index];
                    const uint32_t op = (step.m_code >> 24u) & 0x7fu;
                    if (op == 0x6cu)
                    {
                        const uint32_t first = std::min(step.m_count, 1024u - step.m_destination);
                        std::memcpy(resident.m_data.data() + step.m_destination * 16u,
                            step.m_source, first * 16u);
                        if (first < step.m_count)
                        {
                            std::memcpy(resident.m_data.data(), step.m_source + first * 4u,
                                (step.m_count - first) * 16u);
                        }
                    }
                    else if (op == 0x14u || op == 0x17u)
                    {
                        ++job->m_extra_launches;
                        job->m_failed_launch_code = step.m_code;
                        job->m_issue = {};
                        if (op == 0x17u && !resident.m_state.m_initialized)
                        {
                            job->m_accepted = false;
                        }
                        else
                        {
                            const uint32_t address = op == 0x17u ? resident.m_state.m_tpc :
                                (step.m_code & 0x7ffu) * 8u;
                            job->m_accepted = c_ee_vu1::run(
                                resident.m_state, resident.m_code, resident.m_data,
                                address, step.m_top, step.m_itop, job->m_path1, &job->m_issue);
                            job->m_attempted_pairs += job->m_issue.m_steps;
                        }
                        if (job->m_accepted)
                        {
                            job->m_failed_launch_code = 0u;
                        }
                    }
                    else if (op != 0u && op != 1u && op != 4u)
                    {
                        // The controller only supplies the explicit whitelist.
                        job->m_accepted = false;
                        job->m_host_failed = true;
                    }
                    if (job->m_accepted)
                    {
                        ++job->m_batch_completed;
                    }
                }
            }
            catch (...)
            {
                job->m_accepted = false;
                job->m_host_failed = true;
            }
            job->m_finished_ns = clock_ns();
            job->m_execution_ns = job->m_finished_ns - job->m_started_ns;
            m_finished_ns.store(job->m_finished_ns, std::memory_order_release);
            job->m_compiled_ns = compiled.m_exclusive_ns -
                compiled_before.m_exclusive_ns;
            job->m_compiled_pairs = compiled.m_work - compiled_before.m_work;
            job->m_xgkick_ns = kick.m_exclusive_ns - kick_before.m_exclusive_ns;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_finished = std::move(job);
            m_ready.store(true, std::memory_order_release);
        }
        m_changed.notify_all();
    }
}
} // namespace ee
