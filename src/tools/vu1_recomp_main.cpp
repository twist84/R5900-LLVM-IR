#include "ee_vu1_ir.h"
#include "ee_fmac_policy.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace
{
void print_pcs(const char* name, const std::bitset<2048>& pcs)
{
    std::fprintf(stderr, ",\"%s\":[", name);
    bool first = true;
    for (uint32_t i = 0u; i < pcs.size(); ++i)
    {
        if (pcs.test(i))
        {
            std::fprintf(stderr, "%s%u", first ? "" : ",", i * 8u);
            first = false;
        }
    }
    std::fputc(']', stderr);
}

void print_admission(const ee::s_ee_vu1_cfg_admission& a, bool supported)
{
    const auto boolean = [](bool value) { return value ? "true" : "false"; };
    std::fprintf(stderr,
        "VU1 CFG admission: {\"supported\":%s,\"straight\":%s,\"graph_bounded\":%s,"
        "\"reached\":%zu,\"has_q\":%s,\"has_p\":%s,\"ready_admitted\":%s,"
        "\"state_cap\":%s,\"states\":%u,\"fixed_stalls\":%u",
        boolean(supported), boolean(a.m_straight), boolean(a.m_graph_bounded),
        a.m_reached.count(), boolean(a.m_has_q), boolean(a.m_has_p),
        boolean(a.m_ready_admitted), boolean(a.m_state_cap), a.m_states, a.m_fixed_stalls);
    print_pcs("indirect_pcs", a.m_indirect);
    print_pcs("incomplete_pcs", a.m_incomplete);
    print_pcs("ambiguous_npc_pcs", a.m_ambiguous_npc);
    print_pcs("ambiguous_end_pcs", a.m_ambiguous_end);
    print_pcs("link_continuations", a.m_link_continuations);
    print_pcs("dead_mac_pcs", a.m_dead_mac);
    std::fputs("}\n", stderr);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::strcmp(argv[1], "--arithmetic-policy") == 0)
    {
        std::puts(ee::k_fmac_arithmetic_policy);
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--vu1-aot-abi") == 0)
    {
        std::printf("%u\n", static_cast<unsigned int>(ee::k_fmac_vu1_aot_abi));
        return 0;
    }
    bool scalar_readiness = false;
    bool cfg_admission = false;
    uint32_t register_pilots = 0u;
    if (argc < 4)
    {
        std::fprintf(stderr, "usage: vu1_recomp CODE.bin BYTE_PC OUTPUT.ll [--scalar-readiness] [--register-pilots=1..511] [--cfg-admission]\n");
        return 2;
    }
    for (int i = 4; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--scalar-readiness") == 0)
        {
            scalar_readiness = true;
        }
        else if (std::strcmp(argv[i], "--cfg-admission") == 0)
        {
            cfg_admission = true;
        }
        else if (std::strncmp(argv[i], "--register-pilots=", 18) == 0)
        {
            char* mask_end = nullptr;
            errno = 0;
            const unsigned long mask = std::strtoul(argv[i] + 18, &mask_end, 10);
            if (errno != 0 || mask_end == argv[i] + 18 || *mask_end != '\0' ||
                mask == 0u || mask > 511u)
            {
                return 2;
            }
            register_pilots = static_cast<uint32_t>(mask);
        }
        else
        {
            return 2;
        }
    }
    char* end = nullptr;
    errno = 0;
    const unsigned long start = std::strtoul(argv[2], &end, 0);
    if (errno != 0 || end == argv[2] || *end != '\0' ||
        start >= ee::c_ee_vu1::k_memory_size || (start & 7u) != 0u)
    {
        return 2;
    }
    std::array<uint8_t, ee::c_ee_vu1::k_memory_size> code{};
    std::ifstream input(argv[1], std::ios::binary);
    if (!input.read(reinterpret_cast<char*>(code.data()), code.size()) ||
        input.peek() != std::char_traits<char>::eof())
    {
        std::fprintf(stderr, "VU1 capture must contain exactly 16 KiB\n");
        return 2;
    }
#if defined(_WIN32)
    constexpr bool windows_exports = true;
#else
    constexpr bool windows_exports = false;
#endif
    ee::s_ee_vu1_cfg_admission admission{};
    const auto ir = ee::vu1_aot_module_ir(code, static_cast<uint32_t>(start),
        windows_exports, scalar_readiness, register_pilots, cfg_admission ? &admission : nullptr);
    if (cfg_admission)
    {
        print_admission(admission, !ir.empty());
    }
    if (ir.empty())
    {
        std::puts("VU1 program outside current supported control-flow/instruction subset");
        return 3;
    }
    std::ofstream output(argv[3], std::ios::binary);
    output << ir;
    output.close();
    return output ? 0 : 1;
}
