#include "Interpreter.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "Parser.h"

namespace rp {

    namespace {

        long long integerArithmetic(BinaryOp op, long long lhs, long long rhs, Location location) {
            long long result = 0;
            bool overflow = false;
            switch (op) {
                case BinaryOp::Add:
                    overflow = __builtin_add_overflow(lhs, rhs, &result);
                    break;
                case BinaryOp::Sub:
                    overflow = __builtin_sub_overflow(lhs, rhs, &result);
                    break;
                case BinaryOp::Mul:
                    overflow = __builtin_mul_overflow(lhs, rhs, &result);
                    break;
                default:
                    if (rhs == 0) throw Error(location, "除数为0");
                    // 最小值除以 -1 是除法唯一的溢出情形
                    overflow = lhs == std::numeric_limits<long long>::min() && rhs == -1;
                    if (!overflow) result = op == BinaryOp::Div ? lhs / rhs : lhs % rhs;
            }
            if (overflow) throw Error(location, "整数溢出");
            return result;
        }

        double floatArithmetic(BinaryOp op, double lhs, double rhs, Location location) {
            double result = 0;
            switch (op) {
                case BinaryOp::Add:
                    result = lhs + rhs;
                    break;
                case BinaryOp::Sub:
                    result = lhs - rhs;
                    break;
                case BinaryOp::Mul:
                    result = lhs * rhs;
                    break;
                default:
                    if (rhs == 0) throw Error(location, "除数为0");
                    result = op == BinaryOp::Div ? lhs / rhs : std::fmod(lhs, rhs);
            }
            if (!std::isfinite(result)) throw Error(location, "浮点数溢出");
            return result;
        }

        template <typename T>
        bool compare(BinaryOp op, T lhs, T rhs) {
            switch (op) {
                case BinaryOp::Less:
                    return lhs < rhs;
                case BinaryOp::LessEqual:
                    return lhs <= rhs;
                case BinaryOp::Greater:
                    return lhs > rhs;
                default:
                    return lhs >= rhs;
            }
        }

        Value binary(BinaryOp op, const Value& lhs, const Value& rhs, Location location) {
            if (op == BinaryOp::Equal) return {static_cast<long long>(equal(lhs, rhs))};
            if (op == BinaryOp::NotEqual) return {static_cast<long long>(!equal(lhs, rhs))};

            bool arithmetic = op <= BinaryOp::Mod;
            auto* li = std::get_if<long long>(&lhs.data);
            auto* ri = std::get_if<long long>(&rhs.data);
            if (li && ri) {
                if (arithmetic) return {integerArithmetic(op, *li, *ri, location)};
                return {static_cast<long long>(compare(op, *li, *ri))};
            }

            auto* ld = std::get_if<double>(&lhs.data);
            auto* rd = std::get_if<double>(&rhs.data);
            if ((li || ld) && (ri || rd)) {
                double l = ld ? *ld : static_cast<double>(*li);
                double r = rd ? *rd : static_cast<double>(*ri);
                if (arithmetic) return {floatArithmetic(op, l, r, location)};
                return {static_cast<long long>(compare(op, l, r))};
            }

            // 多值逐项运算：与单个值运算时该值作用于每一项
            const Multi* lm = lhs.multi();
            const Multi* rm = rhs.multi();
            if (arithmetic && (lm || rm)) {
                if (lm && rm && lm->items.size() != rm->items.size()) {
                    throw Error(location, "两个多值的个数不同，无法运算");
                }
                auto result = std::make_shared<Multi>();
                size_t count = (lm ? lm : rm)->items.size();
                for (size_t i = 0; i < count; ++i) {
                    result->items.push_back(binary(op, lm ? lm->items[i] : lhs, rm ? rm->items[i] : rhs, location));
                }
                return {std::move(result)};
            }

            throw Error(location,
                        std::string("无法对") + lhs.typeName() + "和" + rhs.typeName() +
                            (arithmetic ? "进行算术运算" : "比较大小"));
        }

        bool isTrue(const Value& value, Location location) {
            if (auto* integer = std::get_if<long long>(&value.data)) return *integer != 0;
            if (auto* boolean = std::get_if<bool>(&value.data)) return *boolean;
            if (auto* number = std::get_if<double>(&value.data)) return *number != 0;
            throw Error(location, std::string("循环条件不能是") + value.typeName());
        }

        // JSON 中没有多值，放入时转换为数组
        Value toJsonItem(Value value) {
            if (const Multi* multi = value.multi()) {
                auto array = std::make_shared<Array>();
                array->items = multi->items;
                return {std::move(array)};
            }
            return value;
        }

        int depthAround(int depth, const Value& item, Location location) {
            depth = std::max(depth, item.depth() + 1);
            if (depth > maxDepth) throw Error(location, "JSON 嵌套过深");
            return depth;
        }

    }  // namespace

    void Interpreter::run(const Program& program) {
        for (const Stmt& stmt : program) {
            if (auto* print = std::get_if<PrintStmt>(&stmt.node)) {
                output << toText(evaluate(*print->value)) << '\n';
            } else if (auto* assign = std::get_if<AssignStmt>(&stmt.node)) {
                Value value = evaluate(*assign->value);
                variables[assign->name] = std::move(value);
            } else if (auto* arrow = std::get_if<ArrowStmt>(&stmt.node)) {
                evaluate(*arrow->value);
            } else if (auto* loop = std::get_if<WhileStmt>(&stmt.node)) {
                while (isTrue(evaluate(*loop->condition), loop->condition->location)) {
                    run(loop->body);
                }
            }
        }
    }

    Value Interpreter::evaluate(const Expr& expr) {
        if (auto* literal = std::get_if<LiteralExpr>(&expr.node)) {
            return literal->value;
        }
        if (auto* variable = std::get_if<VariableExpr>(&expr.node)) {
            auto it = variables.find(variable->name);
            return it == variables.end() ? Value{} : it->second;
        }
        if (auto* negate = std::get_if<NegateExpr>(&expr.node)) {
            Value operand = evaluate(*negate->operand);
            // 0-x 无法得到 -0.0，浮点数单独处理
            if (auto* number = std::get_if<double>(&operand.data)) return {-*number};
            return binary(BinaryOp::Sub, Value{}, operand, expr.location);
        }
        if (auto* operation = std::get_if<BinaryExpr>(&expr.node)) {
            Value lhs = evaluate(*operation->lhs);
            Value rhs = evaluate(*operation->rhs);
            return binary(operation->op, lhs, rhs, expr.location);
        }
        if (auto* chain = std::get_if<ArrowExpr>(&expr.node)) {
            return evaluateArrow(*chain);
        }
        if (auto* array = std::get_if<ArrayExpr>(&expr.node)) {
            return evaluateArray(*array, expr.location);
        }
        return evaluateObject(std::get<ObjectExpr>(expr.node), expr.location);
    }

    Value Interpreter::evaluateArrow(const ArrowExpr& chain) {
        auto results = std::make_shared<Multi>();
        for (const ArrowStep& step : chain.steps) {
            Value current = variables[step.name];
            Value amount = step.amount ? evaluate(*step.amount) : Value{1LL};
            // a↑(b↑c↑)：a 直接变成右侧的多值，而不是逐项累加；逐项累加用 a+(b↑c↑)
            Value result = amount.multi() ? amount : binary(BinaryOp::Add, current, amount, step.location);
            variables[step.name] = result;

            if (chain.steps.size() == 1) return result;
            if (const Multi* multi = result.multi()) {
                results->items.insert(results->items.end(), multi->items.begin(), multi->items.end());
            } else {
                results->items.push_back(std::move(result));
            }
        }
        return {std::move(results)};
    }

    Value Interpreter::evaluateArray(const ArrayExpr& array, Location location) {
        auto result = std::make_shared<Array>();
        for (const ExprPtr& item : array.items) {
            result->items.push_back(toJsonItem(evaluate(*item)));
            result->depth = depthAround(result->depth, result->items.back(), location);
        }
        return {std::move(result)};
    }

    Value Interpreter::evaluateObject(const ObjectExpr& object, Location location) {
        auto result = std::make_shared<Object>();
        std::unordered_map<std::string, size_t> index;
        for (const auto& [key, expr] : object.members) {
            Value value = toJsonItem(evaluate(*expr));
            result->depth = depthAround(result->depth, value, location);
            // 重复的键以最后一次为准
            auto [it, inserted] = index.emplace(key, result->members.size());
            if (inserted) {
                result->members.emplace_back(key, std::move(value));
            } else {
                result->members[it->second].second = std::move(value);
            }
        }
        return {std::move(result)};
    }

}  // namespace rp
