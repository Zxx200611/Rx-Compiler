#include "IR.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace rxast {
namespace {
using Ty = ResolvedTy;
using K = TypeKind;

struct Value { Ty type; std::string value, place; };
struct LoopTarget { std::string next, done, result; Ty type; bool hasExit = false; };

class Generator {
    const SemanticInfo& sem;
    std::ostringstream module, body, entryAllocas;
    unsigned serial = 0;
    bool closed = false;
    std::vector<std::map<std::string, Value>> scopes;
    std::vector<LoopTarget> loops;
    Ty resultType;
    std::map<std::string, Ty> equalityHelpers, cloneHelpers;

    std::string id() { return "%v" + std::to_string(++serial); }
    std::string label(const char* prefix) { return std::string(prefix) + std::to_string(++serial); }
    void emit(const std::string& line) { if (!closed) body << "  " << line << '\n'; }
    void block(const std::string& name) { body << name << ":\n"; closed = false; }
    void branch(const std::string& name) { emit("br label %" + name); closed = true; }
    void conditional(const std::string& cond, const std::string& yes, const std::string& no) {
        emit("br i1 " + cond + ", label %" + yes + ", label %" + no); closed = true;
    }
    Ty ty(const Expr* e) const { return sem.expressions.at(e).type; }
    std::string ir(Ty t) const {
        switch (t->kind) {
        case K::Unit: case K::Never: return "i8";
        case K::Bool: return "i1";
        case K::I32: case K::U32: case K::Isize: case K::Usize: return "i32";
        case K::Ref: case K::Box: return "ptr";
        case K::Vec: return "{ ptr, i32, i32 }";
        case K::Array: return "[" + std::to_string(t->length) + " x " + ir(t->element) + "]";
        case K::Struct: return "%struct." + t->name;
        }
        throw std::runtime_error("invalid resolved type");
    }
    std::string typeKey(Ty t) const {
        switch (t->kind) {
        case K::Struct: return "s" + std::to_string(t->name.size()) + t->name;
        case K::Ref: return "r" + typeKey(t->element);
        case K::Box: return "b" + typeKey(t->element);
        case K::Vec: return "v" + typeKey(t->element);
        case K::Array: return "a" + std::to_string(t->length) + "_" + typeKey(t->element);
        default: return "p" + std::to_string(static_cast<int>(t->kind));
        }
    }
    bool same(Ty a, Ty b) const {
        return a && b && a->kind == b->kind && a->name == b->name &&
               a->length == b->length && ((!a->element && !b->element) || same(a->element, b->element));
    }
    std::string size(Ty t) {
        auto p = id(); emit(p + " = getelementptr " + ir(t) + ", ptr null, i32 1");
        auto n = id(); emit(n + " = ptrtoint ptr " + p + " to i32"); return n;
    }
    std::string slot(Ty t) { auto p = id(); entryAllocas << "  " << p << " = alloca " << ir(t) << '\n'; return p; }
    std::string completedBody() const {
        auto out = body.str();
        const auto entry = out.find("entry:\n");
        if (entry != std::string::npos) out.insert(entry + 7, entryAllocas.str());
        return out;
    }
    std::string load(Ty t, const std::string& p) { auto v = id(); emit(v + " = load " + ir(t) + ", ptr " + p); return v; }
    void store(Ty t, const std::string& v, const std::string& p) { emit("store " + ir(t) + " " + v + ", ptr " + p); }
    Value value(Ty t, const std::string& v) { return {t, v, {}}; }
    Value address(Ty t, const std::string& p) { return {t, {}, p}; }
    std::string
    read(Value v) { return v.place.empty() ? v.value : load(v.type, v.place); }
    std::string place(Value v) { if (!v.place.empty()) return v.place; auto p = slot(v.type); store(v.type, v.value, p); return p; }
    std::string fieldPtr(Ty owner, const std::string& base, const std::string& field) {
        auto& fields = sem.structures.at(owner->name).fields;
        for (std::size_t i = 0; i < fields.size(); ++i) if (fields[i].first == field) {
            auto p = id(); emit(p + " = getelementptr " + ir(owner) + ", ptr " + base + ", i32 0, i32 " + std::to_string(i)); return p;
        }
        throw std::runtime_error("unresolved field");
    }
    std::string elementPtr(Ty array, const std::string& base, const std::string& index) {
        auto p = id(); emit(p + " = getelementptr " + ir(array) + ", ptr " + base + ", i32 0, i32 " + index); return p;
    }
    std::string ownerName(const PathSegment& s) const { return s.name == "Self" ? currentOwner : s.name; }
    std::string currentOwner;
    std::string pathName(const Path& p) const {
        return p.segments.size() == 1 ? p.segments[0].name : ownerName(p.segments[0]) + "::" + p.segments[1].name;
    }
    static std::string symbol(const std::string& name) {
        if (name == "main") return "@rx_source_main";
        static constexpr char hex[] = "0123456789abcdef";
        std::string out = "@rx_f";
        for (unsigned char c : name) { out += hex[c >> 4]; out += hex[c & 15]; }
        return out;
    }
    std::string coerced(Value v, Ty expected) {
        if (!expected || v.type->kind == K::Never) return read(v);
        if (v.type->kind == K::Ref && expected->kind == K::Ref) {
            Ty from = v.type->element;
            std::string p = read(v);
            while (from && !same(from, expected->element)) {
                if (from->kind != K::Ref && from->kind != K::Box) break;
                p = load(from, p); from = from->element;
            }
            return p;
        }
        return read(v);
    }
    std::string boolAnd(const std::string& a, const std::string& b) {
        auto r = id(); emit(r + " = and i1 " + a + ", " + b); return r;
    }
    std::string equal(Ty t, const std::string& left, const std::string& right) {
        if (t->kind == K::Struct || t->kind == K::Array || t->kind == K::Vec || t->kind == K::Box || t->kind == K::Ref) {
            auto key = typeKey(t); equalityHelpers.emplace(key, t);
            auto result = id();
            emit(result + " = call i1 @rx_eq_" + key + "(" + ir(t) + " " + left + ", " + ir(t) + " " + right + ")");
            return result;
        }
        return equalInline(t, left, right);
    }
    std::string equalInline(Ty t, const std::string& left, const std::string& right) {
        if (t->kind == K::Unit || t->kind == K::Never) return "true";
        if (t->kind == K::Ref) {
            auto a = load(t->element, left), b = load(t->element, right);
            return equal(t->element, a, b);
        }
        if (t->kind == K::Box) {
            auto a = load(t->element, left), b = load(t->element, right);
            return equal(t->element, a, b);
        }
        if (t->kind == K::Vec) {
            auto aData = id(), bData = id(), aLen = id(), bLen = id(), lengths = id();
            emit(aData + " = extractvalue " + ir(t) + " " + left + ", 0");
            emit(bData + " = extractvalue " + ir(t) + " " + right + ", 0");
            emit(aLen + " = extractvalue " + ir(t) + " " + left + ", 1");
            emit(bLen + " = extractvalue " + ir(t) + " " + right + ", 1");
            emit(lengths + " = icmp eq i32 " + aLen + ", " + bLen);
            auto counter = id(), answer = id();
            entryAllocas << "  " << counter << " = alloca i32\n  " << answer << " = alloca i1\n";
            emit("store i32 0, ptr " + counter); emit("store i1 " + lengths + ", ptr " + answer);
            auto head = label("eq.head"), step = label("eq.step"), done = label("eq.done");
            branch(head); block(head);
            auto i = id(), current = id(), more = id();
            emit(i + " = load i32, ptr " + counter); emit(current + " = load i1, ptr " + answer);
            emit(more + " = icmp ult i32 " + i + ", " + aLen);
            conditional(boolAnd(current, more), step, done);
            block(step); auto ap = id(), bp = id();
            emit(ap + " = getelementptr " + ir(t->element) + ", ptr " + aData + ", i32 " + i);
            emit(bp + " = getelementptr " + ir(t->element) + ", ptr " + bData + ", i32 " + i);
            auto eq = equal(t->element, load(t->element, ap), load(t->element, bp));
            emit("store i1 " + eq + ", ptr " + answer);
            auto next = id(); emit(next + " = add i32 " + i + ", 1"); emit("store i32 " + next + ", ptr " + counter);
            branch(head); block(done); return load(std::make_shared<ResolvedType>(ResolvedType{K::Bool, {}, {}, false, 0}), answer);
        }
        if (t->kind == K::Struct || t->kind == K::Array) {
            std::string all = "true";
            if (t->kind == K::Struct) {
                auto& fields = sem.structures.at(t->name).fields;
                for (std::size_t i = 0; i < fields.size(); ++i) {
                    auto a = id(), b = id();
                    emit(a + " = extractvalue " + ir(t) + " " + left + ", " + std::to_string(i));
                    emit(b + " = extractvalue " + ir(t) + " " + right + ", " + std::to_string(i));
                    all = boolAnd(all, equal(fields[i].second, a, b));
                }
            } else for (std::uint64_t i = 0; i < t->length; ++i) {
                auto a = id(), b = id();
                emit(a + " = extractvalue " + ir(t) + " " + left + ", " + std::to_string(i));
                emit(b + " = extractvalue " + ir(t) + " " + right + ", " + std::to_string(i));
                all = boolAnd(all, equal(t->element, a, b));
            }
            return all;
        }
        auto r = id(); emit(r + " = icmp eq " + ir(t) + " " + left + ", " + right); return r;
    }
    std::string clone(Ty t, const std::string& v) {
        if (t->kind == K::Struct || t->kind == K::Array || t->kind == K::Vec || t->kind == K::Box) {
            auto key = typeKey(t); cloneHelpers.emplace(key, t);
            auto result = id(); emit(result + " = call " + ir(t) + " @rx_clone_" + key + "(" + ir(t) + " " + v + ")");
            return result;
        }
        return v;
    }
    std::string cloneInline(Ty t, const std::string& v) {
        if (t->kind == K::Box) {
            auto n = size(t->element), p = id();
            emit(p + " = call ptr @malloc(i32 " + n + ")");
            auto old = load(t->element, v);
            store(t->element, clone(t->element, old), p);
            return p;
        }
        if (t->kind == K::Struct || t->kind == K::Array) {
            std::string out = "poison";
            std::size_t count = t->kind == K::Struct ? sem.structures.at(t->name).fields.size() : static_cast<std::size_t>(t->length);
            if (t->kind == K::Struct && count == 0) return "zeroinitializer";
            if (t->kind == K::Array && count == 0) return "zeroinitializer";
            for (std::size_t i = 0; i < count; ++i) {
                Ty child = t->kind == K::Struct ? sem.structures.at(t->name).fields[i].second : t->element;
                auto x = id(), y = id(); emit(x + " = extractvalue " + ir(t) + " " + v + ", " + std::to_string(i));
                emit(y + " = insertvalue " + ir(t) + " " + out + ", " + ir(child) + " " + clone(child, x) + ", " + std::to_string(i)); out = y;
            }
            return out;
        }
        if (t->kind == K::Vec) return cloneVec(t, v);
        return v;
    }
    std::string cloneVec(Ty t, const std::string& v) {
        auto oldData = id(), len = id();
        emit(oldData + " = extractvalue " + ir(t) + " " + v + ", 0");
        emit(len + " = extractvalue " + ir(t) + " " + v + ", 1");
        auto bytes = id(), n = size(t->element), data = id();
        emit(bytes + " = mul i32 " + len + ", " + n);
        emit(data + " = call ptr @malloc(i32 " + bytes + ")");
        auto counter = id(); entryAllocas << "  " << counter << " = alloca i32\n";
        emit("store i32 0, ptr " + counter);
        auto head = label("clone.head"), step = label("clone.step"), done = label("clone.done"); branch(head); block(head);
        auto i = id(), more = id(); emit(i + " = load i32, ptr " + counter); emit(more + " = icmp ult i32 " + i + ", " + len); conditional(more, step, done);
        block(step); auto src = id(), dst = id();
        emit(src + " = getelementptr " + ir(t->element) + ", ptr " + oldData + ", i32 " + i);
        emit(dst + " = getelementptr " + ir(t->element) + ", ptr " + data + ", i32 " + i);
        store(t->element, clone(t->element, load(t->element, src)), dst);
        auto next = id(); emit(next + " = add i32 " + i + ", 1"); emit("store i32 " + next + ", ptr " + counter); branch(head); block(done);
        auto a = id(), b = id(), c = id();
        emit(a + " = insertvalue " + ir(t) + " poison, ptr " + data + ", 0");
        emit(b + " = insertvalue " + ir(t) + " " + a + ", i32 " + len + ", 1");
        emit(c + " = insertvalue " + ir(t) + " " + b + ", i32 " + len + ", 2"); return c;
    }
    Value binary(BinaryOp op, Value lhs, Value rhs, Ty output) {
        Ty lt = lhs.type, rt = rhs.type;
        auto a = read(lhs), b = read(rhs);
        if (op == BinaryOp::Equal || op == BinaryOp::NotEqual) {
            auto x = equal(lt, a, b);
            if (op == BinaryOp::Equal) return value(output, x);
            auto n = id(); emit(n + " = xor i1 " + x + ", true"); return value(output, n);
        }
        const bool comparison = op >= BinaryOp::Less && op <= BinaryOp::GreaterEqual;
        if (comparison) {
            while (lt->kind == K::Ref) { a = load(lt->element, a); b = load(rt->element, b); lt = lt->element; rt = rt->element; }
            std::string pred;
            bool sign = lt->kind == K::I32 || lt->kind == K::Isize;
            switch (op) {
            case BinaryOp::Less: pred = sign ? "slt" : "ult"; break;
            case BinaryOp::LessEqual: pred = sign ? "sle" : "ule"; break;
            case BinaryOp::Greater: pred = sign ? "sgt" : "ugt"; break;
            default: pred = sign ? "sge" : "uge"; break;
            }
            auto r = id(); emit(r + " = icmp " + pred + " " + ir(lt) + " " + a + ", " + b); return value(output, r);
        }
        if (lt->kind == K::Ref) { a = load(lt->element, a); lt = lt->element; }
        if (rt->kind == K::Ref) { b = load(rt->element, b); rt = rt->element; }
        if (op == BinaryOp::ShiftLeft || op == BinaryOp::ShiftRight) {
            auto masked = id(); emit(masked + " = and i32 " + b + ", 31"); b = masked;
        }
        bool sign = lt->kind == K::I32 || lt->kind == K::Isize;
        std::string instruction;
        switch (op) {
        case BinaryOp::Add: instruction = "add"; break;
        case BinaryOp::Subtract: instruction = "sub"; break;
        case BinaryOp::Multiply: instruction = "mul"; break;
        case BinaryOp::Divide: instruction = sign ? "sdiv" : "udiv"; break;
        case BinaryOp::Remainder: instruction = sign ? "srem" : "urem"; break;
        case BinaryOp::ShiftLeft: instruction = "shl"; break;
        case BinaryOp::ShiftRight: instruction = sign ? "ashr" : "lshr"; break;
        case BinaryOp::BitAnd: case BinaryOp::LogicalAnd: instruction = "and"; break;
        case BinaryOp::BitXor: instruction = "xor"; break;
        case BinaryOp::BitOr: case BinaryOp::LogicalOr: instruction = "or"; break;
        default: throw std::runtime_error("unexpected binary operator");
        }
        auto r = id(); emit(r + " = " + instruction + " " + ir(lt) + " " + a + ", " + b); return value(output, r);
    }
    Value invoke(const std::string& name, const std::vector<Value>& values) {
        const auto& f = sem.functions.at(name);
        std::string args;
        std::size_t i = 0;
        if (f.receiver) { args += ir(f.receiver) + " " + coerced(values[0], f.receiver); ++i; }
        for (std::size_t p = 0; p < f.parameters.size(); ++p, ++i) {
            if (!args.empty()) args += ", ";
            args += ir(f.parameters[p]) + " " + coerced(values[i], f.parameters[p]);
        }
        auto r = id(); emit(r + " = call " + ir(f.result) + " " + symbol(name) + "(" + args + ")");
        return value(f.result, r);
    }
    Value builtin(const std::string& name, Ty owner, std::vector<Value> args, Ty output) {
        if (name == "get_i32") {
            auto p = slot(output); store(output, "0", p);
            emit("call i32 (ptr, ...) @scanf(ptr @rx_fmt_i32, ptr " + p + ")");
            return address(output, p);
        }
        if (name == "print_i32" || name == "println_i32") {
            emit("call i32 (ptr, ...) @printf(ptr " + std::string(name == "print_i32" ? "@rx_fmt_i32" : "@rx_fmt_line") + ", i32 " + read(args[0]) + ")");
            return value(output, "0");
        }
        if (name == "new" && owner->kind == K::Box) {
            auto n = size(owner->element), p = id(); emit(p + " = call ptr @malloc(i32 " + n + ")");
            store(owner->element, coerced(args[0], owner->element), p); return value(output, p);
        }
        if (name == "new" && owner->kind == K::Vec) return value(output, "zeroinitializer");
        if (name == "clone") return value(output, clone(owner, load(owner, read(args[0]))));
        auto receiver = read(args[0]);
        if (owner->kind == K::Array && name == "len") return value(output, std::to_string(owner->length));
        auto lenPtr = id(); emit(lenPtr + " = getelementptr " + ir(owner) + ", ptr " + receiver + ", i32 0, i32 1");
        auto len = load(std::make_shared<ResolvedType>(ResolvedType{K::Usize, {}, {}, false, 0}), lenPtr);
        if (name == "len") return value(output, len);
        if (name == "is_empty") { auto r = id(); emit(r + " = icmp eq i32 " + len + ", 0"); return value(output, r); }
        auto dataPtr = id(); emit(dataPtr + " = getelementptr " + ir(owner) + ", ptr " + receiver + ", i32 0, i32 0");
        auto data = id(); emit(data + " = load ptr, ptr " + dataPtr);
        if (name == "push") {
            auto capPtr = id(), cap = id(), full = id();
            emit(capPtr + " = getelementptr " + ir(owner) + ", ptr " + receiver + ", i32 0, i32 2");
            emit(cap + " = load i32, ptr " + capPtr); emit(full + " = icmp eq i32 " + len + ", " + cap);
            auto grow = label("vec.grow"), ready = label("vec.ready"); conditional(full, grow, ready); block(grow);
            auto twice = id(), zero = id(), capacity = id(), bytes = id(), elementSize = size(owner->element), fresh = id();
            emit(twice + " = mul i32 " + cap + ", 2"); emit(zero + " = icmp eq i32 " + cap + ", 0");
            emit(capacity + " = select i1 " + zero + ", i32 4, i32 " + twice);
            emit(bytes + " = mul i32 " + capacity + ", " + elementSize);
            emit(fresh + " = call ptr @realloc(ptr " + data + ", i32 " + bytes + ")");
            emit("store ptr " + fresh + ", ptr " + dataPtr); emit("store i32 " + capacity + ", ptr " + capPtr); branch(ready); block(ready);
            auto actual = id(), element = id(), next = id(); emit(actual + " = load ptr, ptr " + dataPtr);
            emit(element + " = getelementptr " + ir(owner->element) + ", ptr " + actual + ", i32 " + len);
            store(owner->element, coerced(args[1], owner->element), element);
            emit(next + " = add i32 " + len + ", 1"); emit("store i32 " + next + ", ptr " + lenPtr);
            return value(output, "0");
        }
        if (name == "remove") {
            auto index = read(args[1]), element = id();
            emit(element + " = getelementptr " + ir(owner->element) + ", ptr " + data + ", i32 " + index);
            auto taken = load(owner->element, element);
            auto next = id(), last = id(), count = id(), bytes = id(), elementSize = size(owner->element);
            emit(next + " = add i32 " + index + ", 1"); emit(last + " = sub i32 " + len + ", 1");
            emit(count + " = sub i32 " + last + ", " + index); emit(bytes + " = mul i32 " + count + ", " + elementSize);
            auto src = id(); emit(src + " = getelementptr " + ir(owner->element) + ", ptr " + data + ", i32 " + next);
            auto needMove = id(), moving = label("vec.remove.move"), done = label("vec.remove.done");
            emit(needMove + " = icmp ne i32 " + count + ", 0"); conditional(needMove, moving, done);
            block(moving); emit("call ptr @memmove(ptr " + element + ", ptr " + src + ", i32 " + bytes + ")"); branch(done);
            block(done);
            emit("store i32 " + last + ", ptr " + lenPtr); return value(output, taken);
        }
        throw std::runtime_error("unresolved builtin " + name);
    }
    Value expression(const Expr* e) {
        Ty t = ty(e);
        if (closed) return value(t, "poison");
        const auto& d = e->data;
        if (auto n = std::get_if<IntegerLiteral>(&d)) {
            std::uint64_t v = 0;
            for (char c : n->digits) if (c != '_') v = v * n->base + (c <= '9' ? c - '0' : (c <= 'F' ? c - 'A' : c - 'a') + 10);
            return value(t, std::to_string(static_cast<std::uint32_t>(v)));
        }
        if (auto b = std::get_if<BoolLiteral>(&d)) return value(t, b->value ? "true" : "false");
        if (std::holds_alternative<UnitExpr>(d)) return value(t, "0");
        if (auto p = std::get_if<PathExpr>(&d)) {
            auto name = pathName(p->path);
            if (p->path.segments.size() == 1) {
                for (auto i = scopes.rbegin(); i != scopes.rend(); ++i) {
                    auto f = i->find(name); if (f != i->end()) return f->second;
                }
            }
            auto c = sem.constants.at(sem.expressions.at(e).symbol);
            return value(t, std::to_string(static_cast<std::uint32_t>(c.value)));
        }
        if (auto u = std::get_if<UnaryExpr>(&d)) {
            auto x = expression(u->operand.get());
            if (u->op == UnaryOp::Dereference) return address(t, read(x));
            if (x.type->kind == K::Ref) x = address(t, read(x));
            auto v = read(x), r = id();
            emit(r + " = " + std::string(u->op == UnaryOp::Negate ? "sub " : "xor ") + ir(t) + " " + (u->op == UnaryOp::Negate ? "0" : t->kind == K::Bool ? "true" : "-1") + ", " + v);
            return value(t, r);
        }
        if (auto b = std::get_if<BorrowExpr>(&d)) return value(t, place(expression(b->operand.get())));
        if (auto b = std::get_if<BinaryExpr>(&d)) {
            auto lhs = expression(b->left.get());
            if (closed) return value(t, "poison");
            lhs = value(lhs.type, read(lhs));
            if (b->op == BinaryOp::LogicalAnd || b->op == BinaryOp::LogicalOr) {
                auto destination = slot(t), rhs = label("logic.rhs"), done = label("logic.done");
                auto first = read(lhs);
                store(t, first, destination);
                conditional(first, b->op == BinaryOp::LogicalAnd ? rhs : done, b->op == BinaryOp::LogicalAnd ? done : rhs);
                block(rhs); auto second = expression(b->right.get());
                if (!closed) { store(t, read(second), destination); branch(done); }
                block(done); return address(t, destination);
            }
            auto rhs = expression(b->right.get()); return binary(b->op, lhs, rhs, t);
        }
        if (auto a = std::get_if<AssignmentExpr>(&d)) {
            auto rhs = expression(a->value.get());
            // Capture the right operand before computing a potentially effectful destination.
            rhs = value(rhs.type, read(rhs));
            std::string v;
            if (a->op == AssignmentOp::Assign) v = coerced(rhs, ty(a->target.get()));
            auto target = expression(a->target.get());
            if (a->op != AssignmentOp::Assign) {
                auto old = read(target);
                BinaryOp op = BinaryOp::Add;
                switch (a->op) {
                case AssignmentOp::Add: op = BinaryOp::Add; break; case AssignmentOp::Subtract: op = BinaryOp::Subtract; break;
                case AssignmentOp::Multiply: op = BinaryOp::Multiply; break; case AssignmentOp::Divide: op = BinaryOp::Divide; break;
                case AssignmentOp::Remainder: op = BinaryOp::Remainder; break; case AssignmentOp::BitAnd: op = BinaryOp::BitAnd; break;
                case AssignmentOp::BitOr: op = BinaryOp::BitOr; break; case AssignmentOp::BitXor: op = BinaryOp::BitXor; break;
                case AssignmentOp::ShiftLeft: op = BinaryOp::ShiftLeft; break; case AssignmentOp::ShiftRight: op = BinaryOp::ShiftRight; break;
                default: break;
                }
                v = read(binary(op, value(target.type, old), rhs, target.type));
            }
            if (!closed) store(target.type, v, place(target)); return value(t, "0");
        }
        if (auto c = std::get_if<CastExpr>(&d)) {
            auto x = expression(c->operand.get()); auto v = read(x);
            if (x.type->kind == K::Bool) { auto r = id(); emit(r + " = zext i1 " + v + " to i32"); v = r; }
            return value(t, v);
        }
        if (auto a = std::get_if<ArrayExpr>(&d)) {
            auto p = slot(t);
            for (std::size_t i = 0; i < a->elements.size(); ++i) {
                auto x = expression(a->elements[i].get());
                if (!closed) store(t->element, coerced(x, t->element), elementPtr(t, p, std::to_string(i)));
            }
            return address(t, p);
        }
        if (auto a = std::get_if<RepeatArrayExpr>(&d)) {
            auto p = slot(t);
            auto x = expression(a->element.get());
            auto v = read(x);
            if (!closed) {
                auto index = id(); entryAllocas << "  " << index << " = alloca i32\n";
                emit("store i32 0, ptr " + index);
                auto head = label("array.repeat.head"), step = label("array.repeat.step"), done = label("array.repeat.done");
                branch(head); block(head); auto i = id(), more = id();
                emit(i + " = load i32, ptr " + index);
                emit(more + " = icmp ult i32 " + i + ", " + std::to_string(t->length)); conditional(more, step, done);
                block(step); store(t->element, v, elementPtr(t, p, i));
                auto next = id(); emit(next + " = add i32 " + i + ", 1"); emit("store i32 " + next + ", ptr " + index); branch(head);
                block(done);
            }
            return address(t, p);
        }
        if (auto s = std::get_if<StructExpr>(&d)) {
            auto p = slot(t);
            for (auto& field : s->fields) {
                auto x = expression(field.value.get());
                if (!closed) {
                    auto q = fieldPtr(t, p, field.name);
                    Ty ft;
                    for (auto& f : sem.structures.at(t->name).fields) if (f.first == field.name) ft = f.second;
                    store(ft, coerced(x, ft), q);
                }
            }
            return address(t, p);
        }
        if (auto f = std::get_if<FieldExpr>(&d)) {
            auto base = expression(f->base.get()); Ty bt = base.type;
            while (bt->kind == K::Ref || bt->kind == K::Box) { base = address(bt->element, read(base)); bt = bt->element; }
            return address(t, fieldPtr(bt, place(base), f->name));
        }
        if (auto x = std::get_if<IndexExpr>(&d)) {
            auto base = expression(x->base.get()), index = expression(x->index.get()); Ty bt = base.type;
            while (bt->kind == K::Ref || bt->kind == K::Box) { base = address(bt->element, read(base)); bt = bt->element; }
            if (bt->kind == K::Array) return address(t, elementPtr(bt, place(base), read(index)));
            auto dataPtr = id(), data = id(), element = id();
            emit(dataPtr + " = getelementptr " + ir(bt) + ", ptr " + place(base) + ", i32 0, i32 0");
            emit(data + " = load ptr, ptr " + dataPtr);
            emit(element + " = getelementptr " + ir(t) + ", ptr " + data + ", i32 " + read(index));
            return address(t, element);
        }
        if (auto c = std::get_if<CallExpr>(&d)) {
            auto p = std::get_if<PathExpr>(&c->callee->data); auto name = pathName(p->path);
            std::vector<Value> args;
            for (auto& a : c->arguments) {
                auto x = expression(a.get()); args.push_back(value(x.type, read(x)));
            }
            if (closed) return value(t, "poison");
            if (sem.functions.count(name)) return invoke(name, args);
            Ty owner = t;
            if (p->path.segments.size() == 2 && p->path.segments.back().name != "new") {
                owner = args[0].type->kind == K::Ref ? args[0].type->element : args[0].type;
            }
            return builtin(p->path.segments.back().name, owner, args, t);
        }
        if (auto m = std::get_if<MethodCallExpr>(&d)) {
            auto receiver = expression(m->receiver.get());
            auto& info = sem.expressions.at(e);
            for (unsigned i = 0; i < info.receiverDereferences; ++i) receiver = address(receiver.type->element, read(receiver));
            Ty owner = receiver.type;
            if (info.receiverBorrow) {
                auto ref = std::make_shared<ResolvedType>(ResolvedType{K::Ref, {}, owner, info.receiverBorrow == 2, 0});
                receiver = value(ref, place(receiver));
            }
            receiver = value(receiver.type, read(receiver));
            std::vector<Value> args{receiver};
            for (auto& a : m->arguments) {
                auto x = expression(a.get()); args.push_back(value(x.type, read(x)));
            }
            if (closed) return value(t, "poison");
            if (!info.method.empty()) return invoke(info.method, args);
            owner = receiver.type->element;
            return builtin(m->method.name, owner, args, t);
        }
        if (auto b = std::get_if<BlockExpr>(&d)) {
            scopes.emplace_back();
            for (auto& statement : b->statements) {
                if (closed) break;
                if (auto l = std::get_if<LetStmt>(&statement->data)) {
                    auto x = expression(l->initializer.get());
                    Ty declared = sem.locals.at(l);
                    if (!closed) {
                        auto p = slot(declared); store(declared, coerced(x, declared), p);
                        scopes.back()[l->binding.name] = address(declared, p);
                    }
                } else if (auto s = std::get_if<ExprStmt>(&statement->data)) expression(s->expression.get());
            }
            Value tail = closed ? value(t, "poison") : b->tail ? expression(b->tail.get()) : value(t, "0");
            scopes.pop_back(); return value(t, read(tail));
        }
        if (auto i = std::get_if<IfExpr>(&d)) {
            auto condition = expression(i->condition.get());
            auto yes = label("if.yes"), no = label("if.no"), done = label("if.done");
            auto destination = slot(t);
            if (closed) return value(t, "poison");
            conditional(read(condition), yes, no);
            block(yes); auto thenValue = expression(i->thenBranch.get());
            bool thenReaches = !closed;
            if (thenReaches) { store(t, coerced(thenValue, t), destination); branch(done); }
            block(no); Value elseValue = i->elseBranch ? expression(i->elseBranch.get()) : value(t, "0");
            bool elseReaches = !closed;
            if (elseReaches) { store(t, coerced(elseValue, t), destination); branch(done); }
            if (!thenReaches && !elseReaches) return value(t, "poison");
            block(done); return address(t, destination);
        }
        if (auto l = std::get_if<LoopExpr>(&d)) {
            auto head = label("loop.head"), done = label("loop.done");
            auto destination = slot(t); loops.push_back({head, done, destination, t});
            branch(head); block(head); expression(l->body.get()); if (!closed) branch(head);
            bool hasExit = loops.back().hasExit;
            loops.pop_back();
            if (!hasExit) return value(t, "poison");
            block(done); return address(t, destination);
        }
        if (auto w = std::get_if<WhileExpr>(&d)) {
            auto head = label("while.head"), run = label("while.body"), done = label("while.done");
            branch(head); block(head); auto condition = expression(w->condition.get());
            if (closed) return value(t, "poison");
            conditional(read(condition), run, done);
            loops.push_back({head, done, {}, t}); block(run); expression(w->body.get());
            if (!closed) branch(head); loops.pop_back(); block(done); return value(t, "0");
        }
        if (auto r = std::get_if<ReturnExpr>(&d)) {
            auto x = r->value ? expression(r->value.get()) : value(resultType, "0");
            if (!closed) { emit("ret " + ir(resultType) + " " + coerced(x, resultType)); closed = true; }
            return value(t, "poison");
        }
        if (auto b = std::get_if<BreakExpr>(&d)) {
            auto target = loops.back();
            auto x = b->value ? expression(b->value.get()) : value(target.type, "0");
            if (!closed) {
                if (!target.result.empty()) store(target.type, coerced(x, target.type), target.result);
                loops.back().hasExit = true;
                branch(target.done);
            }
            return value(t, "poison");
        }
        if (std::holds_alternative<ContinueExpr>(d)) {
            branch(loops.back().next); return value(t, "poison");
        }
        throw std::runtime_error("unhandled expression");
    }
    void function(const std::string& name, const FunctionInfo& f) {
        body.str(std::string{}); body.clear(); entryAllocas.str(std::string{}); entryAllocas.clear();
        closed = false; scopes.clear(); scopes.emplace_back(); loops.clear(); currentOwner = f.owner;
        resultType = f.result;
        std::string params;
        unsigned index = 0;
        if (f.receiver) params = ir(f.receiver) + " %a" + std::to_string(index++);
        for (auto t : f.parameters) {
            if (!params.empty()) params += ", ";
            params += ir(t) + " %a" + std::to_string(index++);
        }
        module << "define " << ir(f.result) << ' ' << symbol(name) << '(' << params << ") {\n";
        block("entry"); index = 0;
        if (f.receiver) {
            auto p = slot(f.receiver); store(f.receiver, "%a" + std::to_string(index++), p);
            scopes.back()["self"] = address(f.receiver, p);
        }
        for (std::size_t i = 0; i < f.parameters.size(); ++i) {
            auto p = slot(f.parameters[i]); store(f.parameters[i], "%a" + std::to_string(index++), p);
            scopes.back()[f.declaration->parameters[i].binding.name] = address(f.parameters[i], p);
        }
        auto answer = expression(f.declaration->body.get());
        if (!closed) emit("ret " + ir(f.result) + " " + coerced(answer, f.result));
        module << completedBody() << "}\n\n";
    }
    void helpers() {
        std::set<std::string> emittedEq, emittedClone;
        for (;;) {
            bool progress = false;
            for (auto entry : equalityHelpers) {
                if (!emittedEq.insert(entry.first).second) continue;
                progress = true; body.str(std::string{}); body.clear(); entryAllocas.str(std::string{}); entryAllocas.clear(); closed = false;
                module << "define i1 @rx_eq_" << entry.first << '(' << ir(entry.second) << " %a, " << ir(entry.second) << " %b) {\n";
                block("entry"); auto answer = equalInline(entry.second, "%a", "%b");
                if (!closed) emit("ret i1 " + answer);
                module << completedBody() << "}\n\n";
            }
            for (auto entry : cloneHelpers) {
                if (!emittedClone.insert(entry.first).second) continue;
                progress = true; body.str(std::string{}); body.clear(); entryAllocas.str(std::string{}); entryAllocas.clear(); closed = false;
                module << "define " << ir(entry.second) << " @rx_clone_" << entry.first << '(' << ir(entry.second) << " %a) {\n";
                block("entry"); auto answer = cloneInline(entry.second, "%a");
                if (!closed) emit("ret " + ir(entry.second) + " " + answer);
                module << completedBody() << "}\n\n";
            }
            if (!progress) break;
        }
    }
public:
    explicit Generator(const SemanticInfo& s) : sem(s) {}
    std::string generate() {
        module << "target triple = \"riscv32-unknown-none-elf\"\n";
        module << "target datalayout = \"e-m:e-p:32:32-i64:64-n32-S128\"\n\n";
        for (auto& entry : sem.structures) {
            module << "%struct." << entry.first << " = type { ";
            for (std::size_t i = 0; i < entry.second.fields.size(); ++i) {
                if (i) module << ", "; module << ir(entry.second.fields[i].second);
            }
            if (entry.second.fields.empty()) module << "i8";
            module << " }\n";
        }
        module << "@rx_fmt_i32 = private constant [3 x i8] c\"%d\\00\"\n";
        module << "@rx_fmt_line = private constant [4 x i8] c\"%d\\0A\\00\"\n\n";
        module << "declare i32 @printf(ptr, ...)\n";
        module << "declare i32 @scanf(ptr, ...)\n";
        module << "declare ptr @malloc(i32)\n";
        module << "declare ptr @realloc(ptr, i32)\n";
        module << "declare ptr @memmove(ptr, ptr, i32)\n\n";
        for (auto& entry : sem.functions) function(entry.first, entry.second);
        helpers();
        module << "define i32 @main() {\nentry:\n  %result = call i8 @rx_source_main()\n  ret i32 0\n}\n";
        return module.str();
    }
};
} // namespace

std::string generateIR(const Program& program, const SemanticInfo& semantics) {
    (void)program;      // avoid waring (program not used)
    return Generator(semantics).generate();
}
} // namespace rxast
