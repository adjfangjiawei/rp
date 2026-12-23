#include "Backend/Interpreter/Interpreter.h"

#include <limits>
#include <stdexcept>
#include <utility>

namespace rp {
    namespace backend {

        using namespace frontend;

        namespace {

            struct RuntimeError : std::runtime_error {
                SourceLocation location;

                RuntimeError(const SourceLocation& loc, const std::string& message)
                    : std::runtime_error(message), location(loc) {}
            };

        }  // namespace

        Interpreter::Interpreter(std::ostream& output, std::shared_ptr<DiagnosticEngine> diag)
            : output(output), diagnostics(std::move(diag)) {}

        bool Interpreter::run(const Program& program) {
            try {
                execute(program);
                output.flush();
                return true;
            } catch (const RuntimeError& error) {
                output.flush();
                diagnostics->report(DiagnosticLevel::Error, error.location, error.what());
                return false;
            }
        }

        void Interpreter::execute(const Program& program) {
            for (const Stmt& stmt : program) {
                if (auto* print = std::get_if<PrintStmt>(&stmt.node)) {
                    output << evaluate(*print->value) << '\n';
                } else if (auto* assign = std::get_if<AssignStmt>(&stmt.node)) {
                    long long value = evaluate(*assign->value);
                    variables[assign->name] = value;
                } else if (auto* loop = std::get_if<WhileStmt>(&stmt.node)) {
                    while (evaluate(*loop->condition) != 0) {
                        execute(loop->body);
                    }
                }
            }
        }

        long long Interpreter::evaluate(const Expr& expr) const {
            if (auto* number = std::get_if<NumberExpr>(&expr.node)) {
                return number->value;
            }
            if (auto* variable = std::get_if<VariableExpr>(&expr.node)) {
                auto it = variables.find(variable->name);
                return it == variables.end() ? 0 : it->second;
            }
            if (auto* negate = std::get_if<NegateExpr>(&expr.node)) {
                long long result;
                if (__builtin_sub_overflow(0LL, evaluate(*negate->operand), &result)) {
                    throw RuntimeError(expr.location, "整数溢出");
                }
                return result;
            }
            return evaluateBinary(std::get<BinaryExpr>(expr.node), expr.location);
        }

        long long Interpreter::evaluateBinary(const BinaryExpr& expr, const SourceLocation& location) const {
            long long lhs = evaluate(*expr.lhs);
            long long rhs = evaluate(*expr.rhs);
            long long result = 0;
            bool overflow = false;

            switch (expr.op) {
                case BinaryOp::Add:
                    overflow = __builtin_add_overflow(lhs, rhs, &result);
                    break;
                case BinaryOp::Sub:
                    overflow = __builtin_sub_overflow(lhs, rhs, &result);
                    break;
                case BinaryOp::Mul:
                    overflow = __builtin_mul_overflow(lhs, rhs, &result);
                    break;
                case BinaryOp::Div:
                case BinaryOp::Mod:
                    if (rhs == 0) {
                        throw RuntimeError(location, "除数为0");
                    }
                    // 最小值除以 -1 是除法唯一的溢出情形
                    overflow = lhs == std::numeric_limits<long long>::min() && rhs == -1;
                    if (!overflow) {
                        result = expr.op == BinaryOp::Div ? lhs / rhs : lhs % rhs;
                    }
                    break;
                case BinaryOp::Equal:
                    return lhs == rhs;
                case BinaryOp::NotEqual:
                    return lhs != rhs;
                case BinaryOp::Less:
                    return lhs < rhs;
                case BinaryOp::LessEqual:
                    return lhs <= rhs;
                case BinaryOp::Greater:
                    return lhs > rhs;
                case BinaryOp::GreaterEqual:
                    return lhs >= rhs;
            }

            if (overflow) {
                throw RuntimeError(location, "整数溢出");
            }
            return result;
        }

    }  // namespace backend
}  // namespace rp
