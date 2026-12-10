#include "module_builder.h"
#include "../architecture/ee_scalar_constant.h"
#include "ee_runtime.h"

#include <cstddef>

namespace llvm
{
std::string module_builder::emit_effective_address(const ee::s_ee_instruction& ins)
{
    // Memory helpers consume a 32-bit guest virtual address. Truncation
    // commutes with wrapping addition, including negative displacements.
    // Avoid generating a host addition for the common zero-offset case
    // or loading the immutable zero register for absolute addresses.
    if (ins.rs == 0u)
    {
        return std::to_string(static_cast<uint32_t>(ins.immediate));
    }
    const auto address_bits = ee::scalar_constant::effective_address_bits(
        register_bits(ins.rs), ins.immediate);
    if (const auto constant = address_bits.masked_constant(0xffffffffu))
    {
        return std::to_string(*constant);
    }
    const std::string base = src_lo(ins.rs);
    const std::string low = newtemp();
    m_out += "  " + low + " = trunc i64 " + base + " to i32\n";
    if (ins.immediate == 0)
    {
        record_bits(low, address_bits);
        return low;
    }
    const std::string address = newtemp();
    m_out += "  " + address + " = add i32 " + low + ", " +
             std::to_string(ins.immediate) + "\n";
    record_bits(address, address_bits);
    return address;
}

std::string module_builder::emit_scalar_fastmem_gate(const std::string& address,
    uint32_t width, const std::string& prefix, const std::string& suffix,
    const std::string& slow)
{
    const bool word = width == 4u;
    const std::string check = prefix + "check_" + suffix;
    const std::string direct = prefix + "direct_" + suffix;
    const std::string is_null = newtemp();
    m_out += "  " + is_null + " = icmp eq ptr %rt, null\n";
    m_out += "  br i1 " + is_null + ", label %" + slow + ", label %" + check + "\n";
    m_out += check + ":\n";
    const std::string size_ptr = newtemp();
    const std::string size = newtemp();
    const std::string base_ptr = newtemp();
    const std::string base = newtemp();
    const std::string offset = newtemp();
    const std::string end = newtemp();
    const std::string limit = newtemp();
    const std::string fits = newtemp();
    const std::string present = newtemp();
    const std::string safe = newtemp();
    m_out += "  " + size_ptr + " = getelementptr i8, ptr %rt, i64 " +
             std::to_string(word ? offsetof(ee::s_ee_runtime, m_fastmem_word_size) :
                                   offsetof(ee::s_ee_runtime, m_fastmem_other_scalar_size)) + "\n";
    m_out += "  " + size + " = load i32, ptr " + size_ptr + "\n";
    m_out += "  " + base_ptr + " = getelementptr i8, ptr %rt, i64 " +
             std::to_string(word ? offsetof(ee::s_ee_runtime, m_fastmem_word_base) :
                                   offsetof(ee::s_ee_runtime, m_fastmem_other_scalar_base)) + "\n";
    m_out += "  " + base + " = load ptr, ptr " + base_ptr + "\n";
    m_out += "  " + offset + " = zext i32 " + address + " to i64\n";
    m_out += "  " + end + " = add i64 " + offset + ", " + std::to_string(width) + "\n";
    m_out += "  " + limit + " = zext i32 " + size + " to i64\n";
    m_out += "  " + fits + " = icmp ule i64 " + end + ", " + limit + "\n";
    m_out += "  " + present + " = icmp ne ptr " + base + ", null\n";
    m_out += "  " + safe + " = and i1 " + fits + ", " + present + "\n";
    m_out += "  br i1 " + safe + ", label %" + direct + ", label %" + slow + "\n";
    m_out += direct + ":\n";
    const std::string pointer = newtemp();
    m_out += "  " + pointer + " = getelementptr i8, ptr " + base +
             ", i64 " + offset + "\n";
    return pointer;
}

std::string module_builder::emit_scalar_access(const std::string& address,
                                                 uint32_t width,
                                                 const std::string& write_value)
{
    // The caller has already performed the architectural alignment
    // check and, for stores, the original diagnostic observation.
    // Only an explicitly installed physical RAM span can bypass the bus.
    const bool write = !write_value.empty();
    const bool word = width == 4u;
    const std::string bits = std::to_string(width * 8u);
    const std::string type = "i" + bits;
    const std::string prefix = word ? "fastmem_word_" : "fastmem_scalar_";
    const std::string suffix = std::to_string(m_temp_counter++);
    const std::string direct = prefix + "direct_" + suffix;
    const std::string slow = prefix + "slow_" + suffix;
    const std::string done = prefix + "done_" + suffix;
    const std::string pointer = emit_scalar_fastmem_gate(address, width, prefix, suffix, slow);
    std::string direct_value;
    std::string slow_value;
    if (write)
    {
        m_out += "  store " + type + " " + write_value + ", ptr " + pointer + ", align 1\n";
    }
    else
    {
        direct_value = newtemp();
        m_out += "  " + direct_value + " = load " + type + ", ptr " + pointer + ", align 1\n";
    }
    m_out += "  br label %" + done + "\n";
    m_out += slow + ":\n";
    if (write)
    {
        m_out += "  call void @ee_mem_write" + bits + "(ptr %rt, i32 " + address +
                 ", " + type + " " + write_value + ")\n";
    }
    else
    {
        slow_value = newtemp();
        m_out += "  " + slow_value + " = call " + type + " @ee_mem_read" + bits + "(ptr %rt, i32 " +
                 address + ")\n";
    }
    m_out += "  br label %" + done + "\n";
    m_out += done + ":\n";
    std::string result;
    if (!write)
    {
        result = newtemp();
        m_out += "  " + result + " = phi " + type + " [ " + direct_value + ", %" + direct +
                 " ], [ " + slow_value + ", %" + slow + " ]\n";
    }
    return result;
}

std::string module_builder::emit_unaligned_access(const ee::s_ee_instruction& ins,
    const std::string& address, const std::string& value, uint32_t width,
    bool left, bool write, const char* name)
{
    // The aligned containing access is the only memory span eligible for
    // direct RAM. All rejected addresses retain the original helper ABI.
    const bool word = width == 4u;
    const std::string type = word ? "i32" : "i64";
    const std::string aligned = newtemp();
    m_out += "  " + aligned + " = and i32 " + address +
             (word ? ", -4\n" : ", -8\n");
    if (write)
    {
        // Preserve observation before the RAM gate, including callbacks
        // which may change the installed span.
        emit_guest_store_trace(ins, address, aligned, width, value, 0u);
    }

    const std::string prefix = "fastmem_merge_";
    const std::string suffix = std::to_string(m_temp_counter++);
    const std::string direct = prefix + "direct_" + suffix;
    const std::string slow = prefix + "slow_" + suffix;
    const std::string done = prefix + "done_" + suffix;
    const std::string pointer = emit_scalar_fastmem_gate(aligned, width, prefix, suffix, slow);
    const std::string memory = newtemp();
    const std::string offset = newtemp();
    const std::string shift32 = newtemp();
    m_out += "  " + memory + " = load " + type + ", ptr " + pointer + ", align 1\n";
    m_out += "  " + offset + (left ? " = xor i32 " : " = and i32 ") +
             address + ", " + std::to_string(width - 1u) + "\n";
    std::string lane = offset;
    if (left)
    {
        lane = newtemp();
        m_out += "  " + lane + " = and i32 " + offset + ", " +
                 std::to_string(width - 1u) + "\n";
    }
    m_out += "  " + shift32 + " = shl i32 " + lane + ", 3\n";
    std::string shift = shift32;
    std::string register_value = value;
    if (word)
    {
        register_value = newtemp();
        m_out += "  " + register_value + " = trunc i64 " + value + " to i32\n";
    }
    else
    {
        shift = newtemp();
        m_out += "  " + shift + " = zext i32 " + shift32 + " to i64\n";
    }

    // All counts are below the operand width. A shifted all-ones word
    // identifies replaced bytes without any full-width shift or poison.
    const std::string direction = (left != write) ? "shl" : "lshr";
    const std::string& source = write ? register_value : memory;
    const std::string& old = write ? memory : register_value;
    const std::string mask = newtemp();
    const std::string keep = newtemp();
    const std::string preserved = newtemp();
    const std::string moved = newtemp();
    const std::string merged = newtemp();
    m_out += "  " + mask + " = " + direction + " " + type + " -1, " + shift + "\n";
    m_out += "  " + keep + " = xor " + type + " " + mask + ", -1\n";
    m_out += "  " + preserved + " = and " + type + " " + old + ", " + keep + "\n";
    m_out += "  " + moved + " = " + direction + " " + type + " " + source + ", " + shift + "\n";
    m_out += "  " + merged + " = or " + type + " " + preserved + ", " + moved + "\n";

    std::string direct_value = merged;
    if (write)
    {
        m_out += "  store " + type + " " + merged + ", ptr " + pointer + ", align 1\n";
    }
    else if (word)
    {
        direct_value = newtemp();
        if (left)
        {
            m_out += "  " + direct_value + " = sext i32 " + merged + " to i64\n";
        }
        else
        {
            // Partial LWR keeps the old upper word; a complete LWR
            // sign-extends. The upper 64 GPR bits are never written.
            const std::string full = newtemp();
            const std::string sign_extended = newtemp();
            const std::string zero_extended = newtemp();
            const std::string upper = newtemp();
            const std::string partial = newtemp();
            m_out += "  " + full + " = icmp eq i32 " + shift32 + ", 0\n";
            m_out += "  " + sign_extended + " = sext i32 " + merged + " to i64\n";
            m_out += "  " + zero_extended + " = zext i32 " + merged + " to i64\n";
            m_out += "  " + upper + " = and i64 " + value + ", -4294967296\n";
            m_out += "  " + partial + " = or i64 " + upper + ", " + zero_extended + "\n";
            m_out += "  " + direct_value + " = select i1 " + full + ", i64 " +
                     sign_extended + ", i64 " + partial + "\n";
        }
    }
    m_out += "  br label %" + done + "\n";
    m_out += slow + ":\n";
    std::string slow_value;
    if (write)
    {
        m_out += std::string("  call void @ee_mem_") + name + "(ptr %rt, i32 " +
                 address + ", i64 " + value + ")\n";
    }
    else
    {
        slow_value = newtemp();
        m_out += "  " + slow_value + " = call i64 @ee_mem_" + name + "(ptr %rt, i32 " +
                 address + ", i64 " + value + ")\n";
    }
    m_out += "  br label %" + done + "\n";
    m_out += done + ":\n";
    std::string result;
    if (!write)
    {
        result = newtemp();
        m_out += "  " + result + " = phi i64 [ " + direct_value + ", %" + direct +
                 " ], [ " + slow_value + ", %" + slow + " ]\n";
    }
    return result;
}

void module_builder::emit_guest_store_trace(
    const ee::s_ee_instruction& ins,
    const std::string& effective_address,
    const std::string& affected_address, uint32_t width,
    const std::string& source_value, uint32_t source_lane
)
{
    // Branch before materializing diagnostic-only arguments. Backend-only
    // profiles otherwise pass all twelve arguments to the guarded helper
    // even when tracing is disabled. Keep the check at the original
    // instruction boundary: a previous callback can change the flag.
    const std::string suffix = std::to_string(m_temp_counter++);
    const std::string check = "store_trace_check_" + suffix;
    const std::string invoke = "store_trace_invoke_" + suffix;
    const std::string done = "store_trace_done_" + suffix;
    const std::string is_null = newtemp();
    m_out += "  " + is_null + " = icmp eq ptr %rt, null\n";
    m_out += "  br i1 " + is_null + ", label %" + done + ", label %" + check + "\n";
    m_out += check + ":\n";
    const std::string enabled_ptr = newtemp();
    const std::string enabled = newtemp();
    const std::string active = newtemp();
    m_out += "  " + enabled_ptr + " = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_guest_store_trace_enabled)) + "\n";
    m_out += "  " + enabled + " = load i8, ptr " + enabled_ptr + "\n";
    m_out += "  " + active + " = icmp ne i8 " + enabled + ", 0\n";
    m_out += "  br i1 " + active + ", label %" + invoke + ", label %" + done + "\n";
    m_out += invoke + ":\n";
    // Dirty SSA values dominate this branch. Loads emitted only in the
    // diagnostic arm must not enter the block-wide GPR cache.
    const auto trace_value = [&](uint8_t reg) -> std::string
    {
        if (reg == 0u)
        {
            return "0";
        }
        const auto found = m_cur_lo.find(reg);
        if (found != m_cur_lo.end())
        {
            return found->second;
        }
        const std::string value = newtemp();
        const std::string pointer = gptr_lo(reg);
        m_out += "  " + value + " = load i64, ptr " + pointer + "\n";
        return value;
    };
    const std::string base = trace_value(ins.rs);
    const std::string sp = trace_value(29u);
    const std::string fp = trace_value(30u);
    const std::string ra = trace_value(31u);
    m_out += "  call void @ee_trace_guest_store(ptr %rt, i32 " +
             std::to_string(ins.pc) + ", i32 " +
             std::to_string(ins.opcode_word) + ", i32 " +
             effective_address + ", i32 " + affected_address + ", i32 " +
             std::to_string(width) + ", i64 " + source_value + ", i32 " +
             std::to_string(source_lane) + ", i64 " + base + ", i64 " +
             sp + ", i64 " + fp + ", i64 " + ra + ")\n";
    m_out += "  br label %" + done + "\n";
    m_out += done + ":\n";
}

std::string module_builder::emit_quadword_fastmem_gate(
    const std::string& address, const std::string& suffix,
    const std::string& fallback, bool write)
{
    const std::string check = "fastmem_quad_check_" + suffix;
    const std::string direct = "fastmem_quad_direct_" + suffix;
    const std::string is_null = newtemp();
    m_out += "  " + is_null + " = icmp eq ptr %rt, null\n";
    m_out += "  br i1 " + is_null + ", label %" + fallback +
             ", label %" + check + "\n";
    m_out += check + ":\n";
    const std::string size_ptr = newtemp();
    const std::string size = newtemp();
    const std::string base_ptr = newtemp();
    const std::string base = newtemp();
    const std::string offset = newtemp();
    const std::string end = newtemp();
    const std::string limit = newtemp();
    const std::string fits = newtemp();
    const std::string present = newtemp();
    const std::string span = newtemp();
    m_out += "  " + size_ptr + " = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_fastmem_quad_size)) + "\n";
    m_out += "  " + size + " = load i32, ptr " + size_ptr + "\n";
    m_out += "  " + base_ptr + " = getelementptr i8, ptr %rt, i64 " +
             std::to_string(offsetof(ee::s_ee_runtime, m_fastmem_quad_base)) + "\n";
    m_out += "  " + base + " = load ptr, ptr " + base_ptr + "\n";
    m_out += "  " + offset + " = zext i32 " + address + " to i64\n";
    m_out += "  " + end + " = add i64 " + offset + ", 16\n";
    m_out += "  " + limit + " = zext i32 " + size + " to i64\n";
    m_out += "  " + fits + " = icmp ule i64 " + end + ", " + limit + "\n";
    m_out += "  " + present + " = icmp ne ptr " + base + ", null\n";
    m_out += "  " + span + " = and i1 " + fits + ", " + present + "\n";
    std::string safe = span;
    if (write)
    {
        // A traced store must preserve per-lane trace/write interleaving.
        const std::string trace_ptr = newtemp();
        const std::string trace = newtemp();
        const std::string quiet = newtemp();
        safe = newtemp();
        m_out += "  " + trace_ptr + " = getelementptr i8, ptr %rt, i64 " +
                 std::to_string(offsetof(ee::s_ee_runtime, m_guest_store_trace_enabled)) + "\n";
        m_out += "  " + trace + " = load i8, ptr " + trace_ptr + "\n";
        m_out += "  " + quiet + " = icmp eq i8 " + trace + ", 0\n";
        m_out += "  " + safe + " = and i1 " + span + ", " + quiet + "\n";
    }
    m_out += "  br i1 " + safe + ", label %" + direct + ", label %" + fallback + "\n";
    m_out += direct + ":\n";
    const std::string pointer = newtemp();
    m_out += "  " + pointer + " = getelementptr i8, ptr " + base +
             ", i64 " + offset + "\n";
    return pointer;
}

void module_builder::emit_quadword_read(const std::string& address,
                                        const std::string& lo, const std::string& hi)
{
    // Callers have already masked or checked guest quadword alignment.
    const std::string suffix = std::to_string(m_temp_counter++);
    const std::string direct = "fastmem_quad_direct_" + suffix;
    const std::string slow = "fastmem_quad_slow_" + suffix;
    const std::string done = "fastmem_quad_done_" + suffix;
    const std::string pointer = emit_quadword_fastmem_gate(address, suffix, slow, false);
    const std::string direct_pair = newtemp();
    m_out += "  " + direct_pair + " = load <2 x i64>, ptr " + pointer + ", align 1\n";
    m_out += "  br label %" + done + "\n";
    m_out += slow + ":\n";
    // Shared entry-block slot retains existing ordered bus/FIFO behavior.
    const std::string slow_pair = newtemp();
    m_out += "  call void @ee_mem_read128_guest(ptr %rt, i32 " + address +
             ", ptr %quadword_read_slot)\n";
    m_out += "  " + slow_pair + " = load <2 x i64>, ptr %quadword_read_slot, align 16\n";
    m_out += "  br label %" + done + "\n";
    m_out += done + ":\n";
    const std::string pair = newtemp();
    m_out += "  " + pair + " = phi <2 x i64> [ " + direct_pair + ", %" + direct +
             " ], [ " + slow_pair + ", %" + slow + " ]\n";
    m_out += "  " + lo + " = extractelement <2 x i64> " + pair + ", i32 0\n";
    m_out += "  " + hi + " = extractelement <2 x i64> " + pair + ", i32 1\n";
}

void module_builder::emit_quadword_store(const ee::s_ee_instruction& ins,
                                         const std::string& effective,
                                         const std::string& affected,
                                         const std::string& lo, const std::string& hi)
{
    // The RAM probe either completes the entire untraced write or
    // fails without touching guest state. Only the latter path needs
    // diagnostic context, including the original unmasked address.
    const std::string suffix = std::to_string(m_temp_counter++);
    const std::string fallback = "quad_store_fallback_" + suffix;
    const std::string done = "quad_store_done_" + suffix;
    const std::string slow = "fastmem_quad_slow_" + suffix;
    const std::string pointer = emit_quadword_fastmem_gate(affected, suffix, slow, true);
    const std::string low_pair = newtemp();
    const std::string pair = newtemp();
    m_out += "  " + low_pair + " = insertelement <2 x i64> poison, i64 " + lo + ", i32 0\n";
    m_out += "  " + pair + " = insertelement <2 x i64> " + low_pair +
             ", i64 " + hi + ", i32 1\n";
    m_out += "  store <2 x i64> " + pair + ", ptr " + pointer + ", align 1\n";
    m_out += "  br label %" + done + "\n";
    m_out += slow + ":\n";
    const std::string fused = newtemp();
    const std::string ok = newtemp();
    m_out += "  " + fused + " = call i32 @ee_mem_try_write128_ram(ptr %rt, i32 " +
             affected + ", i64 " + lo + ", i64 " + hi + ")\n";
    m_out += "  " + ok + " = icmp ne i32 " + fused + ", 0\n";
    m_out += "  br i1 " + ok + ", label %" + done + ", label %" + fallback + "\n";
    m_out += fallback + ":\n";
    const auto trace_value = [&](uint8_t reg) -> std::string
    {
        if (reg == 0u)
        {
            return "0";
        }
        const auto found = m_cur_lo.find(reg);
        if (found != m_cur_lo.end())
        {
            return found->second;
        }
        const std::string value = newtemp();
        const std::string pointer = gptr_lo(reg);
        m_out += "  " + value + " = load i64, ptr " + pointer + "\n";
        return value;
    };
    const std::string base = trace_value(ins.rs);
    const std::string sp = trace_value(29u);
    const std::string fp = trace_value(30u);
    const std::string ra = trace_value(31u);
    m_out += "  call void @ee_store_quadword(ptr %rt, i32 " +
             std::to_string(ins.pc) + ", i32 " + std::to_string(ins.opcode_word) +
             ", i32 " + effective + ", i32 " + affected +
             ", i64 " + lo + ", i64 " + hi + ", i64 " + base +
             ", i64 " + sp + ", i64 " + fp + ", i64 " + ra + ")\n";
    m_out += "  br label %" + done + "\n";
    m_out += done + ":\n";
}

} // namespace llvm
