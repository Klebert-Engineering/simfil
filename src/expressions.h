#pragma once

#include "expression-runtime.h"
#include "simfil/diagnostics.h"
#include "simfil/expression-visitor.h"
#include "simfil/expression.h"
#include "simfil/model/nodes.h"
#include "simfil/operator.h"
#include "simfil/sourcelocation.h"

#include <array>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace simfil
{

namespace detail
{

inline auto childAtOrThrow(std::size_t index, std::vector<ExprPtr>& children) -> ExprPtr&
{
    return children.at(index);
}

inline auto childAtOrThrow(std::size_t index, const std::vector<ExprPtr>& children) -> const ExprPtr&
{
    return children.at(index);
}

template <class... Children>
auto childAtOrThrow(std::size_t index, Children&... children) -> ExprPtr&
{
    std::array<ExprPtr*, sizeof...(Children)> childPtrs{&children...};
    if (index >= childPtrs.size())
        throw std::out_of_range("AST child index out of range");
    return *childPtrs[index];
}

template <class... Children>
auto childAtOrThrow(std::size_t index, const Children&... children) -> const ExprPtr&
{
    std::array<const ExprPtr*, sizeof...(Children)> childPtrs{&children...};
    if (index >= childPtrs.size())
        throw std::out_of_range("AST child index out of range");
    return *childPtrs[index];
}

}

/**
 * Emit non-null model nodes in preorder, including the current node. Models
 * advertising recursive cycles suppress active-path back-edges, not repeated
 * siblings. A successful traversal with no emissions produces null.
 */
class WildcardExpr : public Expr
{
public:
    WildcardExpr();
    explicit WildcardExpr(SourceLocation location);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& ores) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto toString() const -> std::string override;

private:
    /**
     * Recursive wildcard walk specialized for the model's cycle policy.
     * TrackCycles records active ancestors for graph models such as SchemaPool;
     * ordinary object/array trees use the specialization without that bookkeeping.
     */
    template <bool TrackCycles> struct Traversal;
};

/** Match declared enum positions when recursive/incomplete schemas prevent exact-path expansion. */
class SchemaEnumExpr : public Expr
{
public:
    /** Retain portable symbol text and the represented root identity, never pool-local field IDs. */
    SchemaEnumExpr(SchemaType root, std::string symbol, SourceLocation location,
                   bool named = false, std::string schemaIdentity = {},
                   TypeId symbolType = NoTypeId);

    /** A declared-position enum predicate produces one boolean value. */
    auto type() const -> Type override { return Type::VALUE; }

    /** Expose the original enum term to schema-independent static query analysis. */
    auto symbol() const -> std::string_view { return symbol_; }

    auto ieval(Context ctx, const Value& value, const ResultFn& result) const
        -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& visitor) const override;
    auto toString() const -> std::string override;

private:
    SchemaType root_;
    std::string symbol_;
    bool named_ = false;
    std::string schemaIdentity_;
    TypeId symbolType_ = NoTypeId;
};

/** Compare a selected value to its own type's symbol; standalone flags use membership instead. */
class SchemaSymbolExpr : public Expr
{
public:
    /** Retain only portable expression/text state; numeric meanings are resolved per emitted value. */
    SchemaSymbolExpr(ExprPtr input, std::string symbol, std::string operation, bool symbolOnLeft,
                     SourceLocation location);

    /** Symbolic predicates construct booleans, never annotated numeric results. */
    auto type() const -> Type override { return Type::VALUE; }

    /** Evaluate the input once, retaining the selected value's concrete type through comparison. */
    auto ieval(Context, const Value&, const ResultFn&) const -> tl::expected<Result, Error> override;

    /** Expose the selected path to generic expression visitors. */
    void accept(ExprVisitor&) const override;

    /** One child selects values; the symbol is metadata, not another root-relative query. */
    auto numChildren() const -> std::size_t override { return 1; }

    /** Permit the ordinary rewrite engine to optimize the selected path. */
    auto childAt(std::size_t i) -> ExprPtr& override { return detail::childAtOrThrow(i, input_); }

    /** Inspect the selected path without changing immutable AST state. */
    auto childAt(std::size_t i) const -> const ExprPtr& override { return detail::childAtOrThrow(i, input_); }

    /** Describe symbolic meaning without pretending it is a globally fixed numeric literal. */
    auto toString() const -> std::string override;

    /** Shared runtime matching for finite paths and conservative recursive traversal. */
    static auto compare(Value const&, std::string_view symbol, std::string_view operation,
                        bool symbolOnLeft = false) -> tl::expected<Value, Error>;
private:
    ExprPtr input_;
    std::string symbol_;
    std::string operation_;
    bool symbolOnLeft_ = false;
};

/**
 * Returns every child of the current node or null.
 */
class AnyChildExpr : public Expr
{
public:
    AnyChildExpr();

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto toString() const -> std::string override;
};

/** Select a named field, or forward the current value for `_`; runtime misses yield null. */
class FieldExpr : public Expr
{
public:
    explicit FieldExpr(std::string name);
    FieldExpr(std::string name, const Token& token);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    auto ieval(Context ctx, Value&& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto toString() const -> std::string override;

    /** Returns true if this field is "_" */
    auto isCurrent() const -> bool;
    auto field() const -> std::string;

    std::string name_;
};

/** Replay a retained value stream; Limit bounds optimizer collection, not constructor input. */
class MultiConstExpr : public Expr
{
public:
    static constexpr size_t Limit = 10000;

    MultiConstExpr() = delete;
    explicit MultiConstExpr(const std::vector<Value>& vec);
    explicit MultiConstExpr(std::vector<Value>&& vec);

    auto type() const -> Type override;
    auto constant() const -> bool override;
    auto ieval(Context ctx, const Value&, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto toString() const -> std::string override;

    const std::vector<Value> values_;
};

/** Emit one retained value independently of the current model input. */
class ConstExpr : public Expr
{
public:
    ConstExpr() = delete;

    template <class CType_>
    requires (!std::is_base_of_v<ConstExpr, std::remove_cvref_t<CType_>>)
    explicit ConstExpr(CType_&& value)
        : value_(Value::make(std::forward<CType_>(value)))
    {}

    template <class CType_>
    requires (!std::is_base_of_v<ConstExpr, std::remove_cvref_t<CType_>>)
    ConstExpr(CType_&& value, const Token& token)
        : Expr(token)
        , value_(Value::make(std::forward<CType_>(value)))
    {}

    ConstExpr(const ConstExpr&) = delete;
    ConstExpr(ConstExpr&&) = delete;
    auto operator=(const ConstExpr&) -> ConstExpr& = delete;
    auto operator=(ConstExpr&&) -> ConstExpr& = delete;

    explicit ConstExpr(Value value);
    ConstExpr(Value value, const Token& token);

    auto type() const -> Type override;
    auto constant() const -> bool override;
    auto ieval(Context ctx, const Value&, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto toString() const -> std::string override;

    auto value() const -> const Value&;

protected:
    const Value value_;
};

/** A constant resolved by the parser from the environment, with its original identifier span. */
class NamedConstantExpr final : public ConstExpr
{
public:
    using ConstExpr::ConstExpr;
};

/** Evaluate container and index streams against the same input, selecting each resulting pair. */
class SubscriptExpr : public Expr
{
public:
    SubscriptExpr(ExprPtr left, ExprPtr index);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& ores) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    ExprPtr left_;
    ExprPtr index_;
};

/**
 * Filter each left value with a predicate evaluated relative to that value.
 * Every truthy predicate emission forwards the left value, so duplicates are
 * possible. Produce null only when the entire successful filter emits nothing.
 */
class SubExpr : public Expr
{
public:
    SubExpr(ExprPtr left, ExprPtr sub);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& ores) const -> tl::expected<Result, Error> override;
    auto ieval(Context ctx, Value&& val, const ResultFn& ores) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    ExprPtr left_, sub_;
};

/** Short-circuit argument streams at the first truthy value; an empty stream is false. */
class AnyExpr : public Expr
{
public:
    explicit AnyExpr(std::vector<ExprPtr> args);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    std::vector<ExprPtr> args_;
};

/** Short-circuit argument streams at the first falsey value; an empty stream is true. */
class EachExpr : public Expr
{
public:
    explicit EachExpr(std::vector<ExprPtr> args);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    std::vector<ExprPtr> args_;
};

/** Resolve a registered function per execution and require at least one successful emission. */
class CallExpression : public Expr
{
public:
    CallExpression(std::string name, std::vector<ExprPtr> args);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    auto ieval(Context ctx, Value&& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    std::string name_;
    std::vector<ExprPtr> args_;
};

/** Evaluate the right path relative to each left value, suppressing intermediate missing values. */
class PathExpr : public Expr
{
public:
    PathExpr(ExprPtr left, ExprPtr right);
    PathExpr(ExprPtr left, ExprPtr right, SourceLocation location);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& ores) const -> tl::expected<Result, Error> override;
    auto ieval(Context ctx, Value&& val, const ResultFn& ores) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    auto left() -> Expr*;
    auto left() const -> const Expr*;
    auto right() -> Expr*;
    auto right() const -> const Expr*;

    ExprPtr left_, right_;
};

/** Evaluates a set of exact path alternatives and forwards every produced value. */
class PathAlternativesExpr : public Expr
{
public:
    explicit PathAlternativesExpr(std::vector<ExprPtr> alternatives, SourceLocation location = {});

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& ores) const -> tl::expected<Result, Error> override;
    auto ieval(Context ctx, Value&& val, const ResultFn& ores) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    std::vector<ExprPtr> alternatives_;
};

/** Call a transient object's meta-type unpack operation; forward ordinary values unchanged.
 *
 * 1... => 1
 * range(1, 10)... => 1,2,3,4,5,6,7,8,9,10
 */
class UnpackExpr : public Expr
{
public:
    explicit UnpackExpr(ExprPtr sub);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    ExprPtr sub_;
};

/**
 * Generic unary operator expression.
 */
template <class Operator>
class UnaryExpr : public Expr
{
public:
    explicit UnaryExpr(ExprPtr sub)
        : sub_(std::move(sub))
    {}

    auto type() const -> Type override
    {
        return Type::VALUE;
    }

    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override
    {
        return sub_->eval(ctx, val, LambdaResultFn([&](Context ctx, Value vv) -> tl::expected<Result, Error> {
            auto v = UnaryOperatorDispatcher<Operator>::dispatch(std::move(vv));
            if (!v)
                return tl::unexpected<Error>(std::move(v.error()));
            return res(ctx, std::move(v.value()));
        }));
    }

    auto accept(ExprVisitor& v) const -> void override
    {
        v.visit(*this);
    }

    auto numChildren() const -> std::size_t override
    {
        return 1;
    }

    auto childAt(std::size_t index) -> ExprPtr& override
    {
        return detail::childAtOrThrow(index, sub_);
    }

    auto childAt(std::size_t index) const -> const ExprPtr& override
    {
        return detail::childAtOrThrow(index, sub_);
    }

    auto toString() const -> std::string override
    {
        return "("s + Operator::name() + " "s + sub_->toString() + ")"s;
    }

    ExprPtr sub_;
};

/**
 * Generic binary operator expression.
 *
 * Apply an operator to every left/right result pair. Both operands evaluate
 * against the original input; the right stream is reevaluated for each left value.
 */
template <class Operator>
class BinaryExpr : public Expr
{
public:
    BinaryExpr(ExprPtr left, ExprPtr right)
        : left_(std::move(left))
        , right_(std::move(right))
    {}

    BinaryExpr(const Token& token, ExprPtr left, ExprPtr right)
        : Expr(token)
        , left_(std::move(left))
        , right_(std::move(right))
    {}

    auto type() const -> Type override
    {
        return Type::VALUE;
    }

    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override
    {
        return left_->eval(ctx, val, LambdaResultFn([this, &res, &val](Context ctx, Value lv) {
            return right_->eval(ctx, val, LambdaResultFn([this, &res, &lv](Context ctx, Value rv) -> tl::expected<Result, Error> {
                auto v = BinaryOperatorDispatcher<Operator>::dispatch(std::move(lv), std::move(rv));
                if (!v)
                    return tl::unexpected<Error>(std::move(v.error()));
                return res(ctx, std::move(v.value()));
            }));
        }));
    }

    auto accept(ExprVisitor& v) const -> void override
    {
        v.visit(*this);
    }

    auto numChildren() const -> std::size_t override
    {
        return 2;
    }

    auto childAt(std::size_t index) -> ExprPtr& override
    {
        return detail::childAtOrThrow(index, left_, right_);
    }

    auto childAt(std::size_t index) const -> const ExprPtr& override
    {
        return detail::childAtOrThrow(index, left_, right_);
    }

    auto toString() const -> std::string override
    {
        return "("s + Operator::name() + " "s + left_->toString() + " "s + right_->toString() + ")"s;
    }

    ExprPtr left_, right_;
};

/** Shared child ownership/navigation for comparisons with runtime type/result diagnostics. */
class ComparisonExprBase : public Expr
{
public:

    ComparisonExprBase(ExprPtr left, ExprPtr right)
        : left_(std::move(left))
        , right_(std::move(right))
    {}

    ComparisonExprBase(const Token& token, ExprPtr left, ExprPtr right)
        : Expr(token)
        , left_(std::move(left))
        , right_(std::move(right))
    {}

    auto type() const -> Type override
    {
        return Type::VALUE;
    }

    auto numChildren() const -> std::size_t override
    {
        return 2;
    }

    auto childAt(std::size_t index) -> ExprPtr& override
    {
        return detail::childAtOrThrow(index, left_, right_);
    }

    auto childAt(std::size_t index) const -> const ExprPtr& override
    {
        return detail::childAtOrThrow(index, left_, right_);
    }

    ExprPtr left_, right_;
};

template <class Operator, class Child>
class ComparisonExpr : public ComparisonExprBase
{
public:
    using ComparisonExprBase::ComparisonExprBase;

    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override
    {
        Diagnostics::ComparisonExprData* diag = nullptr;
        if (ctx.diag)
            diag = &ctx.diag->get<Diagnostics::ComparisonExprData>(*this);
        if (diag) {
            diag->location = sourceLocation();
            diag->evaluations++;
        }

        return left_->eval(ctx, val, LambdaResultFn([this, &res, &val, &diag](Context ctx, Value lv) {
            if (diag)
                diag->leftTypes.set(lv.type);

            return right_->eval(ctx, val, LambdaResultFn([this, &res, &lv, &diag](Context ctx, Value rv) -> tl::expected<Result, Error> {
                if (diag)
                    diag->rightTypes.set(rv.type);

                auto operatorResult = BinaryOperatorDispatcher<Operator>::dispatch(std::move(lv), std::move(rv));
                if (!operatorResult)
                    return tl::unexpected<Error>(std::move(operatorResult.error()));

                if (diag && operatorResult->isa(ValueType::Bool)) {
                    if (operatorResult->template as<ValueType::Bool>())
                        diag->trueResults++;
                    else
                        diag->falseResults++;
                }

                return res(ctx, std::move(operatorResult.value()));
            }));
        }));
    }

    auto accept(ExprVisitor& v) const -> void override
    {
        v.visit(static_cast<const Child&>(*this));
    }

    auto toString() const -> std::string override
    {
        return "("s + Operator::name() + " "s + left_->toString() + " "s + right_->toString() + ")"s;
    }
};

template <>
class BinaryExpr<OperatorEq> : public ComparisonExpr<OperatorEq, BinaryExpr<OperatorEq>>
{
    using ComparisonExpr::ComparisonExpr;
};

template <>
class BinaryExpr<OperatorNeq> : public ComparisonExpr<OperatorNeq, BinaryExpr<OperatorNeq>>
{
    using ComparisonExpr::ComparisonExpr;
};

template <>
class BinaryExpr<OperatorLt> : public ComparisonExpr<OperatorLt, BinaryExpr<OperatorLt>>
{
    using ComparisonExpr::ComparisonExpr;
};

template <>
class BinaryExpr<OperatorLtEq> : public ComparisonExpr<OperatorLtEq, BinaryExpr<OperatorLtEq>>
{
    using ComparisonExpr::ComparisonExpr;
};

template <>
class BinaryExpr<OperatorGt> : public ComparisonExpr<OperatorGt, BinaryExpr<OperatorGt>>
{
    using ComparisonExpr::ComparisonExpr;
};

template <>
class BinaryExpr<OperatorGtEq> : public ComparisonExpr<OperatorGtEq, BinaryExpr<OperatorGtEq>>
{
    using ComparisonExpr::ComparisonExpr;
};

/** Dispatch a user-defined word operator through a transient value's meta-type. */
class UnaryWordOpExpr : public Expr
{
public:
    UnaryWordOpExpr(std::string ident, ExprPtr left);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    std::string ident_;
    ExprPtr left_;
};

/** Pair operand streams and dispatch a word operator to the first transient operand's meta-type. */
class BinaryWordOpExpr : public Expr
{
public:
    BinaryWordOpExpr(std::string ident, ExprPtr left, ExprPtr right);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    std::string ident_;
    ExprPtr left_, right_;
};

/** Preserve falsey left values; evaluate the right stream for each truthy left value. */
class AndExpr : public Expr
{
public:
    AndExpr(ExprPtr left, ExprPtr right);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    ExprPtr left_, right_;
};

/** Preserve truthy left values; evaluate the right stream for each falsey left value. */
class OrExpr : public Expr
{
public:
    OrExpr(ExprPtr left, ExprPtr right);

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto numChildren() const -> std::size_t override;
    auto childAt(std::size_t index) -> ExprPtr& override;
    auto childAt(std::size_t index) const -> const ExprPtr& override;
    auto toString() const -> std::string override;

    ExprPtr left_, right_;
};

/**
 * A specialized expression for queries of the form `**.field`, that
 * takes object schema information into account.
 *
 * Special form of `WildcardExpr`.
 */
class WildcardFieldExpr : public Expr
{
public:
    explicit WildcardFieldExpr(bool recurse, std::string name, SourceLocation location = {});

    auto type() const -> Type override;
    auto ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error> override;
    void accept(ExprVisitor& v) const override;
    auto toString() const -> std::string override;

    std::string name_;
    const bool recurse_ = {};

private:
    /** Own one recursive lookup's callback, schema decisions and optional graph ancestry. */
    template <bool TrackCycles> struct Traversal;
    using SchemaPlan = detail::ExpressionRuntime::WildcardSchemaPlan;

    /** Reuse one graph/type traversal plan in the expression's local runtime state. */
    auto schemaPlan(Context const& ctx, SchemaType const& schema) const -> SchemaPlan const*;

    /** Derive pruning without replacing the schema's ordered runtime traversal. */
    auto buildSchemaPlan(Context const& ctx, SchemaType const& schema, StringId field) const -> SchemaPlan;

    /** Translate selected object child names once into the execution dictionary. */
    auto buildObjectSchemaPlan(Context const& ctx, SchemaType const& schema, StringId field) const -> SchemaPlan;

};

}
