#include "expr.hpp"
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace gp {

namespace {

constexpr double PI_D = 3.141592653589793238462643383279502884;

enum class Tok {
    End, Number, Ident, Plus, Minus, Star, Slash, Caret, DoubleCaret,
    LParen, RParen, LBracket, RBracket, Comma, Bar,
    Eq, Ne, Lt, Le, Gt, Ge, Not, And, Or,
    FloorL, FloorR, CeilL, CeilR, SqrtTok
};

struct Token {
    Tok kind = Tok::End;
    std::string text;
    int start = 0, end = 0;
};

bool starts_with(const std::string &s, size_t i, const char *p) {
    size_t n = std::strlen(p);
    return i + n <= s.size() && std::memcmp(s.data() + i, p, n) == 0;
}

std::string lower_ascii(std::string s) {
    for (char &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::vector<Token> lex(const std::string &src) {
    std::vector<Token> out;
    size_t i = 0;
    const size_t n = src.size();
    while (i < n) {
        unsigned char c = (unsigned char)src[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
        int st = (int)i;
        auto push = [&](Tok k, size_t len) { out.push_back({k, src.substr(i, len), st, (int)(i + len)}); i += len; };
        if (c >= '0' && c <= '9') {
            while (i < n && src[i] >= '0' && src[i] <= '9') ++i;
            if (i < n && src[i] == '.') {
                ++i; while (i < n && src[i] >= '0' && src[i] <= '9') ++i;
            }
            out.push_back({Tok::Number, src.substr(st, i - st), st, (int)i});
            continue;
        }
        if (c == '.' && i + 1 < n && src[i+1] >= '0' && src[i+1] <= '9') {
            ++i; while (i < n && src[i] >= '0' && src[i] <= '9') ++i;
            out.push_back({Tok::Number, src.substr(st, i - st), st, (int)i});
            continue;
        }
        if (starts_with(src, i, "<=")) { push(Tok::Le, 2); continue; }
        if (starts_with(src, i, ">=")) { push(Tok::Ge, 2); continue; }
        if (starts_with(src, i, "==")) { push(Tok::Eq, 2); continue; }
        if (starts_with(src, i, "!=")) { push(Tok::Ne, 2); continue; }
        if (starts_with(src, i, "&&")) { push(Tok::And, 2); continue; }
        if (starts_with(src, i, "||")) { push(Tok::Or, 2); continue; }
        if (starts_with(src, i, "^^")) { push(Tok::DoubleCaret, 2); continue; }
        if (starts_with(src, i, "≤")) { push(Tok::Le, 3); continue; }
        if (starts_with(src, i, "≥")) { push(Tok::Ge, 3); continue; }
        if (starts_with(src, i, "≠")) { push(Tok::Ne, 3); continue; }
        if (starts_with(src, i, "−")) { push(Tok::Minus, 3); continue; }
        if (starts_with(src, i, "×")) { push(Tok::Star, 2); continue; }
        if (starts_with(src, i, "·")) { push(Tok::Star, 2); continue; }
        if (starts_with(src, i, "÷")) { push(Tok::Slash, 2); continue; }
        if (starts_with(src, i, "∧")) { push(Tok::And, 3); continue; }
        if (starts_with(src, i, "∨")) { push(Tok::Or, 3); continue; }
        if (starts_with(src, i, "¬")) { push(Tok::Not, 2); continue; }
        if (starts_with(src, i, "⌊")) { push(Tok::FloorL, 3); continue; }
        if (starts_with(src, i, "⌋")) { push(Tok::FloorR, 3); continue; }
        if (starts_with(src, i, "⌈")) { push(Tok::CeilL, 3); continue; }
        if (starts_with(src, i, "⌉")) { push(Tok::CeilR, 3); continue; }
        if (starts_with(src, i, "√")) { push(Tok::SqrtTok, 3); continue; }
        if (c == '+' ) { push(Tok::Plus, 1); continue; }
        if (c == '-') { push(Tok::Minus, 1); continue; }
        if (c == '*') { push(Tok::Star, 1); continue; }
        if (c == '/') { push(Tok::Slash, 1); continue; }
        if (c == '^') { push(Tok::Caret, 1); continue; }
        if (c == '(') { push(Tok::LParen, 1); continue; }
        if (c == ')') { push(Tok::RParen, 1); continue; }
        if (c == '[') { push(Tok::LBracket, 1); continue; }
        if (c == ']') { push(Tok::RBracket, 1); continue; }
        if (c == ',') { push(Tok::Comma, 1); continue; }
        if (c == '|') { push(Tok::Bar, 1); continue; }
        if (c == '=') { push(Tok::Eq, 1); continue; }
        if (c == '<') { push(Tok::Lt, 1); continue; }
        if (c == '>') { push(Tok::Gt, 1); continue; }
        if (c == '!') { push(Tok::Not, 1); continue; }
        // Identifier: ASCII letters/underscore/digits, or any non-ASCII bytes not matched above.
        bool ident_start = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c >= 0x80;
        if (ident_start) {
            size_t j = i;
            while (j < n) {
                unsigned char d = (unsigned char)src[j];
                if ((d >= 'A' && d <= 'Z') || (d >= 'a' && d <= 'z') || (d >= '0' && d <= '9') || d == '_' || d == '\'') { ++j; continue; }
                if (d >= 0x80) {
                    // Stop at symbols already handled by the lexer.
                    if (starts_with(src, j, "≤") || starts_with(src, j, "≥") || starts_with(src, j, "≠") ||
                        starts_with(src, j, "−") || starts_with(src, j, "×") || starts_with(src, j, "·") ||
                        starts_with(src, j, "÷") || starts_with(src, j, "∧") || starts_with(src, j, "∨") ||
                        starts_with(src, j, "¬") || starts_with(src, j, "⌊") || starts_with(src, j, "⌋") ||
                        starts_with(src, j, "⌈") || starts_with(src, j, "⌉") || starts_with(src, j, "√")) break;
                    ++j; continue;
                }
                break;
            }
            out.push_back({Tok::Ident, src.substr(st, j - st), st, (int)j});
            i = j; continue;
        }
        out.push_back({Tok::End, src.substr(i, 1), st, st + 1});
        return out;
    }
    out.push_back({Tok::End, "", (int)n, (int)n});
    return out;
}

struct FuncSpec { Op op; int min_args; int max_args; };

// Returns true if the name is a function; fills spec.
bool lookup_function(const std::string &raw, FuncSpec &spec) {
    std::string n = raw;
    // Unicode aliases and inverse superscripts.
    auto ends = [](const std::string &s, const std::string &suf) {
        return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
    };
    const std::string inv = "⁻¹";
    if (ends(n, inv)) n = "inverse:" + n.substr(0, n.size() - inv.size());
    std::map<std::string, std::string> alias = {
        {"π", "pi"}, {"θ", "theta"}, {"γ", "gamma"}, {"Γ", "Gamma"},
        {"ψ", "psi"}, {"ζ", "zeta"}, {"Β", "Beta"}, {"Π", "Pi"},
        {"ln", "log"}, {"lgamma", "logGamma"}, {"lnGamma", "logGamma"},
        {"sign", "sgn"}, {"sgn", "sgn"}, {"abs", "abs"}
    };
    auto it = alias.find(n); if (it != alias.end()) n = it->second;
    if (n.rfind("inverse:", 0) == 0) {
        std::string b = n.substr(8);
        if (b == "sin") n = "asin"; else if (b == "cos") n = "acos"; else if (b == "tan") n = "atan";
        else if (b == "csc") n = "acsc"; else if (b == "sec") n = "asec"; else if (b == "cot") n = "acot";
        else if (b == "sinh") n = "asinh"; else if (b == "cosh") n = "acosh"; else if (b == "tanh") n = "atanh";
        else if (b == "csch") n = "acsch"; else if (b == "sech") n = "asech"; else if (b == "coth") n = "acoth";
        else if (b == "erf") n = "erfInv"; else if (b == "erfc") n = "erfcInv";
        else return false;
    }
    static const std::map<std::string, FuncSpec> table = {
        {"abs", {Op::Abs, 1, 1}}, {"sqrt", {Op::Sqrt, 1, 1}}, {"exp", {Op::Exp, 1, 1}},
        {"log", {Op::Log, 1, 2}}, {"sin", {Op::Sin, 1, 1}}, {"cos", {Op::Cos, 1, 1}},
        {"tan", {Op::Tan, 1, 1}}, {"csc", {Op::Csc, 1, 1}}, {"sec", {Op::Sec, 1, 1}}, {"cot", {Op::Cot, 1, 1}},
        {"asin", {Op::Asin, 1, 1}}, {"acos", {Op::Acos, 1, 1}}, {"atan", {Op::Atan, 1, 1}},
        {"acsc", {Op::Acsc, 1, 1}}, {"asec", {Op::Asec, 1, 1}}, {"acot", {Op::Acot, 1, 1}},
        {"atan2", {Op::Atan2, 2, 2}}, {"sinh", {Op::Sinh, 1, 1}}, {"cosh", {Op::Cosh, 1, 1}},
        {"tanh", {Op::Tanh, 1, 1}}, {"csch", {Op::Csch, 1, 1}}, {"sech", {Op::Sech, 1, 1}}, {"coth", {Op::Coth, 1, 1}},
        {"asinh", {Op::Asinh, 1, 1}}, {"acosh", {Op::Acosh, 1, 1}}, {"atanh", {Op::Atanh, 1, 1}},
        {"acsch", {Op::Acsch, 1, 1}}, {"asech", {Op::Asech, 1, 1}}, {"acoth", {Op::Acoth, 1, 1}},
        {"floor", {Op::Floor, 1, 1}}, {"ceil", {Op::Ceil, 1, 1}}, {"round", {Op::Round, 1, 1}},
        {"sgn", {Op::Sign, 1, 1}}, {"mod", {Op::Mod, 2, 2}}, {"gcd", {Op::Gcd, 1, 16}}, {"lcm", {Op::Lcm, 1, 16}},
        {"max", {Op::Max, 1, 32}}, {"min", {Op::Min, 1, 32}}, {"hypot", {Op::Hypot, 2, 2}},
        {"sinc", {Op::Sinc, 1, 1}}, {"erf", {Op::Erf, 1, 1}}, {"erfc", {Op::Erfc, 1, 1}}, {"erfi", {Op::Erfi, 1, 1}},
        {"erfInv", {Op::ErfInv, 1, 1}}, {"erfcInv", {Op::ErfcInv, 1, 1}},
        {"Gamma", {Op::Gamma, 1, 2}}, {"GammaInc", {Op::GammaInc, 2, 2}}, {"gammaInc", {Op::GammaIncLower, 2, 2}},
        {"P", {Op::GammaIncLowerReg, 2, 2}}, {"Q", {Op::GammaIncReg, 2, 2}}, {"Beta", {Op::Beta, 2, 2}},
        {"logGamma", {Op::LnGamma, 1, 1}}, {"digamma", {Op::Digamma, 1, 1}}, {"psi", {Op::Digamma, 1, 2}},
        {"zeta", {Op::Zeta, 1, 1}}, {"BesselJ", {Op::BesselJ, 2, 2}}, {"J", {Op::BesselJ, 2, 2}},
        {"BesselY", {Op::BesselY, 2, 2}}, {"Y", {Op::BesselY, 2, 2}},
        {"BesselI", {Op::BesselI, 2, 2}}, {"I", {Op::BesselI, 2, 2}},
        {"BesselK", {Op::BesselK, 2, 2}}, {"K", {Op::BesselK, 2, 2}},
        {"Ai", {Op::AiryAi, 1, 1}}, {"Ai'", {Op::AiryAiP, 1, 1}}, {"Bi", {Op::AiryBi, 1, 1}}, {"Bi'", {Op::AiryBiP, 1, 1}},
        {"EllipticK", {Op::EllipticK, 1, 1}}, {"EllipticE", {Op::EllipticE, 1, 1}},
        {"W", {Op::LambertW, 1, 1}}, {"lambertW", {Op::LambertW, 1, 1}},
        {"FresnelS", {Op::FresnelS, 1, 1}}, {"FresnelC", {Op::FresnelC, 1, 1}}, {"S", {Op::FresnelS, 1, 1}}, {"C", {Op::FresnelC, 1, 1}},
        {"Si", {Op::Si, 1, 1}}, {"Ci", {Op::Ci, 1, 1}}, {"Shi", {Op::Shi, 1, 1}}, {"Chi", {Op::Chi, 1, 1}},
        {"Ei", {Op::Ei, 1, 1}}, {"Li", {Op::Li, 1, 2}}, {"rankedMin", {Op::RankedMin, 2, 2}}, {"rankedMax", {Op::RankedMax, 2, 2}},
    };
    auto it2 = table.find(n);
    if (it2 == table.end()) {
        // gamma with two arguments is the lower incomplete gamma; one arg is the constant.
        if (raw == "gamma" || raw == "γ") { spec = {Op::GammaIncLower, 2, 2}; return true; }
        return false;
    }
    spec = it2->second;
    return true;
}

ExprPtr mk(Op op, std::vector<ExprPtr> args, int st, int en, ValType ty = ValType::Real) {
    auto e = std::make_shared<Expr>();
    e->op = op; e->args = std::move(args); e->start = st; e->end = en; e->type = ty;
    return e;
}
ExprPtr mk_num(const Arb &a, int st, int en) {
    auto e = std::make_shared<Expr>(); e->op = Op::Number; e->number = a; e->start = st; e->end = en; e->type = ValType::Real; return e;
}
ExprPtr mk_var(VarId v, int st, int en) {
    auto e = std::make_shared<Expr>(); e->op = Op::Var; e->var = v; e->start = st; e->end = en; e->type = ValType::Real; return e;
}
ExprPtr mk_const(Op op, int st, int en) {
    auto e = std::make_shared<Expr>(); e->op = op; e->start = st; e->end = en; e->type = ValType::Real; return e;
}

struct Parser {
    const std::string &src;
    std::vector<Token> toks;
    size_t pos = 0;
    ParseError *err;
    bool failed = false;
    int bar_depth = 0;

    Parser(const std::string &s, ParseError *e) : src(s), toks(lex(s)), err(e) {}

    Token &cur() { return toks[pos < toks.size() ? pos : toks.size() - 1]; }
    bool at(Tok k) { return cur().kind == k; }
    Token take() { Token t = cur(); if (pos < toks.size() - 1) ++pos; return t; }
    bool accept(Tok k) { if (at(k)) { take(); return true; } return false; }

    bool fail(int st, int en, const std::string &msg) {
        if (!failed) { failed = true; err->start = st; err->end = en; err->message = msg; }
        return false;
    }
    bool fail_here(const std::string &msg) { return fail(cur().start, cur().end, msg); }

    ExprPtr require_real(ExprPtr e) {
        if (!e) return nullptr;
        if (e->type != ValType::Real) {
            fail(e->start, e->end, "expected a real-valued expression");
            return nullptr;
        }
        return e;
    }
    ExprPtr require_bool(ExprPtr e) {
        if (!e) return nullptr;
        if (e->type != ValType::Bool) {
            fail(e->start, e->end, "expected a relation (true/false expression)");
            return nullptr;
        }
        return e;
    }

    ExprPtr parse_all() {
        ExprPtr e = parse_or();
        if (failed) return nullptr;
        if (!at(Tok::End)) { fail_here("unexpected token `" + cur().text + "`"); return nullptr; }
        return e;
    }

    ExprPtr parse_or() {
        ExprPtr lhs = parse_and(); if (!lhs) return nullptr;
        while (at(Tok::Or)) {
            Token op = take();
            ExprPtr rhs = parse_and(); if (!rhs) return nullptr;
            lhs = require_bool(lhs); rhs = require_bool(rhs); if (!lhs || !rhs) return nullptr;
            lhs = mk(Op::Or, {lhs, rhs}, lhs->start, rhs->end, ValType::Bool);
            (void)op;
        }
        return lhs;
    }

    ExprPtr parse_and() {
        ExprPtr lhs = parse_not(); if (!lhs) return nullptr;
        while (at(Tok::And)) {
            take();
            ExprPtr rhs = parse_not(); if (!rhs) return nullptr;
            lhs = require_bool(lhs); rhs = require_bool(rhs); if (!lhs || !rhs) return nullptr;
            lhs = mk(Op::And, {lhs, rhs}, lhs->start, rhs->end, ValType::Bool);
        }
        return lhs;
    }

    ExprPtr parse_not() {
        if (at(Tok::Not)) {
            Token t = take();
            ExprPtr x = parse_not(); if (!x) return nullptr;
            x = require_bool(x); if (!x) return nullptr;
            return mk(Op::Not, {x}, t.start, x->end, ValType::Bool);
        }
        return parse_comparison();
    }

    ExprPtr parse_comparison() {
        ExprPtr lhs = parse_add(); if (!lhs) return nullptr;
        ExprPtr acc;
        while (true) {
            Tok k = cur().kind;
            if (k != Tok::Eq && k != Tok::Ne && k != Tok::Lt && k != Tok::Le && k != Tok::Gt && k != Tok::Ge) break;
            Token op = take();
            ExprPtr rhs = parse_add(); if (!rhs) return nullptr;
            lhs = require_real(lhs); rhs = require_real(rhs); if (!lhs || !rhs) return nullptr;
            Op o = Op::Eq;
            if (k == Tok::Eq) o = Op::Eq; else if (k == Tok::Ne) o = Op::Ne; else if (k == Tok::Lt) o = Op::Lt;
            else if (k == Tok::Le) o = Op::Le; else if (k == Tok::Gt) o = Op::Gt; else o = Op::Ge;
            ExprPtr cmp = mk(o, {lhs, rhs}, op.start, rhs->end, ValType::Bool);
            if (!acc) acc = cmp; else acc = mk(Op::And, {acc, cmp}, acc->start, cmp->end, ValType::Bool);
            lhs = rhs;
        }
        return acc ? acc : lhs;
    }

    ExprPtr parse_add() {
        ExprPtr lhs = parse_mul(); if (!lhs) return nullptr;
        while (at(Tok::Plus) || at(Tok::Minus)) {
            Token op = take();
            ExprPtr rhs = parse_mul(); if (!rhs) return nullptr;
            lhs = require_real(lhs); rhs = require_real(rhs); if (!lhs || !rhs) return nullptr;
            lhs = mk(op.kind == Tok::Plus ? Op::Add : Op::Sub, {lhs, rhs}, lhs->start, rhs->end);
        }
        return lhs;
    }

    bool starts_primary() {
        Tok k = cur().kind;
        return k == Tok::Number || k == Tok::Ident || k == Tok::LParen || (k == Tok::Bar && bar_depth == 0) ||
               k == Tok::FloorL || k == Tok::CeilL || k == Tok::SqrtTok;
    }

    ExprPtr parse_mul() {
        ExprPtr lhs = parse_unary(); if (!lhs) return nullptr;
        while (true) {
            if (at(Tok::Star) || at(Tok::Slash)) {
                Token op = take();
                ExprPtr rhs = parse_unary(); if (!rhs) return nullptr;
                lhs = require_real(lhs); rhs = require_real(rhs); if (!lhs || !rhs) return nullptr;
                lhs = mk(op.kind == Tok::Star ? Op::Mul : Op::Div, {lhs, rhs}, lhs->start, rhs->end);
            } else if (starts_primary()) {
                ExprPtr rhs = parse_unary(); if (!rhs) return nullptr;
                lhs = require_real(lhs); rhs = require_real(rhs); if (!lhs || !rhs) return nullptr;
                lhs = mk(Op::Mul, {lhs, rhs}, lhs->start, rhs->end);
            } else break;
        }
        return lhs;
    }

    ExprPtr parse_unary() {
        if (at(Tok::Minus)) {
            Token t = take();
            ExprPtr x = parse_unary(); if (!x) return nullptr;
            x = require_real(x); if (!x) return nullptr;
            return mk(Op::Neg, {x}, t.start, x->end);
        }
        if (at(Tok::Plus)) { take(); return parse_unary(); }
        if (at(Tok::SqrtTok)) {
            Token t = take();
            ExprPtr x = parse_unary(); if (!x) return nullptr;
            x = require_real(x); if (!x) return nullptr;
            return mk(Op::Sqrt, {x}, t.start, x->end);
        }
        return parse_power();
    }

    ExprPtr parse_power() {
        ExprPtr base = parse_primary(); if (!base) return nullptr;
        if (at(Tok::Caret) || at(Tok::DoubleCaret)) {
            Token op = take();
            ExprPtr ex = parse_unary(); if (!ex) return nullptr;
            base = require_real(base); ex = require_real(ex); if (!base || !ex) return nullptr;
            return mk(op.kind == Tok::Caret ? Op::Pow : Op::RealPow, {base, ex}, base->start, ex->end);
        }
        return base;
    }

    bool parse_call_args(std::vector<ExprPtr> &args, int &lp, int &rp) {
        Token l = take(); lp = l.start;
        if (at(Tok::RParen)) { rp = cur().start; take(); return true; }
        while (true) {
            ExprPtr a = parse_or(); if (!a) return false;
            args.push_back(a);
            if (accept(Tok::Comma)) continue;
            if (at(Tok::RParen)) { rp = cur().start; take(); return true; }
            return fail_here("expected `,` or `)`");
        }
    }

    ExprPtr parse_primary() {
        Token t = cur();
        if (t.kind == Tok::Number) {
            take();
            std::string s = t.text;
            if (!s.empty() && s[0] == '.') s = "0" + s;
            if (!s.empty() && s.back() == '.') s.pop_back();
            Arb a = Arb::from_string(s);
            if (!arb_valid(a.raw())) return fail_here("invalid number"), nullptr;
            return mk_num(a, t.start, t.end);
        }
        if (t.kind == Tok::LParen) {
            take();
            ExprPtr e = parse_or(); if (!e) return nullptr;
            if (!at(Tok::RParen)) return fail_here("expected `)`"), nullptr;
            take();
            return e;
        }
        if (t.kind == Tok::FloorL || t.kind == Tok::CeilL) {
            take();
            bool fl = t.kind == Tok::FloorL;
            ExprPtr e = parse_or(); if (!e) return nullptr;
            e = require_real(e); if (!e) return nullptr;
            Tok close = fl ? Tok::FloorR : Tok::CeilR;
            if (!at(close)) return fail_here(fl ? "expected `⌋`" : "expected `⌉`"), nullptr;
            Token r = take();
            return mk(fl ? Op::Floor : Op::Ceil, {e}, t.start, r.end);
        }
        if (t.kind == Tok::Bar) {
            take();
            ++bar_depth;
            ExprPtr e = parse_or();
            --bar_depth;
            if (!e) return nullptr;
            e = require_real(e); if (!e) return nullptr;
            if (!at(Tok::Bar)) return fail_here("expected closing `|`"), nullptr;
            Token r = take();
            return mk(Op::Abs, {e}, t.start, r.end);
        }
        if (t.kind == Tok::LBracket) {
            take();
            std::vector<ExprPtr> items;
            if (!at(Tok::RBracket)) {
                while (true) {
                    ExprPtr a = parse_or(); if (!a) return nullptr;
                    a = require_real(a); if (!a) return nullptr;
                    items.push_back(a);
                    if (accept(Tok::Comma)) continue;
                    break;
                }
            }
            if (!at(Tok::RBracket)) return fail_here("expected `]`"), nullptr;
            Token r = take();
            return mk(Op::List, items, t.start, r.end, ValType::List);
        }
        if (t.kind == Tok::Ident) {
            take();
            std::string raw = t.text;
            if (at(Tok::LParen)) {
                std::string key = raw;
                if (key == "if") {
                    std::vector<ExprPtr> args; int lp, rp;
                    if (!parse_call_args(args, lp, rp)) return nullptr;
                    if (args.size() != 3) return fail(t.start, rp, "function `if` expects 3 arguments"), nullptr;
                    args[0] = require_bool(args[0]); if (!args[0]) return nullptr;
                    if (args[1]->type != args[2]->type || (args[1]->type != ValType::Real && args[1]->type != ValType::Bool))
                        return fail(t.start, rp, "branches of `if` must have the same type"), nullptr;
                    return mk(Op::If, args, t.start, rp, args[1]->type);
                }
                if (key == "list") {
                    std::vector<ExprPtr> args; int lp, rp;
                    if (!parse_call_args(args, lp, rp)) return nullptr;
                    for (auto &a : args) { a = require_real(a); if (!a) return nullptr; }
                    return mk(Op::List, args, t.start, rp, ValType::List);
                }
                FuncSpec spec;
                bool is_func = lookup_function(key, spec);
                // gamma(x) with one argument is the Euler constant times x.
                bool gamma_constant_form = (key == "gamma" || key == "γ");
                // A plain variable/constant followed by parentheses is implicit multiplication.
                if (!is_func && !gamma_constant_form) {
                    ExprPtr base = nullptr;
                    if (key == "x") base = mk_var(VarId::X, t.start, t.end);
                    else if (key == "y") base = mk_var(VarId::Y, t.start, t.end);
                    else if (key == "r") base = mk_var(VarId::R, t.start, t.end);
                    else if (key == "theta" || key == "θ") base = mk_var(VarId::Theta, t.start, t.end);
                    else if (key == "t") base = mk_var(VarId::T, t.start, t.end);
                    else if (key == "m") base = mk_var(VarId::M, t.start, t.end);
                    else if (key == "n") base = mk_var(VarId::N, t.start, t.end);
                    else if (key == "pi" || key == "π") base = mk_const(Op::Pi, t.start, t.end);
                    else if (key == "e") base = mk_const(Op::E, t.start, t.end);
                    else if (key == "gamma" || key == "γ") base = mk_const(Op::EulerGamma, t.start, t.end);
                    else return fail(t.start, t.end, "unknown identifier `" + raw + "`"), nullptr;
                    ExprPtr grp = parse_primary(); if (!grp) return nullptr;
                    grp = require_real(grp); if (!grp) return nullptr;
                    return mk(Op::Mul, {base, grp}, t.start, grp->end);
                }
                // Known function name not itself a variable/constant.
                if (gamma_constant_form) {
                    // Peek argument count by parsing.
                    std::vector<ExprPtr> args; int lp, rp;
                    if (!parse_call_args(args, lp, rp)) return nullptr;
                    if (args.size() == 1) {
                        args[0] = require_real(args[0]); if (!args[0]) return nullptr;
                        ExprPtr c = mk_const(Op::EulerGamma, t.start, t.end);
                        return mk(Op::Mul, {c, args[0]}, t.start, rp);
                    }
                    if (args.size() == 2) {
                        args[0] = require_real(args[0]); args[1] = require_real(args[1]); if (!args[0] || !args[1]) return nullptr;
                        return mk(Op::GammaIncLower, args, t.start, rp);
                    }
                    return fail(t.start, rp, "function `gamma` expects 1 or 2 arguments"), nullptr;
                }
                std::vector<ExprPtr> args; int lp, rp;
                if (!parse_call_args(args, lp, rp)) return nullptr;
                if ((int)args.size() < spec.min_args || (int)args.size() > spec.max_args) {
                    std::string expect = spec.min_args == spec.max_args ? std::to_string(spec.min_args) : (std::to_string(spec.min_args) + " to " + std::to_string(spec.max_args));
                    return fail(t.start, rp, "function `" + raw + "` expects " + expect + " argument(s)"), nullptr;
                }
                if (spec.op == Op::Gamma && args.size() == 2) {
                    args[0] = require_real(args[0]); args[1] = require_real(args[1]); if (!args[0] || !args[1]) return nullptr;
                    return mk(Op::GammaInc, args, t.start, rp);
                }
                if (spec.op == Op::RankedMin || spec.op == Op::RankedMax) {
                    if (args[0]->type != ValType::List || args[1]->type != ValType::Real)
                        return fail(t.start, rp, "`rankedMin`/`rankedMax` expects a list and an index"), nullptr;
                    return mk(spec.op, args, t.start, rp);
                }
                if (spec.op == Op::Log && args.size() == 2) {
                    args[0] = require_real(args[0]); args[1] = require_real(args[1]); if (!args[0] || !args[1]) return nullptr;
                    return mk(Op::LogBase, args, t.start, rp);
                }
                for (auto &a : args) { a = require_real(a); if (!a) return nullptr; }
                return mk(spec.op, args, t.start, rp);
            }
            // No parentheses: constants, variables, or an error for bare function names.
            if (raw == "x") return mk_var(VarId::X, t.start, t.end);
            if (raw == "y") return mk_var(VarId::Y, t.start, t.end);
            if (raw == "r") return mk_var(VarId::R, t.start, t.end);
            if (raw == "theta" || raw == "θ") return mk_var(VarId::Theta, t.start, t.end);
            if (raw == "t") return mk_var(VarId::T, t.start, t.end);
            if (raw == "m") return mk_var(VarId::M, t.start, t.end);
            if (raw == "n") return mk_var(VarId::N, t.start, t.end);
            if (raw == "pi" || raw == "π") return mk_const(Op::Pi, t.start, t.end);
            if (raw == "e") return mk_const(Op::E, t.start, t.end);
            if (raw == "gamma" || raw == "γ") return mk_const(Op::EulerGamma, t.start, t.end);
            if (raw == "i") return fail(t.start, t.end, "complex numbers are not supported by the C++ core yet"), nullptr;
            FuncSpec spec;
            if (lookup_function(raw, spec)) return fail(t.start, t.end, "function `" + raw + "` requires parentheses"), nullptr;
            return fail(t.start, t.end, "unknown identifier `" + raw + "`"), nullptr;
        }
        if (t.kind == Tok::End) return fail_here("unexpected end of input"), nullptr;
        return fail_here("expected expression, found `" + t.text + "`"), nullptr;
    }
};

// ---------- AST utilities ----------

ExprPtr clone_expr(const ExprPtr &e) {
    if (!e) return nullptr;
    auto c = std::make_shared<Expr>(*e);
    c->args.clear();
    for (auto &a : e->args) c->args.push_back(clone_expr(a));
    return c;
}

ExprPtr make_num_d(double d) { return mk_num(Arb(d), 0, 0); }
ExprPtr make_var(VarId v) { return mk_var(v, 0, 0); }
ExprPtr make_hypot_xy() {
    ExprPtr x = make_var(VarId::X), y = make_var(VarId::Y);
    ExprPtr x2 = mk(Op::Pow, {x, make_num_d(2.0)}, 0, 0);
    ExprPtr y2 = mk(Op::Pow, {y, make_num_d(2.0)}, 0, 0);
    return mk(Op::Sqrt, {mk(Op::Add, {x2, y2}, 0, 0)}, 0, 0);
}
ExprPtr make_atan2_yx() {
    return mk(Op::Atan2, {make_var(VarId::Y), make_var(VarId::X)}, 0, 0);
}
ExprPtr make_pi() { return mk_const(Op::Pi, 0, 0); }

ExprPtr substitute_polar(const ExprPtr &e, const ExprPtr &r_repl, const ExprPtr &th_repl) {
    if (!e) return nullptr;
    if (e->op == Op::Var) {
        if (e->var == VarId::R) return clone_expr(r_repl);
        if (e->var == VarId::Theta) return clone_expr(th_repl);
        return clone_expr(e);
    }
    ExprPtr c = clone_expr(e);
    c->args.clear();
    for (auto &a : e->args) c->args.push_back(substitute_polar(a, r_repl, th_repl));
    return c;
}

void flatten_and(const ExprPtr &e, std::vector<ExprPtr> &out) {
    if (!e) return;
    if (e->op == Op::And) { flatten_and(e->args[0], out); flatten_and(e->args[1], out); }
    else out.push_back(e);
}
ExprPtr make_and(const std::vector<ExprPtr> &xs) {
    if (xs.empty()) return nullptr;
    ExprPtr acc = xs[0];
    for (size_t i = 1; i < xs.size(); ++i) acc = mk(Op::And, {acc, xs[i]}, acc->start, xs[i]->end, ValType::Bool);
    return acc;
}

bool is_var(const ExprPtr &e, VarId v) { return e && e->op == Op::Var && e->var == v; }
bool has_any(const ExprPtr &e, std::initializer_list<VarId> vs) {
    for (VarId v : vs) if (expr_contains_var(*e, v)) return true;
    return false;
}

bool is_comparison(const ExprPtr &e) {
    return e && (e->op == Op::Eq || e->op == Op::Ne || e->op == Op::Lt || e->op == Op::Le || e->op == Op::Gt || e->op == Op::Ge);
}

bool detect_param_cartesian(std::vector<ExprPtr> &cs, ExprPtr &fx, ExprPtr &fy, ExprPtr &pred) {
    size_t ix = SIZE_MAX, iy = SIZE_MAX;
    for (size_t i = 0; i < cs.size(); ++i) {
        ExprPtr c = cs[i];
        if (!c || c->op != Op::Eq) continue;
        ExprPtr a = c->args[0], b = c->args[1];
        if (is_var(a, VarId::X) && !has_any(b, {VarId::X, VarId::Y, VarId::R, VarId::Theta}) && ix == SIZE_MAX) { ix = i; fx = b; }
        else if (is_var(b, VarId::X) && !has_any(a, {VarId::X, VarId::Y, VarId::R, VarId::Theta}) && ix == SIZE_MAX) { ix = i; fx = a; }
        if (is_var(a, VarId::Y) && !has_any(b, {VarId::X, VarId::Y, VarId::R, VarId::Theta}) && iy == SIZE_MAX) { iy = i; fy = b; }
        else if (is_var(b, VarId::Y) && !has_any(a, {VarId::X, VarId::Y, VarId::R, VarId::Theta}) && iy == SIZE_MAX) { iy = i; fy = a; }
    }
    if (ix == SIZE_MAX || iy == SIZE_MAX || ix == iy) return false;
    std::vector<ExprPtr> rest;
    for (size_t i = 0; i < cs.size(); ++i) {
        if (i == ix || i == iy) continue;
        if (has_any(cs[i], {VarId::X, VarId::Y, VarId::R, VarId::Theta})) return false;
        rest.push_back(cs[i]);
    }
    pred = make_and(rest);
    return true;
}

bool detect_param_polar(std::vector<ExprPtr> &cs, ExprPtr &fr, ExprPtr &fth, ExprPtr &pred) {
    size_t ir = SIZE_MAX, ith = SIZE_MAX;
    for (size_t i = 0; i < cs.size(); ++i) {
        ExprPtr c = cs[i];
        if (!c || c->op != Op::Eq) continue;
        ExprPtr a = c->args[0], b = c->args[1];
        if (is_var(a, VarId::R) && !has_any(b, {VarId::X, VarId::Y, VarId::R, VarId::Theta}) && ir == SIZE_MAX) { ir = i; fr = b; }
        else if (is_var(b, VarId::R) && !has_any(a, {VarId::X, VarId::Y, VarId::R, VarId::Theta}) && ir == SIZE_MAX) { ir = i; fr = a; }
        if (is_var(a, VarId::Theta) && !has_any(b, {VarId::X, VarId::Y, VarId::R, VarId::Theta}) && ith == SIZE_MAX) { ith = i; fth = b; }
        else if (is_var(b, VarId::Theta) && !has_any(a, {VarId::X, VarId::Y, VarId::R, VarId::Theta}) && ith == SIZE_MAX) { ith = i; fth = a; }
    }
    if (ir == SIZE_MAX || ith == SIZE_MAX || ir == ith) return false;
    std::vector<ExprPtr> rest;
    for (size_t i = 0; i < cs.size(); ++i) {
        if (i == ir || i == ith) continue;
        if (has_any(cs[i], {VarId::X, VarId::Y, VarId::R, VarId::Theta})) return false;
        rest.push_back(cs[i]);
    }
    pred = make_and(rest);
    return true;
}

bool is_affine_in(const Expr &e, VarId v, Arb &a, Arb &b) {
    // Returns true if e = a * v + b with a, b constant expressions.
    auto is_const = [&](const Expr &x) {
        struct C { VarId v; static bool chk(const Expr &y, VarId vv) {
            if (y.op == Op::Var) return y.var != vv;
            for (auto &c : y.args) if (!chk(*c, vv)) return false;
            return true;
        } };
        return C::chk(x, v);
    };
    if (e.op == Op::Var) {
        if (e.var == v) { a = Arb(1.0); b = Arb(0.0); return true; }
        return false;
    }
    if (is_const(e)) {
        Args args; IVal val = eval_real(e, args);
        if (val.def != DEF_FULL) return false;
        a = Arb(0.0); b = val.a; return true;
    }
    if (e.op == Op::Neg) {
        Arb ca, cb; if (!is_affine_in(*e.args[0], v, ca, cb)) return false;
        a = Arb(); arb_neg(a.raw(), ca.raw()); arb_neg(b.raw(), cb.raw()); return true;
    }
    if (e.op == Op::Add || e.op == Op::Sub) {
        Arb a1,b1,a2,b2; if (!is_affine_in(*e.args[0], v, a1, b1) || !is_affine_in(*e.args[1], v, a2, b2)) return false;
        if (e.op == Op::Add) { arb_add(a.raw(), a1.raw(), a2.raw(), PREC); arb_add(b.raw(), b1.raw(), b2.raw(), PREC); }
        else { arb_sub(a.raw(), a1.raw(), a2.raw(), PREC); arb_sub(b.raw(), b1.raw(), b2.raw(), PREC); }
        return true;
    }
    if (e.op == Op::Mul) {
        // one factor must be constant
        bool c0 = is_const(*e.args[0]), c1 = is_const(*e.args[1]);
        if (c0 == c1) return false;
        const Expr &ce = c0 ? *e.args[0] : *e.args[1];
        const Expr &ve = c0 ? *e.args[1] : *e.args[0];
        Args args; IVal cv = eval_real(ce, args); if (cv.def != DEF_FULL) return false;
        Arb va, vb; if (!is_affine_in(ve, v, va, vb)) return false;
        arb_mul(a.raw(), va.raw(), cv.a.raw(), PREC); arb_mul(b.raw(), vb.raw(), cv.a.raw(), PREC); return true;
    }
    if (e.op == Op::Div) {
        if (!is_const(*e.args[1])) return false;
        Args args; IVal cv = eval_real(*e.args[1], args); if (cv.def != DEF_FULL || contains_zero(cv.a.raw())) return false;
        Arb va, vb; if (!is_affine_in(*e.args[0], v, va, vb)) return false;
        arb_div(a.raw(), va.raw(), cv.a.raw(), PREC); arb_div(b.raw(), vb.raw(), cv.a.raw(), PREC); return true;
    }
    return false;
}

double approx_d(arb_srcptr x) { double lo, hi; bounds_d(x, lo, hi); return 0.5 * (lo + hi); }
bool is_zero_arb(arb_srcptr x) { return arb_is_zero(x) != 0; }

bool period_of(const Expr &e, VarId v, double &period) {
    // period == 0: independent of v. NAN: no common period found.
    if (!expr_contains_var(e, v)) { period = 0.0; return true; }
    switch (e.op) {
    case Op::Var: period = NAN; return false;
    case Op::Sin: case Op::Cos: case Op::Csc: case Op::Sec: {
        Arb a, b;
        if (is_affine_in(*e.args[0], v, a, b) && !is_zero_arb(a.raw())) {
            double ad = std::fabs(approx_d(a.raw()));
            if (ad > 0 && std::isfinite(ad)) { period = 2.0 * PI_D / ad; return true; }
        }
        period = NAN; return false;
    }
    case Op::Tan: case Op::Cot: {
        Arb a, b;
        if (is_affine_in(*e.args[0], v, a, b) && !is_zero_arb(a.raw())) {
            double ad = std::fabs(approx_d(a.raw()));
            if (ad > 0 && std::isfinite(ad)) { period = PI_D / ad; return true; }
        }
        period = NAN; return false;
    }
    case Op::Add: case Op::Sub: {
        double p1, p2;
        bool ok1 = period_of(*e.args[0], v, p1), ok2 = period_of(*e.args[1], v, p2);
        if (!ok1 && !ok2) { period = NAN; return false; }
        if (!ok1) { period = p2; return true; }
        if (!ok2) { period = p1; return true; }
        if (p1 == 0.0) { period = p2; return true; }
        if (p2 == 0.0) { period = p1; return true; }
        for (int n1 = 1; n1 <= 12; ++n1) for (int n2 = 1; n2 <= 12; ++n2) {
            if (std::fabs(n1 * p1 - n2 * p2) <= 1e-9 * std::max(std::fabs(n1 * p1), std::fabs(n2 * p2))) { period = n1 * p1; return true; }
        }
        period = NAN; return false;
    }
    case Op::Mul: {
        bool c0 = !expr_contains_var(*e.args[0], v), c1 = !expr_contains_var(*e.args[1], v);
        if (c0 || c1) { period_of(*(c0 ? e.args[1] : e.args[0]), v, period); return true; }
        period = NAN; return false;
    }
    case Op::Div: {
        if (!expr_contains_var(*e.args[1], v)) { period_of(*e.args[0], v, period); return true; }
        period = NAN; return false;
    }
    case Op::Pow: case Op::RealPow: {
        if (!expr_contains_var(*e.args[1], v)) { period_of(*e.args[0], v, period); return true; }
        period = NAN; return false;
    }
    case Op::Neg: case Op::Abs: case Op::Sqrt: case Op::Exp: case Op::Log: case Op::LogBase:
    case Op::Sinh: case Op::Cosh: case Op::Tanh: case Op::Asinh: case Op::Acosh: case Op::Atanh:
    case Op::Asin: case Op::Acos: case Op::Atan: case Op::Sign: case Op::Floor: case Op::Ceil: case Op::Round:
    case Op::Sinc: case Op::Gamma: case Op::LnGamma: case Op::Digamma: case Op::Zeta: case Op::Erf: case Op::Erfc: case Op::Erfi: {
        // If the argument is affine, sin/cos handled above; otherwise periodic if argument is periodic.
        if (e.args.size() == 1) {
            double p; if (period_of(*e.args[0], v, p)) { period = p; return true; }
        }
        period = NAN; return false;
    }
    case Op::If: {
        // condition, then, else: combine branches and condition
        double pc, p1, p2;
        bool okc = period_of(*e.args[0], v, pc), ok1 = period_of(*e.args[1], v, p1), ok2 = period_of(*e.args[2], v, p2);
        if (!okc || !ok1 || !ok2) { period = NAN; return false; }
        double ps[3] = {pc, p1, p2}; period = 0.0;
        for (double p : ps) {
            if (p == 0.0) continue;
            if (period == 0.0) period = p;
            else {
                bool found = false;
                for (int n1 = 1; n1 <= 12 && !found; ++n1) for (int n2 = 1; n2 <= 12 && !found; ++n2)
                    if (std::fabs(n1 * period - n2 * p) <= 1e-9 * std::max(n1 * period, n2 * p)) { period = n1 * period; found = true; }
                if (!found) { period = NAN; return false; }
            }
        }
        return true;
    }
    default:
        period = NAN; return false;
    }
}

void infer_t_range(Relation &rel, double xmin, double xmax, double ymin, double ymax) {
    double p1 = NAN, p2 = NAN, pp = NAN;
    bool ok1 = period_of(*rel.fx, VarId::T, p1);
    bool ok2 = period_of(*rel.fy, VarId::T, p2);
    bool okp = rel.predicate ? period_of(*rel.predicate, VarId::T, pp) : true;
    double per = 0.0; bool have = false, bad = false;
    double ps[3] = {ok1 ? p1 : NAN, ok2 ? p2 : NAN, okp ? pp : NAN};
    for (int i = 0; i < 3; ++i) {
        double p = ps[i];
        if (std::isnan(p)) {
            // Only the predicate may be non-periodic if fx/fy are periodic; otherwise no period.
            if (i < 2 && expr_contains_var(i == 0 ? *rel.fx : *rel.fy, VarId::T)) { bad = true; break; }
            continue;
        }
        if (p == 0.0) continue;
        if (!have) { per = p; have = true; }
        else {
            bool found = false;
            for (int n1 = 1; n1 <= 12 && !found; ++n1) for (int n2 = 1; n2 <= 12 && !found; ++n2)
                if (std::fabs(n1 * per - n2 * p) <= 1e-9 * std::max(n1 * per, n2 * p)) { per = n1 * per; found = true; }
            if (!found) { bad = true; break; }
        }
    }
    if (have && !bad) {
        rel.periodic = true; rel.t_min = 0.0; rel.t_max = per; return;
    }
    rel.periodic = false;
    // Try explicit bounds from predicate comparisons of t with constant expressions.
    double lo = -INFINITY, hi = INFINITY; bool have_lo = false, have_hi = false;
    if (rel.predicate) {
        std::vector<ExprPtr> cs; flatten_and(rel.predicate, cs);
        for (auto &c : cs) {
            if (!c || (c->op != Op::Lt && c->op != Op::Le && c->op != Op::Gt && c->op != Op::Ge && c->op != Op::Eq)) continue;
            ExprPtr a = c->args[0], b = c->args[1];
            auto const_val = [&](const ExprPtr &x, double &val) -> bool {
                if (has_any(x, {VarId::T, VarId::M, VarId::N, VarId::X, VarId::Y, VarId::R, VarId::Theta})) return false;
                Args args; IVal v = eval_real(*x, args);
                if (v.def != DEF_FULL) return false;
                double l, h; bounds_d(v.a.raw(), l, h);
                if (l != h) return false;
                val = 0.5 * (l + h); return std::isfinite(val);
            };
            bool tleft = is_var(a, VarId::T), tright = is_var(b, VarId::T);
            double val;
            Op o = c->op;
            if (tleft && const_val(b, val)) {
                if (o == Op::Lt || o == Op::Le) { if (val < hi) { hi = val; have_hi = true; } }
                else if (o == Op::Gt || o == Op::Ge) { if (val > lo) { lo = val; have_lo = true; } }
                else if (o == Op::Eq) { lo = hi = val; have_lo = have_hi = true; }
            } else if (tright && const_val(a, val)) {
                if (o == Op::Lt || o == Op::Le) { if (val > lo) { lo = val; have_lo = true; } }
                else if (o == Op::Gt || o == Op::Ge) { if (val < hi) { hi = val; have_hi = true; } }
                else if (o == Op::Eq) { lo = hi = val; have_lo = have_hi = true; }
            }
        }
    }
    if (have_lo && have_hi && lo < hi) { rel.t_min = lo; rel.t_max = hi; return; }
    // Derive from an affine coordinate function: x = a t + b or y = a t + b.
    auto derive = [&](const ExprPtr &f, double lo_b, double hi_b, double &t0, double &t1) -> bool {
        Arb a, b; if (!is_affine_in(*f, VarId::T, a, b) || is_zero_arb(a.raw())) return false;
        double ad = approx_d(a.raw()), bd = approx_d(b.raw());
        if (!std::isfinite(ad) || !std::isfinite(bd) || ad == 0.0) return false;
        double u = (lo_b - bd) / ad, v = (hi_b - bd) / ad;
        t0 = std::min(u, v); t1 = std::max(u, v); return true;
    };
    double t0, t1;
    if (derive(rel.fx, xmin, xmax, t0, t1) || derive(rel.fy, ymin, ymax, t0, t1)) { rel.t_min = t0; rel.t_max = t1; return; }
    rel.t_min = -10.0; rel.t_max = 10.0;
}

} // namespace

bool expr_contains_var(const Expr &e, VarId v) {
    if (e.op == Op::Var && e.var == v) return true;
    for (auto &a : e.args) if (a && expr_contains_var(*a, v)) return true;
    return false;
}
bool expr_contains_any_var(const Expr &e) {
    if (e.op == Op::Var) return true;
    for (auto &a : e.args) if (a && expr_contains_any_var(*a)) return true;
    return false;
}
bool expr_contains_op(const Expr &e, Op op) {
    if (e.op == op) return true;
    for (auto &a : e.args) if (a && expr_contains_op(*a, op)) return true;
    return false;
}

bool parse_expression_only(const std::string &source, ExprPtr &out, ParseError &err) {
    Parser p(source, &err);
    out = p.parse_all();
    return !p.failed && out != nullptr;
}

bool parse_relation(const std::string &source, Relation &out, ParseError &err) {
    out = Relation();
    out.source = source;
    Parser p(source, &err);
    ExprPtr e = p.parse_all();
    if (p.failed || !e) return false;
    if (e->type != ValType::Bool) {
        err = {e->start, e->end, "relation must be of type boolean"};
        return false;
    }
    out.source_ast = e;
    std::vector<ExprPtr> cs; flatten_and(e, cs);

    ExprPtr fx, fy, fr, fth, pred;
    if (cs.size() >= 2 && detect_param_cartesian(cs, fx, fy, pred)) {
        out.type = RelationType::Parametric;
        out.fx = fx; out.fy = fy; out.predicate = pred; out.ast = e;
        infer_t_range(out, -10, 10, -10, 10);
        if (expr_contains_var(*out.fx, VarId::M) || expr_contains_var(*out.fx, VarId::N) ||
            expr_contains_var(*out.fy, VarId::M) || expr_contains_var(*out.fy, VarId::N) ||
            (pred && (expr_contains_var(*pred, VarId::M) || expr_contains_var(*pred, VarId::N)))) {
            err = {e->start, e->end, "free integer parameters m, n are not supported by the C++ core yet"};
            return false;
        }
        return true;
    }
    if (cs.size() >= 2 && detect_param_polar(cs, fr, fth, pred)) {
        out.type = RelationType::Parametric;
        out.is_polar_parametric = true;
        ExprPtr c = mk(Op::Cos, {fth}, 0, 0);
        ExprPtr s = mk(Op::Sin, {fth}, 0, 0);
        out.fx = mk(Op::Mul, {fr, c}, 0, 0);
        out.fy = mk(Op::Mul, {fr, s}, 0, 0);
        out.predicate = pred; out.ast = e;
        infer_t_range(out, -10, 10, -10, 10);
        if (expr_contains_var(*out.fx, VarId::M) || expr_contains_var(*out.fx, VarId::N) ||
            expr_contains_var(*out.fy, VarId::M) || expr_contains_var(*out.fy, VarId::N) ||
            (pred && (expr_contains_var(*pred, VarId::M) || expr_contains_var(*pred, VarId::N)))) {
            err = {e->start, e->end, "free integer parameters m, n are not supported by the C++ core yet"};
            return false;
        }
        return true;
    }

    // Polar implicit expansion: r, theta -> two Cartesian variants (positive and negative r).
    if (has_any(e, {VarId::R, VarId::Theta})) {
        // Split the plane at the negative x-axis with half-plane guards so that
        // atan2 never straddles its branch cut (this is what keeps the negative
        // x-axis from becoming a permanently uncertain stripe).  Four variants
        // cover (r > 0 / r < 0) x (principal atan2 / opposite atan2).
        ExprPtr hyp = make_hypot_xy();
        ExprPtr neg_hyp = mk(Op::Neg, {clone_expr(hyp)}, 0, 0);
        auto make_atan2 = [](bool negY, bool negX) {
            ExprPtr ye = negY ? mk(Op::Neg, {make_var(VarId::Y)}, 0, 0) : make_var(VarId::Y);
            ExprPtr xe = negX ? mk(Op::Neg, {make_var(VarId::X)}, 0, 0) : make_var(VarId::X);
            return mk(Op::Atan2, {ye, xe}, 0, 0);
        };
        ExprPtr at = make_atan2(false, false);
        ExprPtr anti = make_atan2(true, true);
        // Guard overlap is widened to 0.05|y|: this makes a pixel column that
        // contains x = 0 fall inside at least one branch's domain (so vertical
        // polar rays are certifiable) while still excluding the branch cut
        // region on the far side of the negative x-axis.
        ExprPtr eps_abs_y = mk(Op::Mul, {make_num_d(0.05), mk(Op::Abs, {make_var(VarId::Y)}, 0, 0)}, 0, 0);
        ExprPtr neg_eps_abs_y = mk(Op::Neg, {clone_expr(eps_abs_y)}, 0, 0);
        ExprPtr cond_right = mk(Op::Gt, {make_var(VarId::X), neg_eps_abs_y}, 0, 0, ValType::Bool);
        ExprPtr cond_left = mk(Op::Lt, {make_var(VarId::X), eps_abs_y}, 0, 0, ValType::Bool);
        auto make_false = [](bool value) {
            auto b = std::make_shared<Expr>();
            b->op = Op::BoolConst; b->number = Arb(value ? 1.0 : 0.0);
            b->literal = value ? "true" : "false"; b->type = ValType::Bool;
            return b;
        };
        auto guarded = [&](const ExprPtr &cond, ExprPtr body) {
            return mk(Op::If, {cond, body, make_false(false)}, 0, 0, ValType::Bool);
        };
        ExprPtr th_pi_at = mk(Op::Add, {make_pi(), clone_expr(at)}, 0, 0);
        ExprPtr th_pi_anti = mk(Op::Add, {make_pi(), clone_expr(anti)}, 0, 0);
        ExprPtr v11 = guarded(cond_right, substitute_polar(e, hyp, at));
        ExprPtr v12 = guarded(cond_left, substitute_polar(e, clone_expr(hyp), th_pi_anti));
        ExprPtr v21 = guarded(cond_left, substitute_polar(e, neg_hyp, anti));
        ExprPtr v22 = guarded(cond_right, substitute_polar(e, mk(Op::Neg, {clone_expr(hyp)}, 0, 0), th_pi_at));
        e = mk(Op::Or, {mk(Op::Or, {v11, v12}, 0, 0, ValType::Bool),
                        mk(Op::Or, {v21, v22}, 0, 0, ValType::Bool)}, 0, 0, ValType::Bool);
    }
    // Free parameters in implicit relations are not supported yet.
    if (has_any(e, {VarId::T, VarId::M, VarId::N})) {
        err = {e->start, e->end, "free parameters t, m, n in implicit relations are not supported by the C++ core yet"};
        return false;
    }

    out.ast = e;
    // Classify explicit relations for API information.
    {
        std::vector<ExprPtr> ecs; flatten_and(e, ecs);
        auto has_var_named = [&](const ExprPtr &x, VarId v) { return expr_contains_var(*x, v); };
        bool explicitX = false, explicitY = false;
        if (ecs.size() == 1 && ecs[0]->op == Op::Or) {
            // no explicit classification for polar disjunctions
        } else {
            for (auto &c : ecs) {
                if (c->op != Op::Or && is_comparison(c) && c->op != Op::Ne) {
                    ExprPtr a = c->args[0], b = c->args[1];
                    if (is_var(a, VarId::Y) && !has_var_named(b, VarId::Y)) { explicitX = true; break; }
                    if (is_var(b, VarId::Y) && !has_var_named(a, VarId::Y)) { explicitX = true; break; }
                }
            }
            if (explicitX) {
                bool ok = true;
                for (auto &c : ecs) {
                    if (c->op == Op::Or) { ok = false; break; }
                    if (is_comparison(c) && c->op != Op::Ne) {
                        ExprPtr a = c->args[0], b = c->args[1];
                        if ((is_var(a, VarId::Y) && !has_var_named(b, VarId::Y)) || (is_var(b, VarId::Y) && !has_var_named(a, VarId::Y))) continue;
                    }
                    if (has_var_named(c, VarId::Y)) { ok = false; break; }
                }
                if (ok) out.type = RelationType::ExplicitX; else explicitX = false;
            }
            if (!explicitX) {
                for (auto &c : ecs) {
                    if (c->op != Op::Or && is_comparison(c) && c->op != Op::Ne) {
                        ExprPtr a = c->args[0], b = c->args[1];
                        if (is_var(a, VarId::X) && !has_var_named(b, VarId::X)) { explicitY = true; break; }
                        if (is_var(b, VarId::X) && !has_var_named(a, VarId::X)) { explicitY = true; break; }
                    }
                }
                if (explicitY) {
                    bool ok = true;
                    for (auto &c : ecs) {
                        if (c->op == Op::Or) { ok = false; break; }
                        if (is_comparison(c) && c->op != Op::Ne) {
                            ExprPtr a = c->args[0], b = c->args[1];
                            if ((is_var(a, VarId::X) && !has_var_named(b, VarId::X)) || (is_var(b, VarId::X) && !has_var_named(a, VarId::X))) continue;
                        }
                        if (has_var_named(c, VarId::X)) { ok = false; break; }
                    }
                    if (ok) out.type = RelationType::ExplicitY;
                }
            }
        }
    }
    return true;
}

void infer_parametric_t_range(Relation &rel, double xmin, double xmax, double ymin, double ymax) {
    infer_t_range(rel, xmin, xmax, ymin, ymax);
}

const char *relation_type_name(RelationType t) {
    switch (t) { case RelationType::Implicit: return "implicit"; case RelationType::ExplicitX: return "explicit_x";
        case RelationType::ExplicitY: return "explicit_y"; case RelationType::Parametric: return "parametric"; }
    return "implicit";
}
std::string var_name(VarId v) {
    switch (v) { case VarId::X: return "x"; case VarId::Y: return "y"; case VarId::R: return "r"; case VarId::Theta: return "theta";
        case VarId::T: return "t"; case VarId::M: return "m"; case VarId::N: return "n"; }
    return "?";
}

std::string dump_expr(const Expr &e) {
    auto bin = [&](const char *s) { return "(" + dump_expr(*e.args[0]) + " " + s + " " + dump_expr(*e.args[1]) + ")"; };
    switch (e.op) {
    case Op::Number: {
        char *s = arb_get_str(e.number.raw(), 17, 0); std::string r(s ? s : "0"); if (s) flint_free(s); return r;
    }
    case Op::Pi: return "pi"; case Op::E: return "e"; case Op::EulerGamma: return "euler_gamma";
    case Op::Var: return var_name(e.var);
    case Op::Add: return bin("+"); case Op::Sub: return bin("-"); case Op::Mul: return bin("*"); case Op::Div: return bin("/");
    case Op::Pow: return bin("^"); case Op::RealPow: return bin("^^");
    case Op::Eq: return bin("="); case Op::Ne: return bin("!="); case Op::Lt: return bin("<"); case Op::Le: return bin("<=");
    case Op::Gt: return bin(">"); case Op::Ge: return bin(">="); case Op::And: return bin("&&"); case Op::Or: return bin("||");
    case Op::Neg: return "(-" + dump_expr(*e.args[0]) + ")";
    case Op::Not: return "(!" + dump_expr(*e.args[0]) + ")";
    case Op::BoolConst: return e.number.raw() && arb_is_zero(e.number.raw()) ? "false" : "true";
    default: {
        std::string name;
        switch (e.op) {
        case Op::Abs: name="abs"; break; case Op::Sqrt: name="sqrt"; break; case Op::Exp: name="exp"; break;
        case Op::Log: name="log"; break; case Op::LogBase: name="logbase"; break; case Op::Sin: name="sin"; break;
        case Op::Cos: name="cos"; break; case Op::Tan: name="tan"; break; case Op::Cot: name="cot"; break;
        case Op::Sec: name="sec"; break; case Op::Csc: name="csc"; break; case Op::Asin: name="asin"; break;
        case Op::Acos: name="acos"; break; case Op::Atan: name="atan"; break; case Op::Acsc: name="acsc"; break;
        case Op::Asec: name="asec"; break; case Op::Acot: name="acot"; break; case Op::Atan2: name="atan2"; break;
        case Op::Sinh: name="sinh"; break; case Op::Cosh: name="cosh"; break; case Op::Tanh: name="tanh"; break;
        case Op::Csch: name="csch"; break; case Op::Sech: name="sech"; break; case Op::Coth: name="coth"; break;
        case Op::Asinh: name="asinh"; break; case Op::Acosh: name="acosh"; break; case Op::Atanh: name="atanh"; break;
        case Op::Acsch: name="acsch"; break; case Op::Asech: name="asech"; break; case Op::Acoth: name="acoth"; break;
        case Op::Floor: name="floor"; break; case Op::Ceil: name="ceil"; break; case Op::Round: name="round"; break;
        case Op::Sign: name="sgn"; break; case Op::Mod: name="mod"; break; case Op::Gcd: name="gcd"; break;
        case Op::Lcm: name="lcm"; break; case Op::Max: name="max"; break; case Op::Min: name="min"; break;
        case Op::Hypot: name="hypot"; break; case Op::Sinc: name="sinc"; break; case Op::Erf: name="erf"; break;
        case Op::Erfc: name="erfc"; break; case Op::Erfi: name="erfi"; break; case Op::ErfInv: name="erfInv"; break;
        case Op::ErfcInv: name="erfcInv"; break; case Op::Gamma: name="Gamma"; break; case Op::LnGamma: name="logGamma"; break;
        case Op::Digamma: name="digamma"; break; case Op::PolyGamma: name="polygamma"; break; case Op::Zeta: name="zeta"; break;
        case Op::Beta: name="Beta"; break; case Op::GammaInc: name="GammaInc"; break; case Op::GammaIncLower: name="GammaIncLower"; break;
        case Op::GammaIncReg: name="Q"; break; case Op::GammaIncLowerReg: name="P"; break;
        case Op::BesselJ: name="besselJ"; break; case Op::BesselY: name="besselY"; break; case Op::BesselI: name="besselI"; break;
        case Op::BesselK: name="besselK"; break; case Op::AiryAi: name="airyAi"; break; case Op::AiryAiP: name="airyAiP"; break;
        case Op::AiryBi: name="airyBi"; break; case Op::AiryBiP: name="airyBiP"; break; case Op::EllipticK: name="ellipticK"; break;
        case Op::EllipticE: name="ellipticE"; break; case Op::LambertW: name="lambertW"; break; case Op::FresnelS: name="fresnelS"; break;
        case Op::FresnelC: name="fresnelC"; break; case Op::Si: name="Si"; break; case Op::Ci: name="Ci"; break;
        case Op::Shi: name="Shi"; break; case Op::Chi: name="Chi"; break; case Op::Ei: name="Ei"; break; case Op::Li: name="Li"; break;
        case Op::RankedMin: name="rankedMin"; break; case Op::RankedMax: name="rankedMax"; break; case Op::If: name="if"; break;
        case Op::Boole: name="boole"; break; case Op::List: name="list"; break;
        default: name="op"; break;
        }
        std::string s = "(" + name;
        for (auto &a : e.args) { s += " "; s += a ? dump_expr(*a) : "nil"; }
        s += ")"; return s;
    }
    }
}

} // namespace gp
