// Development-only native prototype: never installed into the scheduler.
#include "ee_runtime.h"

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>

namespace
{
using ee::s_ee_vu0_state;
using op = ee::e_ee_vu0_micro_opcode;
constexpr uint32_t k_nop = (11u << 6u) | 0x3fu;

class c_ialu_ir
{
public:
    std::string m_ir = "define i32 @probe(ptr %vu) {\nentry:\n";

    std::string value(const std::string& expression)
    {
        const auto name = "%v" + std::to_string(m_next++);
        m_ir += "  " + name + " = " + expression + "\n";
        return name;
    }

    std::string pointer(size_t offset)
    {
        return value("getelementptr i8, ptr %vu, i64 " + std::to_string(offset));
    }

    std::string load(const std::string& type, size_t offset, uint32_t alignment)
    {
        const auto ptr = pointer(offset);
        return value("load " + type + ", ptr " + ptr + ", align " +
            std::to_string(alignment));
    }

    void store(const std::string& type, const std::string& operand,
        size_t offset, uint32_t alignment)
    {
        const auto ptr = pointer(offset);
        m_ir += "  store " + type + " " + operand + ", ptr " + ptr +
            ", align " + std::to_string(alignment) + "\n";
    }

    static size_t vi_offset(uint32_t index)
    {
        return offsetof(s_ee_vu0_state, m_vi) + index * sizeof(uint32_t);
    }

    std::string read_vi(uint32_t index)
    {
        if (index == 0u)
        {
            return "0";
        }
        return value("trunc i32 " + load("i32", vi_offset(index), 4u) + " to i16");
    }

private:
    uint32_t m_next = 0u;
};

// The fixture alone calls this emitter and executes its result on the exact
// preflight snapshot. It is not a guarded executable or reusable code cache.
std::string lift_prefix(const s_ee_vu0_state& state, uint32_t count)
{
    ee::s_ee_vu0_ialu_identity identity{};
    if (ee::ee_vu0_capture_ialu_identity(&state, count, &identity) != 1u ||
        ee::ee_vu0_validate_ialu_identity(&state, &identity, count, count) != 1u)
    {
        return {};
    }

    c_ialu_ir ir;
    uint32_t backup_cycles = 0u;
    uint32_t backup_register = 0u;
    uint32_t pc = state.m_micro_pc;
    for (uint32_t pair = 0u; pair < count; ++pair)
    {
        ee::s_ee_vu0_micro_instruction ins{};
        if (ee::ee_vu0_peek_micro_instruction(&state, pc, &ins) != 0u ||
            ins.m_lower != identity.m_words[pair][0] ||
            ins.m_upper != identity.m_words[pair][1])
        {
            return {};
        }

        const auto cycle = ir.load("i64", offsetof(s_ee_vu0_state, m_cycle), 8u);
        ir.store("i64", ir.value("add i64 " + cycle + ", 1"),
            offsetof(s_ee_vu0_state, m_cycle), 8u);
        if (backup_cycles != 0u)
        {
            --backup_cycles;
            ir.store("i32", std::to_string(backup_cycles),
                offsetof(s_ee_vu0_state, m_vi_backup_cycles), 4u);
        }

        const auto& fields = ins.m_lower_fields;
        uint32_t destination = fields.m_id;
        std::string mnemonic;
        std::string rhs;
        switch (fields.m_operation)
        {
        case op::IADD: mnemonic = "add"; break;
        case op::ISUB: mnemonic = "sub"; break;
        case op::IAND: mnemonic = "and"; break;
        case op::IOR: mnemonic = "or"; break;
        case op::IADDI:
        {
            mnemonic = "add";
            destination = fields.m_it;
            const uint32_t immediate = (ins.m_lower >> 6u) & 31u;
            rhs = std::to_string(immediate < 16u ? immediate : immediate + 65504u);
            break;
        }
        case op::IADDIU:
        case op::ISUBIU:
            mnemonic = fields.m_operation == op::IADDIU ? "add" : "sub";
            destination = fields.m_it;
            rhs = std::to_string(((ins.m_lower >> 10u) & 0x7800u) |
                (ins.m_lower & 0x7ffu));
            break;
        default:
            return {};
        }

        if (destination != 0u)
        {
            const auto lhs = ir.read_vi(fields.m_is);
            if (rhs.empty())
            {
                rhs = ir.read_vi(fields.m_it);
            }
            const auto result = ir.value(mnemonic + " i16 " + lhs + ", " + rhs);
            const auto old = ir.load("i32", c_ialu_ir::vi_offset(destination), 4u);
            if (backup_cycles == 0u || backup_register != destination)
            {
                const auto old_low = ir.value("and i32 " + old + ", 65535");
                ir.store("i32", old_low, offsetof(s_ee_vu0_state, m_vi_backup_old_value), 4u);
                ir.store("i32", std::to_string(destination),
                    offsetof(s_ee_vu0_state, m_vi_backup_register), 4u);
                backup_register = destination;
            }
            backup_cycles = 2u;
            ir.store("i32", "2", offsetof(s_ee_vu0_state, m_vi_backup_cycles), 4u);
            const auto high = ir.value("and i32 " + old + ", 4294901760");
            const auto low = ir.value("zext i16 " + result + " to i32");
            ir.store("i32", ir.value("or i32 " + high + ", " + low),
                c_ialu_ir::vi_offset(destination), 4u);
        }

        pc = (ins.m_pc + 8u) & ee::EE_VU0_MICRO_MEMORY_MASK;
        ir.store("i32", std::to_string(pc), offsetof(s_ee_vu0_state, m_micro_pc), 4u);
        ir.store("i32", std::to_string(pc >> 3u), offsetof(s_ee_vu0_state, m_tpc), 4u);
    }
    ir.m_ir += "  ret i32 " + std::to_string(count) + "\n}\n";
    return ir.m_ir;
}

constexpr uint32_t three(uint32_t opcode, uint32_t dst, uint32_t s, uint32_t t)
{
    return (0x40u << 25u) | (t << 16u) | (s << 11u) | (dst << 6u) | opcode;
}

constexpr uint32_t small_imm(uint32_t dst, uint32_t s, uint32_t bits)
{
    return (0x40u << 25u) | (dst << 16u) | (s << 11u) | ((bits & 31u) << 6u) | 0x32u;
}

constexpr uint32_t wide_imm(uint32_t opcode, uint32_t dst, uint32_t s, uint32_t bits)
{
    return (opcode << 25u) | (dst << 16u) | (s << 11u) |
        ((bits & 0x7800u) << 10u) | (bits & 0x7ffu);
}

void install(s_ee_vu0_state& state, uint32_t pc, uint32_t lo)
{
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        state.m_micro_memory[pc + i] = static_cast<uint8_t>(lo >> (i * 8u));
        state.m_micro_memory[pc + 4u + i] = static_cast<uint8_t>(k_nop >> (i * 8u));
    }
}

bool parse(std::string_view input, uint32_t& value)
{
    const auto result = std::from_chars(input.data(), input.data() + input.size(), value);
    return result.ec == std::errc{} && result.ptr == input.data() + input.size();
}

bool write(const std::string& path, const char* bytes, size_t size)
{
    std::ofstream out(path, std::ios::binary);
    out.write(bytes, static_cast<std::streamsize>(size));
    out.close();
    return static_cast<bool>(out);
}
} // namespace

int main(int argc, char** argv)
{
    uint32_t scenario = 0u, count = 0u, seed = 0u;
    if (argc != 5 || !parse(argv[2], scenario) || scenario > 1u ||
        !parse(argv[3], count) || count == 0u || count > 8u ||
        !parse(argv[4], seed))
    {
        return 1;
    }

    constexpr std::array<uint32_t, 8> k_ops{
        three(0x30u, 3u, 1u, 2u), three(0x31u, 3u, 3u, 2u),
        three(0x34u, 4u, 3u, 1u), three(0x35u, 4u, 4u, 2u),
        small_imm(5u, 4u, 16u), wide_imm(8u, 5u, 5u, 0x7fffu),
        wide_imm(9u, 5u, 5u, 0x7fffu), three(0x30u, 0u, 5u, 0u)
    };
    constexpr std::array<uint32_t, 8> k_backup_ops{
        small_imm(1u, 1u, 31u), small_imm(1u, 1u, 1u),
        small_imm(0u, 1u, 1u), small_imm(1u, 0u, 0u),
        small_imm(2u, 1u, 15u), small_imm(0u, 0u, 0u),
        small_imm(0u, 0u, 0u), three(0x35u, 15u, 2u, 0u)
    };
    s_ee_vu0_state state;
    ee::s_ee_cpu_state cpu;
    std::memset(&state, 0, sizeof(state));
    std::memset(&cpu, 0, sizeof(cpu));
    uint32_t random = seed ^ 0x5900b1u;
    for (auto& reg : state.m_vi)
    {
        random = random * 1664525u + 1013904223u;
        reg = random;
    }
    state.m_vpu_status = 1u;
    state.m_running = 1u;
    state.m_cycle = seed;
    state.m_vi_backup_register = 7u;
    state.m_vi_backup_old_value = 0xfedcu;
    state.m_micro_pc = scenario == 0u ? 0x80u : 0xff8u;
    state.m_tpc = state.m_micro_pc >> 3u;
    uint32_t pc = state.m_micro_pc;
    for (const auto lower : scenario == 0u ? k_ops : k_backup_ops)
    {
        install(state, pc, lower);
        pc = (pc + 8u) & ee::EE_VU0_MICRO_MEMORY_MASK;
    }

    const auto ir = lift_prefix(state, count);
    const std::string base = argv[1];
    if (ir.empty() || !write(base + ".ll", ir.data(), ir.size()) ||
        !write(base + ".initial", reinterpret_cast<const char*>(&state), sizeof(state)))
    {
        return 1;
    }

    ee::s_ee_vu0_ialu_engine engine{};
    const auto result = ee::ee_vu0_execute_ialu_callback(&engine, &cpu, &state, count,
        ee::EE_VU0_EXECUTE_STOP_AT_E | ee::EE_VU0_EXECUTE_EXACT_CYCLES, 0u);
    if (result != static_cast<uint32_t>(ee::e_ee_vu0_sync_result::COMPLETE) ||
        state.m_cycle != static_cast<uint64_t>(seed) + count)
    {
        return 1;
    }
    return write(base + ".expected", reinterpret_cast<const char*>(&state),
        sizeof(state)) ? 0 : 1;
}
