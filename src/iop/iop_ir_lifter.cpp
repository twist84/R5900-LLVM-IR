#include "iop_ir_lifter.h"

namespace iop
{
std::string iop_lift_module_ir(const s_iop_ir_module& module,
    const std::string& symbol)
{
    return mips::lift_module_ir(mips::e_ir_target::iop, module, symbol);
}

bool iop_lift_regions_ir(const s_iop_ir_module& module,
    const std::vector<std::vector<uint32_t>>& regions,
    const std::string& symbol, std::vector<std::string>* code,
    std::string* dispatcher)
{
    return mips::lift_regions_ir(mips::e_ir_target::iop, module, regions, symbol,
        code, dispatcher);
}

std::string iop_table_module_ir(const std::vector<s_iop_ir_table_entry>& entries,
    bool windows_exports)
{
    return mips::table_module_ir(mips::e_ir_target::iop, entries, windows_exports);
}
} // namespace iop
