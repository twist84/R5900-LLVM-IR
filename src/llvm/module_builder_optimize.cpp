#include "module_builder.h"

#include <cctype>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace llvm
{
  // ---- IR text optimisation passes (Phase 7) ----

namespace {

bool is_pure_binop_def(const std::string& line, std::string* def_out,
                       std::string* rhs_out)
{
    // Match: "  %tN = <op> <ty> <ops...>"  (no call, load, store, br, ret)
    size_t p = 0;
    while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
    if (p >= line.size() || line[p] != '%') return false;
    // Only optimizer-generated temporaries (%t followed by digits) are
    // eligible for textual CSE/DCE. Named SSA values such as %trace_enabled,
    // %trace_ptr_field and %trace_ptr are part of the instruction-count
    // helper and must remain defined. The previous prefix-only check
    // mistakenly classified any %trace_* value as a disposable %tN.
    if (p + 2 >= line.size() || line[p + 1] != 't' ||
        !std::isdigit(static_cast<unsigned char>(line[p + 2])))
    {
        return false;
    }
    size_t name_end = p + 3;
    while (name_end < line.size() &&
           std::isdigit(static_cast<unsigned char>(line[name_end])))
    {
        ++name_end;
    }
    if (name_end < line.size() &&
        (std::isalnum(static_cast<unsigned char>(line[name_end])) ||
         line[name_end] == '_'))
    {
        return false;
    }
    size_t eq = line.find('=', name_end);
    if (eq == std::string::npos) return false;
    std::string def = line.substr(p, name_end - p);

    size_t rhs = eq + 1;
    while (rhs < line.size() && (line[rhs] == ' ' || line[rhs] == '\t')) ++rhs;
    // Reject side-effecting / memory ops.
    static const char* ban[] = {
        "call ", "load ", "store ", "br ", "ret ", "phi ", "alloca ",
        "invoke ", "landingpad ", "atomicrmw ", "cmpxchg "
    };
    for (const char* b : ban) {
        if (line.compare(rhs, std::strlen(b), b) == 0) return false;
    }
    if (def_out) *def_out = def;
    if (rhs_out) *rhs_out = line.substr(rhs);
    return true;
}

} // namespace

std::string module_builder::optimize_ir(const std::string& ir, int level)
{
    if (level <= 0) return ir;

    // Split into lines (preserve empties for readability).
    std::vector<std::string> lines;
    {
        std::string::size_type start = 0;
        while (start < ir.size()) {
            auto nl = ir.find('\n', start);
            if (nl == std::string::npos) {
                lines.push_back(ir.substr(start));
                break;
            }
            lines.push_back(ir.substr(start, nl - start));
            start = nl + 1;
        }
    }

    // ---- Level 1: preserve architectural state stores ----
    // Every store emitted by the current EE backend writes architectural CPU
    // or VU0 state.  The old "dead store" pass treated a value used only by a
    // store as dead, but that store is itself an observable side effect.  It
    // also failed to canonicalise distinct GEP temporaries that can alias the
    // same HI/LO or GPR field, so it could remove writes that a later load
    // observes (e.g. MTHI1 followed by MFHI1).
    //
    // Keep all stores until we have memory-effect/alias analysis capable of
    // proving a write redundant.  Level 1 intentionally performs no store
    // elimination; higher levels still optimise pure SSA expressions.

    // ---- Level 2: local common-subexpression elimination ----
    // Within a basic block (between labels / terminators), if two pure binops
    // share an identical RHS, rewrite later uses of the second def to the first.
    if (level >= 2) {
        std::map<std::string, std::string> rewrite; // old %t -> canonical %t
        std::map<std::string, std::string> rhs_to_def; // rhs text -> first def
        std::vector<std::string> cse_out;
        cse_out.reserve(lines.size());

        auto flush_block = [&]() {
            rhs_to_def.clear();
        };

        for (const auto& line : lines) {
            size_t lead = 0;
            while (lead < line.size() &&
                   (line[lead] == ' ' || line[lead] == '\t'))
                ++lead;

            // Label or terminator → end of local CSE scope.
            bool is_label = !line.empty() && line.back() == ':' &&
                            line.find('=') == std::string::npos;
            bool is_term =
                line.compare(lead, 3, "br ") == 0 ||
                line.compare(lead, 4, "ret ") == 0;
            if (is_label || is_term) {
                if (is_term) {
                    // Still emit terminator after applying rewrites.
                } else {
                    flush_block();
                    cse_out.push_back(line);
                    continue;
                }
            }

            std::string def, rhs;
            if (is_pure_binop_def(line, &def, &rhs)) {
                // Apply prior rewrites to RHS so CSE chains.
                std::string rhs2 = rhs;
                for (const auto& kv : rewrite) {
                    size_t p = 0;
                    while ((p = rhs2.find(kv.first, p)) != std::string::npos) {
                        // Ensure token boundary (simple digit/alpha end).
                        size_t end = p + kv.first.size();
                        if (end < rhs2.size() &&
                            (std::isalnum(static_cast<unsigned char>(rhs2[end])) ||
                             rhs2[end] == '_')) {
                            p = end;
                            continue;
                        }
                        rhs2.replace(p, kv.first.size(), kv.second);
                        p += kv.second.size();
                    }
                }
                auto it = rhs_to_def.find(rhs2);
                if (it != rhs_to_def.end()) {
                    rewrite[def] = it->second;
                    continue; // drop duplicate pure def
                }
                rhs_to_def[rhs2] = def;
                // Rebuild line with rewritten RHS if needed.
                if (rhs2 != rhs) {
                    size_t eq = line.find('=');
                    cse_out.push_back(line.substr(0, eq + 1) + " " + rhs2);
                } else {
                    cse_out.push_back(line);
                }
                if (is_term) flush_block();
                continue;
            }

            // Rewrite operands in non-pure lines.
            std::string rewritten = line;
            for (const auto& kv : rewrite) {
                size_t p = 0;
                while ((p = rewritten.find(kv.first, p)) != std::string::npos) {
                    size_t end = p + kv.first.size();
                    if (end < rewritten.size() &&
                        (std::isalnum(static_cast<unsigned char>(rewritten[end])) ||
                         rewritten[end] == '_')) {
                        p = end;
                        continue;
                    }
                    rewritten.replace(p, kv.first.size(), kv.second);
                    p += kv.second.size();
                }
            }
            cse_out.push_back(rewritten);
            if (is_term) flush_block();
        }
        lines.swap(cse_out);
    }

    // ---- Level 3: dead temp elimination ----
    // Drop pure %tN = ... definitions whose result is never used.
    if (level >= 3) {
        // Iterate to fixed point (removing a def can kill more).
        for (int pass = 0; pass < 4; ++pass) {
            std::set<std::string> used;
            for (const auto& line : lines) {
                auto eq = line.find('=');
                size_t scan = (eq != std::string::npos) ? eq + 1 : 0;
                size_t pos = scan;
                while ((pos = line.find("%t", pos)) != std::string::npos) {
                    size_t end = pos + 2;
                    while (end < line.size() &&
                           std::isdigit(static_cast<unsigned char>(line[end])))
                        ++end;
                    if (end > pos + 2)
                        used.insert(line.substr(pos, end - pos));
                    pos = end;
                }
            }
            std::vector<std::string> kept;
            kept.reserve(lines.size());
            bool removed = false;
            for (const auto& line : lines) {
                std::string def, rhs;
                if (is_pure_binop_def(line, &def, &rhs) &&
                    used.find(def) == used.end()) {
                    removed = true;
                    continue;
                }
                kept.push_back(line);
            }
            lines.swap(kept);
            if (!removed) break;
        }
    }

    std::string result;
    result.reserve(ir.size());
    for (size_t i = 0; i < lines.size(); ++i) {
        result += lines[i];
        result += '\n';
    }
    return result;
}

} // namespace llvm
