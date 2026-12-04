#include "ee_vu1_aot.h"
#include "ee_vu1_ir.h"
#include "ee_runtime_profile.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <utility>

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
namespace
{
using t_load_clock = std::chrono::steady_clock;

uint64_t load_elapsed_ns(t_load_clock::time_point start)
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        t_load_clock::now() - start).count());
}

// Diagnostic identity of the on-disk binary, not an authenticity check.
bool native_file_fingerprint(const std::filesystem::path& path, uint64_t& hash)
{
    std::ifstream input(path, std::ios::binary);
    std::array<char, 16384> bytes{};
    hash = UINT64_C(14695981039346656037);
    for (; input; )
    {
        input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        const auto count = input.gcount();
        for (std::streamsize i = 0; i < count; ++i)
        {
            hash ^= static_cast<uint8_t>(bytes[static_cast<size_t>(i)]);
            hash *= UINT64_C(1099511628211);
        }
    }
    return input.eof() && !input.bad();
}

void close_library(void* library)
{
#if defined(_WIN32)
    FreeLibrary(static_cast<HMODULE>(library));
#else
    dlclose(library);
#endif
}

uint32_t word(const uint8_t* data)
{
    uint32_t value = 0u;
    std::memcpy(&value, data, sizeof(value));
    return value;
}

bool exact_match(const t_vu1_code& code, uint32_t pc,
    const std::vector<uint8_t>& program)
{
    size_t offset = 0u;
    while (offset < program.size())
    {
        const size_t count = std::min(program.size() - offset,
            code.size() - pc);
        if (std::memcmp(code.data() + pc, program.data() + offset, count) != 0)
        {
            return false;
        }
        offset += count;
        pc = 0u;
    }
    return true;
}
struct s_native_kick_context
{
    const t_vu1_code& m_data;
    std::vector<uint8_t>& m_path1;
    s_ee_vu1_issue m_issue{};
    std::vector<uint32_t>* m_memo_kicks = nullptr;
    std::vector<uint32_t>* m_replay_kicks = nullptr;
};

uint32_t native_kick(void* context, uint32_t address)
{
    auto& kick = *static_cast<s_native_kick_context*>(context);
    return c_ee_vu1::kick(kick.m_data, address, kick.m_path1, kick.m_issue) ? 1u : 0u;
}
uint32_t native_kick_shadow(void* context, uint32_t address)
{
    auto& kick = *static_cast<s_native_kick_context*>(context);
    kick.m_memo_kicks->push_back(address);
    return native_kick(context, address);
}
uint32_t native_kick_replay(void* context, uint32_t address)
{
    auto& kick = *static_cast<s_native_kick_context*>(context);
    kick.m_replay_kicks->push_back(address);
    return kick.m_memo_kicks != nullptr ? native_kick_shadow(context, address) :
        native_kick(context, address);
}
uint64_t native_efu(uint32_t index, uint32_t component, uint32_t x,
    uint32_t y, uint32_t z, uint32_t w)
{
    uint32_t value = 0u;
    uint32_t latency = 0u;
    if (!c_ee_vu1::efu({x, y, z, w}, index, component, value, latency))
    {
        return 0u;
    }
    return (static_cast<uint64_t>(latency) << 32u) | value;
}
} // namespace

c_ee_vu1_aot::c_ee_vu1_aot()
{
    const char* replay = std::getenv("PS2_VU1_REPLAY_CAPTURE");
    if (replay != nullptr && *replay != '\0')
    {
        constexpr std::array<std::pair<uint32_t, uint64_t>, 5> targets{{
            {0x0730u, UINT64_C(0x80e18246ed4922d9)},
            {0x0620u, UINT64_C(0xa915d89f3ba0632f)},
            {0x0130u, UINT64_C(0xd24243d85623a7b6)},
            {0x0420u, UINT64_C(0x98852bb5a156b5ea)},
            {0x05a0u, UINT64_C(0xbf5c11d796155398)}
        }};
        std::string error;
        if (!enable_replay_capture(replay, targets, &error))
        {
            ++m_replay_errors;
            std::fprintf(stderr, "VU1 replay capture failed: %s\n", error.c_str());
        }
    }
    const char* enabled = std::getenv("PS2_VU1_MEMO_SHADOW");
    if (enabled != nullptr && std::strcmp(enabled, "1") == 0)
    {
        const char* targets = std::getenv("PS2_VU1_MEMO_TARGETS");
        unsigned int pc0 = 0u, pc1 = 0u;
        unsigned long long hash0 = 0u, hash1 = 0u;
        char trailing = '\0';
        if (targets != nullptr &&
            std::sscanf(targets, "%4x:%16llx,%4x:%16llx%c", &pc0, &hash0, &pc1, &hash1, &trailing) == 4 &&
            pc0 < c_ee_vu1::k_memory_size && pc1 < c_ee_vu1::k_memory_size &&
            (pc0 & 7u) == 0u && (pc1 & 7u) == 0u && (pc0 != pc1 || hash0 != hash1))
        {
            m_memo_targets = {{{pc0, static_cast<uint64_t>(hash0)}, {pc1, static_cast<uint64_t>(hash1)}}};
            m_memo_enabled = true;
        }
        else
        {
            std::fputs("VU1 memo shadow disabled: expected two pc:code_fnv1a64 targets\n", stderr);
        }
    }
}

c_ee_vu1_aot::~c_ee_vu1_aot()
{
    for (void* library : m_libraries)
    {
        close_library(library);
    }
}

bool c_ee_vu1_aot::open(const std::string& path, std::string* error)
{
    const auto load_start = t_load_clock::now();
#if defined(_WIN32)
    void* library = LoadLibraryA(path.c_str());
    const auto symbol = [library](const char* name)
    {
        return GetProcAddress(static_cast<HMODULE>(library), name);
    };
#else
    void* library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    const auto symbol = [library](const char* name)
    {
        return dlsym(library, name);
    };
#endif
    m_library_load_ns += load_elapsed_ns(load_start);
    const auto reject = [&](const char* reason)
    {
        if (error != nullptr)
        {
            *error = std::string(reason) + ": " + path;
        }
        if (library != nullptr)
        {
            close_library(library);
        }
        return false;
    };
    if (library == nullptr)
    {
        return reject("cannot load VU1 AOT library");
    }
    const auto lookup_start = t_load_clock::now();
    const auto table = reinterpret_cast<t_vu1_aot_table>(symbol("ee_vu1_aot_table_v1"));
    std::string reason;
    bool registered = false;
    if (table != nullptr)
    {
        m_symbol_lookup_ns += load_elapsed_ns(lookup_start);
        registered = register_table(table(), &reason);
    }
    else
    {
        const s_vu1_aot_exports exports{
            reinterpret_cast<t_vu1_aot_info>(symbol("ee_vu1_aot_info")),
            reinterpret_cast<t_vu1_aot_code>(symbol("ee_vu1_aot_code")),
            reinterpret_cast<t_vu1_aot_entry>(symbol("ee_vu1_program")),
            reinterpret_cast<t_vu1_aot_mul_profile>(symbol("ee_vu1_mul_profile"))
        };
        const auto shortcut_profile = reinterpret_cast<t_vu1_aot_mul_profile>(
            symbol("ee_vu1_shortcut_profile"));
        m_symbol_lookup_ns += load_elapsed_ns(lookup_start);
        const auto add_shortcut_profile = reinterpret_cast<t_vu1_aot_mul_profile>(
            symbol("ee_vu1_add_shortcut_profile"));
        registered = register_programs(std::span(&exports, 1u), &reason, shortcut_profile,
            add_shortcut_profile);
    }
    if (!registered)
    {
        return reject(reason.c_str());
    }
    m_libraries.push_back(library);
    return true;
}

bool c_ee_vu1_aot::register_table(const s_vu1_aot_table* table, std::string* error)
{
    if (table == nullptr || table->m_version != k_vu1_aot_table_version ||
        table->m_count == 0u || table->m_programs == nullptr)
    {
        if (error != nullptr)
        {
            *error = "invalid VU1 AOT registration table";
        }
        return false;
    }
    return register_programs(std::span(table->m_programs, table->m_count), error);
}

bool c_ee_vu1_aot::register_programs(std::span<const s_vu1_aot_exports> exports,
    std::string* error, t_vu1_aot_mul_profile shortcut_profile,
    t_vu1_aot_mul_profile add_shortcut_profile)
{
    const auto registration_start = t_load_clock::now();
    std::vector<std::pair<uint32_t, s_program>> pending(exports.size());
    for (size_t index = 0u; index < exports.size(); ++index)
    {
        auto& [start, program] = pending[index];
        if (!validate_program(exports[index], start, program, error))
        {
            m_registration_ns += load_elapsed_ns(registration_start);
            return false;
        }
        program.m_library_index = m_program_count + index;
        program.m_shortcut_profile = shortcut_profile;
        program.m_add_shortcut_profile = add_shortcut_profile;
    }
    for (auto& [start, program] : pending)
    {
        m_programs[start >> 3u].push_back(std::move(program));
    }
    m_program_count += pending.size();
    m_registration_ns += load_elapsed_ns(registration_start);
    return true;
}

bool c_ee_vu1_aot::validate_program(const s_vu1_aot_exports& exports, uint32_t& start,
    s_program& program, std::string* error) const
{
    const auto reject = [error](const char* reason)
    {
        if (error != nullptr)
        {
            *error = reason;
        }
        return false;
    };
    const auto& [info, bytes, entry, mul_profile] = exports;
    if (info == nullptr || bytes == nullptr || entry == nullptr)
    {
        return reject("missing VU1 AOT exports");
    }
    const uint32_t* metadata = info();
    if (metadata == nullptr || metadata[0] != k_vu1_aot_abi)
    {
        return reject("VU1 AOT ABI mismatch");
    }
    start = metadata[1];
    const uint32_t steps = metadata[2];
    const uint32_t cycles = metadata[3];
    const uint32_t next_pc = metadata[4];
    const uint8_t* code_bytes = bytes();
    const bool dynamic = steps == 0u;
    if (start >= c_ee_vu1::k_memory_size || (start & 7u) != 0u ||
        (dynamic ? (cycles != 0u || next_pc != 0u) :
            (steps < 2u || steps > 2049u || cycles < steps ||
             cycles > steps * 4u || next_pc != ((start + steps * 8u) & 0x3fffu))) ||
        code_bytes == nullptr)
    {
        return reject("invalid VU1 AOT metadata");
    }

    // Validate the exact encoded program with the current lifter. Reject
    // stale coverage or timing metadata even if the ABI version matches.
    t_vu1_code image{};
    const uint32_t size = dynamic ? c_ee_vu1::k_memory_size : steps * 8u;
    for (uint32_t i = 0u; i < size; ++i)
    {
        image[(start + i) & 0x3fffu] = code_bytes[i];
    }
    program.m_steps = steps;
    program.m_cycles = cycles;
    program.m_next_pc = next_pc;
    program.m_code.assign(code_bytes, code_bytes + size);
    program.m_entry = entry;
    program.m_mul_profile = mul_profile;
    const auto lifted = vu1_lift_program_ir(image, start);
    if (lifted.m_ir.empty() || lifted.m_steps != steps ||
        lifted.m_cycles != cycles || lifted.m_next_pc != next_pc ||
        !exact_match(image, start, program.m_code))
    {
        return reject("VU1 AOT code or timing validation failed");
    }
    program.m_writes_data = lifted.m_writes_data;
    if (dynamic)
    {
        // The embedded bytes are rotated by start. Derive ranges from
        // the exact graph used to generate the switch, not a hash or
        // a guessed microprogram extent. Coalesce adjacent pairs.
        for (uint32_t index = 0u; index < lifted.m_reached.size(); ++index)
        {
            if (!lifted.m_reached.test(index))
            {
                continue;
            }
            const uint32_t pc = index * 8u;
            const uint32_t offset = (pc - start) & 0x3fffu;
            if (!program.m_ranges.empty())
            {
                auto& last = program.m_ranges.back();
                if (last.m_pc + last.m_size == pc &&
                    last.m_offset + last.m_size == offset)
                {
                    last.m_size += 8u;
                    continue;
                }
            }
            program.m_ranges.push_back({pc, offset, 8u});
        }
        if (program.m_ranges.empty())
        {
            return reject("empty VU1 AOT dynamic code guard");
        }
    }
    // Identity of the embedded, validated code bytes (not a native
    // library hash). Stable across optimization levels and AOT ABIs.
    program.m_code_hash = UINT64_C(14695981039346656037);
    for (uint8_t byte : program.m_code)
    {
        program.m_code_hash ^= byte;
        program.m_code_hash *= UINT64_C(1099511628211);
    }
    return true;
}

size_t c_ee_vu1_aot::open_directory(const std::string& path, std::string* error)
{
#if defined(_WIN32)
    const char* suffix = ".dll";
#else
    const char* suffix = ".so";
#endif
    std::vector<std::filesystem::path> paths;
    std::error_code ec;
    for (const auto& item : std::filesystem::directory_iterator(path, ec))
    {
        if (item.path().extension() == suffix)
        {
            paths.push_back(std::filesystem::absolute(item.path(), ec));
            if (ec)
            {
                break;
            }
        }
    }
    if (ec)
    {
        if (error != nullptr)
        {
            *error = ec.message();
        }
        return 0u;
    }
    std::sort(paths.begin(), paths.end());
    std::fprintf(stderr, "VU1 AOT directory: %s\n", path.c_str());
    const size_t before = program_count();
    for (const auto& item : paths)
    {
        std::string message;
        if (open(item.string(), &message))
        {
            uint64_t hash = 0u;
            if (native_file_fingerprint(item, hash))
            {
                std::fprintf(stderr, "VU1 AOT library: %s fnv1a64=%016llx\n",
                    item.filename().string().c_str(), static_cast<unsigned long long>(hash));
            }
            else
            {
                std::fprintf(stderr, "VU1 AOT library: %s fingerprint unavailable\n",
                    item.filename().string().c_str());
            }
        }
        else if (error != nullptr)
        {
            *error += (error->empty() ? "" : "; ") + message;
        }
    }
    return program_count() - before;
}

bool c_ee_vu1_aot::enable_capture(const std::string& path, std::string* error,
    bool misses_only)
{
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    if (ec)
    {
        if (error != nullptr)
        {
            *error = ec.message();
        }
        return false;
    }
    m_capture_path = path;
    m_capture_misses_only = misses_only;
    m_has_code = false;
    m_captured_entries.reset();
    return true;
}

void c_ee_vu1_aot::capture(const t_vu1_code& code, uint32_t pc)
{
    // At most 32 MiB of new captures per process. Full image identity
    // is checked before reusing a seen-entry bit or an existing file.
    if (m_capture_path.empty() || m_captures >= 2048u ||
        m_capture_errors >= 16u)
    {
        return;
    }
    pc &= 0x3ff8u;
    if (!m_has_code || m_last_code != code)
    {
        m_last_code = code;
        m_has_code = true;
        m_captured_entries.reset();
        m_capture_hash = UINT64_C(14695981039346656037);
        for (uint8_t byte : code)
        {
            m_capture_hash ^= byte;
            m_capture_hash *= UINT64_C(1099511628211);
        }
    }
    if (m_captured_entries.test(pc >> 3u))
    {
        return;
    }
    char name[64];
    std::snprintf(name, sizeof(name), "%04x-%016llx", pc,
        static_cast<unsigned long long>(m_capture_hash));
    for (uint32_t collision = 0u; collision < 16u; ++collision)
    {
        const auto path = std::filesystem::path(m_capture_path) /
            (std::string(name) + "-" + std::to_string(collision) + ".bin");
        std::error_code ec;
        const bool exists = std::filesystem::exists(path, ec);
        if (ec)
        {
            break;
        }
        if (exists)
        {
            t_vu1_code previous{};
            std::ifstream input(path, std::ios::binary);
            if (input.read(reinterpret_cast<char*>(previous.data()), previous.size()) &&
                input.peek() == std::char_traits<char>::eof() && previous == code)
            {
                m_captured_entries.set(pc >> 3u);
                return;
            }
            continue;
        }
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<const char*>(code.data()), code.size());
        output.close();
        if (output)
        {
            ++m_captures;
            m_captured_entries.set(pc >> 3u);
            return;
        }
        break;
    }
    ++m_capture_errors;
}

bool c_ee_vu1_aot::enable_replay_capture(const std::string& path,
    std::span<const std::pair<uint32_t, uint64_t>> targets, std::string* error)
{
    std::error_code ec;
    for (size_t i = 0u; i < targets.size(); ++i)
    {
        const auto& [pc, hash] = targets[i];
        if (pc >= c_ee_vu1::k_memory_size || (pc & 7u) != 0u || hash == 0u ||
            std::find(targets.begin(), targets.begin() + static_cast<std::ptrdiff_t>(i), targets[i]) !=
                targets.begin() + static_cast<std::ptrdiff_t>(i))
        {
            if (error != nullptr)
            {
                *error = "invalid or duplicate capture identity";
            }
            return false;
        }
    }
    if (path.empty() || targets.empty() || !m_replay_path.empty() ||
        !std::filesystem::create_directory(path, ec))
    {
        if (error != nullptr)
        {
            *error = ec ? ec.message() : "capture requires a fresh directory and explicit targets";
        }
        return false;
    }
    m_replay_path = path;
    for (const auto& [pc, hash] : targets)
    {
        s_replay_target target{};
        target.m_pc = pc;
        target.m_hash = hash;
        m_replay_targets.push_back(std::move(target));
    }
    return true;
}

std::unique_ptr<s_vu1_replay_record> c_ee_vu1_aot::begin_replay_capture(
    uint32_t pc, uint64_t hash, const s_ee_vu1_state& state, const t_vu1_code& code,
    const t_vu1_code& data, uint32_t top, uint32_t itop, const std::vector<uint8_t>& path)
{
    for (auto& target : m_replay_targets)
    {
        if (target.m_pc != pc || target.m_hash != hash)
        {
            continue;
        }
        const uint64_t seen = ++target.m_seen;
        const bool sample = seen == 1u || seen == 16u || seen == 128u || seen == 1024u ||
            seen == 4096u || seen == 16384u || (seen % 32768u) == 0u;
        if (!sample || target.m_written >= 16u || m_replay_errors != 0u)
        {
            break;
        }
        if (path.size() > c_vu1_replay_codec::k_max_path)
        {
            ++m_replay_errors;
            break;
        }
        auto record = std::make_unique<s_vu1_replay_record>();
        record->m_abi = k_vu1_aot_abi;
        record->m_pc = pc;
        record->m_code_hash = hash;
        record->m_ordinal = seen;
        record->m_top = top;
        record->m_itop = itop;
        record->m_code = code;
        record->m_before = state;
        record->m_data_before = data;
        record->m_path_before = path;
        if (target.m_last && c_vu1_replay_codec::same_input(*target.m_last, *record))
        {
            break;
        }
        return record;
    }
    return {};
}

void c_ee_vu1_aot::finish_replay_capture(s_vu1_replay_record& record,
    const s_ee_vu1_state& state, const t_vu1_code& data,
    const std::vector<uint8_t>& path, const s_ee_vu1_issue& issue, bool accepted)
{
    record.m_after = state;
    record.m_data_after = data;
    record.m_path_after = path;
    record.m_issue = issue;
    record.m_accepted = accepted;
    char filename[96]{};
    std::snprintf(filename, sizeof(filename), "%04x-%016llx-%012llu.vur",
        static_cast<unsigned int>(record.m_pc),
        static_cast<unsigned long long>(record.m_code_hash),
        static_cast<unsigned long long>(record.m_ordinal));
    bool written = false;
    try
    {
        written = c_vu1_replay_codec::write(m_replay_path / filename, record);
    }
    catch (const std::filesystem::filesystem_error&)
    {
        written = false;
    }
    if (!written)
    {
        ++m_replay_errors;
        std::fprintf(stderr, "VU1 replay capture write failed: %s\n", filename);
        return;
    }
    for (auto& target : m_replay_targets)
    {
        if (target.m_pc == record.m_pc && target.m_hash == record.m_code_hash)
        {
            ++target.m_written;
            target.m_last = std::make_unique<s_vu1_replay_record>(std::move(record));
            break;
        }
    }
}

bool c_ee_vu1_aot::try_run(s_ee_vu1_state& state, const t_vu1_code& code,
    t_vu1_code& data, uint32_t pc, uint32_t top, uint32_t itop,
    std::vector<uint8_t>& path1, s_ee_vu1_issue& issue, uint64_t expected_code_hash,
    std::vector<uint32_t>* observed_kicks)
{
    if (observed_kicks != nullptr)
    {
        observed_kicks->clear();
    }
    pc &= 0x3ff8u;
    auto& candidates = m_programs[pc >> 3u];
    auto reason = e_vu1_aot_fallback::invalid_state;
    // A compiled entry assumes initialized constant registers. If a
    // caller supplies a noncanonical state, the interpreter owns it.
    if (state.m_initialized && state.m_vi[0] == 0u &&
        state.m_vf[0] == std::array<uint32_t, 4>{0u, 0u, 0u, 0x3f800000u})
    {
        reason = candidates.empty() ? e_vu1_aot_fallback::no_entry :
            e_vu1_aot_fallback::code_mismatch;
        for (auto& program : candidates)
        {
            const bool matches = program.m_steps != 0u ?
                exact_match(code, pc, program.m_code) :
                std::all_of(program.m_ranges.begin(), program.m_ranges.end(),
                    [&](const s_code_range& range)
                    {
                        return std::memcmp(code.data() + range.m_pc,
                            program.m_code.data() + range.m_offset,
                            range.m_size) == 0;
                    });
            if (!matches || (expected_code_hash != 0u && program.m_code_hash != expected_code_hash))
            {
                continue;
            }
            std::unique_ptr<s_vu1_replay_record> replay;
            if (!m_replay_targets.empty())
            {
                replay = begin_replay_capture(pc, program.m_code_hash, state, code, data, top, itop, path1);
            }
            // Keep candidate state and any memory stores private until
            // successful completion. Read-only programs avoid the copy.
            auto next = state;
            t_vu1_code staged_data;
            if (program.m_writes_data)
            {
                staged_data = data;
            }
            auto& native_data = program.m_writes_data ? staged_data : data;
            uint8_t* data_ptr = native_data.data();
            // The shared XGKICK parser only appends. Roll back the
            // appended suffix on any native failure, including a later
            // unknown jump or malformed GIFtag. Existing PATH1 bytes
            // still count toward the same aggregate budget.
            const size_t path1_before = path1.size();
            s_native_kick_context kick{native_data, path1, {}};
            kick.m_replay_kicks = replay ? &replay->m_kicks : observed_kicks;
            // Limit to two exact matched program identities per backend.
            // At most 256 MiB of stored key/output payload in total.
            if (m_memo_enabled && !program.m_memo && m_memo_programs < m_memo_targets.size() &&
                std::find(m_memo_targets.begin(), m_memo_targets.end(),
                    std::pair<uint32_t, uint64_t>{pc, program.m_code_hash}) != m_memo_targets.end())
            {
                program.m_memo = std::make_unique<s_vu1_memo_profile>();
                ++m_memo_programs;
            }
            auto* memo = program.m_memo.get();
            struct s_memo_observation
            {
                std::string m_full, m_data;
                std::vector<uint32_t> m_kicks;
            };
            std::optional<s_memo_observation> observation;
            if (memo != nullptr)
            {
                const auto start = c_vu1_memo_shadow::t_clock::now();
                observation.emplace();
                observation->m_full = c_vu1_memo_shadow::input(state, data, top, itop, path1_before, true);
                observation->m_data = c_vu1_memo_shadow::input(state, data, top, itop, path1_before, false);
                kick.m_memo_kicks = &observation->m_kicks;
                memo->m_snapshot_ns += c_vu1_memo_shadow::elapsed(start);
            }
            std::array<uint32_t, 128> vf{};
            static_assert(sizeof(vf) == sizeof(next.m_vf), "VF ABI");
            std::memcpy(vf.data(), next.m_vf.data(), sizeof(vf));
            uint32_t steps = 0u;
            uint32_t cycles = 0u;
            uint32_t last_pc = 0u;
            const bool profiled = g_runtime_profile.m_enabled;
            const auto& compiled = g_runtime_profile.m_counters[
                static_cast<size_t>(e_runtime_profile_id::vu1_compiled)];
            const uint64_t before = profiled ? compiled.m_exclusive_ns : 0u;
            c_runtime_profile_scope scope(e_runtime_profile_id::vu1_compiled,
                0u, &steps);
            const auto finish_attempt = [&]()
            {
                // Reuse the existing completed scope; do not add clock
                // reads or include nested XGKICK time in the program cost.
                scope.stop();
                ++program.m_attempts;
                program.m_attempted_pairs += steps;
                if (profiled)
                {
                    ++program.m_profiled_attempts;
                    program.m_profiled_pairs += steps;
                    program.m_compiled_exclusive_ns += compiled.m_exclusive_ns - before;
                }
            };
            steps = program.m_entry(next.m_vi.data(), &next.m_i,
                &next.m_tpc, top, itop, vf.data(), &next.m_q, &next.m_mac,
                &next.m_status, data_ptr, &cycles, &last_pc, next.m_acc.data(), &next.m_clip, kick.m_replay_kicks != nullptr ? native_kick_replay : memo != nullptr ? native_kick_shadow : native_kick, &kick,
                &next.m_p, &next.m_r, native_efu, &next.m_acc_overflow_mask);
            if (replay && observed_kicks != nullptr)
            {
                *observed_kicks = replay->m_kicks;
            }
            if (steps < 2u || steps > c_ee_vu1::k_max_steps ||
                cycles < steps || cycles > steps * 64u ||
                last_pc >= c_ee_vu1::k_memory_size || (last_pc & 7u) != 0u ||
                next.m_tpc >= c_ee_vu1::k_memory_size || (next.m_tpc & 7u) != 0u ||
                (program.m_steps != 0u &&
                    (steps != program.m_steps || cycles != program.m_cycles ||
                     next.m_tpc != program.m_next_pc ||
                     last_pc != ((program.m_next_pc - 8u) & 0x3fffu))) ||
                next.m_vi[0] != 0u || vf[0] != 0u || vf[1] != 0u ||
                vf[2] != 0u || vf[3] != 0x3f800000u ||
                kick.m_issue.m_kick_reject != e_ee_vu1_kick_reject::none)
            {
                path1.resize(path1_before);
                reason = e_vu1_aot_fallback::native_rejected;
                finish_attempt();
                if (memo != nullptr)
                {
                    ++memo->m_rejected;
                }
                if (replay)
                {
                    auto rejected = kick.m_issue;
                    rejected.m_steps = steps;
                    rejected.m_cycles = cycles;
                    rejected.m_pc = last_pc;
                    if (last_pc < c_ee_vu1::k_memory_size && (last_pc & 7u) == 0u)
                    {
                        rejected.m_lower = word(code.data() + last_pc);
                        rejected.m_upper = word(code.data() + last_pc + 4u);
                    }
                    finish_replay_capture(*replay, state, data, path1, rejected, false);
                }
                break;
            }
            std::memcpy(next.m_vf.data(), vf.data(), sizeof(vf));
            state = next;
            if (program.m_writes_data)
            {
                data = staged_data;
            }
            issue.m_steps = steps;
            issue.m_cycles = cycles;
            issue.m_pc = last_pc;
            issue.m_lower = word(code.data() + issue.m_pc);
            issue.m_upper = word(code.data() + issue.m_pc + 4u);
            ++m_native_runs;
            m_native_pairs += steps;
            finish_attempt();
            if (memo != nullptr)
            {
                const auto start = c_vu1_memo_shadow::t_clock::now();
                const auto result = c_vu1_memo_shadow::output(state, data, steps, cycles,
                    last_pc, observation->m_kicks, path1, path1_before);
                memo->m_output_ns += c_vu1_memo_shadow::elapsed(start);
                const uint64_t native_ns = profiled ? compiled.m_exclusive_ns - before : 0u;
                memo->m_full.observe(std::move(observation->m_full), result, native_ns);
                memo->m_data_only.observe(std::move(observation->m_data), result, native_ns);
            }
            ++program.m_native_runs;
            program.m_native_pairs += steps;
            if (replay)
            {
                finish_replay_capture(*replay, state, data, path1, issue, true);
            }
            return true;
        }
    }
    ++m_fallbacks;
    ++m_fallback_reasons[static_cast<size_t>(reason)];
    ++m_fallback_pcs[pc >> 3u];
    if (m_capture_misses_only &&
        (reason == e_vu1_aot_fallback::no_entry ||
         reason == e_vu1_aot_fallback::code_mismatch))
    {
        capture(code, pc);
    }
    return false;
}

void c_ee_vu1_aot::write_load_profile(FILE* output) const
{
    std::fprintf(output,
        "VU1 AOT startup: {\"libraries\":%zu,\"programs\":%zu,"
        "\"load_ns\":%llu,\"symbol_lookup_ns\":%llu,\"registration_ns\":%llu}\n",
        m_libraries.size(), program_count(),
        static_cast<unsigned long long>(m_library_load_ns),
        static_cast<unsigned long long>(m_symbol_lookup_ns),
        static_cast<unsigned long long>(m_registration_ns));
}

void c_ee_vu1_aot::write_json(FILE* output) const
{
    std::fprintf(output,
        "{\"enabled\":true,\"programs\":%zu,\"native_runs\":%llu,"
        "\"native_pairs\":%llu,\"interpreter_fallbacks\":%llu,"
        "\"captures\":%llu,\"capture_errors\":%llu,"
        "\"fallback_reasons\":{\"no_entry\":%llu,\"code_mismatch\":%llu,"
        "\"invalid_state\":%llu,\"native_rejected\":%llu},"
        "\"fallback_pcs\":[",
        program_count(), static_cast<unsigned long long>(m_native_runs),
        static_cast<unsigned long long>(m_native_pairs),
        static_cast<unsigned long long>(m_fallbacks),
        static_cast<unsigned long long>(m_captures),
        static_cast<unsigned long long>(m_capture_errors),
        static_cast<unsigned long long>(fallback_count(e_vu1_aot_fallback::no_entry)),
        static_cast<unsigned long long>(fallback_count(e_vu1_aot_fallback::code_mismatch)),
        static_cast<unsigned long long>(fallback_count(e_vu1_aot_fallback::invalid_state)),
        static_cast<unsigned long long>(fallback_count(e_vu1_aot_fallback::native_rejected)));
    bool first = true;
    for (uint32_t index = 0u; index < m_fallback_pcs.size(); ++index)
    {
        if (m_fallback_pcs[index] != 0u)
        {
            std::fprintf(output, "%s{\"pc\":%u,\"count\":%llu}",
                first ? "" : ",", index * 8u,
                static_cast<unsigned long long>(m_fallback_pcs[index]));
            first = false;
        }
    }
    std::fputs("],\"program_profiles\":[", output);
    first = true;
    for (size_t index = 0u; index < m_programs.size(); ++index)
    {
        for (const auto& program : m_programs[index])
        {
            uint64_t mul_profile[3]{};
            if (program.m_mul_profile != nullptr)
            {
                program.m_mul_profile(mul_profile);
            }
            std::fprintf(output,
                "%s{\"pc\":%zu,\"library_index\":%zu,\"code_fnv1a64\":\"%016llx\","
                "\"attempts\":%llu,\"attempted_pairs\":%llu,\"native_runs\":%llu,"
                "\"native_pairs\":%llu,\"profiled_attempts\":%llu,\"profiled_pairs\":%llu,"
                "\"compiled_exclusive_ns\":%llu",
                first ? "" : ",", index * 8u, program.m_library_index,
                static_cast<unsigned long long>(program.m_code_hash),
                static_cast<unsigned long long>(program.m_attempts),
                static_cast<unsigned long long>(program.m_attempted_pairs),
                static_cast<unsigned long long>(program.m_native_runs),
                static_cast<unsigned long long>(program.m_native_pairs),
                static_cast<unsigned long long>(program.m_profiled_attempts),
                static_cast<unsigned long long>(program.m_profiled_pairs),
                static_cast<unsigned long long>(program.m_compiled_exclusive_ns));
            if (program.m_mul_profile != nullptr)
            {
                std::fprintf(output,
                    ",\"vu_mul_profile\":{\"mul4_calls\":%llu,"
                    "\"correction_calls\":%llu,\"correction_lanes\":%llu}",
                    static_cast<unsigned long long>(mul_profile[0]),
                    static_cast<unsigned long long>(mul_profile[1]),
                    static_cast<unsigned long long>(mul_profile[2]));
            }
            if (program.m_shortcut_profile != nullptr)
            {
                uint64_t shortcut[3]{};
                program.m_shortcut_profile(shortcut);
                std::fprintf(output,
                    ",\"vu_shortcut_profile\":{\"vector_mul_calls\":%llu,"
                    "\"host_mul_calls\":%llu,\"exact_fallback_calls\":%llu}",
                    static_cast<unsigned long long>(shortcut[0]),
                    static_cast<unsigned long long>(shortcut[1]),
                    static_cast<unsigned long long>(shortcut[2]));
            }
            if (program.m_add_shortcut_profile != nullptr)
            {
                uint64_t shortcut[3]{};
                program.m_add_shortcut_profile(shortcut);
                std::fprintf(output,
                    ",\"vu_add_shortcut_profile\":{\"vector_add_calls\":%llu,"
                    "\"host_add_calls\":%llu,\"exact_add_fallback_calls\":%llu}",
                    static_cast<unsigned long long>(shortcut[0]),
                    static_cast<unsigned long long>(shortcut[1]),
                    static_cast<unsigned long long>(shortcut[2]));
            }
            if (program.m_memo)
            {
                const auto& memo = *program.m_memo;
                std::fprintf(output, ",\"memo_shadow\":{\"snapshot_ns\":%llu,\"output_ns\":%llu,\"rejected\":%llu,\"full\":",
                    static_cast<unsigned long long>(memo.m_snapshot_ns),
                    static_cast<unsigned long long>(memo.m_output_ns),
                    static_cast<unsigned long long>(memo.m_rejected));
                memo.m_full.write_json(output);
                std::fputs(",\"data_only\":", output);
                memo.m_data_only.write_json(output);
                std::fputc('}', output);
            }
            std::fputc('}', output);
            first = false;
        }
    }
    std::fputc(']', output);
    if (!m_replay_targets.empty() || m_replay_errors != 0u)
    {
        std::fprintf(output, ",\"replay_capture\":{\"errors\":%llu,\"targets\":[",
            static_cast<unsigned long long>(m_replay_errors));
        bool first_target = true;
        for (const auto& target : m_replay_targets)
        {
            std::fprintf(output, "%s{\"pc\":%u,\"code_fnv1a64\":\"%016llx\",\"seen\":%llu,\"written\":%u}",
                first_target ? "" : ",", static_cast<unsigned int>(target.m_pc),
                static_cast<unsigned long long>(target.m_hash),
                static_cast<unsigned long long>(target.m_seen), static_cast<unsigned int>(target.m_written));
            first_target = false;
        }
        std::fputs("]}", output);
    }
    std::fputc('}', output);
}
} // namespace ee
