#pragma once

#include <cstddef>
#include <cstdint>

namespace iop
{
class c_kernel;
}

namespace ee::runner_detail
{
void dump_iop_rpc_wait_threads(
    const iop::c_kernel& kernel, uint32_t semaphore_id, uint32_t turn
);
void dump_pending_iop_guest_rpc(
    const iop::c_kernel& kernel, uint64_t ee_dispatches,
    size_t pending_calls, const char* phase
);
}
