#pragma once
#include <cstdint>
#include <vector>

// Adapted from d2r-mobile (MIT, copyright 2026 jhaizhou), revision
// f1e4b081af8ea65d95f0bf490a568cb657c3917e. SPIRV-Tools is Apache-2.0.
enum class XbgInlineResult { Unchanged, Changed, Invalid };
XbgInlineResult xbg_inline_subgroup_helpers(std::vector<uint32_t> &words);

// Preserve every referenced output component while dropping trailing unused members.
XbgInlineResult xbg_trim_unused_vertex_outputs(std::vector<uint32_t> &words);

XbgInlineResult xbg_optimize_compute_instructions(std::vector<uint32_t> &words);
