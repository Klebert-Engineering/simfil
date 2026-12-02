#include "expressions.h"

#include "fmt/format.h"
#include "simfil/environment.h"
#include "simfil/expression.h"
#include "simfil/model/string-pool.h"
#include "simfil/model/schema-pool.h"
#include "simfil/model/model.h"
#include "simfil/result.h"
#include "simfil/sourcelocation.h"
#include "simfil/value.h"
#include "simfil/function.h"
#include "simfil/diagnostics.h"

#include "fmt/core.h"
#include "fmt/ranges.h"
#include "src/expected.h"
#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <ranges>
#include <type_traits>

namespace simfil
{
namespace
{

/** One stack-linked graph traversal position; scope exit restores the caller's ancestry.
 * Repeated siblings remain independent and entering a position never allocates. */
class GraphTraversalFrame
{
public:
    /** Reject an active-path back-edge without changing the current path head. */
    GraphTraversalFrame(GraphTraversalFrame const*& head, ModelNode const& node) noexcept
        : head_(head), previous_(head), owner_(node.borrowedModel()),
          key_(owner_ ? owner_->recursiveTraversalKey(node) : node.addr())
    {
        for (auto previous = head; previous; previous = previous->previous_)
            if (previous->owner_ == owner_ && previous->key_ == key_)
                return;
        head = this;
        entered_ = true;
    }

    /** Restore the previous frame on normal, short-circuit and error returns. */
    ~GraphTraversalFrame()
    {
        if (entered_)
            head_ = previous_;
    }

    /** A frame cannot be copied while another scope points to its stack address. */
    GraphTraversalFrame(GraphTraversalFrame const&) = delete;
    GraphTraversalFrame& operator=(GraphTraversalFrame const&) = delete;

    /** Distinguish a new active vertex from a suppressed recursive reference. */
    explicit operator bool() const noexcept { return entered_; }

private:
    GraphTraversalFrame const*& head_;
    GraphTraversalFrame const* previous_;
    Model const* owner_;
    ModelNodeAddress key_;
    bool entered_ = false;
};

/**
 * Track emissions and synthesize null/undef only after successful empty traversal.
 * finish() preserves downstream errors and short-circuit stops.
 */
template <class InnerFn = const ResultFn&>
struct CountedResultFn : ResultFn
{
    mutable std::size_t calls = 0;
    bool finished = false;
    InnerFn fn;
    Context nonctx;

    CountedResultFn(InnerFn fn, Context ctx)
        : fn(fn)
        , nonctx(ctx)
    {}

    CountedResultFn(const CountedResultFn&) = delete;
    CountedResultFn(CountedResultFn&&) = delete;

    auto operator()(Context ctx, const Value& vv) const noexcept -> tl::expected<Result, Error> override
    {
        assert(!finished);
        ++calls;
        return fn(ctx, vv);
    }

    auto operator()(Context ctx, Value&& vv) const noexcept -> tl::expected<Result, Error> override
    {
        assert(!finished);
        ++calls;
        return fn(ctx, std::move(vv));
    }

    /** Supply the missing-value result only after successful traversal, preserving consumer errors/stops. */
    auto finish(tl::expected<Result, Error> status = Result::Continue) -> tl::expected<Result, Error>
    {
        assert(!finished);
        finished = true;
        if (status && *status == Result::Continue && calls == 0) {
            if (nonctx.phase == Context::Phase::Compilation)
                return fn(nonctx, Value::undef());
            else
                return fn(nonctx, Value::null());
        }
        return status;
    }
};

/**
 * Bridge a named model lookup to the expression's result stream. A model
 * callback has only a stop flag, so keep the consumer's actual error or Stop.
 * The caller owns missing-value semantics: a wildcard skips an absent member
 * while a standalone field supplies null (or undef during compilation).
 */
template <class Emit, class Missing = std::nullptr_t>
auto visitQueryField(ModelNode const& parent, StringId field, Emit&& emit, Missing missing = nullptr,
                     Diagnostics::FieldExprData* diag = nullptr) -> tl::expected<Result, Error>
{
    bool found = false;
    std::optional<Error> error;
    auto complete = parent.iterateField(field, ModelNode::IterLambda([&](ModelNode const& child) {
        if (diag) {
            ++diag->hits;
            diag = nullptr;
        }
        if constexpr (!std::is_null_pointer_v<Missing>)
            found = true;
        auto result = emit(child);
        if (!result) {
            error = std::move(result).error();
            return false;
        }
        return *result == Result::Continue;
    }));
    if (error)
        return tl::unexpected(std::move(*error));
    // Wildcards and subscripts already handle an empty traversal at their outer boundary.
    if constexpr (!std::is_null_pointer_v<Missing>) {
        if (!found)
            return missing();
    }
    return complete ? Result::Continue : Result::Stop;
}

auto boolify(const Value& v) -> bool
{
    /* Needed because DispatchOperator* returns
     * Undef if any argument is Undef. */
    if (v.isa(ValueType::Undef))
        return false;
    return UnaryOperatorDispatcher<OperatorBool>::dispatch(v).value_or(Value::f()).as<ValueType::Bool>();
}

}

WildcardExpr::WildcardExpr() = default;

SchemaEnumExpr::SchemaEnumExpr(SchemaType root, std::string symbol,
                               SourceLocation location, bool named,
                               std::string schemaIdentity, TypeId symbolType)
    : Expr(location), root_(root.retain()), symbol_(std::move(symbol)), named_(named),
      schemaIdentity_(std::move(schemaIdentity)), symbolType_(symbolType) {}

auto SchemaEnumExpr::ieval(Context ctx, const Value& value, const ResultFn& result) const -> tl::expected<Result, Error>
{
    if (ctx.phase == Context::Compilation)
        return result(ctx, Value::undef());

    // Each pending value carries the schema namespace of its incoming edge.
    // Push children in reverse order to preserve ordinary forward traversal.
    std::vector<std::tuple<Value, std::vector<TypeId>, std::size_t, SchemaType>> pending;
    pending.emplace_back(value, std::vector<TypeId>{root_.id()}, 0, root_);
    while (!pending.empty()) {
        if (ctx.canceled())
            return Result::Stop;
        auto [nodeValue, types, depth, binding] = std::move(pending.back());
        pending.pop_back();
        if (ctx.evaluation && !ctx.step(depth))
            return Result::Stop;

        auto concrete = nodeValue.schemaType();
        if (concrete) {
            types = {concrete.id()};
            binding = concrete;
        }
        // Candidate types retain their namespace even when the child has no unique provenance.
        auto lookup = [&](TypeId id) { return binding ? binding.pool()->schemaType(id) : SchemaType{}; };

        // Only declared symbols can match; alternatives share this value's
        // position rather than adding another runtime data level.
        if (named_ || (nodeValue.isa(ValueType::String) && nodeValue.as<ValueType::String>() == symbol_)) {
            std::vector<TypeId> alternatives = types, visited;
            while (!alternatives.empty()) {
                if (ctx.evaluation && !ctx.step())
                    return Result::Stop;
                auto id = alternatives.back();
                alternatives.pop_back();
                if (std::ranges::find(visited, id) != visited.end())
                    continue;
                visited.push_back(id);
                auto schema = lookup(id);
                if (!schema)
                    continue;
                auto selectedType =
                    !symbolType_ ||
                    (binding && binding.pool()->identity() == schemaIdentity_ &&
                     id == symbolType_);
                if (selectedType && named_ && schema.namedValue(symbol_)) {
                    auto match = SchemaSymbolExpr::compare(nodeValue, symbol_, "member");
                    TRY_EXPECTED(match);
                    if (match->isa(ValueType::Bool) && match->as<ValueType::Bool>())
                        return result(ctx, Value::t());
                }
                if (selectedType && !named_ &&
                    schema.hasDirectEnumSymbol(symbol_))
                    return result(ctx, Value::t());
                alternatives.insert(alternatives.end(), schema.alternatives().begin(), schema.alternatives().end());
            }
        }

        auto node = nodeValue.node();
        auto type = nodeValue.type;
        if (type != ValueType::Object && type != ValueType::Array)
            continue;
        // Carry schema state along actual finite data paths, not a truncated list
        // of schema paths. Unrelated string fields are never enum matches.
        for (std::int64_t i = node->size(); i-- > 0;) {
            if (ctx.evaluation && !ctx.step(depth + 1))
                return Result::Stop;
            std::vector<TypeId> children;
            std::optional<StringId> field = node->keyAt(i);
            if (binding && type == ValueType::Object) {
                auto owner = node->owningModel();
                auto name = owner ? owner->lookupStringId(*field) : std::nullopt;
                if (!name)
                    continue;
                field = binding.pool()->dictionary().get(*name);
                // A missing name is not the valid empty-string field (whose id is also zero).
                if (*field == StringPool::Empty && !name->empty())
                    field.reset();
            }
            for (auto typeRef : types) {
                auto schema = lookup(typeRef);
                if (!schema || (type == ValueType::Object && !field))
                    children.push_back(NoTypeId);
                else
                {
                    auto next = type != ValueType::Object ? schema.itemTypes() : schema.fieldTypes(*field);
                    children.insert(children.end(), next.begin(), next.end());
                }
            }
            // Explicit hasSymbol starts without a compile-time root. A
            // runtime overlay may itself be untyped while retaining typed
            // descendants; those declarations must remain discoverable.
            if (!children.empty() || !root_)
                if (auto child = node->at(i))
                    pending.emplace_back(Value::at(*node, *child, i),
                                         std::move(children), depth + 1, binding);
        }
    }
    return result(ctx, Value::f());
}

void SchemaEnumExpr::accept(ExprVisitor& visitor) const { visitor.visit(static_cast<const Expr&>(*this)); }
auto SchemaEnumExpr::toString() const -> std::string { return fmt::format("({} {} {})", named_ ? "schema-symbol" : "schema-enum", root_.id(), symbol_); }

SchemaSymbolExpr::SchemaSymbolExpr(ExprPtr input, std::string symbol, std::string operation, bool symbolOnLeft,
                                 SourceLocation location)
    : Expr(location), input_(std::move(input)), symbol_(std::move(symbol)),
      operation_(std::move(operation)), symbolOnLeft_(symbolOnLeft) {}

auto SchemaSymbolExpr::compare(Value const& value, std::string_view symbol, std::string_view operation,
                               bool symbolOnLeft) -> tl::expected<Value, Error>
{
    if (value.type == ValueType::Undef)
        return Value::undef();
    if (value.type == ValueType::Null)
        return Value::make(operation == "!=");
    auto definition = value.schemaType();
    // A standalone shorthand may visit several types at the same path. Only the actual type decides.
    if (operation == "member" && definition && !definition.namedValue(symbol))
        return Value::f();
    if (operation == "member" && value.type == ValueType::Bitmask) {
        auto result = value.as<ValueType::Bitmask>().hasFlag(symbol);
        TRY_EXPECTED(result);
        return Value::make(*result);
    }
    auto literal = value.namedValue(symbol);
    TRY_EXPECTED(literal);
    auto const& left = symbolOnLeft ? *literal : value;
    auto const& right = symbolOnLeft ? value : *literal;
    if (operation == "==" || operation == "member")
        return BinaryOperatorDispatcher<OperatorEq>::dispatch(left, right);
    if (operation == "!=")
        return BinaryOperatorDispatcher<OperatorNeq>::dispatch(left, right);
    if (operation == "<")
        return BinaryOperatorDispatcher<OperatorLt>::dispatch(left, right);
    if (operation == "<=")
        return BinaryOperatorDispatcher<OperatorLtEq>::dispatch(left, right);
    if (operation == ">")
        return BinaryOperatorDispatcher<OperatorGt>::dispatch(left, right);
    if (operation == ">=")
        return BinaryOperatorDispatcher<OperatorGtEq>::dispatch(left, right);
    return tl::unexpected(Error{Error::InvalidOperands, "Unsupported symbolic comparison"});
}

auto SchemaSymbolExpr::ieval(Context ctx, const Value& value, const ResultFn& result) const -> tl::expected<Result, Error>
{
    if (ctx.phase == Context::Compilation)
        return result(ctx, Value::undef());
    return input_->eval(ctx, value, LambdaResultFn([&](Context selectedContext, Value selected) -> tl::expected<Result, Error> {
        auto matched = compare(selected, symbol_, operation_, symbolOnLeft_);
        TRY_EXPECTED(matched);
        return result(selectedContext, std::move(*matched));
    }));
}

void SchemaSymbolExpr::accept(ExprVisitor& visitor) const { visitor.visit(static_cast<const Expr&>(*this)); }
auto SchemaSymbolExpr::toString() const -> std::string
{
    return fmt::format("(schema-symbol {} {} {}{})", operation_, input_->toString(), symbolOnLeft_ ? "left:" : "", symbol_);
}

WildcardExpr::WildcardExpr(SourceLocation location)
    : Expr(location)
{}

auto WildcardExpr::type() const -> Type
{
    return Type::PATH;
}

/** Traverse one wildcard evaluation with compile-time optional graph ancestry. */
template <bool TrackCycles>
struct WildcardExpr::Traversal
{
    Context& ctx;
    ResultFn& res;

    [[no_unique_address]] std::conditional_t<TrackCycles, GraphTraversalFrame const*, std::monostate> ancestry{};

    [[nodiscard]] auto iterate(ModelNode const& val, std::size_t depth = 0,
                               ModelNode const* parent = nullptr, std::int64_t index = 0) noexcept -> tl::expected<Result, Error>
    {
        // Even a suppressed back-edge consumes cooperative work and observes cancellation.
        if (ctx.evaluation && !ctx.step(depth))
            return Result::Stop;
        if constexpr (TrackCycles)
        {
            GraphTraversalFrame frame(ancestry, val);
            if (!frame)
                return Result::Continue;
            return visit(val, depth, parent, index);
        }
        else
            return visit(val, depth, parent, index);
    }

    [[nodiscard]] auto visit(ModelNode const& val, std::size_t depth = 0,
                               ModelNode const* parent = nullptr, std::int64_t index = 0) noexcept -> tl::expected<Result, Error>
    {
        const auto valType = val.type();
        if (valType == ValueType::Null) [[unlikely]]
            return Result::Continue;

        auto result = res(ctx, parent ? Value::at(*parent, val, index) : Value::field(val));
        TRY_EXPECTED(result);
        if (*result == Result::Stop) [[unlikely]]
            return *result;

        tl::expected<Result, Error> finalResult = Result::Continue;
        std::int64_t childIndex = 0;
        val.iterate(ModelNode::IterLambda([&, this](const auto& subNode) {
            auto subResult = iterate(subNode, depth + 1, &val, childIndex++);
            if (!subResult) {
                finalResult = std::move(subResult);
                return false;
            }

            if (*subResult == Result::Stop) {
                finalResult = Result::Stop;
                return false;
            }

            return true;
        }));

        return finalResult;
    }
};

auto WildcardExpr::ieval(Context ctx, const Value& val, const ResultFn& ores) const -> tl::expected<Result, Error>
{
    if (ctx.phase == Context::Phase::Compilation)
        return ores(ctx, Value::undef());

    CountedResultFn<const ResultFn&> res(ores, ctx);

    tl::expected<Result, Error> r = Result::Continue;
    if (auto node = val.nodePtr())
    {
        auto owner = (*node)->borrowedModel();
        r = owner && owner->supportsRecursiveCycles()
            ? Traversal<true>{ctx, res}.iterate(**node)
            : Traversal<false>{ctx, res}.iterate(**node);
    }
    return res.finish(std::move(r));
}

void WildcardExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto WildcardExpr::toString() const -> std::string
{
    return "**"s;
}

AnyChildExpr::AnyChildExpr() = default;

auto AnyChildExpr::type() const -> Type
{
    return Type::PATH;
}

auto AnyChildExpr::ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    if (ctx.phase == Context::Phase::Compilation)
        return res(ctx, Value::undef());

    if (!val.node() || !val.node()->size())
        return res(ctx, Value::null());

    tl::expected<Result, Error> result = Result::Continue;
    std::int64_t childIndex = 0;
    val.node()->iterate(ModelNode::IterLambda([&](auto subNode) -> bool {
        result = res(ctx, Value::at(*val.node(), subNode, childIndex++));
        return result && *result == Result::Continue;
    }));
    return result;
}

void AnyChildExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto AnyChildExpr::toString() const -> std::string
{
    return "*"s;
}

FieldExpr::FieldExpr(std::string name)
    : name_(std::move(name))
{}

FieldExpr::FieldExpr(std::string name, const Token& token)
    : Expr(token)
    , name_(std::move(name))
{}

auto FieldExpr::type() const -> Type
{
    return Type::FIELD;
}

auto FieldExpr::ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    return ieval(ctx, Value{val}, res);
}

auto FieldExpr::ieval(Context ctx, Value&& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    Diagnostics::FieldExprData* diag = nullptr;
    if (ctx.diag)
        diag = &ctx.diag->get<Diagnostics::FieldExprData>(*this);

    if (diag) {
        diag->evaluations++;
        diag->location = sourceLocation();
        if (diag->name.empty())
            diag->name = name_;
    }

    if (val.isa(ValueType::Undef))
        return res(ctx, std::move(val));

    /* Special case: _ points to the current node */
    if (name_ == "_") {
        if (diag)
            diag->hits++;
        return res(ctx, std::move(val));
    }

    if (!val.node())
        return res(ctx, Value::null());

    const auto nameId = ctx.runtime ?
        ctx.runtime->fieldId(id(), name_) :
        ctx.env->strings()->get(name_);
    if (!nameId)
        /* If the field name is not in the string cache, then there
           is no field with that name. */
        return res(ctx, Value::null());

    auto const& parent = *val.node();
    return visitQueryField(parent, nameId, [&](ModelNode const& child) {
        return res(ctx, ctx.runtime ? ctx.runtime->fieldValue(id(), name_, parent, child)
                                    : Value::field(parent, child, nameId));
    }, [&] {
        return res(ctx, ctx.phase == Context::Phase::Compilation ? Value::undef() : Value::null());
    }, diag);
}

void FieldExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto FieldExpr::toString() const -> std::string
{
    return name_;
}

auto FieldExpr::isCurrent() const -> bool
{
    return name_ == "_";
}

auto FieldExpr::field() const -> std::string
{
    return name_;
}

MultiConstExpr::MultiConstExpr(const std::vector<Value>& vec)
    : values_(vec)
{}

MultiConstExpr::MultiConstExpr(std::vector<Value>&& vec)
    : values_(std::move(vec))
{}

auto MultiConstExpr::type() const -> Type
{
    return Type::VALUE;
}

auto MultiConstExpr::constant() const -> bool
{
    return true;
}

auto MultiConstExpr::ieval(Context ctx, const Value&, const ResultFn& res) const -> tl::expected<Result, Error>
{
    for (const auto& v : values_) {
        auto r = res(ctx, v);
        TRY_EXPECTED(r);
        if (*r == Result::Stop)
            return Result::Stop;
    }

    return Result::Continue;
}

void MultiConstExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto MultiConstExpr::toString() const -> std::string
{
    auto items = values_ | std::views::transform([](const auto& arg) {
        return arg.toString();
    });

    return fmt::format("{{{}}}", fmt::join(items, " "));
}

ConstExpr::ConstExpr(Value value)
    : value_(std::move(value))
{}

ConstExpr::ConstExpr(Value value, const Token& token)
    : Expr(token)
    , value_(std::move(value))
{}

auto ConstExpr::type() const -> Type
{
    return Type::VALUE;
}

auto ConstExpr::constant() const -> bool
{
    return true;
}

auto ConstExpr::ieval(Context ctx, const Value&, const ResultFn& res) const -> tl::expected<Result, Error>
{
    return res(ctx, value_);
}

void ConstExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto ConstExpr::toString() const -> std::string
{
    if (value_.isa(ValueType::String))
        return fmt::format("\"{}\"", value_.toString());
    return value_.toString();
}

auto ConstExpr::value() const -> const Value&
{
    return value_;
}

SubscriptExpr::SubscriptExpr(ExprPtr left, ExprPtr index)
    : left_(std::move(left))
    , index_(std::move(index))
{}

auto SubscriptExpr::type() const -> Type
{
    return Type::SUBSCRIPT;
}

auto SubscriptExpr::ieval(Context ctx, const Value& val, const ResultFn& ores) const -> tl::expected<Result, Error>
{
    auto res = CountedResultFn<const ResultFn&>(ores, ctx);
    auto r = left_->eval(ctx, val, LambdaResultFn([this, &val, &res](Context ctx, const Value& lval) {
        return index_->eval(ctx, val, LambdaResultFn([this, &res, &lval](Context ctx, const Value& ival) -> tl::expected<Result, Error> {
            /* Field subscript */
            if (auto* parentNode = lval.node()) {
                auto const& parent = *parentNode;

                /* Array subscript */
                if (ival.isa(ValueType::Int)) {
                    auto index = ival.as<ValueType::Int>();
                    // Custom model nodes may throw for invalid indices. Keep
                    // query bounds handling outside at(), including inside
                    // noexcept result callbacks.
                    if (index < 0 || static_cast<uint64_t>(index) >= parent.size())
                        return Result::Continue;
                    if (auto node = parent.at(index))
                        return res(ctx, Value::at(parent, *node, index));
                    return Result::Continue;
                }
                /* String subscript */
                else if (ival.isa(ValueType::String)) {
                    // Both the key bytes and the dictionary outlive this synchronous lookup.
                    if (auto field = ctx.env->stringPool->get(ival.stringView())) {
                        return visitQueryField(parent, field, [&](ModelNode const& child) {
                            return res(ctx, Value::field(parent, child, field));
                        });
                    }
                    // A missing member is a normal lookup miss, not an invalid string index.
                    return Result::Continue;
                }
                ctx.env->warn("Invalid subscript index type "s + valueType2String(ival.type), this->toString());
                return Result::Continue;
            } else {
                auto v = BinaryOperatorDispatcher<OperatorSubscript>::dispatch(lval, ival);
                TRY_EXPECTED(v);
                return res(ctx, std::move(v.value()));
            }
        }));
    }));
    TRY_EXPECTED(r);
    return res.finish(std::move(r));
}

void SubscriptExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto SubscriptExpr::numChildren() const -> std::size_t
{
    return 2;
}

auto SubscriptExpr::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, left_, index_);
}

auto SubscriptExpr::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, left_, index_);
}

auto SubscriptExpr::toString() const -> std::string
{
    return fmt::format("(index {} {})", left_->toString(), index_->toString());
}

SubExpr::SubExpr(ExprPtr left, ExprPtr sub)
    : left_(std::move(left))
    , sub_(std::move(sub))
{}

auto SubExpr::type() const -> Type
{
    return Type::SUBEXPR;
}

auto SubExpr::ieval(Context ctx, const Value& val, const ResultFn& ores) const -> tl::expected<Result, Error>
{
    return ieval(ctx, Value{val}, ores);
}

auto SubExpr::ieval(Context ctx, Value&& val, const ResultFn& ores) const -> tl::expected<Result, Error>
{
    /* Do not return null unless we have _no_ matching value. */
    auto res = CountedResultFn<const ResultFn&>(ores, ctx);

    auto r = left_->eval(ctx, val, LambdaResultFn([this, &res](Context ctx, const Value& lv) -> tl::expected<Result, Error> {
        return sub_->eval(ctx, lv, LambdaResultFn([&res, &lv](const Context& ctx, const Value& vv) -> tl::expected<Result, Error> {
            auto bv = UnaryOperatorDispatcher<OperatorBool>::dispatch(vv);
            TRY_EXPECTED(bv);
            if (bv->isa(ValueType::Undef))
                return Result::Continue;

            if (bv->isa(ValueType::Bool) && bv->template as<ValueType::Bool>())
                return res(ctx, lv);

            return Result::Continue;
        }));
    }));
    return res.finish(std::move(r));
}

auto SubExpr::toString() const -> std::string
{
    return fmt::format("(sub {} {})", left_->toString(), sub_->toString());
}

void SubExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto SubExpr::numChildren() const -> std::size_t
{
    return 2;
}

auto SubExpr::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, left_, sub_);
}

auto SubExpr::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, left_, sub_);
}

AnyExpr::AnyExpr(std::vector<ExprPtr> args)
    : args_(std::move(args))
{}

auto AnyExpr::type() const -> Type
{
    return Type::VALUE;
}

auto AnyExpr::ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    auto subctx = ctx;
    auto result = false; /* At least one value is true  */
    auto undef = false;  /* At least one value is undef */

    for (const auto& arg : args_) {
        auto res = arg->eval(ctx, val, LambdaResultFn([&](Context, const Value& vv) {
            if (ctx.phase == Context::Phase::Compilation) {
                if (vv.isa(ValueType::Undef)) {
                    undef = true;
                    return Result::Stop;
                }
            }

            result = result || boolify(vv);
            return result ? Result::Stop : Result::Continue;
        }));
        TRY_EXPECTED(res);
        if (result || undef)
            break;
    }

    if (undef)
        return res(subctx, Value::undef());

    return res(subctx, Value::make(result));
}

auto AnyExpr::accept(ExprVisitor& v) const -> void
{
    v.visit(*this);
}

auto AnyExpr::numChildren() const -> std::size_t
{
    return args_.size();
}

auto AnyExpr::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, args_);
}

auto AnyExpr::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, args_);
}

auto AnyExpr::toString() const -> std::string
{
    if (args_.empty())
        return "any()"s;

    auto items = args_ | std::views::transform([](const auto& arg) {
        return arg->toString();
    });

    return fmt::format("(any {})", fmt::join(items, " "));
}

EachExpr::EachExpr(std::vector<ExprPtr> args)
    : args_(std::move(args))
{}

auto EachExpr::type() const -> Type
{
    return Type::VALUE;
}

auto EachExpr::ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    auto subctx = ctx;
    auto result = true; /* All values are true  */
    auto undef = false; /* At least one value is undef */

    for (const auto& arg : args_) {
        auto argRes = arg->eval(ctx, val, LambdaResultFn([&](Context, const Value& vv) {
            if (ctx.phase == Context::Phase::Compilation) {
                if (vv.isa(ValueType::Undef)) {
                    undef = true;
                    return Result::Stop;
                }
            }
            result = result && boolify(vv);
            return result ? Result::Continue : Result::Stop;
        }));
        TRY_EXPECTED(argRes);
        if (!result || undef)
            break;
    }

    if (undef)
        return res(subctx, Value::undef());

    return res(subctx, Value::make(result));
}

auto EachExpr::accept(ExprVisitor& v) const -> void
{
    v.visit(*this);
}

auto EachExpr::numChildren() const -> std::size_t
{
    return args_.size();
}

auto EachExpr::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, args_);
}

auto EachExpr::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, args_);
}

auto EachExpr::toString() const -> std::string
{
    if (args_.empty())
        return "each()"s;

    auto items = args_ | std::views::transform([](const auto& arg) {
        return arg->toString();
    });

    return fmt::format("(each {})", fmt::join(items, " "));
}

CallExpression::CallExpression(std::string name, std::vector<ExprPtr> args)
    : name_(std::move(name))
    , args_(std::move(args))
{}

auto CallExpression::type() const -> Type
{
    return Type::VALUE;
}

auto CallExpression::ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    return ieval(ctx, Value{val}, res);
}

auto CallExpression::ieval(Context ctx, Value&& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    const auto* function = ctx.runtime ?
        ctx.runtime->function(id(), name_) :
        ctx.env->findFunction(name_);
    if (!function)
        return tl::unexpected<Error>(
            Error::UnknownFunction,
            fmt::format("Unknown function '{}'", name_));

    auto anyval = false;
    auto result = function->eval(
        ctx,
        std::move(val),
        args_,
        LambdaResultFn(
            [&res, &anyval](const Context& ctx, Value&& vv)
            {
                anyval = true;
                return res(ctx, std::move(vv));
            }));
    if (!result)
        return result;
    if (!anyval)
        return tl::unexpected<Error>(Error::InternalError, "Function did not call result callback");

    return result;
}

void CallExpression::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto CallExpression::numChildren() const -> std::size_t
{
    return args_.size();
}

auto CallExpression::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, args_);
}

auto CallExpression::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, args_);
}

auto CallExpression::toString() const -> std::string
{
    if (args_.empty())
        return fmt::format("({})", name_);

    auto items = args_ | std::views::transform([](const auto& arg) {
        return arg->toString();
    });

    return fmt::format("({} {})", name_, fmt::join(items, " "));
}

PathExpr::PathExpr(ExprPtr left, ExprPtr right)
    : left_(std::move(left))
    , right_(std::move(right))
{
    assert(left_.get());
    assert(right_.get());
}

PathExpr::PathExpr(ExprPtr left, ExprPtr right, SourceLocation location)
    : Expr(location)
    , left_(std::move(left))
    , right_(std::move(right))
{
    assert(left_.get());
    assert(right_.get());
}

auto PathExpr::type() const -> Type
{
    return Type::PATH;
}

auto PathExpr::ieval(Context ctx, const Value& val, const ResultFn& ores) const -> tl::expected<Result, Error>
{
    return ieval(ctx, Value{val}, ores);
}

auto PathExpr::ieval(Context ctx, Value&& val, const ResultFn& ores) const -> tl::expected<Result, Error>
{
    auto res = CountedResultFn<const ResultFn&>(ores, ctx);

    auto r = left_->eval(ctx, std::move(val), LambdaResultFn([this, &res](Context ctx, Value&& v) -> tl::expected<Result, Error> {
        if (v.isa(ValueType::Undef))
            return ctx.phase == Context::Compilation ? Result::Continue : res(ctx, std::move(v));

        if (v.isa(ValueType::Null) && !v.node())
            return Result::Continue;

        return right_->eval(ctx, std::move(v), LambdaResultFn([this, &res](Context ctx, Value&& vv) -> tl::expected<Result, Error> {
            // Compilation uses undef as an unknown sentinel; native runtime undef is a value.
            if (vv.isa(ValueType::Undef))
                return ctx.phase == Context::Compilation ? Result::Continue : res(ctx, std::move(vv));

            if (vv.isa(ValueType::Null) && !vv.node())
                return Result::Continue;

            return res(ctx, std::move(vv));
        }));
    }));
    return res.finish(std::move(r));
};

void PathExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto PathExpr::numChildren() const -> std::size_t
{
    return 2;
}

auto PathExpr::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, left_, right_);
}

auto PathExpr::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, left_, right_);
}

auto PathExpr::toString() const -> std::string
{
    return fmt::format("(. {} {})", left_->toString(), right_->toString());
}

auto PathExpr::left() -> Expr*
{
    return left_.get();
}

auto PathExpr::left() const -> const Expr*
{
    return left_.get();
}

auto PathExpr::right() -> Expr*
{
    return right_.get();
}

auto PathExpr::right() const -> const Expr*
{
    return right_.get();
}

PathAlternativesExpr::PathAlternativesExpr(std::vector<ExprPtr> alternatives, SourceLocation location)
    : Expr(location)
    , alternatives_(std::move(alternatives))
{}

auto PathAlternativesExpr::type() const -> Type
{
    return Type::PATH;
}

auto PathAlternativesExpr::ieval(Context ctx, const Value& val, const ResultFn& ores) const -> tl::expected<Result, Error>
{
    CountedResultFn<const ResultFn&> res(ores, ctx);
    auto finalResult = Result::Continue;

    for (auto const& alternative : alternatives_) {
        auto result = alternative->eval(ctx, val, LambdaResultFn([&res](Context ctx, Value&& vv) -> tl::expected<Result, Error> {
            return res(ctx, std::move(vv));
        }));
        TRY_EXPECTED(result);
        if (*result == Result::Stop) {
            finalResult = Result::Stop;
            break;
        }
    }

    return res.finish(finalResult);
}

auto PathAlternativesExpr::ieval(Context ctx, Value&& val, const ResultFn& ores) const -> tl::expected<Result, Error>
{
    return ieval(ctx, val, ores);
}

void PathAlternativesExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto PathAlternativesExpr::numChildren() const -> std::size_t
{
    return alternatives_.size();
}

auto PathAlternativesExpr::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, alternatives_);
}

auto PathAlternativesExpr::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, alternatives_);
}

auto PathAlternativesExpr::toString() const -> std::string
{
    auto items = alternatives_ | std::views::transform([](const auto& arg) {
        return arg->toString();
    });
    return fmt::format("(paths {})", fmt::join(items, " "));
}

UnpackExpr::UnpackExpr(ExprPtr sub)
    : sub_(std::move(sub))
{}

auto UnpackExpr::type() const -> Type
{
    return Type::VALUE;
}

auto UnpackExpr::ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    auto anyval = false;
    auto r = sub_->eval(ctx, val, LambdaResultFn([&res, &anyval](Context ctx, Value&& v) -> tl::expected<Result, Error> {
        if (v.isa(ValueType::TransientObject)) {
            const auto& obj = v.as<ValueType::TransientObject>();
            tl::expected<Result, Error> emitted = Result::Continue;
            auto unpacked = obj.meta->unpack(obj, [&](Value vv) {
                if (!emitted || *emitted == Result::Stop)
                    return false;
                anyval = true;
                emitted = res(ctx, std::move(vv));
                return emitted && *emitted == Result::Continue;
            });
            // The callback can carry an error, not merely an early-stop flag.
            TRY_EXPECTED(emitted);
            if (*emitted == Result::Stop)
                return Result::Stop;
            TRY_EXPECTED(unpacked);
        } else {
            anyval = true;
            auto r = res(ctx, std::move(v));
            TRY_EXPECTED(r);
            if (*r == Result::Stop)
                return Result::Stop;
        }
        return Result::Continue;
    }));
    TRY_EXPECTED(r);

    if (!anyval && *r != Result::Stop)
        r = res(ctx, Value::null());
    return r;
}

void UnpackExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto UnpackExpr::numChildren() const -> std::size_t
{
    return 1;
}

auto UnpackExpr::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, sub_);
}

auto UnpackExpr::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, sub_);
}

auto UnpackExpr::toString() const -> std::string
{
    return fmt::format("(... {})", sub_->toString());
}

UnaryWordOpExpr::UnaryWordOpExpr(std::string ident, ExprPtr left)
    : ident_(std::move(ident))
    , left_(std::move(left))
{}

auto UnaryWordOpExpr::type() const -> Type
{
    return Type::VALUE;
}

auto UnaryWordOpExpr::ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    return left_->eval(ctx, val, LambdaResultFn([this, &res](const Context& ctx, Value&& val) -> tl::expected<Result, Error> {
        if (val.isa(ValueType::Undef))
            return res(ctx, std::move(val));

        if (val.isa(ValueType::TransientObject)) {
            const auto& obj = val.as<ValueType::TransientObject>();
            auto v = obj.meta->unaryOp(ident_, obj);
            TRY_EXPECTED(v);
            return res(ctx, std::move(v.value()));
        }

        return tl::unexpected<Error>(Error::InvalidOperator,
                                     fmt::format("Invalid operator '{}' for value of type {}", ident_, valueType2String(val.type)));
    }));
}

void UnaryWordOpExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto UnaryWordOpExpr::numChildren() const -> std::size_t
{
    return 1;
}

auto UnaryWordOpExpr::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, left_);
}

auto UnaryWordOpExpr::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, left_);
}

auto UnaryWordOpExpr::toString() const -> std::string
{
    return fmt::format("({} {})", ident_, left_->toString());
}

BinaryWordOpExpr::BinaryWordOpExpr(std::string ident, ExprPtr left, ExprPtr right)
    : ident_(std::move(ident))
    , left_(std::move(left))
    , right_(std::move(right))
{}

auto BinaryWordOpExpr::type() const -> Type
{
    return Type::VALUE;
}

auto BinaryWordOpExpr::ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    return left_->eval(ctx, val, LambdaResultFn([this, &res, &val](const Context& ctx, const Value& lval) {
        return right_->eval(ctx, val, LambdaResultFn([this, &res, &lval](const Context& ctx, const Value& rval) -> tl::expected<Result, Error> {
            if (lval.isa(ValueType::Undef) || rval.isa(ValueType::Undef))
                return res(ctx, Value::undef());

            if (lval.isa(ValueType::TransientObject)) {
                const auto& obj = lval.as<ValueType::TransientObject>();
                auto v = obj.meta->binaryOp(ident_, obj, rval);
                TRY_EXPECTED(v);
                return res(ctx, std::move(v.value()));
            }

            if (rval.isa(ValueType::TransientObject)) {
                const auto& obj = rval.as<ValueType::TransientObject>();
                auto v = obj.meta->binaryOp(ident_, lval, obj);
                TRY_EXPECTED(v);
                return res(ctx, std::move(v.value()));
            }

            return tl::unexpected<Error>(Error::InvalidOperator,
                                         fmt::format("Invalid operator '{}' for values of type {} and {}",
                                                     ident_, valueType2String(lval.type), valueType2String(rval.type)));
        }));
    }));
}

void BinaryWordOpExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto BinaryWordOpExpr::numChildren() const -> std::size_t
{
    return 2;
}

auto BinaryWordOpExpr::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, left_, right_);
}

auto BinaryWordOpExpr::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, left_, right_);
}

auto BinaryWordOpExpr::toString() const -> std::string
{
    return fmt::format("({} {} {})", ident_, left_->toString(), right_->toString());
}

AndExpr::AndExpr(ExprPtr left, ExprPtr right)
    : left_(std::move(left))
    , right_(std::move(right))
{
    assert(left_.get());
    assert(right_.get());
}

auto AndExpr::type() const -> Type
{
    return Type::VALUE;
}

auto AndExpr::ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    /* Operator and behaves like in lua:
     * 'a and b' returns a if 'not a?' else b is returned */
    return left_->eval(ctx, val, LambdaResultFn([this, &res, &val](const Context& ctx, Value&& lval) -> tl::expected<Result, Error> {
        if (lval.isa(ValueType::Undef))
            return res(ctx, lval);

        auto v = UnaryOperatorDispatcher<OperatorBool>::dispatch(lval);
        TRY_EXPECTED(v);
        if (v->isa(ValueType::Bool))
            if (!v->template as<ValueType::Bool>())
                return res(ctx, std::move(lval));

        return right_->eval(ctx, val, LambdaResultFn([&res](const Context& ctx, Value&& rval) {
            return res(ctx, std::move(rval));
        }));
    }));
}

void AndExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto AndExpr::numChildren() const -> std::size_t
{
    return 2;
}

auto AndExpr::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, left_, right_);
}

auto AndExpr::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, left_, right_);
}

auto AndExpr::toString() const -> std::string
{
    return fmt::format("(and {} {})", left_->toString(), right_->toString());
}

OrExpr::OrExpr(ExprPtr left, ExprPtr right)
    : left_(std::move(left))
    , right_(std::move(right))
{
    assert(left_.get());
    assert(right_.get());
}

auto OrExpr::type() const -> Type
{
    return Type::VALUE;
}

auto OrExpr::ieval(Context ctx, const Value& val, const ResultFn& res) const -> tl::expected<Result, Error>
{
    /* Operator or behaves like in lua:
     * 'a or b' returns a if 'a?' else b is returned */
    return left_->eval(ctx, val, LambdaResultFn([this, &res, &val](Context ctx, Value&& lval) -> tl::expected<Result, Error> {
        if (lval.isa(ValueType::Undef))
            return res(ctx, lval);

        auto v = UnaryOperatorDispatcher<OperatorBool>::dispatch(lval);
        TRY_EXPECTED(v);
        if (v->isa(ValueType::Bool))
            if (v->template as<ValueType::Bool>())
                return res(ctx, std::move(lval));

        return right_->eval(ctx, val, LambdaResultFn([&](Context ctx, Value&& rval) {
            return res(ctx, std::move(rval));
        }));
    }));

}

void OrExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto OrExpr::numChildren() const -> std::size_t
{
    return 2;
}

auto OrExpr::childAt(std::size_t index) -> ExprPtr&
{
    return detail::childAtOrThrow(index, left_, right_);
}

auto OrExpr::childAt(std::size_t index) const -> const ExprPtr&
{
    return detail::childAtOrThrow(index, left_, right_);
}

auto OrExpr::toString() const -> std::string
{
    return fmt::format("(or {} {})", left_->toString(), right_->toString());
}

WildcardFieldExpr::WildcardFieldExpr(bool recurse, std::string name, SourceLocation location)
    : Expr(location)
    , name_(std::move(name))
    , recurse_(recurse)
{}

auto WildcardFieldExpr::buildObjectSchemaPlan(
    const Context& ctx,
    const SchemaType& schema,
    StringId fieldId) const -> SchemaPlan
{
    SchemaPlan plan;
    plan.kind = SchemaPlan::Kind::Object;
    plan.directField = false;

    std::size_t fieldCount = 0;
    bool unknownNames = false;
    const auto canonical = schema.canonicalField(fieldId);
    schema.forEachField([&](SchemaField const& occurrence) {
        auto field = occurrence.nameId();
        auto children = occurrence.types();
        ++fieldCount;
        if (field == canonical)
            plan.directField = true;
        // Context members are addressable explicitly, but are absent from the
        // runtime child's enumerated stream (for example an OverlayNode).
        if (schema.fieldRole(field) == SchemaType::FieldRole::Context)
            return;
        const auto descendsToTarget = children.empty() ||
            std::ranges::any_of(children, [&schema, fieldId](auto id) {
                auto child = schema.pool()->schemaType(id);
                return !child || child.canHaveField(fieldId);
            });
        if (descendsToTarget) {
            auto name = schema.pool()->dictionary().resolve(field);
            auto runtimeField = name ? ctx.env->strings()->get(*name) : StringPool::Empty;
            if (runtimeField == StringPool::Empty && (!name || !name->empty()))
                unknownNames = true;
            field = runtimeField;
            plan.objectChildFields.push_back(field);
        }
    });

    std::ranges::sort(plan.objectChildFields);
    auto duplicates = std::ranges::unique(plan.objectChildFields);
    plan.objectChildFields.erase(duplicates.begin(), duplicates.end());

    const auto sparseChildPlan = plan.objectChildFields.size() * 2 < fieldCount;
    const auto skipsLargeDirectLookup = !plan.directField && fieldCount > 4;
    if (unknownNames || (!sparseChildPlan && !skipsLargeDirectLookup)) {
        plan.kind = SchemaPlan::Kind::Unknown;
        plan.directField = true;
        plan.objectChildFields.clear();
    }

    return plan;
}

auto WildcardFieldExpr::buildSchemaPlan(const Context& ctx, const SchemaType& schema, StringId fieldId)
    const -> SchemaPlan
{
    SchemaPlan plan;
    plan.canHaveField = schema.canHaveField(fieldId);
    if (!plan.canHaveField) {
        plan.directField = false;
        return plan;
    }

    // Alternatives and open objects cannot be reduced to one exhaustive field list.
    if (schema.composition() != SchemaType::Composition::None || schema.open())
        return plan;
    if (schema.hasAffinity(ValueType::Object) && !schema.hasAffinity(ValueType::Array))
        return buildObjectSchemaPlan(ctx, schema, fieldId);
    if (schema.hasAffinity(ValueType::Array) && !schema.hasAffinity(ValueType::Object)) {
        plan.kind = SchemaPlan::Kind::Array;
        // Named array lookups are terminals too, including Context edges. Only
        // elements are traversed below; lookup-only children must not be descended.
        plan.directField = false;
        const auto canonical = schema.canonicalField(fieldId);
        schema.forEachField([&](SchemaField const& field) {
            plan.directField |= field.nameId() == canonical;
        });
    }

    return plan;
}

auto WildcardFieldExpr::schemaPlan(Context const& ctx, SchemaType const& schema) const -> SchemaPlan const*
{
    if (!ctx.runtime)
        return nullptr;
    return ctx.runtime->wildcardSchemaPlan(id(), schema, [this, &ctx, &schema] {
        auto field = ctx.runtime->schemaFieldId(id(), name_, schema);
        return buildSchemaPlan(ctx, schema, field);
    });
}

auto WildcardFieldExpr::type() const -> Type
{
    return Type::PATH;
}

/** Traverse one wildcard evaluation with compile-time optional graph ancestry. */
template <bool TrackCycles>
struct WildcardFieldExpr::Traversal
{
    Context& ctx;
    ResultFn& res;
    const WildcardFieldExpr& expr;
    StringId field;
    Diagnostics::FieldExprData* diag;
    size_t maxDepth = 0; // 0 = recurse inf.
    bool pruneRoot = true;

    struct SchemaDecision {
        bool canHaveField = true;
        const SchemaPlan* plan = nullptr;
    };

    [[no_unique_address]] std::conditional_t<TrackCycles, GraphTraversalFrame const*, std::monostate> ancestry{};

    [[nodiscard]] auto iterate(ModelNode const& val, size_t depth) noexcept -> tl::expected<Result, Error>
    {
        // Even a suppressed back-edge consumes cooperative work and observes cancellation.
        if (ctx.evaluation && !ctx.step(depth))
            return Result::Stop;
        if constexpr (TrackCycles)
        {
            GraphTraversalFrame frame(ancestry, val);
            if (!frame)
                return Result::Continue;
            return visit(val, depth);
        }
        else
            return visit(val, depth);
    }

    [[nodiscard]] auto visit(ModelNode const& val, size_t depth) noexcept -> tl::expected<Result, Error>
    {
        if (maxDepth > 0 && depth > maxDepth) {
            return Result::Continue;
        }

        if (field == StringPool::StaticStringIds::Empty)
            return Result::Continue;

        const auto valType = val.type();
        if (valType == ValueType::Null) [[unlikely]]
            return Result::Continue;

        const auto schemaDecision = decideBySchema(val, depth);
        if (!schemaDecision.canHaveField)
            return Result::Continue;

        if (diag)
            diag->evaluations++;

        const auto plan = matchingPlan(schemaDecision.plan, valType);
        auto directResult = emitDirectField(val, plan, depth);
        TRY_EXPECTED(directResult);
        if (*directResult == Result::Stop)
            return Result::Stop;

        // Once the requested non-recursive depth has been processed, avoid
        // descending just to let the next call reject the child by depth.
        if (maxDepth > 0 && depth >= maxDepth)
            return Result::Continue;

        if (plan && plan->kind == SchemaPlan::Kind::Object) {
            return iterateObjectFields(val, *plan, depth);
        }

        return iterateAllChildren(val, depth);
    }

    [[nodiscard]] auto decideBySchema(ModelNode const& val, size_t depth) const noexcept -> SchemaDecision
    {
        if (!(depth > 0 || pruneRoot))
            return {};

        auto schema = val.schemaType();
        if (!schema && val.schema())
            if (auto root = ctx.env->schema())
                schema = root.pool()->schemaType(val.schema());
        if (!schema)
            return {};
        if (ctx.env->enableWildcardFieldPlans)
            if (auto plan = expr.schemaPlan(ctx, schema))
                return {plan->canHaveField, plan};

        // Basic pruning shares the same canonical graph and dictionary cache,
        // but continues with generic child enumeration instead of a field plan.
        auto schemaField = ctx.runtime ? ctx.runtime->schemaFieldId(expr.id(), expr.name_, schema)
            : schema.pool()->dictionary().get(expr.name_);
        if (schema.canHaveField(schemaField))
            return {};

        return {false, nullptr};
    }

    [[nodiscard]] static auto matchingPlan(const SchemaPlan* plan, ValueType valType) noexcept -> const SchemaPlan*
    {
        if (!plan)
            return nullptr;

        if (plan->kind == SchemaPlan::Kind::Object && valType == ValueType::Object)
            return plan;

        if (plan->kind == SchemaPlan::Kind::Array && valType == ValueType::Array)
            return plan;

        return nullptr;
    }

    [[nodiscard]] auto emitDirectField(ModelNode const& val,
                                       const SchemaPlan* plan,
                                       size_t depth) noexcept -> tl::expected<Result, Error>
    {
        const auto directFieldPossible = !plan || plan->directField;
        if (!directFieldPossible || (maxDepth > 0 && depth == 0))
            return Result::Continue;

        return visitQueryField(val, field, [&](ModelNode const& child) {
            return res(ctx, ctx.runtime ? ctx.runtime->fieldValue(expr.id(), expr.name_, val, child)
                                        : Value::field(val, child, field));
        }, nullptr, diag);
    }

    [[nodiscard]] auto iterateObjectFields(ModelNode const& val,
                                           const SchemaPlan& plan,
                                           size_t depth) noexcept -> tl::expected<Result, Error>
    {
        if (plan.objectChildFields.empty())
            return Result::Continue;

        // For dense plans the normal iterator is cheaper because it resolves
        // each child once and lets that child's schema reject irrelevant paths.
        if (plan.objectChildFields.size() * 2 >= val.size())
            return iterateAllChildren(val, depth);

        tl::expected<Result, Error> finalResult = Result::Continue;
        for (auto i = 0u; i < val.size(); ++i) {
            if (ctx.evaluation && !ctx.step(depth))
                return Result::Stop;
            if (!std::ranges::binary_search(plan.objectChildFields, val.keyAt(i)))
                continue;

            auto child = val.at(i);
            if (!child)
                continue;

            auto subResult = iterate(*child, depth + 1);
            if (!subResult)
                return subResult;

            if (*subResult == Result::Stop)
                return Result::Stop;
        }

        return finalResult;
    }

    [[nodiscard]] auto iterateAllChildren(ModelNode const& val, size_t depth) noexcept -> tl::expected<Result, Error>
    {
        tl::expected<Result, Error> finalResult = Result::Continue;
        val.iterate(ModelNode::IterLambda([&, this](const auto& subNode) {
            auto subResult = iterate(subNode, depth + 1);
            if (!subResult) {
                finalResult = std::move(subResult);
                return false;
            }

            if (*subResult == Result::Stop) {
                finalResult = Result::Stop;
                return false;
            }

            return true;
        }));

        return finalResult;
    }
};

auto WildcardFieldExpr::ieval(Context ctx, const Value& val, const ResultFn& ores) const -> tl::expected<Result, Error>
{
    if (ctx.phase == Context::Phase::Compilation)
        return ores(ctx, Value::undef());

    CountedResultFn<const ResultFn&> res(ores, ctx);

    Diagnostics::FieldExprData* diag = nullptr;
    if (ctx.diag)
        diag = &ctx.diag->get<Diagnostics::FieldExprData>(*this);

    if (diag) {
        diag->location = sourceLocation();
        if (diag->name.empty())
            diag->name = name_;
    }

    // An unknown dictionary name cannot match a runtime field. finish() still
    // supplies the usual null result for this successful empty traversal.
    const auto nameId = ctx.runtime ?
        ctx.runtime->fieldId(id(), name_) :
        ctx.env->strings()->get(name_);
    if (!nameId) {
        if (diag)
            diag->evaluations++;
        return res.finish();
    }

    tl::expected<Result, Error> r = Result::Continue;
    if (auto node = val.nodePtr())
    {
        auto owner = (*node)->borrowedModel();
        r = recurse_ && owner && owner->supportsRecursiveCycles()
            ? Traversal<true>{ctx, res, *this, nameId, diag, 0, true}.iterate(**node, 0)
            : Traversal<false>{ctx, res, *this, nameId, diag, recurse_ ? 0ul : 1ul, recurse_}
                  .iterate(**node, 0);
    }
    return res.finish(std::move(r));
}

void WildcardFieldExpr::accept(ExprVisitor& v) const
{
    v.visit(*this);
}

auto WildcardFieldExpr::toString() const -> std::string
{
    return fmt::format("{}.{}", recurse_ ? "**" : "*", name_);
}

}
