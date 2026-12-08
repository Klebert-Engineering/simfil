#include "simfil/model/schema-pool.h"
#include "simfil/overlay.h"
#include "simfil/simfil.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace simfil;

/** One object column exposes its stored array as a sequence only for named lookup. */
class ReadingPool final : public ModelPool
{
public:
    using ModelPool::resolve;
    StringId const reading = strings()->emplace("reading").value();
    [[nodiscard]] unsigned visits() const { return visits_; }
    void resetVisits() { visits_ = 0; }

    auto resolve(ModelNode const& node, ResolveFn const& cb) const -> tl::expected<void, Error> override
    {
        if (node.addr().column() != FirstCustomColumnId)
            return ModelPool::resolve(node, cb);
        cb(*model_ptr<Row>::make(shared_from_this(), node.addr()));
        return {};
    }

private:
    mutable unsigned visits_ = 0;

    class Row final : public Object
    {
    public:
        using Object::Object;

        bool iterateField(StringId const& field, IterCallback const& cb) const override
        {
            auto const& pool = static_cast<ReadingPool const&>(model());
            if (field != pool.reading)
                return Object::iterateField(field, cb);
            auto values = get(field);
            if (!values)
                return true;
            return values->iterate(IterLambda([&pool, &cb](ModelNode const& value) {
                ++pool.visits_;
                return cb(value);
            }));
        }
    };
};

/** Compile a value-producing query so the test observes the actual ordered result sequence. */
auto evaluate(Environment& env, ModelNode const& root, std::string_view query, Diagnostics* diag = nullptr)
    -> std::vector<Value>
{
    CAPTURE(query);
    auto ast = compile(env, query, false);
    REQUIRE(ast);
    auto result = eval(env, **ast, root, diag);
    REQUIRE(result);
    return std::move(*result);
}

TEST_CASE("Virtual named fields yield ordered results without changing structural access", "[model.field-stream]")
{
    auto pool = std::make_shared<ReadingPool>();
    auto root = pool->newObject();
    auto storage = pool->newObject();
    auto row = pool->resolve(ModelNodeAddress{ModelPool::FirstCustomColumnId, storage->addr().index()});
    auto readings = pool->newArray();
    REQUIRE(storage->addField("reading", readings));
    REQUIRE(root->addField("row", row));
    REQUIRE(root->addField("key", "reading"));
    Environment env(pool->strings());

    SECTION("No emitted child has the ordinary missing-field result, not a numeric zero")
    {
        for (auto query : {"row.reading", "row[key]", "row['unknown']", "*.reading", "**.reading"}) {
            CAPTURE(query);
            auto values = evaluate(env, *root, query);
            REQUIRE(values.size() == 1);
            CHECK(values.front().isa(ValueType::Null));
        }
        CHECK(pool->visits() == 0);
        CHECK(env.warnings.empty());
        auto invalid = evaluate(env, *root, "row[true]");
        REQUIRE(invalid.size() == 1);
        CHECK(invalid.front().isa(ValueType::Null));
        REQUIRE(env.warnings.size() == 1);
        CHECK(env.warnings.front().first == "Invalid subscript index type bool");
    }

    auto graph = std::make_shared<SchemaPool>();
    auto inherited = graph->newScalarType(SchemaType::Kind::Float);
    auto explicitType = graph->newScalarType(SchemaType::Kind::Float);
    REQUIRE(inherited.id() != explicitType.id());
    auto rowType = graph->newObjectType();
    rowType.addField("reading", inherited);
    auto rootType = graph->newObjectType();
    rootType.addField("row", rowType);
    rootType.addField("key", graph->newScalarType(SchemaType::Kind::String));
    // A sparse recursive plan can descend only through row; the unplanned traversal also visits the other children.
    rootType.addField("noise", inherited);
    REQUIRE(root->addField("noise", 1.0));
    graph->finalize("field-stream-test");
    pool->setSchemaPool(graph);
    REQUIRE(root->setSchema(rootType.id()));
    REQUIRE(storage->setSchema(rowType.id()));
    readings->append(0.02);
    readings->append(pool->newTypedValue(0.0, explicitType));
    readings->append(0.02);

    SECTION("Static, dynamic, child and recursive field lookup agree on values and exact types")
    {
        for (bool plans : {false, true}) {
            env.enableWildcardFieldPlans = plans;
            for (auto query : {"row.reading", "row[key]", "row['reading']", "*.reading", "**.reading"}) {
                CAPTURE(plans, query);
                pool->resetVisits();
                auto values = evaluate(env, *root, query);
                REQUIRE(values.size() == 3);
                for (auto const& value : values) {
                    REQUIRE(value.isa(ValueType::Float));
                    CHECK(value.schemaType().pool() == graph.get());
                }
                CHECK(values[0].as<ValueType::Float>() == 0.02);
                CHECK(values[1].as<ValueType::Float>() == 0.0);
                CHECK(values[2].as<ValueType::Float>() == 0.02);
                CHECK(values[0].schemaType().id() == inherited.id());
                CHECK(values[1].schemaType().id() == explicitType.id());
                CHECK(values[2].schemaType().id() == inherited.id());
                CHECK(pool->visits() == 3);
            }
        }
        auto count = evaluate(env, *root, "count(row.reading == 0.02)");
        REQUIRE(count.size() == 1);
        CHECK(count.front().as<ValueType::Int>() == 2);
    }

    SECTION("Structural and unqualified wildcard access see exactly the stored tree")
    {
        CHECK(row->get(pool->reading)->addr() == readings->addr());
        for (auto query : {"row[0]", "row.*"}) {
            auto values = evaluate(env, *root, query);
            REQUIRE(values.size() == 1);
            REQUIRE(values.front().isa(ValueType::Array));
            CHECK(values.front().node()->addr() == readings->addr());
        }
        auto tree = evaluate(env, *root, "row.**");
        REQUIRE(tree.size() == 5);
        CHECK(tree[0].isa(ValueType::Object));
        CHECK(tree[1].isa(ValueType::Array));
        CHECK(tree[2].as<ValueType::Float>() == 0.02);
        CHECK(tree[3].as<ValueType::Float>() == 0.0);
        CHECK(tree[4].as<ValueType::Float>() == 0.02);
        CHECK(pool->visits() == 0);
    }

    SECTION("Ordinary objects keep first-match lookup and do not flatten arrays")
    {
        REQUIRE(storage->addField("reading", 7.0));
        REQUIRE(root->addField("ordinary", storage));
        for (auto query : {"ordinary.reading", "ordinary[key]"}) {
            auto values = evaluate(env, *root, query);
            REQUIRE(values.size() == 1);
            REQUIRE(values.front().isa(ValueType::Array));
            CHECK(values.front().node()->addr() == readings->addr());
        }
        std::string const longName(64, 'x');
        REQUIRE(storage->addField(longName, 7.0));
        REQUIRE(root->addField("longKey", std::string_view(longName)));
        auto byLongKey = evaluate(env, *root, "ordinary[longKey]");
        REQUIRE(byLongKey.size() == 1);
        CHECK(byLongKey.front().as<ValueType::Float>() == 7.0);
        CHECK(pool->visits() == 0);
    }

    SECTION("Overrides shadow the whole stream; unshadowed fields pass through overlay handles")
    {
        auto overlay = model_ptr<OverlayNode>::make(Value::field(row));
        ModelNode::Ptr handle = overlay;
        auto values = evaluate(env, *handle, "reading");
        REQUIRE(values.size() == 3);
        CHECK(values[0].schemaType().id() == inherited.id());
        CHECK(values[1].schemaType().id() == explicitType.id());
        CHECK(pool->visits() == 3);
        for (auto replacement : {Value::make(0.0), Value::null(), Value::field(readings)}) {
            overlay->set(pool->reading, replacement);
            auto shadowed = evaluate(env, *handle, "reading");
            REQUIRE(shadowed.size() == 1);
            CHECK(shadowed.front().type == replacement.type);
        }
        overlay->set(pool->reading, Value::make(0.0).withSchemaType(explicitType));
        CHECK(overlay->get(pool->reading)->schemaType() == explicitType);
        CHECK(pool->visits() == 3);
    }

    SECTION("A callback stop, budget or error stops the field provider immediately")
    {
        for (auto query : {"row.reading", "row[key]", "*.reading", "**.reading"}) {
            CAPTURE(query);
            auto ast = compile(env, query, false);
            REQUIRE(ast);
            BoundExpression bound(SharedAST(std::move(*ast)), env);
            pool->resetVisits();
            auto stopped = bound.eval(*root, LambdaResultFn([](Context const&, Value const&) { return Result::Stop; }));
            REQUIRE(stopped);
            CHECK(stopped->reason == EvaluationSummary::Reason::ConsumerStopped);
            CHECK(pool->visits() == 1);
            pool->resetVisits();
            auto limited = bound.eval(*root, LambdaResultFn([](Context const&, Value const&) { return Result::Continue; }),
                                      EvaluationOptions{.maxResults = 2});
            REQUIRE(limited);
            CHECK(limited->reason == EvaluationSummary::Reason::ResultLimit);
            CHECK(pool->visits() == 2);
            pool->resetVisits();
            auto failed = bound.eval(*root, LambdaResultFn([](Context const&, Value const&) -> tl::expected<Result, Error> {
                return tl::unexpected<Error>(Error::InvalidArguments, "reading rejected");
            }));
            REQUIRE_FALSE(failed);
            CHECK(failed.error().message == "reading rejected");
            CHECK(pool->visits() == 1);
        }
    }

    SECTION("Comparisons see each visited reading; field hits count matched lookups")
    {
        for (std::string_view field : {"row.reading", "row[key]", "*.reading", "**.reading"}) {
            CAPTURE(field);
            Diagnostics diag;
            pool->resetVisits();
            auto values = evaluate(env, *root, "any(" + std::string(field) + " == 0)", &diag);
            REQUIRE(values.size() == 1);
            CHECK(values.front().as<ValueType::Bool>());
            CHECK(pool->visits() == 2);
            // A computed subscript diagnoses its key expression, not a fictitious static field.
            auto name = field == "row[key]" ? "key" : "reading";
            auto access = std::ranges::find(diag.fieldData_, name, &Diagnostics::FieldExprData::name);
            REQUIRE(access != diag.fieldData_.end());
            CHECK(access->hits == 1);
            REQUIRE(diag.comparisonData_.size() == 1);
            CHECK(diag.comparisonData_.front().trueResults == 1);
            CHECK(diag.comparisonData_.front().falseResults == 1);
        }
    }
}
} // namespace
