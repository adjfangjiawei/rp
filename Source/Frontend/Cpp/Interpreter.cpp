#include "Interpreter.h"

#include "Cpp.h"

#include "Library.h"

#include <utility>

namespace rp {

    Interpreter::Interpreter(std::ostream& output) : runtime(output) {
        runtime.invoke = [this](Runtime::Invocation& invocation, bool needResult) {
            if (!invocation.method) return runtime.reflect(invocation);
            const Function& function = *reinterpret_cast<const Function*>(invocation.method->code);
            declare(function);
            runtime.enterMethod(invocation);
            execute(function.body);
            return runtime.leave(needResult);
        };
    }

    void Interpreter::run(const Program& program) {
        try {
            execute(program);
        } catch (Error& error) {
            error.location = runtime.locate(error.location);
            throw;
        }
    }

    void Interpreter::execute(const Program& program) {
        for (const Stmt& stmt : program) execute(stmt);
    }

    void Interpreter::execute(const Stmt& stmt) {
        if (auto* print = std::get_if<PrintStmt>(&stmt.node)) {
            runtime.print(view(*print->value), print->value->location);
        } else if (auto* assignment = std::get_if<AssignStmt>(&stmt.node)) {
            assign(*assignment);
        } else if (auto* binding = std::get_if<BindStmt>(&stmt.node)) {
            bind(*binding);
        } else if (auto* expression = std::get_if<ExprStmt>(&stmt.node)) {
            const Expr& expr = *expression->value;
            if (auto* flow = std::get_if<FlowExpr>(&expr.node)) {
                evaluateFlow(*flow, false);
            } else if (std::holds_alternative<PairExpr>(expr.node)) {
                slotsOf(expr);  // 与自己的内部交换后，右侧可能已不在原处，因此不去读取
            } else if (auto* chain = std::get_if<ArrowExpr>(&expr.node)) {
                evaluateArrow(*chain, false);
            } else {
                evaluate(expr);
            }
        } else if (auto* loop = std::get_if<WhileStmt>(&stmt.node)) {
            bool localized = initialize(loop->header);
            if (!loop->fresh.empty()) runtime.beginLoop();
            for (const Path& path : loop->fresh) runtime.addFresh(path);
            if (const ExprPtr& condition = loop->header.condition) {
                while (runtime.truth(evaluate(*condition), condition->location)) {
                    execute(loop->body);
                    if (!loop->fresh.empty()) runtime.nextTurn();
                }
            } else {
                runRange(*loop);
            }
            if (!loop->fresh.empty()) runtime.endLoop();
            if (localized) runtime.restoreLocals();
        } else if (auto* branch = std::get_if<IfStmt>(&stmt.node)) {
            // 前面条件中的初始化在后面的分支中仍有效
            int localized = 0;
            for (const IfStmt::Branch& candidate : branch->branches) {
                localized += initialize(candidate.header);
                const ExprPtr& condition = candidate.header.condition;
                if (condition && !runtime.truth(evaluate(*condition), condition->location)) continue;
                execute(candidate.body);
                break;
            }
            for (; localized > 0; --localized) runtime.restoreLocals();
        } else if (auto* definition = std::get_if<FunctionStmt>(&stmt.node)) {
            declare(*definition->function);
        } else if (auto* definition = std::get_if<StructStmt>(&stmt.node)) {
            declare(*definition->structure);
        } else if (auto* declaration = std::get_if<DeclStmt>(&stmt.node)) {
            runtime.declare(resolve(declaration->target).ref());
        } else if (auto* deletion = std::get_if<DeleteStmt>(&stmt.node)) {
            runtime.release(resolve(deletion->target).ref());
        } else if (auto* switching = std::get_if<SwitchStmt>(&stmt.node)) {
            runSwitch(*switching);
        } else if (std::holds_alternative<FallStmt>(stmt.node)) {
            throw Fallthrough{};
        }
    }

    void Interpreter::runSwitch(const SwitchStmt& stmt) {
        Value operand = evaluate(*stmt.value);
        bool falling = false;  // 上一个 case 中写了单独的 ↓，直接落进这个 case，不再判断
        for (const SwitchStmt::Case& instance : stmt.cases) {
            if (!falling) {
                bool matched = false;
                for (const ExprPtr& condition : instance.conditions) {  // 多匹配时逐个与操作数相等比较
                    const Value candidate = evaluate(*condition);
                    if (instance.conditional) {
                        matched = runtime.truth(candidate, condition->location);
                    } else {
                        matched = runtime.truth(runtime.arithmetic(BinaryOp::Equal, operand, candidate, condition->location),
                                                condition->location);
                    }
                    if (matched) break;
                }
                if (!matched) continue;
            }
            falling = false;
            try {
                execute(instance.body);
            } catch (const Fallthrough&) {
                falling = true;  // ↓：继续执行下一个 case 的语句体
                continue;
            }
            break;  // 第一个匹配的 case 执行完即结束（没有 ↓ 不落入下一个）
        }
    }

    bool Interpreter::initialize(const Header& header) {
        if (header.init.empty() && header.statics.empty()) return false;
        Runtime::Scope* scope = nullptr;
        if (!header.statics.empty()) {
            Runtime::Scope*& created = scopes[&header];
            if (!created) {
                created = runtime.newScope();
                for (const std::string& name : header.statics) created->statics.emplace(name, nullptr);
            }
            scope = created;
        }
        const bool first = runtime.beginLocals(scope);
        for (size_t i = 0; i < header.init.size(); ++i) {
            if (first || !header.once[i]) execute(header.init[i]);
        }
        runtime.endLocals();
        return true;
    }

    Runtime::Scope* Interpreter::scopeOf(const Function& function) {
        auto it = scopes.find(&function);
        if (it != scopes.end()) return it->second;
        Runtime::Scope* scope = runtime.newScope();
        scopes.emplace(&function, scope);
        scope->outer.insert(function.outer.begin(), function.outer.end());
        scope->members.insert(function.members.begin(), function.members.end());
        for (const std::string& name : function.statics) scope->statics.emplace(name, nullptr);
        for (const auto& [name, owner] : function.captured) scope->captured.emplace(name, scopeOf(*owner));
        scope->library = function.library;
        if (function.owner) scope->type = typeOf(*function.owner);
        return scope;
    }

    Runtime::Type* Interpreter::typeOf(const StructDef& structure) {
        auto it = types.find(&structure);
        if (it != types.end()) return it->second;
        Runtime::Type* type = runtime.newType(structure.name, structure.base ? typeOf(*structure.base) : nullptr);
        types.emplace(&structure, type);
        for (const StructDef::Field& field : structure.fields) Runtime::addField(type, field.name, field.isPublic);
        if (!structure.init.body.empty()) {
            type->scope = scopeOf(structure.init);
            type->code = reinterpret_cast<std::uintptr_t>(&structure.init);
        }
        for (const auto& method : structure.methods) {
            Runtime::Method entry{method->name, method->isPublic, scopeOf(*method), reinterpret_cast<std::uintptr_t>(method.get()), 0, {}};
            for (const Function::Parameter& parameter : method->parameters) entry.parameters.push_back({parameter.name, parameter.output});
            type->methods.push_back(std::move(entry));
        }
        return type;
    }

    void Interpreter::declare(const StructDef& structure) {
        for (const auto& nested : structure.structs) declare(*nested);
        for (const auto& method : structure.methods) declare(*method);
    }

    Value Interpreter::create(const StructDef& structure, Location location) {
        const Runtime::Type* type = typeOf(structure);
        std::shared_ptr<Struct> instance = Runtime::create(type);
        for (const Runtime::Type* part : Runtime::initializers(type)) {
            runtime.enter(part->scope, {}, location, instance);
            execute(reinterpret_cast<const Function*>(part->code)->body);
            runtime.leave(false);
        }
        return {std::move(instance)};
    }

    Value Interpreter::evaluateMethod(const Call& call) {
        Operand base;
        if (call.base) base = reference(*call.base);
        const size_t count = call.names.empty() ? call.args.size() : Runtime::named;
        Runtime::Invocation invocation = runtime.beginMethod(call.base ? &base : nullptr, call.name, count,
                                                             call.fixed ? typeOf(*call.fixed) : nullptr, !call.statement, call.location);
        if (invocation.method) declare(*reinterpret_cast<const Function*>(invocation.method->code));
        for (size_t i = 0; i < call.args.size(); ++i) {
            runtime.addArgument(invocation, reference(*call.args[i]), call.args[i]->location, call.names.empty() ? "" : call.names[i]);
        }
        if (!invocation.method) return runtime.reflect(invocation);
        const Function& function = *reinterpret_cast<const Function*>(invocation.method->code);
        runtime.enterMethod(invocation);
        execute(function.body);
        return runtime.leave(!call.statement);
    }

    Runtime::Scope* Interpreter::declare(const Function& function) {
        Runtime::Scope* scope = scopeOf(function);
        if (!function.init.empty() && scope->start()) {
            runtime.enter(scope, {}, function.location);  // 没有实例
            execute(function.init);
            runtime.leave(false);
        }
        return scope;
    }

    void Interpreter::runRange(const WhileStmt& loop) {
        const Range& range = loop.header.range;
        // 边界只在开始时求值一次
        std::vector<long long> bounds;
        for (const ExprPtr& bound : range.bounds) {
            bounds.push_back(runtime.rangeBound(evaluate(*bound), bound->location));
        }
        Operand name;
        if (range.name) name = resolve(*range.name);

        for (const Range::Segment& segment : range.segments()) {
            long long i = bounds[segment.from];
            const long long stop = bounds[segment.to];
            for (const long long step = i < stop ? 1 : -1; i != stop; i += step) {
                if (range.name) runtime.write(name.ref(), Value{i}, false);
                execute(loop.body);
                if (!loop.fresh.empty()) runtime.nextTurn();
            }
        }
    }

    Value Interpreter::evaluate(const Expr& expr) {
        if (auto* literal = std::get_if<LiteralExpr>(&expr.node)) return literal->value;
        if (std::holds_alternative<Path>(expr.node)) return runtime.load(reference(expr));
        if (std::holds_alternative<PairExpr>(expr.node)) return runtime.load(slotsOf(expr));
        if (auto* negate = std::get_if<NegateExpr>(&expr.node)) {
            return runtime.negate(evaluate(*negate->operand), expr.location);
        }
        if (auto* operation = std::get_if<BinaryExpr>(&expr.node)) {
            Value lhs = operation->canViewLeft() ? view(*operation->lhs) : evaluate(*operation->lhs);
            Value rhs = view(*operation->rhs);
            return runtime.arithmetic(operation->op, lhs, rhs, expr.location);
        }
        if (auto* compare = std::get_if<CompareExpr>(&expr.node)) {
            bool result = true;
            Value lhs = evaluate(*compare->operands[0]);
            for (size_t i = 0; i < compare->ops.size(); ++i) {
                const Expr& operand = *compare->operands[i + 1];
                Value rhs = evaluate(operand);
                // 已不成立时仍求值，使其中的箭头总会执行
                if (!runtime.truth(runtime.arithmetic(compare->ops[i], lhs, rhs, operand.location), operand.location)) result = false;
                lhs = std::move(rhs);
            }
            return {result};
        }
        if (auto* chain = std::get_if<ArrowExpr>(&expr.node)) return evaluateArrow(*chain, true);
        if (auto* flow = std::get_if<FlowExpr>(&expr.node)) return evaluateFlow(*flow, true);
        if (auto* literal = std::get_if<SetExpr>(&expr.node)) {
            Value set{std::make_shared<Set>()};
            for (const ExprPtr& item : literal->items) runtime.insert(set, evaluate(*item), item->location);
            return set;
        }
        if (auto* literal = std::get_if<TupleExpr>(&expr.node)) {
            Value tuple{std::make_shared<Tuple>()};
            for (const ExprPtr& item : literal->items) runtime.appendValue(tuple, evaluate(*item));
            return tuple;
        }
        if (auto* access = std::get_if<AccessExpr>(&expr.node)) {
            Value base = evaluate(*access->base);
            return runtime.access(std::move(base), resolve(access->path).ref());
        }
        if (auto* call = std::get_if<CallExpr>(&expr.node)) return evaluateCall(*call->call);
        if (auto* meta = std::get_if<MetaExpr>(&expr.node)) return runtime.meta(reference(*meta->value), expr.location);
        if (auto* typed = std::get_if<TypedExpr>(&expr.node)) {
            Value value = evaluate(*typed->value);
            if (typed->structure) Runtime::checkType(value, typeOf(*typed->structure), expr.location);
            if (typed->enumeration) Runtime::checkType(value, typed->enumeration, expr.location);
            return value;
        }
        if (auto* created = std::get_if<NewExpr>(&expr.node)) return runtime.makeNew(evaluate(*created->operand), expr.location);
        if (auto* address = std::get_if<AddressExpr>(&expr.node)) {
            if (!address->take) {
                if (auto* path = std::get_if<Path>(&address->operand->node)) return runtime.castAddressPath(resolve(*path).ref());
                return runtime.castAddress(evaluate(*address->operand), expr.location);
            }
            if (auto* path = std::get_if<Path>(&address->operand->node)) return runtime.addressOf(resolve(*path).ref());
            return runtime.addressOfValue(evaluate(*address->operand), expr.location);
        }
        if (auto* array = std::get_if<ArrayExpr>(&expr.node)) return evaluateArray(*array, false);
        return evaluateObject(std::get<ObjectExpr>(expr.node), false);
    }

    Value Interpreter::view(const Expr& expr) {
        auto* path = std::get_if<Path>(&expr.node);
        if (!path) return evaluate(expr);
        return path->hasComputedIndex() ? runtime.view(resolve(*path)) : runtime.read(*path);
    }

    Runtime::Operand Interpreter::reference(const Expr& expr) {
        auto* path = std::get_if<Path>(&expr.node);
        return path ? resolve(*path) : Operand(evaluate(expr));
    }

    Runtime::Operand Interpreter::resolve(const Path& path) {
        if (!path.hasComputedIndex()) return Operand(&path);
        Path resolved = path;
        for (Segment& segment : resolved.segments) {
            if (!segment.index) continue;
            const std::shared_ptr<const Expr> index = segment.index;
            runtime.setIndex(segment, view(*index), index->location);
        }
        return Operand(std::move(resolved));
    }

    Runtime::Operand Interpreter::slotsOf(const Expr& expr) {
        Operand result;
        if (auto* pair = std::get_if<PairExpr>(&expr.node)) {
            runtime.appendSlots(result.slots, slotsOf(*pair->first));
            for (const PairExpr::Step& step : pair->steps) {
                Operand operand = slotsOf(*step.operand);
                if (step.swap) {
                    runtime.appendSwapped(result.slots, operand);
                } else {
                    runtime.appendSlots(result.slots, operand);
                }
            }
            return result;
        }
        if (auto* tuple = std::get_if<TupleExpr>(&expr.node)) {
            for (const ExprPtr& item : tuple->items) runtime.appendSlots(result.slots, slotsOf(*item));
            return result;
        }
        return reference(expr);
    }

    bool Interpreter::adjustInteger(const ArrowStep& step, Value* result) {
        if (step.target.stars > 0) return false;  // 解引用的路径走通用箭头
        if (step.base || step.ops.size() != 1 || (step.ops[0] != 1 && step.ops[0] != arrow::down)) return false;
        long long amount = 1;
        if (step.amount) {
            const long long* source = nullptr;
            if (auto* path = std::get_if<Path>(&step.amount->node)) {
                if (path->stars > 0) return false;
                source = runtime.integerCell(*path, false);
            }
            if (auto* literal = std::get_if<LiteralExpr>(&step.amount->node)) source = std::get_if<long long>(&literal->value.data);
            if (!source) return false;
            amount = *source;
        }
        long long* target = runtime.integerCell(step.target, true);
        if (!target) return false;
        long long value = 0;
        bool overflow = step.ops[0] == arrow::down ? __builtin_sub_overflow(*target, amount, &value)
                                                   : __builtin_add_overflow(*target, amount, &value);
        if (overflow) return false;
        *target = value;
        if (result) result->data = value;
        return true;
    }

    Value Interpreter::evaluateArrow(const ArrowExpr& chain, bool needResult) {
        Value results;
        if (needResult && chain.steps.size() > 1) results.data = std::make_shared<Tuple>();
        for (const ArrowStep& step : chain.steps) {
            Value simple;
            if (adjustInteger(step, needResult ? &simple : nullptr)) {
                if (needResult && chain.steps.size() == 1) return simple;
                if (needResult) runtime.appendValue(results, simple);
                continue;
            }
            Operand left;
            if (!step.base) {
                left = resolve(step.target);
            } else {
                left = std::holds_alternative<PairExpr>(step.base->node) ? slotsOf(*step.base) : Operand(evaluate(*step.base));
            }
            Runtime::Arrow arrow = runtime.beginArrow(std::move(left), step.ops.data(), step.ops.size(), step.location);
            Operand amount;
            if (step.amount) amount = slotsOf(*step.amount);
            Value result = runtime.finishArrow(arrow, step.amount ? &amount : nullptr, needResult);
            if (needResult && chain.steps.size() == 1) return result;
            if (needResult) runtime.appendValue(results, result);
        }
        return results;
    }

    Value Interpreter::evaluateCall(const Call& call) {
        if (call.structure) return create(*call.structure, call.location);
        if (call.method) return evaluateMethod(call);
        if (call.library) {
            std::vector<Value> values;
            std::vector<Operand> operands;
            std::vector<bool> writable;
            for (const ExprPtr& argument : call.args) {
                operands.push_back(reference(*argument));
                values.push_back(runtime.view(operands.back()));
                writable.push_back(operands.back().isPath());
            }
            Runtime::shareNativeArguments(values, operands);
            std::vector<Native::Update> updates;
            Value result = callEntry(call.library->entry, nullptr, "", values, writable, false, &updates, call.location);
            for (Native::Update& update : updates) {
                const Path& target = operands[update.index].ref();
                runtime.writeNative(target, std::move(update.value));
            }
            return result;
        }
        Runtime::Scope* scope = declare(*call.function);
        std::vector<Runtime::Argument> arguments;
        size_t next = 0;
        for (const Function::Parameter& parameter : call.function->parameters) {
            if (!parameter.output) {
                arguments.push_back(Runtime::inputArgument(parameter.name, parameter.viewed ? view(*call.args[next++]) : evaluate(*call.args[next++])));
            } else if (call.omitsOutputs()) {
                arguments.push_back(runtime.outputArgument(parameter.name, nullptr));
            } else {
                arguments.push_back(runtime.outputArgument(parameter.name, &reference(*call.args[next++]).ref()));
            }
        }
        runtime.enter(scope, std::move(arguments), call.location, call.function->owner ? runtime.self() : nullptr);
        execute(call.function->body);
        return runtime.leave(!call.statement);
    }

    Value Interpreter::evaluateFlow(const FlowExpr& flow, bool needResult) {
        Operand state = flow.startsWithTargets() ? slotsOf(*flow.first) : reference(*flow.first);
        if (flow.clear) runtime.flowClear(state);
        for (const FlowStep& step : flow.steps) {
            if (!step.operand) {
                if (step.location.line > 0) runtime.flowAlone(state, step.kind == FlowStep::Nothing, step.location);
            } else if (step.kind == FlowStep::Assign) {
                runtime.flowAssign(state, slotsOf(*step.operand), step.operand->location);
            } else if (step.kind == FlowStep::Take) {
                runtime.flowTake(state, reference(*step.operand), step.operand->location);
            }
        }
        // 清空或赋值后，右侧可能已不在原处，因此不需要结果时不去读取
        return needResult ? runtime.load(state) : Value{};
    }

    Value Interpreter::evaluateArray(const ArrayExpr& array, bool linking) {
        auto result = std::make_shared<Array>();
        for (const ExprPtr& item : array.items) result->items.push_back(evaluateItem(*item, linking));
        return {std::move(result)};
    }

    // 从上到下、由外到内求值：先确定键名，再进入它的值
    Value Interpreter::evaluateObject(const ObjectExpr& object, bool linking) {
        Runtime::ObjectBuilder builder;
        for (const ObjectExpr::Entry& entry : object.entries) {
            runtime.objectKey(builder, entry.key, entry.quoted, entry.bound, entry.location);
            runtime.objectValue(builder, evaluateItem(*entry.value, linking));
        }
        return {std::move(builder.object)};
    }

    Ref Interpreter::evaluateItem(const Expr& expr, bool linking) {
        if (auto* binding = std::get_if<BindExpr>(&expr.node)) return evaluateItem(*binding->source, true);
        if (auto* array = std::get_if<ArrayExpr>(&expr.node)) return makeCell(evaluateArray(*array, linking));
        if (auto* object = std::get_if<ObjectExpr>(&expr.node)) return makeCell(evaluateObject(*object, linking));
        if (linking && isMember(expr)) return runtime.memberCell(evaluate(expr), true);
        Operand operand = reference(expr);
        return linking && operand.isPath() ? runtime.link(operand.ref(), true) : runtime.itemOf(operand, expr.location);
    }

    void Interpreter::assign(const AssignStmt& stmt) {
        if (!stmt.value) return runtime.reset(resolve(stmt.target).ref(), stmt.toValue);
        if (auto* path = std::get_if<Path>(&stmt.value->node)) {
            Operand source = resolve(*path);
            return runtime.assignPath(resolve(stmt.target).ref(), source.ref(), stmt.toValue);
        }
        bool fresh = runtime.isFresh(stmt.target);
        Value value = evaluate(*stmt.value);
        runtime.assign(resolve(stmt.target).ref(), std::move(value), stmt.toValue, fresh);
    }

    void Interpreter::bind(const BindStmt& stmt) {
        Operand left = resolve(stmt.target);
        if (!stmt.source) return runtime.unbind(left.ref());
        if (auto* path = std::get_if<Path>(&stmt.source->node)) {
            return runtime.bind(left.ref(), resolve(*path).ref());
        }
        if (isMember(*stmt.source)) return runtime.bindMember(left.ref(), evaluate(*stmt.source));
        // 先补上左侧，右侧的字面量才能引用到它
        Ref cell = runtime.link(left.ref(), false);
        runtime.bindCell(left.ref(), cell, evaluateItem(*stmt.source, true)->value);
    }

}  // namespace rp
