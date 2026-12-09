#pragma once

// Optional native ORC shared-library ABI. No LLVM SDK headers enter the
// runner (the textual emitter owns a separate namespace named llvm).
#include "ee_runtime.h"
#include "ee_dispatcher.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace ee
{
class c_ee_live_jit
{
    struct s_import
    {
        const char* m_name;
        uintptr_t m_address;
    };
    using t_create = void* (*)(unsigned, const s_import*, size_t, char*, size_t);
    using t_compile = uintptr_t (*)(void*, uint32_t, const char*, const char*, size_t, char*, size_t);
    using t_destroy = void (*)(void*);
    using t_write_training_profile = int (*)(void*, const char*, char*, size_t);
    struct s_entry
    {
        t_ee_translated_entry m_target;
        std::vector<std::pair<uint32_t, uint32_t>> m_words;
    };

#if defined(_WIN32)
    HMODULE m_library = nullptr;
#else
    void* m_library = nullptr;
#endif
    void* m_session = nullptr;
    t_compile m_compile = nullptr;
    t_destroy m_destroy = nullptr;
    t_write_training_profile m_write_training_profile = nullptr;
    bool m_training_export_attempted = false;
    using t_overlay_resolve = t_ee_translated_entry (*)(uint32_t);
    using t_overlay_owner = uint32_t (*)(uint32_t, t_ee_translated_entry);
    t_overlay_resolve m_overlay_resolve = nullptr;
    t_overlay_owner m_overlay_owner = nullptr;
    std::unordered_map<uint32_t, std::shared_ptr<s_entry>> m_entries;

    template<typename T>
    T symbol(const char* name) const
    {
#if defined(_WIN32)
        return reinterpret_cast<T>(GetProcAddress(m_library, name));
#else
        return reinterpret_cast<T>(dlsym(m_library, name));
#endif
    }

    template<typename Read>
    static bool matches(const s_entry& entry, Read&& read)
    {
        for (const auto& [pc, word] : entry.m_words)
        {
            uint32_t actual = 0;
            if (!read(pc, actual) || actual != word)
            {
                return false;
            }
        }
        return true;
    }

public:
    c_ee_live_jit() = default;
    c_ee_live_jit(const c_ee_live_jit&) = delete;
    c_ee_live_jit& operator=(const c_ee_live_jit&) = delete;
    ~c_ee_live_jit()
    {
        m_entries.clear();
        if (m_session != nullptr)
        {
            m_destroy(m_session);
        }
        if (m_library != nullptr)
        {
#if defined(_WIN32)
            FreeLibrary(m_library);
#else
            dlclose(m_library);
#endif
        }
    }

    bool open(const char* path, std::string& error, bool training = false)
    {
        if (m_library != nullptr || path == nullptr || !std::filesystem::path(path).is_absolute())
        {
            error = "invalid native ORC library path";
            return false;
        }
#if defined(_WIN32)
        m_library = LoadLibraryW(std::filesystem::path(path).c_str());
#else
        m_library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
        if (m_library == nullptr)
        {
            error = "cannot load native ORC library";
            return false;
        }
        const auto create = symbol<t_create>(training ? "ee_orc_create_training" : "ee_orc_create");
        if (training)
        {
            m_write_training_profile = symbol<t_write_training_profile>("ee_orc_write_training_profile");
            if (m_write_training_profile == nullptr)
            {
                error = "native ORC training export unavailable";
                return false;
            }
        }
        m_compile = symbol<t_compile>("ee_orc_compile");
        m_destroy = symbol<t_destroy>("ee_orc_destroy");
        if (create == nullptr || m_compile == nullptr || m_destroy == nullptr)
        {
            error = "incomplete native ORC ABI";
            return false;
        }
#define EE_BIND(name) {#name, reinterpret_cast<uintptr_t>(&ee::name)}
        const s_import imports[] =
        {
            EE_BIND(ee_mem_read8), EE_BIND(ee_mem_read16), EE_BIND(ee_mem_read32),
            EE_BIND(ee_mem_read64), EE_BIND(ee_mem_read128),
            EE_BIND(ee_mem_write8), EE_BIND(ee_mem_write16), EE_BIND(ee_mem_write32),
            EE_BIND(ee_mem_write64), EE_BIND(ee_mem_write128),
            EE_BIND(ee_mem_read128_guest), EE_BIND(ee_mem_write128_words),
            EE_BIND(ee_mem_is_quadword_fifo), EE_BIND(ee_mem_try_write128_ram),
            EE_BIND(ee_mem_read128_pair), EE_BIND(ee_mem_write128_pair),
            EE_BIND(ee_trace_guest_store), EE_BIND(ee_trace_guest_v0_write),
            EE_BIND(ee_mem_lwl), EE_BIND(ee_mem_lwr), EE_BIND(ee_mem_ldl), EE_BIND(ee_mem_ldr),
            EE_BIND(ee_mem_swl), EE_BIND(ee_mem_swr), EE_BIND(ee_mem_sdl), EE_BIND(ee_mem_sdr),
            EE_BIND(ee_raise_exception), EE_BIND(ee_exception_return),
            EE_BIND(ee_cop0_write), EE_BIND(ee_cop0_clock_sync),
            EE_BIND(ee_cop0_clock_write), EE_BIND(ee_cop0_perf_transfer),
            EE_BIND(ee_cop0_get_branch_condition), EE_BIND(ee_vu0_qmfc2),
            EE_BIND(ee_vu0_qmtc2), EE_BIND(ee_vu0_cfc2), EE_BIND(ee_vu0_ctc2),
            EE_BIND(ee_vu0_macro_fmac), EE_BIND(ee_vu0_macro_scalar),
            EE_BIND(ee_vu0_macro_indexed_memory), EE_BIND(ee_vu0_get_branch_condition)
        };
#undef EE_BIND
        char message[2048]{};
        m_session = create(0u, imports, sizeof(imports) / sizeof(imports[0]),
                           message, sizeof(message));
        error = message;
        return m_session != nullptr;
    }

    // The supervisor authenticates the private native file against the same
    // staged IR and plan. Use the existing data-dispatch ABI; never invoke
    // the overlay's whole-game dispatcher or publish unlisted targets.
    bool open_overlay(const std::filesystem::path& path, std::string& error)
    {
        if (m_library != nullptr || !path.is_absolute())
        {
            error = "invalid sparse AOT library path";
            return false;
        }
#if defined(_WIN32)
        m_library = LoadLibraryW(path.c_str());
#else
        m_library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
        if (m_library == nullptr)
        {
            error = "cannot load sparse AOT library";
            return false;
        }
        m_overlay_resolve = symbol<t_overlay_resolve>("ee_game_resolve_entry");
        m_overlay_owner = symbol<t_overlay_owner>("ee_game_resolve_owner");
        if (m_overlay_resolve == nullptr || m_overlay_owner == nullptr)
        {
            error = "incomplete sparse AOT dispatch ABI";
            return false;
        }
        return true;
    }

    bool active() const { return m_session != nullptr || m_overlay_resolve != nullptr; }

    // Caller must have stopped executing guest entries and completed all
    // pending ORC materialization. Normal and overlay sessions cannot export.
    bool write_training_profile(const char* path, std::string& error)
    {
        if (m_session == nullptr || m_write_training_profile == nullptr ||
            m_training_export_attempted || path == nullptr || *path == '\0')
        {
            error = "no unexported ORC training session";
            return false;
        }
        const std::filesystem::path output(path);
        std::error_code status_error;
        const auto status = std::filesystem::symlink_status(output, status_error);
        if (!output.is_absolute() ||
            (status_error && status_error != std::errc::no_such_file_or_directory) ||
            status.type() != std::filesystem::file_type::not_found)
        {
            error = "ORC training output must be fresh and absolute";
            return false;
        }
        m_training_export_attempted = true;
        char message[2048]{};
        const bool written = m_write_training_profile(m_session, path, message, sizeof(message)) == 1;
        error = message;
        return written;
    }

    template<typename Read>
    bool resolve(uint32_t pc, Read&& read, t_ee_translated_entry& target) const
    {
        target = nullptr;
        const auto it = m_entries.find(pc);
        if (it == m_entries.end())
        {
            return true;
        }
        if (!matches(*it->second, read))
        {
            return false;
        }
        target = it->second->m_target;
        return true;
    }

    // For a patch generation the caller independently validates original
    // dispatch ownership and supplies projected (not yet active) words.
    // Ordinary miss admission retains the same disjoint ownership checks.
    template<typename Read, typename Owned>
    bool admit(const std::filesystem::path& plan, uint32_t requested,
               Read&& read, Owned&& owned, std::string& error, bool diagnostic = false,
               const std::function<void()>& poll_host = {})
    {
        if (!active())
        {
            error = "JIT session unavailable";
            return false;
        }
        std::ifstream input(plan, std::ios::binary);
        std::string magic, name;
        uint32_t pc = 0, words = 0, blocks = 0;
        if (!(input >> magic >> pc >> words >> blocks >> name) ||
            magic != "EE_JIT_V1" || pc != requested || words == 0 ||
            words > 65536 || blocks == 0 || blocks > words)
        {
            error = "invalid JIT plan";
            return false;
        }
        char expected[32]{};
        std::snprintf(expected, sizeof(expected), "ee_fn_%08x", pc);
        if (name != expected || owned(pc) || m_entries.contains(pc))
        {
            error = "JIT entry symbol or ownership differs";
            return false;
        }
        auto entry = std::make_shared<s_entry>();
        uint32_t prior = 0;
        for (uint32_t i = 0; i < words; ++i)
        {
            uint32_t address = 0, word = 0;
            if (!(input >> address >> word) || address <= prior || (address & 3))
            {
                error = "invalid JIT instruction inventory";
                return false;
            }
            prior = address;
            entry->m_words.emplace_back(address, word);
        }
        std::vector<uint32_t> targets;
        prior = 0;
        for (uint32_t i = 0; i < blocks; ++i)
        {
            uint32_t address = 0;
            if (!(input >> address) || address <= prior || (address & 3) ||
                owned(address) || m_entries.contains(address) ||
                !std::binary_search(entry->m_words.begin(), entry->m_words.end(),
                    std::pair<uint32_t, uint32_t>{address, 0u},
                    [](const auto& a, const auto& b) { return a.first < b.first; }))
            {
                error = "invalid or overlapping JIT dispatch entry";
                return false;
            }
            prior = address;
            targets.push_back(address);
        }
        std::string trailing;
        if (input >> trailing || !std::binary_search(targets.begin(), targets.end(), pc) ||
            !matches(*entry, read))
        {
            error = "JIT plan or live code identity differs";
            return false;
        }
        std::error_code ec;
        if (m_overlay_resolve != nullptr)
        {
            entry->m_target = m_overlay_resolve(pc);
            if (entry->m_target == nullptr)
            {
                error = "sparse AOT entry missing";
                return false;
            }
            for (const uint32_t target : targets)
            {
                if (m_overlay_resolve(target) != entry->m_target ||
                    m_overlay_owner(target, entry->m_target) != pc)
                {
                    error = "sparse AOT dispatch ownership differs";
                    return false;
                }
            }
            if (!matches(*entry, read))
            {
                error = "sparse AOT live code identity differs";
                return false;
            }
        }
        else
        {
            const auto path = plan.parent_path() / "module.ll";
            const auto size = std::filesystem::file_size(path, ec);
            if (ec || size == 0 || size > 16u * 1024u * 1024u)
            {
                error = "invalid JIT IR size";
                return false;
            }
            std::ifstream source(path, std::ios::binary);
            const std::string ir((std::istreambuf_iterator<char>(source)), {});
            if (ir.size() != size)
            {
                error = "JIT IR read failed";
                return false;
            }
            char message[2048]{};
            if (diagnostic)
            {
                std::fprintf(stderr, "EE JIT materialization begin: pc=0x%08x ir_bytes=%zu words=%u blocks=%u\n",
                    pc, ir.size(), words, blocks);
                std::fflush(stderr);
            }
            const auto compile = [&]()
            {
                return m_compile(m_session, pc, name.c_str(), ir.data(), ir.size(),
                    message, sizeof(message));
            };
            uintptr_t address = 0;
            if (poll_host)
            {
                // Only ORC materialization runs on the worker. Guest
                // memory, dispatch ownership and publication remain on
                // the runner thread, after the worker has joined.
                auto future = std::async(std::launch::async, compile);
                while (future.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready)
                {
                    poll_host();
                }
                address = future.get();
            }
            else
            {
                address = compile();
            }
            if (diagnostic)
            {
                std::fprintf(stderr, "EE JIT materialization end: pc=0x%08x success=%u\n",
                    pc, address != 0u ? 1u : 0u);
                std::fflush(stderr);
            }
            if (!address || !matches(*entry, read))
            {
                error = address ? "JIT code changed during compile" : message;
                return false;
            }
            entry->m_target = reinterpret_cast<t_ee_translated_entry>(address);
        }
        for (const uint32_t target : targets)
        {
            m_entries.emplace(target, entry);
        }
        // Acknowledgement is published only after complete live-word
        // verification and successful materialization; the supervisor
        // persists the corresponding immutable discovery evidence.
        const auto accepted = plan.parent_path() / "accepted.txt";
        const auto pending = plan.parent_path() / "accepted.tmp";
        {
            std::ofstream output(pending, std::ios::binary | std::ios::trunc);
            output << pc << '\n';
            output.close();
            if (!output)
            {
                error = "cannot acknowledge JIT admission";
                return false;
            }
        }
        std::filesystem::rename(pending, accepted, ec);
        if (ec)
        {
            error = "cannot publish JIT admission: " + ec.message();
            return false;
        }
        return true;
    }
};
}
