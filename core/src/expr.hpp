#pragma once
#include "arb_util.hpp"
#include <memory>
#include <string>
#include <vector>

namespace gp {

enum class VarId { X = 0, Y, R, Theta, T, M, N };
enum class ValType { Real, Bool, List, Error };
enum class RelationType { Implicit, ExplicitX, ExplicitY, Parametric };

enum class Op {
    Number, Pi, E, EulerGamma, Var,
    Add, Sub, Mul, Div, Pow, RealPow, Neg,
    Abs, Sqrt, Exp, Log, LogBase,
    Sin, Cos, Tan, Cot, Sec, Csc,
    Asin, Acos, Atan, Acsc, Asec, Acot, Atan2,
    Sinh, Cosh, Tanh, Csch, Sech, Coth,
    Asinh, Acosh, Atanh, Acsch, Asech, Acoth,
    Floor, Ceil, Round, Sign, Mod, Gcd, Lcm, Max, Min, Hypot, Sinc,
    Erf, Erfc, Erfi, ErfInv, ErfcInv,
    Gamma, LnGamma, Digamma, PolyGamma, Zeta, Beta,
    GammaInc, GammaIncLower, GammaIncReg, GammaIncLowerReg,
    BesselJ, BesselY, BesselI, BesselK,
    AiryAi, AiryAiP, AiryBi, AiryBiP,
    EllipticK, EllipticE, LambertW,
    FresnelS, FresnelC, Si, Ci, Shi, Chi, Ei, Li,
    RankedMin, RankedMax,
    If, Boole,
    BoolConst, Eq, Ne, Lt, Le, Gt, Ge, And, Or, Not,
    List
};

struct Expr;
using ExprPtr = std::shared_ptr<Expr>;

struct Expr {
    Op op = Op::Number;
    std::vector<ExprPtr> args;
    Arb number;
    std::string literal;
    VarId var = VarId::X;
    int start = 0;
    int end = 0;
    ValType type = ValType::Error;
};

struct ParseError {
    int start = 0;
    int end = 0;
    std::string message;
};

struct Relation {
    std::string source;
    ExprPtr source_ast;
    ExprPtr ast;
    RelationType type = RelationType::Implicit;
    ExprPtr fx;
    ExprPtr fy;
    ExprPtr predicate;
    double t_min = 0.0;
    double t_max = 6.28318530717958647692;
    bool periodic = false;
    bool is_polar_parametric = false;
};

struct Args {
    bool has_x = false, has_y = false, has_t = false, has_m = false, has_n = false;
    Arb x, y, t, m, n;
};

enum Def : unsigned char { DEF_NONE = 0, DEF_PARTIAL = 1, DEF_FULL = 2 };
enum Tri : unsigned char { TRI_FALSE = 0, TRI_UNCERTAIN = 1, TRI_TRUE = 2 };

struct IVal {
    Arb a;
    Def def = DEF_FULL;
};

bool parse_relation(const std::string &source, Relation &out, ParseError &err);
bool parse_expression_only(const std::string &source, ExprPtr &out, ParseError &err);
void infer_parametric_t_range(Relation &rel, double xmin, double xmax, double ymin, double ymax);
IVal eval_real(const Expr &e, const Args &args);
Tri eval_bool(const Expr &e, const Args &args);
bool expr_contains_var(const Expr &e, VarId v);
bool expr_contains_any_var(const Expr &e);
bool expr_contains_op(const Expr &e, Op op);
std::string dump_expr(const Expr &e);
const char *relation_type_name(RelationType t);
std::string var_name(VarId v);

} // namespace gp
