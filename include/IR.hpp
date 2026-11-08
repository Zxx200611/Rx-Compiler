#pragma once

#include "Semantic.hpp"

#include <string>

namespace rxast {

// The input must have passed checkProgram. The result is a complete LLVM
// module for the RV32IM/ILP32 target, including a C-compatible main wrapper.
std::string generateIR(const Program& program, const SemanticInfo& semantics);

} // namespace rxast
