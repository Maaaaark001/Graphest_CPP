#pragma once
#include "arb_util.hpp"
#include <memory>
#include <string>
#include <vector>

namespace gp {

enum class VarId { X = 0, Y, R, Theta, T, M, N };
enum class ValType { Real, Complex, Bool, List, Error };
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
    Gamma, LnGamma, Digamma, PolyGamma, Zeta, HurwitzZeta, Beta,
    GammaInc, GammaIncLower, GammaIncReg, GammaIncLowerReg,
    BesselJ, BesselY, BesselI, BesselK,
    AiryAi, AiryAiP, AiryBi, AiryBiP,
    EllipticK, EllipticE, EllipticEInc, EllipticF, EllipticPi, EllipticPiInc,
    LambertW,
    FresnelS, FresnelC, Si, Ci, Shi, Chi, Ei, ExpIntegralE, Li,
    BetaInc, BetaIncReg,
    Re, Im, Arg, Conj, ComplexI,
    RankedMin, RankedMax,
    If, Boole, Undefined,
    InverseGammaIncReg, InverseGammaIncLowerReg, InverseBetaIncReg,
    JacobiSN, JacobiCN, JacobiDN, JacobiNS, JacobiNC, JacobiND,
    JacobiSC, JacobiSD, JacobiCS, JacobiCD, JacobiDS, JacobiDC,
    InverseJacobiCD, InverseJacobiCN, InverseJacobiDN,
    InverseJacobiSC, InverseJacobiSD, InverseJacobiSN,
    Root,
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
    // Free integer parameters (m, n) of a parametric relation: whether they
    // occur and the integer domain they range over (endpoints may be ±inf).
    bool has_m = false, has_n = false;
    double m_min = 0.0, m_max = 0.0, n_min = 0.0, n_max = 0.0;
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
// Parameter domains for implicit relations with free parameters (t real,
// m/n integers). Outputs are conservative/working ranges used by the renderer.
void infer_implicit_param_info(const Relation &rel, double xmin, double xmax, double ymin, double ymax,
                               double &t_min, double &t_max,
                               int &m_min, int &m_max, int &n_min, int &n_max);
IVal eval_real(const Expr &e, const Args &args);
Tri eval_bool(const Expr &e, const Args &args);
struct CVal {
    IVal re, im;
};
CVal eval_complex(const Expr &e, const Args &args);
bool expr_contains_var(const Expr &e, VarId v);
bool expr_contains_any_var(const Expr &e);
bool expr_contains_op(const Expr &e, Op op);
bool expr_structurally_equal(const Expr &a, const Expr &b);
void intern_relation(Relation &rel);
std::string dump_expr(const Expr &e);
const char *relation_type_name(RelationType t);
std::string var_name(VarId v);

} // namespace gp
