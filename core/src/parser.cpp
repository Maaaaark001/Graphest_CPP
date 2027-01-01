#include "expr.hpp"
#include <flint/acb.h>
#include <flint/acb_elliptic.h>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>
#include <sstream>
#include <stdexcept>
#include <functional>

namespace gp {

namespace {

constexpr double PI_D = 3.141592653589793238462643383279502884;

enum class Tok {
    End, Number, Ident, Plus, Minus, Star, Slash, Caret, DoubleCaret,
    LParen, RParen, LBracket, RBracket, Comma, Bar,
    Eq, Ne, Lt, Le, Gt, Ge, Not, And, Or,
    FloorL, FloorR, CeilL, CeilR, Tilde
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
        if (starts_with(src, i, "√")) { push(Tok::Ident, 3); continue; }
        // Unicode superscripts: x² -> x^2, x⁻¹ -> x^(-1).
        {
            auto sup_digit = [&](size_t k, int &len) -> char {
                unsigned char a = (unsigned char)src[k];
                if (a == 0xC2 && k + 1 < n) {
                    unsigned char b = (unsigned char)src[k + 1];
                    if (b == 0xB9) { len = 2; return '1'; }
                    if (b == 0xB2) { len = 2; return '2'; }
                    if (b == 0xB3) { len = 2; return '3'; }
                }
                if (a == 0xE2 && k + 2 < n && (unsigned char)src[k + 1] == 0x81) {
                    unsigned char b = (unsigned char)src[k + 2];
                    if (b >= 0xB0 && b <= 0xB9) { len = 3; return (char)('0' + (b - 0xB0)); }
                    if (b == 0xBB) { len = 3; return '-'; }
                }
                len = 0; return 0;
            };
            int l0 = 0; char d0 = sup_digit(i, l0);
            if (d0) {
                size_t k = i; std::string digs;
                while (k < n) {
                    int l = 0; char d = sup_digit(k, l);
                    if (!d) break;
                    digs.push_back(d); k += (size_t)l;
                }
                out.push_back({Tok::Caret, "^", st, st});
                out.push_back({Tok::Number, digs, st, (int)k});
                i = k; continue;
            }
        }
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
        if (c == '~') { push(Tok::Tilde, 1); continue; }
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
                    // A superscript exponent terminates a variable/constant but not a
                    // function name (sec⁻¹ stays one identifier).
                    const std::string sofar = src.substr(st, j - st);
                    const bool var_like = (sofar == "x" || sofar == "y" || sofar == "r" ||
                                           sofar == "t" || sofar == "m" || sofar == "n" ||
                                           sofar == "pi" || sofar == "e" || sofar == "gamma" ||
                                           sofar == "theta");
                    if (var_like && (starts_with(src, j, "¹") || starts_with(src, j, "²") ||
                                     starts_with(src, j, "³") || starts_with(src, j, "⁰") ||
                                     starts_with(src, j, "⁴") || starts_with(src, j, "⁵") ||
                                     starts_with(src, j, "⁶") || starts_with(src, j, "⁷") ||
                                     starts_with(src, j, "⁸") || starts_with(src, j, "⁹") ||
                                     starts_with(src, j, "⁻"))) break;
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

// Sentinel for functions that upstream defines as left-associative binary functions and thus
// accepts any number of arguments (>= 2): gcd, lcm, max, min.
constexpr int kVariadic = 1 << 30;

// Canonicalizes Unicode aliases and inverse superscripts.
std::string canonical_name(const std::string &raw) {
    std::string n = raw;
    auto ends = [](const std::string &s, const std::string &suf) {
        return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
    };
    const std::string inv = "⁻¹";
    if (ends(n, inv)) n = "inverse:" + n.substr(0, n.size() - inv.size());
    static const std::map<std::string, std::string> alias = {
        {"π", "pi"}, {"θ", "theta"}, {"γ", "gamma"}, {"Γ", "Gamma"},
        {"ψ", "psi"}, {"ζ", "zeta"}, {"Β", "Beta"}, {"Π", "Pi"},
        {"logΓ", "logGamma"}, {"ln", "log"}, {"lgamma", "logGamma"}, {"lnGamma", "logGamma"},
        {"sign", "sgn"}, {"sgn", "sgn"}, {"abs", "abs"}, {"lambertW", "W"},
        {"polygamma", "psi"}, {"Zeta", "zeta"},
        {"BesselJ", "J"}, {"BesselY", "Y"}, {"BesselI", "I"}, {"BesselK", "K"},
        {"EllipticK", "K"}, {"EllipticE", "E"}, {"EllipticF", "F"}, {"EllipticFInc", "F"},
        {"EllipticPi", "Pi"}, {"√", "sqrt"},
        {"FresnelS", "S"}, {"FresnelC", "C"},
        {"LambertW", "W"}, {"BetaInc", "Beta"}, {"BetaIncReg", "I"}, {"ExpIntegralE", "En"},
    };
    auto it = alias.find(n); if (it != alias.end()) n = it->second;
    if (n.rfind("inverse:", 0) == 0) {
        std::string b = n.substr(8);
        if (b == "sin") n = "asin"; else if (b == "cos") n = "acos"; else if (b == "tan") n = "atan";
        else if (b == "csc") n = "acsc"; else if (b == "sec") n = "asec"; else if (b == "cot") n = "acot";
        else if (b == "sinh") n = "asinh"; else if (b == "cosh") n = "acosh"; else if (b == "tanh") n = "atanh";
        else if (b == "csch") n = "acsch"; else if (b == "sech") n = "asech"; else if (b == "coth") n = "acoth";
        else if (b == "erf") n = "erfInv"; else if (b == "erfc") n = "erfcInv";
        else if (b == "P") n = "invP"; else if (b == "Q") n = "invQ"; else if (b == "I") n = "invI";
        else if (b == "cd") n = "invCD"; else if (b == "dc") n = "invDC";
        else if (b == "cn") n = "invCN"; else if (b == "nc") n = "invNC";
        else if (b == "dn") n = "invDN"; else if (b == "nd") n = "invND";
        else if (b == "sc") n = "invSC"; else if (b == "cs") n = "invCS";
        else if (b == "sd") n = "invSD"; else if (b == "ds") n = "invDS";
        else if (b == "sn") n = "invSN"; else if (b == "ns") n = "invNS";
        else return "";
    }
    return n;
}

// Base table; overloaded names (E, K, I, Beta, Pi, F, psi, W, Li, Gamma, ...)
// are disambiguated by arity in resolve_call below.
static const std::map<std::string, FuncSpec> kFuncTable = {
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
    {"sgn", {Op::Sign, 1, 1}}, {"mod", {Op::Mod, 2, 2}}, {"gcd", {Op::Gcd, 2, kVariadic}}, {"lcm", {Op::Lcm, 2, kVariadic}},
    {"max", {Op::Max, 2, kVariadic}}, {"min", {Op::Min, 2, kVariadic}}, {"hypot", {Op::Hypot, 2, 2}},
    {"sinc", {Op::Sinc, 1, 1}}, {"erf", {Op::Erf, 1, 1}}, {"erfc", {Op::Erfc, 1, 1}}, {"erfi", {Op::Erfi, 1, 1}},
    {"erfInv", {Op::ErfInv, 1, 1}}, {"erfcInv", {Op::ErfcInv, 1, 1}},
    {"Gamma", {Op::Gamma, 1, 2}}, {"GammaInc", {Op::GammaInc, 2, 2}}, {"gammaInc", {Op::GammaIncLower, 2, 2}},
    {"P", {Op::GammaIncLowerReg, 2, 2}}, {"Q", {Op::GammaIncReg, 2, 2}},
    {"Beta", {Op::Beta, 2, 3}}, {"logGamma", {Op::LnGamma, 1, 1}}, {"digamma", {Op::Digamma, 1, 1}},
    {"psi", {Op::Digamma, 1, 2}}, {"zeta", {Op::Zeta, 1, 2}}, {"J", {Op::BesselJ, 2, 2}},
    {"Y", {Op::BesselY, 2, 2}}, {"I", {Op::BesselI, 2, 3}}, {"K", {Op::EllipticK, 1, 2}},
    {"Ai", {Op::AiryAi, 1, 1}}, {"Ai'", {Op::AiryAiP, 1, 1}}, {"Bi", {Op::AiryBi, 1, 1}}, {"Bi'", {Op::AiryBiP, 1, 1}},
    {"E", {Op::EllipticE, 1, 2}}, {"F", {Op::EllipticF, 2, 2}},
    {"Pi", {Op::EllipticPi, 2, 3}}, {"W", {Op::LambertW, 1, 2}},
    {"S", {Op::FresnelS, 1, 1}}, {"C", {Op::FresnelC, 1, 1}},
    {"Si", {Op::Si, 1, 1}}, {"Ci", {Op::Ci, 1, 1}}, {"Shi", {Op::Shi, 1, 1}}, {"Chi", {Op::Chi, 1, 1}},
    {"Ei", {Op::Ei, 1, 1}}, {"En", {Op::ExpIntegralE, 2, 2}}, {"Li", {Op::Li, 2, 2}}, {"li", {Op::Li, 1, 1}},
    {"Re", {Op::Re, 1, 1}}, {"Im", {Op::Im, 1, 1}}, {"Arg", {Op::Arg, 1, 1}},
    {"arg", {Op::Arg, 1, 1}}, {"Conj", {Op::Conj, 1, 1}},
    {"rankedMin", {Op::RankedMin, 2, 2}}, {"rankedMax", {Op::RankedMax, 2, 2}},
    {"smallest", {Op::RankedMin, 2, 2}}, {"largest", {Op::RankedMax, 2, 2}},
    {"invP", {Op::InverseGammaIncLowerReg, 2, 2}}, {"invQ", {Op::InverseGammaIncReg, 2, 2}},
    {"invI", {Op::InverseBetaIncReg, 3, 3}},
    {"root", {Op::Root, 2, 2}},
    {"sn", {Op::JacobiSN, 2, 2}}, {"cn", {Op::JacobiCN, 2, 2}}, {"dn", {Op::JacobiDN, 2, 2}},
    {"ns", {Op::JacobiNS, 2, 2}}, {"nc", {Op::JacobiNC, 2, 2}}, {"nd", {Op::JacobiND, 2, 2}},
    {"sc", {Op::JacobiSC, 2, 2}}, {"sd", {Op::JacobiSD, 2, 2}}, {"cs", {Op::JacobiCS, 2, 2}},
    {"cd", {Op::JacobiCD, 2, 2}}, {"ds", {Op::JacobiDS, 2, 2}}, {"dc", {Op::JacobiDC, 2, 2}},
    {"invCD", {Op::InverseJacobiCD, 2, 2}}, {"invDC", {Op::InverseJacobiCD, 2, 2}},
    {"invCN", {Op::InverseJacobiCN, 2, 2}}, {"invNC", {Op::InverseJacobiCN, 2, 2}},
    {"invDN", {Op::InverseJacobiDN, 2, 2}}, {"invND", {Op::InverseJacobiDN, 2, 2}},
    {"invSC", {Op::InverseJacobiSC, 2, 2}}, {"invCS", {Op::InverseJacobiSC, 2, 2}},
    {"invSD", {Op::InverseJacobiSD, 2, 2}}, {"invDS", {Op::InverseJacobiSD, 2, 2}},
    {"invSN", {Op::InverseJacobiSN, 2, 2}}, {"invNS", {Op::InverseJacobiSN, 2, 2}},
};

// Returns true if the name is a function; fills spec (base overload).
bool lookup_function(const std::string &raw, FuncSpec &spec) {
    std::string n = canonical_name(raw);
    if (n.empty()) return false;
    if (n == "gamma" || n == "γ") { spec = {Op::GammaIncLower, 2, 2}; return true; }
    auto it = kFuncTable.find(n);
    if (it == kFuncTable.end()) return false;
    spec = it->second;
    return true;
}

// Disambiguates overloaded built-ins by argument count.
bool resolve_call(const std::string &raw, size_t argc, Op &op, std::string &err) {
    std::string n = canonical_name(raw);
    if (n.empty()) { err = "unknown function"; return false; }
    auto need = [&](int lo, int hi) {
        if ((int)argc >= lo && (int)argc <= hi) return true;
        if (lo == hi) err = "expects " + std::to_string(lo) + " argument(s)";
        else if (hi >= kVariadic) err = "expects at least " + std::to_string(lo) + " arguments";
        else err = "expects " + std::to_string(lo) + " to " + std::to_string(hi) + " arguments";
        return false;
    };
    if (n == "E") { if (argc == 1) { op = Op::EllipticE; return true; } if (argc == 2) { op = Op::EllipticEInc; return true; } need(1, 2); return false; }
    if (n == "K") { if (argc == 1) { op = Op::EllipticK; return true; } if (argc == 2) { op = Op::BesselK; return true; } need(1, 2); return false; }
    if (n == "I") { if (argc == 2) { op = Op::BesselI; return true; } if (argc == 3) { op = Op::BetaIncReg; return true; } need(2, 3); return false; }
    if (n == "F") { if (argc == 2) { op = Op::EllipticF; return true; } need(2, 2); return false; }
    if (n == "Pi") {
        if (argc == 2) { op = Op::EllipticPi; return true; }
        if (argc == 3) { op = Op::EllipticPiInc; return true; }
        need(2, 3); return false;
    }
    if (n == "Beta") { if (argc == 2) { op = Op::Beta; return true; } if (argc == 3) { op = Op::BetaInc; return true; } need(2, 3); return false; }
    if (n == "Gamma") { if (argc == 1) { op = Op::Gamma; return true; } if (argc == 2) { op = Op::GammaInc; return true; } need(1, 2); return false; }
    if (n == "psi") { if (argc == 1) { op = Op::Digamma; return true; } if (argc == 2) { op = Op::PolyGamma; return true; } need(1, 2); return false; }
    if (n == "zeta") { if (argc == 1) { op = Op::Zeta; return true; } if (argc == 2) { op = Op::HurwitzZeta; return true; } need(1, 2); return false; }
    if (n == "W") { if (argc == 1 || argc == 2) { op = Op::LambertW; return true; } need(1, 2); return false; }
    if (n == "log") { if (argc == 1) { op = Op::Log; return true; } if (argc == 2) { op = Op::LogBase; return true; } need(1, 2); return false; }
    if (n == "gamma" || n == "γ") { if (argc == 2) { op = Op::GammaIncLower; return true; } err = "expects 1 (constant multiple) or 2 arguments"; return false; }
    auto it = kFuncTable.find(n);
    if (it == kFuncTable.end()) { err = "unknown function"; return false; }
    if (!need(it->second.min_args, it->second.max_args)) return false;
    op = it->second.op;
    return true;
}

// Functions that only accept real arguments (ordering, rounding, number theory).
bool real_only_op(Op op) {
    switch (op) {
    case Op::Floor: case Op::Ceil: case Op::Round: case Op::Mod: case Op::Gcd: case Op::Lcm:
    case Op::Max: case Op::Min: case Op::Hypot: case Op::Atan2: case Op::RankedMin: case Op::RankedMax:
    case Op::ErfInv: case Op::ErfcInv: case Op::ExpIntegralE:
    case Op::InverseGammaIncReg: case Op::InverseGammaIncLowerReg: case Op::InverseBetaIncReg:
    case Op::InverseJacobiCD: case Op::InverseJacobiCN: case Op::InverseJacobiDN:
    case Op::InverseJacobiSC: case Op::InverseJacobiSD: case Op::InverseJacobiSN:
        return true;
    default: return false;
    }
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
            fail(e->start, e->end, e->type == ValType::Complex ? "expected a real-valued expression (use Re/Im/abs/arg)" : "expected a real-valued expression");
            return nullptr;
        }
        return e;
    }
    ExprPtr require_numeric(ExprPtr e) {
        if (!e) return nullptr;
        if (e->type != ValType::Real && e->type != ValType::Complex) {
            fail(e->start, e->end, "expected a real or complex expression");
            return nullptr;
        }
        return e;
    }
    static ValType numeric_result(const ExprPtr &a, const ExprPtr &b) {
        return (a->type == ValType::Complex || b->type == ValType::Complex) ? ValType::Complex : ValType::Real;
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
            lhs = require_numeric(lhs); rhs = require_numeric(rhs); if (!lhs || !rhs) return nullptr;
            Op o = Op::Eq;
            if (k == Tok::Eq) o = Op::Eq; else if (k == Tok::Ne) o = Op::Ne; else if (k == Tok::Lt) o = Op::Lt;
            else if (k == Tok::Le) o = Op::Le; else if (k == Tok::Gt) o = Op::Gt; else o = Op::Ge;
            ExprPtr cmp;
            if (lhs->type == ValType::Complex || rhs->type == ValType::Complex) {
                if (o != Op::Eq && o != Op::Ne)
                    return fail(op.start, rhs->end, "complex values only support = and ≠ comparisons"), nullptr;
                ExprPtr lre = mk(Op::Re, {lhs}, lhs->start, lhs->end, ValType::Real);
                ExprPtr lim = mk(Op::Im, {lhs}, lhs->start, lhs->end, ValType::Real);
                ExprPtr rre = mk(Op::Re, {rhs}, rhs->start, rhs->end, ValType::Real);
                ExprPtr rim = mk(Op::Im, {rhs}, rhs->start, rhs->end, ValType::Real);
                ExprPtr c1 = mk(o, {lre, rre}, op.start, rhs->end, ValType::Bool);
                ExprPtr c2 = mk(o, {lim, rim}, op.start, rhs->end, ValType::Bool);
                cmp = mk(o == Op::Eq ? Op::And : Op::Or, {c1, c2}, op.start, rhs->end, ValType::Bool);
            } else {
                cmp = mk(o, {lhs, rhs}, op.start, rhs->end, ValType::Bool);
            }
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
            lhs = require_numeric(lhs); rhs = require_numeric(rhs); if (!lhs || !rhs) return nullptr;
            ValType ty = numeric_result(lhs, rhs);
            lhs = mk(op.kind == Tok::Plus ? Op::Add : Op::Sub, {lhs, rhs}, lhs->start, rhs->end, ty);
        }
        return lhs;
    }

    bool starts_primary() {
        Tok k = cur().kind;
        return k == Tok::Number || k == Tok::Ident || k == Tok::LParen || (k == Tok::Bar && bar_depth == 0) ||
               k == Tok::FloorL || k == Tok::CeilL;
    }

    ExprPtr parse_mul() {
        ExprPtr lhs = parse_unary(); if (!lhs) return nullptr;
        while (true) {
            if (at(Tok::Star) || at(Tok::Slash)) {
                Token op = take();
                ExprPtr rhs = parse_unary(); if (!rhs) return nullptr;
                lhs = require_numeric(lhs); rhs = require_numeric(rhs); if (!lhs || !rhs) return nullptr;
                ValType ty = numeric_result(lhs, rhs);
                lhs = mk(op.kind == Tok::Star ? Op::Mul : Op::Div, {lhs, rhs}, lhs->start, rhs->end, ty);
            } else if (starts_primary()) {
                ExprPtr rhs = parse_unary(); if (!rhs) return nullptr;
                lhs = require_numeric(lhs); rhs = require_numeric(rhs); if (!lhs || !rhs) return nullptr;
                ValType ty = numeric_result(lhs, rhs);
                lhs = mk(Op::Mul, {lhs, rhs}, lhs->start, rhs->end, ty);
            } else break;
        }
        return lhs;
    }

    ExprPtr parse_unary() {
        if (at(Tok::Minus)) {
            Token t = take();
            ExprPtr x = parse_unary(); if (!x) return nullptr;
            x = require_numeric(x); if (!x) return nullptr;
            return mk(Op::Neg, {x}, t.start, x->end, x->type);
        }
        if (at(Tok::Plus)) { take(); return parse_unary(); }
        if (at(Tok::Tilde)) {
            Token t = take();
            ExprPtr x = parse_unary(); if (!x) return nullptr;
            x = require_numeric(x); if (!x) return nullptr;
            return mk(Op::Conj, {x}, t.start, x->end, x->type);
        }
        return parse_power();
    }

    ExprPtr parse_power() {
        ExprPtr base = parse_primary(); if (!base) return nullptr;
        if (at(Tok::Caret) || at(Tok::DoubleCaret)) {
            Token op = take();
            ExprPtr ex = parse_unary(); if (!ex) return nullptr;
            base = require_numeric(base); ex = require_numeric(ex); if (!base || !ex) return nullptr;
            ValType ty = numeric_result(base, ex);
            return mk(op.kind == Tok::Caret ? Op::Pow : Op::RealPow, {base, ex}, base->start, ex->end, ty);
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
            e = require_numeric(e); if (!e) return nullptr;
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
                    if (args.size() < 2) return fail(t.start, rp, "function `if` expects at least 2 arguments"), nullptr;
                    size_t n = args.size(), pairs = n / 2;
                    bool has_else = (n % 2 == 1);
                    for (size_t i = 0; i < pairs; ++i) {
                        args[2 * i] = require_bool(args[2 * i]);
                        if (!args[2 * i]) return nullptr;
                    }
                    bool any_bool = false, any_complex = false;
                    auto consider = [&](const ExprPtr &v) -> bool {
                        if (v->type == ValType::Bool) { any_bool = true; return true; }
                        if (v->type == ValType::Real) return true;
                        if (v->type == ValType::Complex) { any_complex = true; return true; }
                        return false;
                    };
                    for (size_t i = 0; i < pairs; ++i) {
                        if (!consider(args[2 * i + 1]))
                            return fail(t.start, rp, "branches of `if` must be real or complex"), nullptr;
                    }
                    if (has_else) {
                        if (!consider(args[n - 1]))
                            return fail(t.start, rp, "branches of `if` must be real or complex"), nullptr;
                    }
                    if (any_bool) {
                        if (!has_else) return fail(t.start, rp, "branches of `if` must have the same type"), nullptr;
                        for (size_t i = 0; i < pairs; ++i)
                            if (args[2 * i + 1]->type != ValType::Bool)
                                return fail(t.start, rp, "branches of `if` must have the same type"), nullptr;
                        if (args[n - 1]->type != ValType::Bool)
                            return fail(t.start, rp, "branches of `if` must have the same type"), nullptr;
                    } else if (any_complex) {
                        // real and complex branches can be mixed; real values are promoted
                    }
                    ValType result = any_bool ? ValType::Bool : (any_complex ? ValType::Complex : ValType::Real);
                    ExprPtr acc;
                    if (has_else) acc = args[n - 1];
                    else acc = mk(Op::Undefined, {}, rp, rp, result);
                    for (size_t i = pairs; i-- > 0;) {
                        acc = mk(Op::If, {args[2 * i], args[2 * i + 1], acc}, t.start, rp, result);
                    }
                    return acc;
                }
                if (key == "list") {
                    std::vector<ExprPtr> args; int lp, rp;
                    if (!parse_call_args(args, lp, rp)) return nullptr;
                    for (auto &a : args) { a = require_real(a); if (!a) return nullptr; }
                    return mk(Op::List, args, t.start, rp, ValType::List);
                }
                bool gamma_constant_form = (key == "gamma" || key == "γ");
                FuncSpec spec;
                bool is_func = lookup_function(key, spec) || gamma_constant_form;
                // A plain variable/constant followed by parentheses is implicit multiplication.
                if (!is_func) {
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
                    else if (key == "i") base = mk(Op::ComplexI, {}, t.start, t.end, ValType::Complex);
                    else return fail(t.start, t.end, "unknown identifier `" + raw + "`"), nullptr;
                    ExprPtr grp = parse_primary(); if (!grp) return nullptr;
                    grp = require_numeric(grp); if (!grp) return nullptr;
                    ValType ty = numeric_result(base, grp);
                    return mk(Op::Mul, {base, grp}, t.start, grp->end, ty);
                }
                if (gamma_constant_form) {
                    std::vector<ExprPtr> args; int lp, rp;
                    if (!parse_call_args(args, lp, rp)) return nullptr;
                    if (args.size() == 1) {
                        args[0] = require_numeric(args[0]); if (!args[0]) return nullptr;
                        ExprPtr c = mk_const(Op::EulerGamma, t.start, t.end);
                        return mk(Op::Mul, {c, args[0]}, t.start, rp, args[0]->type);
                    }
                    if (args.size() == 2) {
                        args[0] = require_real(args[0]); args[1] = require_real(args[1]); if (!args[0] || !args[1]) return nullptr;
                        return mk(Op::GammaIncLower, args, t.start, rp);
                    }
                    return fail(t.start, rp, "function `gamma` expects 1 or 2 arguments"), nullptr;
                }
                std::vector<ExprPtr> args; int lp, rp;
                if (!parse_call_args(args, lp, rp)) return nullptr;
                Op op = Op::Number;
                std::string why;
                if (!resolve_call(key, args.size(), op, why))
                    return fail(t.start, rp, "function `" + raw + "` " + why), nullptr;
                // Upstream Def::binary_of_recip: dc⁻¹(x, m) = cd⁻¹(1/x, m), etc.
                {
                    const std::string cn = canonical_name(key);
                    const bool recip = cn == "invDC" || cn == "invNC" || cn == "invND" ||
                                       cn == "invCS" || cn == "invDS" || cn == "invNS";
                    if (recip) {
                        ExprPtr one = mk_num(Arb(1.0), args[0]->start, args[0]->start);
                        args[0] = mk(Op::Div, {one, args[0]}, args[0]->start, args[0]->end);
                    }
                }
                if (op == Op::RankedMin || op == Op::RankedMax) {
                    if (args[0]->type != ValType::List || args[1]->type != ValType::Real)
                        return fail(t.start, rp, "`rankedMin`/`rankedMax` expects a list and an index"), nullptr;
                    return mk(op, args, t.start, rp);
                }
                if (op == Op::Root) {
                    if (args[0]->type != ValType::List || args[1]->type != ValType::Real)
                        return fail(t.start, rp, "`root` expects a list and an index"), nullptr;
                    return mk(op, args, t.start, rp);
                }
                if (real_only_op(op)) {
                    for (auto &a : args) { a = require_real(a); if (!a) return nullptr; }
                } else if (op == Op::Re || op == Op::Im || op == Op::Arg) {
                    args[0] = require_numeric(args[0]); if (!args[0]) return nullptr;
                } else {
                    for (auto &a : args) { a = require_numeric(a); if (!a) return nullptr; }
                }
                ValType result = ValType::Real;
                if (op == Op::Re || op == Op::Im || op == Op::Arg || op == Op::Abs) {
                    result = ValType::Real;
                } else {
                    for (auto &a : args) if (a->type == ValType::Complex) result = ValType::Complex;
                }
                // Upstream defines gcd/lcm/max/min as binary left-associative functions, so
                // `max(a, b, c)` folds to `(Max (Max a b) c)`. Match that AST shape.
                if (op == Op::Gcd || op == Op::Lcm || op == Op::Max || op == Op::Min) {
                    ExprPtr acc = args[0];
                    for (size_t i = 1; i < args.size(); ++i) acc = mk(op, {acc, args[i]}, t.start, rp, result);
                    return acc;
                }
                return mk(op, args, t.start, rp, result);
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
            if (raw == "true" || raw == "false") {
                auto e = std::make_shared<Expr>(); e->op = Op::BoolConst; e->literal = raw; e->start = t.start; e->end = t.end; e->type = ValType::Bool; return e;
            }
            if (raw == "i") return mk(Op::ComplexI, {}, t.start, t.end, ValType::Complex);
            if (raw == "∞") {
                auto e = std::make_shared<Expr>(); e->op = Op::Number; e->start = t.start; e->end = t.end;
                e->type = ValType::Real; arb_pos_inf(e->number.raw()); return e;
            }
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

ExprPtr substitute_var(const ExprPtr &e, VarId v, const ExprPtr &repl) {
    if (!e) return nullptr;
    if (e->op == Op::Var && e->var == v) return clone_expr(repl);
    ExprPtr c = clone_expr(e);
    c->args.clear();
    for (auto &a : e->args) c->args.push_back(substitute_var(a, v, repl));
    return c;
}

ExprPtr make_bool_const(bool value) {
    auto e = std::make_shared<Expr>();
    e->op = Op::BoolConst; e->number = Arb(value ? 1.0 : 0.0);
    e->literal = value ? "true" : "false"; e->type = ValType::Bool;
    return e;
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

// ---------------------------------------------------------------------------
// Complex expression normalization.
//
// Parsing represents complex arithmetic as Complex-typed expression nodes.
// Two rewrites make those relations both visible to the real-valued renderer
// and easier to analyze:
//   * exp(i * r) with real r  ->  cos(r) + i sin(r)
//   * Re/Im/Conj of sums, products, negations and known constants
//     (e.g. Re(x + i y) -> x, Im(x + i y) -> y).
// This lets `x + i y = exp(i t)` become the parametric relation
// x = cos(t), y = sin(t), and improves IVT continuity for complex relations.
// ---------------------------------------------------------------------------

bool expr_is_const_value(const ExprPtr &e, double &out) {
    if (!e || expr_contains_any_var(*e)) return false;
    Args args;
    IVal v = eval_real(*e, args);
    if (v.def != DEF_FULL) return false;
    double lo, hi;
    bounds_d(v.a.raw(), lo, hi);
    if (!(std::isfinite(lo) && std::isfinite(hi)) || lo != hi) return false;
    out = lo;
    return true;
}

bool expr_is_zero(const ExprPtr &e) {
    if (!e) return false;
    double v;
    return expr_is_const_value(e, v) && v == 0.0;
}

bool expr_is_one(const ExprPtr &e) {
    if (!e) return false;
    double v;
    return expr_is_const_value(e, v) && v == 1.0;
}

ExprPtr make_numeric_const(double v, ValType ty, int st, int en) {
    auto e = mk_num(Arb(v), st, en);
    e->type = ty;
    return e;
}

ExprPtr simp_add(ExprPtr a, ExprPtr b) {
    if (expr_is_zero(a)) return b;
    if (expr_is_zero(b)) return a;
    ValType ty = (a->type == ValType::Complex || b->type == ValType::Complex) ? ValType::Complex : ValType::Real;
    return mk(Op::Add, {a, b}, a->start, b->end, ty);
}

ExprPtr simp_sub(ExprPtr a, ExprPtr b) {
    if (expr_is_zero(b)) return a;
    if (expr_is_zero(a)) {
        if (b->op == Op::Neg && b->args.size() == 1) return b->args[0];
        return mk(Op::Neg, {b}, a->start, b->end, b->type);
    }
    ValType ty = (a->type == ValType::Complex || b->type == ValType::Complex) ? ValType::Complex : ValType::Real;
    return mk(Op::Sub, {a, b}, a->start, b->end, ty);
}

ExprPtr simp_mul(ExprPtr a, ExprPtr b) {
    ValType ty = (a->type == ValType::Complex || b->type == ValType::Complex) ? ValType::Complex : ValType::Real;
    if (expr_is_zero(a) || expr_is_zero(b)) return make_numeric_const(0.0, ty, a->start, b->end);
    if (expr_is_one(a)) return b;
    if (expr_is_one(b)) return a;
    return mk(Op::Mul, {a, b}, a->start, b->end, ty);
}

ExprPtr simp_neg(ExprPtr a) {
    if (a->op == Op::Neg && a->args.size() == 1) return a->args[0];
    double v;
    if (expr_is_const_value(a, v)) return make_numeric_const(-v, a->type, a->start, a->end);
    return mk(Op::Neg, {a}, a->start, a->end, a->type);
}

ExprPtr normalize_complex_expr(const ExprPtr &e);
ExprPtr complex_re(const ExprPtr &e);
ExprPtr complex_im(const ExprPtr &e);
ExprPtr complex_conj(const ExprPtr &e);

// If e = i * r with real r, return r; otherwise null.
ExprPtr pure_imaginary_real(const ExprPtr &e) {
    if (!e || e->type != ValType::Complex) return nullptr;
    if (e->op == Op::ComplexI) return make_num_d(1.0);
    if (e->op == Op::Neg && e->args.size() == 1) {
        ExprPtr r = pure_imaginary_real(e->args[0]);
        if (!r) return nullptr;
        return simp_neg(r);
    }
    if (e->op == Op::Mul && e->args.size() == 2) {
        const ExprPtr &a = e->args[0], &b = e->args[1];
        if (a->op == Op::ComplexI && b->type == ValType::Real) return b;
        if (b->op == Op::ComplexI && a->type == ValType::Real) return a;
    }
    if (e->op == Op::Div && e->args.size() == 2) {
        // i * r / c where c is a real constant.
        if (e->args[1]->type == ValType::Real) {
            ExprPtr r = pure_imaginary_real(e->args[0]);
            if (r) return mk(Op::Div, {r, e->args[1]}, r->start, e->args[1]->end, ValType::Real);
        }
    }
    return nullptr;
}

ExprPtr complex_re(const ExprPtr &e) {
    if (!e) return nullptr;
    if (e->type != ValType::Complex) return e;
    int st = e->start, en = e->end;
    switch (e->op) {
    case Op::ComplexI:
        return make_num_d(0.0);
    case Op::Number:
        return e;
    case Op::Neg:
        return simp_neg(complex_re(e->args[0]));
    case Op::Conj:
        return complex_re(e->args[0]);
    case Op::Re:
        return e->args[0];
    case Op::Add:
        return simp_add(complex_re(e->args[0]), complex_re(e->args[1]));
    case Op::Sub:
        return simp_sub(complex_re(e->args[0]), complex_re(e->args[1]));
    case Op::Mul: {
        const ExprPtr &a = e->args[0], &b = e->args[1];
        if (a->op == Op::ComplexI) return simp_neg(complex_im(b));
        if (b->op == Op::ComplexI) return simp_neg(complex_im(a));
        if (a->type != ValType::Complex) return simp_mul(complex_re(b), a);
        if (b->type != ValType::Complex) return simp_mul(complex_re(a), b);
        return simp_sub(simp_mul(complex_re(a), complex_re(b)),
                        simp_mul(complex_im(a), complex_im(b)));
    }
    case Op::Div:
        if (e->args[1]->type != ValType::Complex) {
            return mk(Op::Div, {complex_re(e->args[0]), e->args[1]}, st, en, ValType::Real);
        }
        break;
    case Op::Exp: {
        // e = exp(a + i b) = exp(a) (cos b + i sin b)
        const ExprPtr &arg = e->args[0];
        if (arg->op == Op::Add && arg->args.size() == 2) {
            ExprPtr re = complex_re(arg->args[0]), im = complex_im(arg->args[0]);
            (void)re; (void)im;
        }
        break;
    }
    default:
        break;
    }
    return mk(Op::Re, {e}, st, en, ValType::Real);
}

ExprPtr complex_im(const ExprPtr &e) {
    if (!e) return nullptr;
    if (e->type != ValType::Complex) return make_num_d(0.0);
    int st = e->start, en = e->end;
    switch (e->op) {
    case Op::ComplexI:
        return make_num_d(1.0);
    case Op::Number:
        return make_num_d(0.0);
    case Op::Neg:
        return simp_neg(complex_im(e->args[0]));
    case Op::Conj:
        return simp_neg(complex_im(e->args[0]));
    case Op::Im:
        return e->args[0];
    case Op::Add:
        return simp_add(complex_im(e->args[0]), complex_im(e->args[1]));
    case Op::Sub:
        return simp_sub(complex_im(e->args[0]), complex_im(e->args[1]));
    case Op::Mul: {
        const ExprPtr &a = e->args[0], &b = e->args[1];
        if (a->op == Op::ComplexI) return complex_re(b);
        if (b->op == Op::ComplexI) return complex_re(a);
        if (a->type != ValType::Complex) return simp_mul(complex_im(b), a);
        if (b->type != ValType::Complex) return simp_mul(complex_im(a), b);
        return simp_add(simp_mul(complex_re(a), complex_im(b)),
                        simp_mul(complex_im(a), complex_re(b)));
    }
    case Op::Div:
        if (e->args[1]->type != ValType::Complex) {
            return mk(Op::Div, {complex_im(e->args[0]), e->args[1]}, st, en, ValType::Real);
        }
        break;
    default:
        break;
    }
    return mk(Op::Im, {e}, st, en, ValType::Real);
}

ExprPtr complex_conj(const ExprPtr &e) {
    if (!e) return nullptr;
    if (e->type != ValType::Complex) return e;
    int st = e->start, en = e->end;
    switch (e->op) {
    case Op::ComplexI:
        return mk(Op::Neg, {e}, st, en, ValType::Complex);
    case Op::Number:
        return e;
    case Op::Neg:
        return simp_neg(complex_conj(e->args[0]));
    case Op::Conj:
        return e->args[0];
    case Op::Add:
        return mk(Op::Add, {complex_conj(e->args[0]), complex_conj(e->args[1])}, st, en, ValType::Complex);
    case Op::Sub:
        return mk(Op::Sub, {complex_conj(e->args[0]), complex_conj(e->args[1])}, st, en, ValType::Complex);
    case Op::Mul:
        return mk(Op::Mul, {complex_conj(e->args[0]), complex_conj(e->args[1])}, st, en, ValType::Complex);
    case Op::Div:
        if (e->args[1]->type != ValType::Complex)
            return mk(Op::Div, {complex_conj(e->args[0]), e->args[1]}, st, en, ValType::Complex);
        break;
    case Op::Re: case Op::Im:
        return e;
    default:
        break;
    }
    return mk(Op::Conj, {e}, st, en, ValType::Complex);
}

ExprPtr normalize_complex_expr(const ExprPtr &e) {
    if (!e) return nullptr;
    auto c = std::make_shared<Expr>(*e);
    c->args.clear();
    for (auto &a : e->args) c->args.push_back(normalize_complex_expr(a));
    switch (c->op) {
    case Op::Add:
        return simp_add(c->args[0], c->args[1]);
    case Op::Sub:
        return simp_sub(c->args[0], c->args[1]);
    case Op::Mul:
        return simp_mul(c->args[0], c->args[1]);
    case Op::Neg:
        return simp_neg(c->args[0]);
    case Op::Re:
        return complex_re(c->args[0]);
    case Op::Im:
        return complex_im(c->args[0]);
    case Op::Conj:
        return complex_conj(c->args[0]);
    case Op::Exp: {
        if (c->args.size() == 1 && c->args[0]->type == ValType::Complex) {
            ExprPtr r = pure_imaginary_real(c->args[0]);
            if (r) {
                ExprPtr cs = mk(Op::Cos, {r}, c->start, c->end, ValType::Real);
                ExprPtr sn = mk(Op::Sin, {r}, c->start, c->end, ValType::Real);
                ExprPtr i = mk(Op::ComplexI, {}, c->start, c->end, ValType::Complex);
                ExprPtr is = mk(Op::Mul, {i, sn}, c->start, c->end, ValType::Complex);
                return mk(Op::Add, {cs, is}, c->start, c->end, ValType::Complex);
            }
        }
        return c;
    }
    default:
        return c;
    }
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
    case Op::JacobiSN: case Op::JacobiCN: case Op::JacobiDN: case Op::JacobiNS:
    case Op::JacobiNC: case Op::JacobiND: case Op::JacobiSC: case Op::JacobiSD:
    case Op::JacobiCS: case Op::JacobiCD: case Op::JacobiDS: case Op::JacobiDC: {
        Arb a, b;
        if (!is_affine_in(*e.args[0], v, a, b) || is_zero_arb(a.raw())) { period = NAN; return false; }
        if (expr_contains_any_var(*e.args[1])) { period = NAN; return false; }
        Args noargs; IVal mv = eval_real(*e.args[1], noargs);
        if (mv.def != DEF_FULL) { period = NAN; return false; }
        double mlo, mhi; bounds_d(mv.a.raw(), mlo, mhi);
        if (!std::isfinite(mlo) || !std::isfinite(mhi)) { period = NAN; return false; }
        double mval = 0.5 * (mlo + mhi);
        bool reciproc = false;
        if (mhi < 1.0) reciproc = false;
        else if (mlo > 1.0) reciproc = true;
        else { period = NAN; return false; }
        auto pq = [&](Op op, int &p, int &q) {
            // C=0, D=1, N=2, S=3
            switch (op) {
            case Op::JacobiSN: p = 3; q = 2; break;
            case Op::JacobiCN: p = 0; q = 2; break;
            case Op::JacobiDN: p = 1; q = 2; break;
            case Op::JacobiNS: p = 2; q = 3; break;
            case Op::JacobiNC: p = 2; q = 0; break;
            case Op::JacobiND: p = 2; q = 1; break;
            case Op::JacobiSC: p = 3; q = 0; break;
            case Op::JacobiSD: p = 3; q = 1; break;
            case Op::JacobiCS: p = 0; q = 3; break;
            case Op::JacobiCD: p = 0; q = 1; break;
            case Op::JacobiDS: p = 1; q = 3; break;
            default: p = 1; q = 0; break; // DC
            }
        };
        int p, q; pq(e.op, p, q);
        int c;
        if (!reciproc) {
            c = ((p == 0 && q == 3) || (p == 3 && q == 0) || (p == 1 && q == 2) || (p == 2 && q == 1)) ? 2 : 4;
        } else {
            c = ((p == 0 && q == 2) || (p == 2 && q == 0) || (p == 1 && q == 3) || (p == 3 && q == 1)) ? 2 : 4;
        }
        acb_t cm, kout; acb_init(cm); acb_init(kout);
        if (!reciproc) {
            acb_set_d(cm, mval);
        } else {
            acb_set_d(cm, 1.0 / mval);
        }
        acb_elliptic_k(kout, cm, PREC);
        Arb kreal; acb_get_real(kreal.raw(), kout);
        double kd = 0.0;
        if (acb_is_finite(kout) && arb_valid(kreal.raw())) {
            double kl, kh; bounds_d(kreal.raw(), kl, kh); kd = 0.5 * (kl + kh);
        }
        acb_clear(cm); acb_clear(kout);
        if (!std::isfinite(kd) || kd <= 0.0) { period = NAN; return false; }
        double per = c * kd;
        if (reciproc) per /= std::sqrt(mval);
        double ad = std::fabs(approx_d(a.raw()));
        if (!(ad > 0.0) || !std::isfinite(ad)) { period = NAN; return false; }
        period = per / ad;
        return true;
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
    default: {
        // Generic structural periodicity: an expression depending on v is
        // periodic if every argument that depends on v is periodic and the
        // periods have a finite common multiple. (Re/Im/Conj, comparisons,
        // products with constants, and general analytic functions fall here.)
        bool any = false;
        double per = 0.0;
        for (auto &a : e.args) {
            if (!a) continue;
            double p = 0.0;
            if (!period_of(*a, v, p)) { period = NAN; return false; }
            if (p == 0.0) continue;
            if (!any) { per = p; any = true; continue; }
            bool found = false;
            for (int n1 = 1; n1 <= 12 && !found; ++n1) for (int n2 = 1; n2 <= 12 && !found; ++n2)
                if (std::fabs(n1 * per - n2 * p) <= 1e-9 * std::max(n1 * per, n2 * p)) {
                    per = n1 * per; found = true;
                }
            if (!found) { period = NAN; return false; }
        }
        if (!any) { period = 0.0; return true; }
        period = per;
        return true;
    }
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

// Syntactic identity of two AST subtrees (source positions ignored). Used for
// exact algebraic short-circuits such as f = f and for hash-consing.
bool expr_structurally_equal(const Expr &a, const Expr &b) {
    if (&a == &b) return true;
    if (a.op != b.op || a.var != b.var || a.args.size() != b.args.size()) return false;
    if (a.op == Op::Number) {
        if (!arb_equal(a.number.raw(), b.number.raw())) return false;
    } else if (a.op == Op::BoolConst) {
        if (a.literal != b.literal) return false;
    }
    for (size_t i = 0; i < a.args.size(); ++i) {
        if (!a.args[i] || !b.args[i]) { if (a.args[i] != b.args[i]) return false; continue; }
        if (!expr_structurally_equal(*a.args[i], *b.args[i])) return false;
    }
    return true;
}

namespace {
uint64_t mix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}
uint64_t expr_hash(const Expr &e) {
    uint64_t h = mix64((uint64_t)e.op * 1315423911ULL + (uint64_t)e.var * 2654435761ULL);
    if (e.op == Op::Number) {
        char *s = arb_get_str(e.number.raw(), 40, 0);
        std::string str = s ? s : "";
        if (s) flint_free(s);
        uint64_t sh = 1469598103934665603ULL;
        for (unsigned char c : str) { sh ^= c; sh *= 1099511628211ULL; }
        h ^= mix64(sh);
    } else if (e.op == Op::BoolConst) {
        h ^= std::hash<std::string>{}(e.literal);
    }
    for (const auto &a : e.args) h = mix64(h ^ (a ? expr_hash(*a) : 0xdeadbeefULL));
    return h;
}
struct ExprInterner {
    std::unordered_map<uint64_t, std::vector<ExprPtr>> buckets;
    std::unordered_map<const Expr *, ExprPtr> memo;
    ExprPtr intern(const ExprPtr &e) {
        if (!e) return nullptr;
        auto mi = memo.find(e.get());
        if (mi != memo.end()) return mi->second;
        ExprPtr copy = std::make_shared<Expr>(*e);
        copy->args.clear();
        for (const auto &a : e->args) {
            copy->args.push_back(intern(a));
        }
        uint64_t h = expr_hash(*copy);
        auto &vec = buckets[h];
        for (const auto &cand : vec) {
            if (expr_structurally_equal(*cand, *copy)) {
                memo[e.get()] = cand;
                return cand;
            }
        }
        vec.push_back(copy);
        memo[e.get()] = copy;
        return copy;
    }
};
} // namespace

// Shares structurally identical subtrees (textual repeats, cloned polar
// branches, repeated terms in long products/disjunctions). Evaluation then
// memoizes by node pointer, which is a large speedup for GrafEq examples.
void intern_relation(Relation &rel) {
    ExprInterner in;
    rel.ast = in.intern(rel.ast);
    rel.fx = in.intern(rel.fx);
    rel.fy = in.intern(rel.fy);
    rel.predicate = in.intern(rel.predicate);
}

bool parse_expression_only(const std::string &source, ExprPtr &out, ParseError &err) {
    Parser p(source, &err);
    out = p.parse_all();
    return !p.failed && out != nullptr;
}

// Integer domain of a free integer parameter (m or n), derived from the
// comparison conjuncts of the relation (`m > 3`, `|n| <= 4`, `n = 2`, ...).
// Endpoints are integers or ±infinity, mirroring upstream integer_param_range.
static void infer_integer_param_bounds(const ExprPtr &e, VarId var, double &out_min, double &out_max) {
    double lo = -INFINITY, hi = INFINITY;
    std::vector<ExprPtr> cs;
    flatten_and(e, cs);
    auto const_val = [](const ExprPtr &x, double &val) -> bool {
        if (!x || has_any(x, {VarId::T, VarId::M, VarId::N, VarId::X, VarId::Y, VarId::R, VarId::Theta})) return false;
        Args args;
        IVal v = eval_real(*x, args);
        if (v.def != DEF_FULL) return false;
        double l, h;
        bounds_d(v.a.raw(), l, h);
        if (!(std::isfinite(l) && std::isfinite(h)) || l != h) return false;
        val = l;
        return true;
    };
    auto apply = [&](Op o, double val) {
        switch (o) {
        case Op::Lt: hi = std::min(hi, std::ceil(val) - 1.0); break;
        case Op::Le: hi = std::min(hi, std::floor(val)); break;
        case Op::Gt: lo = std::max(lo, std::floor(val) + 1.0); break;
        case Op::Ge: lo = std::max(lo, std::ceil(val)); break;
        case Op::Eq: lo = std::max(lo, std::ceil(val)); hi = std::min(hi, std::floor(val)); break;
        default: break;
        }
    };
    auto invert = [](Op o) {
        switch (o) {
        case Op::Lt: return Op::Gt;
        case Op::Le: return Op::Ge;
        case Op::Gt: return Op::Lt;
        case Op::Ge: return Op::Le;
        default: return Op::Eq;
        }
    };
    for (auto &c : cs) {
        if (!c || !is_comparison(c)) continue;
        ExprPtr a = c->args[0], b = c->args[1];
        double val;
        if (is_var(a, var) && const_val(b, val)) { apply(c->op, val); continue; }
        if (is_var(b, var) && const_val(a, val)) { apply(invert(c->op), val); continue; }
        // |var| <= k  ==>  -k <= var <= k
        auto apply_abs = [&](Op o, double k) {
            if (k < 0.0) return;
            if (o == Op::Le) { double f = std::floor(k); lo = std::max(lo, -f); hi = std::min(hi, f); }
            else if (o == Op::Lt) { double f = std::ceil(k) - 1.0; if (f < 0.0) f = -1.0; lo = std::max(lo, -f); hi = std::min(hi, f); }
            else if (o == Op::Eq) { double f = std::floor(k); lo = std::max(lo, -f); hi = std::min(hi, f); }
        };
        if (a && a->op == Op::Abs && a->args.size() == 1 && is_var(a->args[0], var) && const_val(b, val)) { apply_abs(c->op, val); continue; }
        if (b && b->op == Op::Abs && b->args.size() == 1 && is_var(b->args[0], var) && const_val(a, val)) { apply_abs(invert(c->op), val); continue; }
    }
    if (lo > hi) { lo = hi = 0.0; }
    out_min = lo;
    out_max = hi;
}

// Detects free integer parameters of a parametric relation and their domains.
static void classify_free_integer_params(Relation &out) {
    out.has_m = expr_contains_var(*out.fx, VarId::M) || expr_contains_var(*out.fy, VarId::M) ||
                (out.predicate && expr_contains_var(*out.predicate, VarId::M));
    out.has_n = expr_contains_var(*out.fx, VarId::N) || expr_contains_var(*out.fy, VarId::N) ||
                (out.predicate && expr_contains_var(*out.predicate, VarId::N));
    out.m_min = out.m_max = out.n_min = out.n_max = 0.0;
    if (out.has_m) infer_integer_param_bounds(out.ast, VarId::M, out.m_min, out.m_max);
    if (out.has_n) infer_integer_param_bounds(out.ast, VarId::N, out.n_min, out.n_max);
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
    // Rewrite complex projections/constants into real expressions where possible.
    e = normalize_complex_expr(e);
    out.source_ast = e;
    // Existential elimination for an explicit definition `t = E(x, y)` (or
    // `E(x, y) = t`): substitute E for t in the remaining conjuncts and drop
    // the defining equality. This handles non-parametric implicit relations
    // such as `y = t` (which then becomes true everywhere).
    for (int iter = 0; iter < 4; ++iter) {
        std::vector<ExprPtr> eqs; flatten_and(e, eqs);
        size_t found = SIZE_MAX; ExprPtr repl;
        for (size_t i = 0; i < eqs.size(); ++i) {
            if (!eqs[i] || eqs[i]->op != Op::Eq) continue;
            ExprPtr a = eqs[i]->args[0], b = eqs[i]->args[1];
            if (is_var(a, VarId::T) && !expr_contains_var(*b, VarId::T)) { found = i; repl = b; break; }
            if (is_var(b, VarId::T) && !expr_contains_var(*a, VarId::T)) { found = i; repl = a; break; }
        }
        if (found == SIZE_MAX) break;
        std::vector<ExprPtr> rest;
        for (size_t i = 0; i < eqs.size(); ++i) {
            if (i == found) continue;
            rest.push_back(substitute_var(eqs[i], VarId::T, repl));
        }
        if (rest.empty()) e = make_bool_const(true);
        else e = make_and(rest);
    }
    std::vector<ExprPtr> cs; flatten_and(e, cs);

    ExprPtr fx, fy, fr, fth, pred;
    if (cs.size() >= 2 && detect_param_cartesian(cs, fx, fy, pred)) {
        out.type = RelationType::Parametric;
        out.fx = fx; out.fy = fy; out.predicate = pred; out.ast = e;
        infer_t_range(out, -10, 10, -10, 10);
        classify_free_integer_params(out);
        intern_relation(out);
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
        classify_free_integer_params(out);
        intern_relation(out);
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
    out.ast = e;
    bool has_free_params = has_any(e, {VarId::T, VarId::M, VarId::N});
    // Classify explicit relations for API information.
    if (!has_free_params) {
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
    intern_relation(out);
    return true;
}

void infer_parametric_t_range(Relation &rel, double xmin, double xmax, double ymin, double ymax) {
    infer_t_range(rel, xmin, xmax, ymin, ymax);
}

void infer_implicit_param_info(const Relation &rel, double xmin, double xmax, double ymin, double ymax,
                               double &t_min, double &t_max,
                               int &m_min, int &m_max, int &n_min, int &n_max) {
    t_min = -10.0; t_max = 10.0;
    m_min = -12; m_max = 12; n_min = -12; n_max = 12;
    if (!rel.ast) return;
    const ExprPtr &e = rel.ast;
    std::vector<ExprPtr> cs; flatten_and(e, cs);
    auto const_val = [&](const ExprPtr &x, double &val) -> bool {
        if (!x || has_any(x, {VarId::T, VarId::M, VarId::N, VarId::X, VarId::Y, VarId::R, VarId::Theta})) return false;
        Args args; IVal v = eval_real(*x, args);
        if (v.def != DEF_FULL) return false;
        double l, h; bounds_d(v.a.raw(), l, h);
        if (!(std::isfinite(l) && std::isfinite(h)) || l != h) return false;
        val = l; return true;
    };
    auto is_coord = [&](const ExprPtr &x, VarId v) { return is_var(x, v); };

    // --- real parameter t -------------------------------------------------
    if (expr_contains_var(*e, VarId::T)) {
        double per = NAN;
        bool ok = period_of(*e, VarId::T, per);
        if (ok && std::isfinite(per) && per > 0.0) {
            t_min = 0.0; t_max = per;
        } else {
            double lo = -INFINITY, hi = INFINITY; bool have_lo = false, have_hi = false;
            for (auto &c : cs) {
                if (!c || (c->op != Op::Lt && c->op != Op::Le && c->op != Op::Gt && c->op != Op::Ge && c->op != Op::Eq)) continue;
                ExprPtr a = c->args[0], b = c->args[1];
                bool tl = is_var(a, VarId::T), tr = is_var(b, VarId::T);
                double val; Op o = c->op;
                if (tl && const_val(b, val)) {
                    if (o == Op::Lt || o == Op::Le) { if (val < hi) { hi = val; have_hi = true; } }
                    else if (o == Op::Gt || o == Op::Ge) { if (val > lo) { lo = val; have_lo = true; } }
                    else if (o == Op::Eq) { lo = hi = val; have_lo = have_hi = true; }
                } else if (tr && const_val(a, val)) {
                    if (o == Op::Lt || o == Op::Le) { if (val > lo) { lo = val; have_lo = true; } }
                    else if (o == Op::Gt || o == Op::Ge) { if (val < hi) { hi = val; have_hi = true; } }
                    else if (o == Op::Eq) { lo = hi = val; have_lo = have_hi = true; }
                }
            }
            if (have_lo && have_hi && lo < hi) {
                t_min = lo; t_max = hi;
            } else {
                bool derived = false;
                for (auto &c : cs) {
                    if (!c || c->op != Op::Eq) continue;
                    for (int side = 0; side < 2 && !derived; ++side) {
                        ExprPtr coord = c->args[side], rhs = c->args[1 - side];
                        VarId cv; double vlo, vhi;
                        if (is_coord(coord, VarId::X)) { cv = VarId::X; vlo = xmin; vhi = xmax; }
                        else if (is_coord(coord, VarId::Y)) { cv = VarId::Y; vlo = ymin; vhi = ymax; }
                        else continue;
                        (void)cv;
                        Arb A, B;
                        if (!is_affine_in(*rhs, VarId::T, A, B) || is_zero_arb(A.raw())) continue;
                        double ad = approx_d(A.raw()), bd = approx_d(B.raw());
                        if (!std::isfinite(ad) || !std::isfinite(bd) || ad == 0.0) continue;
                        double u = (vlo - bd) / ad, v = (vhi - bd) / ad;
                        t_min = std::min(u, v); t_max = std::max(u, v); derived = true;
                    }
                }
                if (!derived) {
                    double R = std::max({10.0, std::fabs(xmin), std::fabs(xmax), std::fabs(ymin), std::fabs(ymax)});
                    t_min = have_lo ? lo : -R;
                    t_max = have_hi ? hi : R;
                }
            }
        }
    }

    // --- integer parameters m and n --------------------------------------
    auto scan_integer = [&](VarId var, int &out_min, int &out_max, double &exp_lo, bool &has_exp_lo, double &exp_hi, bool &has_exp_hi) {
        for (auto &c : cs) {
            if (!c || !is_comparison(c)) continue;
            ExprPtr a = c->args[0], b = c->args[1];
            auto apply_direct = [&](Op o, double val) {
                switch (o) {
                case Op::Lt:  exp_hi = std::min(exp_hi, std::ceil(val) - 1.0); has_exp_hi = true; break;
                case Op::Le:  exp_hi = std::min(exp_hi, std::floor(val)); has_exp_hi = true; break;
                case Op::Gt:  exp_lo = std::max(exp_lo, std::floor(val) + 1.0); has_exp_lo = true; break;
                case Op::Ge:  exp_lo = std::max(exp_lo, std::ceil(val)); has_exp_lo = true; break;
                case Op::Eq:  exp_lo = std::max(exp_lo, std::ceil(val)); has_exp_lo = true;
                              exp_hi = std::min(exp_hi, std::floor(val)); has_exp_hi = true; break;
                default: break;
                }
            };
            auto invert = [](Op o) {
                switch (o) { case Op::Lt: return Op::Gt; case Op::Le: return Op::Ge; case Op::Gt: return Op::Lt;
                    case Op::Ge: return Op::Le; default: return Op::Eq; }
            };
            double val;
            if (is_var(a, var) && const_val(b, val)) { apply_direct(c->op, val); continue; }
            if (is_var(b, var) && const_val(a, val)) { apply_direct(invert(c->op), val); continue; }
            auto apply_abs = [&](Op o, double val) {
                if (val < 0.0) return;
                if (o == Op::Le) { double k = std::floor(val); exp_lo = std::max(exp_lo, -k); has_exp_lo = true; exp_hi = std::min(exp_hi, k); has_exp_hi = true; }
                else if (o == Op::Lt) { double k = std::ceil(val) - 1.0; if (k < 0) k = -1; exp_lo = std::max(exp_lo, -k); has_exp_lo = true; exp_hi = std::min(exp_hi, k); has_exp_hi = true; }
                else if (o == Op::Eq) { double k = std::floor(val); exp_lo = std::max(exp_lo, -k); has_exp_lo = true; exp_hi = std::min(exp_hi, k); has_exp_hi = true; }
            };
            if (a->op == Op::Abs && a->args.size() == 1 && is_var(a->args[0], var) && const_val(b, val)) { apply_abs(c->op, val); continue; }
            if (b->op == Op::Abs && b->args.size() == 1 && is_var(b->args[0], var) && const_val(a, val)) { apply_abs(invert(c->op), val); continue; }
        }
    };
    auto coordinate_coupling = [&](VarId coord, VarId param) -> double {
        double best = 0.0;
        std::function<void(const ExprPtr &)> rec = [&](const ExprPtr &x) {
            if (!x) return;
            if ((x->op == Op::Sub || x->op == Op::Add) && x->args.size() == 2) {
                for (int side = 0; side < 2; ++side) {
                    const ExprPtr &ca = x->args[side], &cb = x->args[1 - side];
                    if (is_coord(ca, coord) && expr_contains_var(*cb, param)) {
                        Arb A, B;
                        if (is_affine_in(*cb, param, A, B) && !is_zero_arb(A.raw())) {
                            double ad = std::fabs(approx_d(A.raw()));
                            if (std::isfinite(ad) && ad > 0.0 && (best == 0.0 || ad < best)) best = ad;
                        }
                    }
                }
            }
            for (auto &a : x->args) rec(a);
        };
        rec(e);
        return best;
    };
    auto finalize_int = [&](int &lo, int &hi, VarId var, VarId coord, double cmin, double cmax) {
        double exp_lo = -INFINITY, exp_hi = INFINITY; bool has_lo = false, has_hi = false;
        scan_integer(var, lo, hi, exp_lo, has_lo, exp_hi, has_hi);
        double coupling = coordinate_coupling(coord, var);
        double dlo = -12.0, dhi = 12.0;
        if (coupling > 0.0) {
            double margin = 0.15 * (cmax - cmin) + 0.5;
            double u = (cmin - margin) / coupling, v = (cmax + margin) / coupling;
            dlo = std::floor(std::min(u, v)); dhi = std::ceil(std::max(u, v));
        }
        if (has_lo) dlo = std::max(dlo, exp_lo);
        if (has_hi) dhi = std::min(dhi, exp_hi);
        dlo = std::max(dlo, -64.0); dhi = std::min(dhi, 64.0);
        if (dlo > dhi) { dlo = -12.0; dhi = 12.0; }
        lo = (int)dlo; hi = (int)dhi;
    };
    if (expr_contains_var(*e, VarId::M)) finalize_int(m_min, m_max, VarId::M, VarId::X, xmin, xmax);
    if (expr_contains_var(*e, VarId::N)) finalize_int(n_min, n_max, VarId::N, VarId::Y, ymin, ymax);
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
        case Op::HurwitzZeta: name="hurwitzZeta"; break; case Op::Undefined: name="undefined"; break;
        case Op::Beta: name="Beta"; break; case Op::GammaInc: name="GammaInc"; break; case Op::GammaIncLower: name="GammaIncLower"; break;
        case Op::GammaIncReg: name="Q"; break; case Op::GammaIncLowerReg: name="P"; break;
        case Op::BesselJ: name="besselJ"; break; case Op::BesselY: name="besselY"; break; case Op::BesselI: name="besselI"; break;
        case Op::BesselK: name="besselK"; break; case Op::AiryAi: name="airyAi"; break; case Op::AiryAiP: name="airyAiP"; break;
        case Op::AiryBi: name="airyBi"; break; case Op::AiryBiP: name="airyBiP"; break; case Op::EllipticK: name="ellipticK"; break;
        case Op::EllipticE: name="ellipticE"; break; case Op::LambertW: name="lambertW"; break; case Op::FresnelS: name="fresnelS"; break;
        case Op::FresnelC: name="fresnelC"; break; case Op::Si: name="Si"; break; case Op::Ci: name="Ci"; break;
        case Op::Shi: name="Shi"; break; case Op::Chi: name="Chi"; break; case Op::Ei: name="Ei"; break; case Op::Li: name="Li"; break;
        case Op::EllipticEInc: name="ellipticEInc"; break; case Op::EllipticF: name="ellipticF"; break;
        case Op::EllipticPi: name="ellipticPi"; break; case Op::EllipticPiInc: name="ellipticPiInc"; break;
        case Op::ExpIntegralE: name="expint"; break; case Op::BetaInc: name="betaInc"; break;
        case Op::BetaIncReg: name="betaIncReg"; break; case Op::Re: name="re"; break; case Op::Im: name="im"; break;
        case Op::Arg: name="arg"; break; case Op::Conj: name="conj"; break; case Op::ComplexI: name="i"; break;
        case Op::RankedMin: name="rankedMin"; break; case Op::RankedMax: name="rankedMax"; break; case Op::If: name="if"; break;
        case Op::Boole: name="boole"; break; case Op::List: name="list"; break;
        case Op::InverseGammaIncReg: name="invQ"; break; case Op::InverseGammaIncLowerReg: name="invP"; break;
        case Op::InverseBetaIncReg: name="invI"; break; case Op::Root: name="root"; break;
        case Op::JacobiSN: name="sn"; break; case Op::JacobiCN: name="cn"; break; case Op::JacobiDN: name="dn"; break;
        case Op::JacobiNS: name="ns"; break; case Op::JacobiNC: name="nc"; break; case Op::JacobiND: name="nd"; break;
        case Op::JacobiSC: name="sc"; break; case Op::JacobiSD: name="sd"; break; case Op::JacobiCS: name="cs"; break;
        case Op::JacobiCD: name="cd"; break; case Op::JacobiDS: name="ds"; break; case Op::JacobiDC: name="dc"; break;
        case Op::InverseJacobiCD: name="invCD"; break; case Op::InverseJacobiCN: name="invCN"; break;
        case Op::InverseJacobiDN: name="invDN"; break; case Op::InverseJacobiSC: name="invSC"; break;
        case Op::InverseJacobiSD: name="invSD"; break; case Op::InverseJacobiSN: name="invSN"; break;
        default: name="op"; break;
        }
        std::string s = "(" + name;
        for (auto &a : e.args) { s += " "; s += a ? dump_expr(*a) : "nil"; }
        s += ")"; return s;
    }
    }
}

} // namespace gp
