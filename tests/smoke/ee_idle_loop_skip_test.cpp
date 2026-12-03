// Host-only idle-loop skip: eligibility of retail-shaped poll loops and the
// side-effect-free prediction of their next iteration.

#include "ee_idle_loop_skip.h"

#include <cstdio>
#include <string_view>
#include <map>
#include <vector>

namespace
{
int g_pass = 0;
int g_fail = 0;

void check(bool ok, const char* name)
{
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    (ok ? g_pass : g_fail)++;
}

struct s_code
{
    uint32_t base = 0u;
    std::vector<uint32_t> words;

    constexpr bool operator()(uint32_t pc, uint32_t* word) const
    {
        if (pc < base || pc >= base + 4u * words.size() || (pc & 3u) != 0u)
        {
            return false;
        }
        *word = words[(pc - base) / 4u];
        return true;
    }
};

// Retail SDBZ VSync wait at 0x00175210:
//   lw v0,0(v1) ; andi v0,v0,4 ; bne v0,zero,exit ; nop
//   lw v0,0(sp) ; beq v0,zero,0x00175210 ; nop
const s_code k_vsync = {0x00175210u, {
    0x8c620000u, 0x30420004u, 0x14400004u, 0x00000000u,
    0x8fa20000u, 0x1040fffau, 0x00000000u}};

struct s_memory
{
    std::map<uint32_t, uint64_t> values;
    bool refuse = false;
    mutable int reads = 0;

    bool operator()(uint32_t address, uint32_t, uint64_t* raw) const
    {
        ++reads;
        if (refuse)
        {
            return false;
        }
        const auto found = values.find(address);
        *raw = found != values.end() ? found->second : 0u;
        return true;
    }
};
// Keep vector-owning fixtures non-const during constant evaluation:
// GCC 15 rejects construction of some const aggregate vector subobjects.
// The analyzer still receives the same read-only instruction words.
consteval bool test_rejected_loops()
{
    struct s_rejected
    {
        const char* name;
        s_code code;
        const char* reason;
    };
    s_rejected rejected[] = {
        {"store inside the loop", {0x00300000u, {
            0xac400000u,   // sw   zero,0(v0)
            0x1000fffeu,   // b    0x00300000
            0x00000000u}}, "unsupported instruction"},
        {"loop-carried counter", {0x00300000u, {
            0x25080001u,   // addiu t0,t0,1
            0x1509fffeu,   // bne   t0,t1,0x00300000
            0x00000000u}}, "loop-carried register"},
        {"branch-likely backedge", {0x00300000u, {
            0x8c820000u,   // lw   v0,0(a0)
            0x5040fffeu,   // beql v0,zero,0x00300000
            0x00000000u}}, "unsupported instruction"},
        {"call inside the loop", {0x00300000u, {
            0x0c0c0000u,   // jal  0x00300000
            0x00000000u,
            0x1000fffdu,   // b    0x00300000
            0x00000000u}}, "unsupported instruction"},
        {"branch into the loop body", {0x00300000u, {
            0x8c820000u,   // lw   v0,0(a0)
            0x10400001u,   // beq  v0,zero,0x0030000c (inside)
            0x00000000u,
            0x8c830004u,   // lw   v1,4(a0)
            0x1000fffbu,   // b    0x00300000
            0x00000000u}}, "branch into the loop body"},
        {"syscall inside the loop", {0x00300000u, {
            0x0000000cu,   // syscall
            0x1000fffeu,
            0x00000000u}}, "unsupported instruction"},
    };
    for (const s_rejected& item : rejected)
    {
        ee::s_idle_loop_shape shape = ee::analyze_idle_loop(item.code.base, item.code);
        const bool ok = !shape.eligible && std::string_view(shape.reason) == item.reason;
        if (!ok)
        {
            return false;
        }
    }

    s_code no_backedge = {0x00300000u, std::vector<uint32_t>(40u, 0u)};
    return !ee::analyze_idle_loop(0x00300000u, no_backedge).eligible;
}

static_assert(test_rejected_loops(), "unsafe idle-loop shape accepted");

consteval bool test_idle_probe_entry_candidate()
{
    constexpr uint32_t headers[] = {0x1000u, 0x2000u};
    for (uint32_t mask = 0u; mask < 8u; ++mask)
    {
        const bool eligible = (mask & 1u) != 0u;
        const bool event_timed = (mask & 2u) != 0u;
        const bool member = (mask & 4u) != 0u;
        const uint32_t pc = member ? 0x2000u : 0x3000u;
        const bool eager = ee::idle_probe_entry_candidate(
            headers, pc, eligible, event_timed, false);
        const bool lazy = ee::idle_probe_entry_candidate(
            headers, pc, eligible, event_timed, true);
        const bool old_arm = eligible && (!event_timed || member);
        const bool new_arm = eligible && (!event_timed || lazy);
        if (eager != member || lazy != (eligible && event_timed && member) ||
            old_arm != new_arm ||
            (event_timed && old_arm && eager != lazy))
        {
            return false;
        }
    }
    return !ee::idle_probe_entry_candidate({}, 0x1000u, true, true, true);
}
static_assert(test_idle_probe_entry_candidate(), "idle probe lookup changed admission");

consteval bool test_idle_prediction()
{
    s_code code{0x00200000u, {0x80820000u, 0x0441fffeu, 0u}};
    auto shape = ee::analyze_idle_loop(code.base, code);
    uint64_t gpr[32]{};
    gpr[4] = 0x00400000u;
    gpr[2] = 0x12345678u;

    uint64_t value = 0x7fu;
    bool refuse = false;
    const auto load = [&](uint32_t address, uint32_t width, uint64_t* raw)
    {
        if (refuse || address != 0x00400000u || width != 1u)
        {
            return false;
        }
        *raw = value;
        return true;
    };

    uint32_t executed = 0u;
    if (!shape.eligible || ee::predict_idle_iteration(shape, gpr, load, &executed)
            != ee::e_idle_iteration::loops || executed != 3u)
    {
        return false;
    }
    value = 0x80u;
    if (ee::predict_idle_iteration(shape, gpr, load, &executed)
            != ee::e_idle_iteration::exits || executed != 0u)
    {
        return false;
    }
    refuse = true;
    return ee::predict_idle_iteration(shape, gpr, load, &executed)
            == ee::e_idle_iteration::unsupported &&
        executed == 0u && gpr[2] == 0x12345678u;
}

static_assert(test_idle_prediction(), "idle-loop prediction semantics");

consteval bool test_idle_shape_identity()
{
    s_code code{0x00200000u, {0x80820000u, 0x0441fffeu, 0u}};
    auto shape = ee::analyze_idle_loop(code.base, code);
    if (!ee::idle_loop_shape_matches(shape, code))
    {
        return false;
    }
    code.words[2] = 1u; // delay-slot mutation must prevent arming
    if (ee::idle_loop_shape_matches(shape, code))
    {
        return false;
    }
    code.words[2] = 0u;
    if (!ee::idle_loop_shape_matches(shape, code))
    {
        return false;
    }
    code.words.pop_back(); // even an expected zero requires backing
    if (ee::idle_loop_shape_matches(shape, code))
    {
        return false;
    }
    shape.eligible = false;
    return !ee::idle_loop_shape_matches(shape, code);
}

static_assert(test_idle_shape_identity(), "idle probe must reject stale or missing instruction bytes");

// Compare the actual polling ALU against independently expressed guest
// operations, including ignored upper bits and negative shift operands.
consteval bool test_idle_scalar_operations()
{
    using namespace ee::idle_loop_detail;
    uint64_t gpr[32]{};
    gpr[4] = 0x8000000080000000ull;
    gpr[5] = 0x0123456780000000ull;
    for (uint32_t shift = 0u; shift < 32u; ++shift)
    {
        const uint32_t word = (5u << 16u) | (6u << 11u) | (shift << 6u);
        const uint64_t expected_word = UINT64_MAX << (31u - shift);
        const uint64_t expected_double = UINT64_MAX << (63u - shift);
        if (alu(word | 3u, gpr) != expected_word ||
            alu((word ^ ((5u ^ 4u) << 16u)) | 0x3bu, gpr) !=
                (expected_double | (uint64_t{1} << (31u - shift))) ||
            alu((word ^ ((5u ^ 4u) << 16u)) | 0x3fu, gpr) !=
                (UINT64_MAX << (31u - shift)))
        {
            return false;
        }
    }
    return alu(0x0085302au, gpr) == 1u &&
        alu(0x2886ffffu, gpr) == 1u &&
        extend_load(0x80000000u, 0x80u) == 0xffffffffffffff80ull &&
        extend_load(0x84000000u, 0x8000u) == 0xffffffffffff8000ull &&
        extend_load(0x8c000000u, 0x80000000u) == 0xffffffff80000000ull;
}

static_assert(test_idle_scalar_operations(), "shared scalar arithmetic in idle-loop prediction");


} // namespace

int main()
{
    using ee::e_idle_iteration;

    static_assert(ee::idle_skip_reaches_event(21u, 20u, true));
    static_assert(ee::idle_skip_reaches_event(20u, 20u, true));
    static_assert(!ee::idle_skip_reaches_event(19u, 20u, true));
    static_assert(!ee::idle_skip_reaches_event(21u, 20u, false));

    check(ee::idle_loop_iteration_budget(20u, 7u, 100u) == 3u,
          "event-bounded skip reaches the first loop header past the deadline");
    check(ee::idle_loop_iteration_budget(20u, 7u, 2u) == 2u,
          "event-bounded skip respects the configured safepoint limit");
    check(ee::idle_loop_iteration_budget(0u, 7u, 100u) == 0u &&
              ee::idle_loop_iteration_budget(20u, 0u, 100u) == 0u,
          "event-bounded skip refuses empty or invalid iteration budgets");

    const ee::s_idle_loop_shape vsync = ee::analyze_idle_loop(0x00175210u, k_vsync);
    check(vsync.eligible && vsync.words.size() == 7u &&
              vsync.backedge_pc == 0x00175224u,
          "retail VSync poll loop is an eligible 7-instruction loop");

    uint64_t gpr[32] = {};
    gpr[3] = 0x1000f000u;   // v1: INTC_STAT
    gpr[29] = 0x01ff0000u;  // sp
    gpr[2] = 0x12345678u;   // stale v0 is overwritten before any use

    s_memory memory;
    check(ee::predict_idle_iteration(vsync, gpr, memory) == e_idle_iteration::loops,
          "no VBlank bit and zero flag keeps polling");
    memory.values[0x1000f000u] = 4u;
    check(ee::predict_idle_iteration(vsync, gpr, memory) == e_idle_iteration::exits,
          "INTC_STAT VBlank-start bit leaves the loop");
    memory.values[0x1000f000u] = 0u;
    memory.values[0x01ff0000u] = 1u;
    check(ee::predict_idle_iteration(vsync, gpr, memory) == e_idle_iteration::exits,
          "nonzero stack flag leaves through the backedge fall-through");
    memory.values.clear();
    memory.refuse = true;
    check(ee::predict_idle_iteration(vsync, gpr, memory) == e_idle_iteration::unsupported,
          "a load the host refuses makes the iteration unsupported");
    check(gpr[2] == 0x12345678u, "prediction never writes guest registers");

    // Byte loads are sign extended exactly as LB does.
    const s_code byte_poll = {0x00200000u, {
        0x80820000u,   // lb   v0,0(a0)
        0x0441fffeu,   // bgez v0,0x00200000
        0x00000000u}};
    const ee::s_idle_loop_shape byte_shape = ee::analyze_idle_loop(0x00200000u, byte_poll);
    s_memory byte_memory;
    uint64_t byte_gpr[32] = {};
    byte_gpr[4] = 0x00400000u;
    byte_memory.values[0x00400000u] = 0x7fu;
    check(byte_shape.eligible &&
              ee::predict_idle_iteration(byte_shape, byte_gpr, byte_memory) ==
                  e_idle_iteration::loops,
          "positive LB byte keeps a BGEZ poll looping");
    byte_memory.values[0x00400000u] = 0x80u;
    check(ee::predict_idle_iteration(byte_shape, byte_gpr, byte_memory) ==
              e_idle_iteration::exits,
          "LB sign-extends 0x80 so BGEZ falls through");

    // A forward branch can bypass an instruction, but its delay slot
    // executes on both paths. The merge reads a definitely assigned v1.
    const s_code forward_poll = {0x00310000u, {
        0x8c820000u,   // lw v0,0(a0)
        0x10400002u,   // beq v0,zero,merge
        0x24030001u,   // addiu v1,zero,1 (delay slot)
        0x24030002u,   // addiu v1,zero,2
        0x00601021u,   // merge: addu v0,v1,zero
        0x1000fffau,   // b header
        0x00000000u}};
    const auto forward_shape = ee::analyze_idle_loop(
        forward_poll.base, forward_poll, true);
    s_memory forward_memory;
    uint64_t forward_gpr[32] = {};
    forward_gpr[4] = 0x00400000u;
    uint32_t executed = 0u;
    check(forward_shape.eligible &&
        ee::predict_idle_iteration(forward_shape, forward_gpr,
            forward_memory, &executed) == e_idle_iteration::loops &&
        executed == 6u, "taken forward branch charges only executed instructions");
    forward_memory.values[0x00400000u] = 1u;
    check(ee::predict_idle_iteration(forward_shape, forward_gpr,
        forward_memory, &executed) == e_idle_iteration::loops &&
        executed == 7u, "fallthrough charges the complete loop");
    forward_memory.refuse = true;
    check(ee::predict_idle_iteration(forward_shape, forward_gpr,
        forward_memory, &executed) == e_idle_iteration::unsupported &&
        executed == 0u, "unsupported prediction publishes no loop charge");
    auto carried = forward_poll;
    carried.words[2] = 0u; // v1 now has no reaching write on the taken path.
    const auto carried_shape = ee::analyze_idle_loop(carried.base, carried, true);
    check(!carried_shape.eligible &&
        std::string_view(carried_shape.reason) == "loop-carried register" &&
        carried_shape.carried_read_pc == carried.base + 16u &&
        carried_shape.carried_read_register == 3u,
        "merge identifies the register and PC lacking an incoming write");
    auto delay_entry = forward_poll;
    delay_entry.words[1] = 0x10400004u; // target the final branch delay slot.
    check(!ee::analyze_idle_loop(delay_entry.base, delay_entry, true).eligible,
        "forward branch into a delay slot is rejected");
    auto secondary_loop = forward_poll;
    secondary_loop.words[4] = 0x1000fffdu; // backwards to index 2.
    secondary_loop.words[5] = 0u;
    secondary_loop.words.push_back(0x1000fff8u);
    secondary_loop.words.push_back(0u);
    check(!ee::analyze_idle_loop(secondary_loop.base, secondary_loop, true).eligible,
        "secondary backward edge is rejected");

    std::printf("ee_idle_loop_skip_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
