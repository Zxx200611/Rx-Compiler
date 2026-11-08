#pragma once

#include "AstBuild.hpp"
#include <cstdint>
#include <map>
#include <memory>

namespace rxast {

enum class TypeKind { Unit, Never, I32, U32, Isize, Usize, Bool, Struct, Ref, Array, Box, Vec };
struct ResolvedType;
using ResolvedTy = std::shared_ptr<const ResolvedType>;
struct ResolvedType {
    TypeKind kind;
    std::string name;
    ResolvedTy element;
    bool mut = false;
    std::uint64_t length = 0;
};
struct FunctionInfo {
    const FunctionDecl* declaration = nullptr;
    std::string owner;
    std::vector<ResolvedTy> parameters;
    ResolvedTy receiver, result;
};
struct StructInfo {
    const StructDecl* declaration = nullptr;
    std::vector<std::pair<std::string, ResolvedTy>> fields;
};
struct ConstantInfo { ResolvedTy type; std::uint64_t value = 0; };
struct ExpressionInfo {
    ResolvedTy type, expected;
    std::string symbol; // Resolved constant or function name, when applicable.
    std::string method; // Selected user method; empty for a builtin.
    unsigned receiverDereferences = 0;
    unsigned receiverBorrow = 0; // 0: none, 1: shared, 2: mutable.
    bool place = false;
};
struct SemanticInfo {
    std::map<const Expr*, ExpressionInfo> expressions;
    std::map<const LetStmt*, ResolvedTy> locals;
    std::map<std::string, FunctionInfo> functions;
    std::map<std::string, StructInfo> structures;
    std::map<std::string, ConstantInfo> constants;
};

struct SemanticResult {
    std::vector<Diagnostic> diagnostics;
    SemanticInfo info;
    explicit operator bool() const noexcept { return diagnostics.empty(); }
};

SemanticResult checkProgram(const Program& program);
SemanticResult checkSource(const std::string& source, std::string sourceName = {});

} // namespace rxast
