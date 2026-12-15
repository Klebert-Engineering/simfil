#include "simfil/simfil.h"
#include "simfil/model/model.h"
#include <catch2/catch_test_macros.hpp>
#include <catch2/benchmark/catch_benchmark.hpp>
#include <vector>
#include <cstdint>

#if __has_include(<valgrind/callgrind.h>)
#    include <valgrind/callgrind.h>
#else
#    define RUNNING_ON_VALGRIND false
#    define CALLGRIND_START_INSTRUMENTATION (void)0
#    define CALLGRIND_STOP_INSTRUMENTATION (void)0
#endif


using namespace simfil;
using FieldList = std::vector<std::pair<std::string,
                                        ModelNode::Ptr>>;

/* Generate array with `gen` items. */
template <class _Gen>
static auto generate_array(ModelPoolPtr& model, _Gen&& gen) -> ModelNode::Ptr
{
    auto values = gen(model);
    auto arr = model->newArray(values.size());
    for (ModelNode::Ptr&& value : std::move(values)) {
        arr->append(value);
    }
    return arr;
}

/* Generate array of `gen` with `n` items. */
template <class _Gen>
static auto generate_n(ModelPoolPtr& model, std::size_t n, _Gen&& gen) -> ModelNode::Ptr
{
    auto arr = model->newArray(n);
    for (auto i = 0u; i < n; ++i)
        arr->append(gen(model));
    return arr;
}

/* Generate object with <key, value> `gen` fields. */
template <class _Gen>
static auto generate_object(ModelPoolPtr& model, _Gen&& gen) -> ModelNode::Ptr
{
    auto fields = gen(model);
    auto obj = model->newObject(fields.size());
    for (auto&& [key, value] : fields) {
        obj->addField(key, value);
    }
    return obj;
}

/* Generate single value. */
template <class _Value>
static auto generate_value(ModelPoolPtr& model, _Value value) -> ModelNode::Ptr
{
    return model->newValue(value);
}

/* Generate random integer value. */
static auto rand_num(ModelPoolPtr& model) -> ModelNode::Ptr
{
    return generate_value<int64_t>(model, rand());
}

/* Generate object tree with depth `_Size`.
 * - Leaf nodes are set to random integer values
 * - Keys are "SUB_%d" with '%d' being the field index
 */
template <std::size_t _HeadSize, std::size_t... _Size>
static auto generate_sub_tree_n(ModelPoolPtr& m) -> ModelNode::Ptr
{
    if (_HeadSize <= 0) {
        return rand_num(m);
    }

    return generate_object(m, [&](auto& m) {
        FieldList fields;
        for (auto j = 0; j < _HeadSize; ++j) {
            fields.emplace_back(std::string("SUB_") + std::to_string(j),
                                generate_sub_tree_n<_Size..., 0>(m));
        }
        return fields;
    });
}

/* Generate `n` test model objects. */
static auto generate_model(std::size_t n)
{
    auto model = std::make_shared<simfil::ModelPool>();
    model->addRoot(generate_n(model, n, [&, i = 0u](auto& m) mutable {
        ++i;
        return generate_object(m, [&](auto& m) {
            FieldList fields;
            fields.emplace_back("id", generate_value<int64_t>(m, i));
            fields.emplace_back("type", rand_num(m));
            fields.emplace_back("value", rand_num(m));
            fields.emplace_back("properties", generate_sub_tree_n<5, 2, 1, 1, 3>(m));
            fields.emplace_back("numbers",
                                ::generate_n(m, 50, [](auto& m)
                                {
                                    return rand_num(m);
                                }));
            return fields;
        });
    }));
    return model;
}

static auto result(const ModelPoolPtr& model, std::string_view query)
{
    Environment env(model->strings());
    auto ast = compile(env, query, false);
    if (!ast)
        INFO(ast.error().message);
    REQUIRE(ast.has_value());
    INFO("AST: " << (*ast)->expr().toString());

    auto root = model->root(0);
    REQUIRE(root);
    return eval(env, **ast, **root, nullptr);
}

static auto joined_result(const ModelPoolPtr& model, std::string_view query)
{
    auto res = result(model, query).value();

    std::string vals;
    for (const auto& vv : res) {
        if (!vals.empty())
            vals.push_back('|');
        vals += vv.toString();
    }
    return vals;
}

TEST_CASE("Ordinary object and array field access", "[.perf.field-access]")
{
    if (RUNNING_ON_VALGRIND)
        SKIP("Skipping benchmarks when running under valgrind");
    auto model = std::make_shared<ModelPool>();
    constexpr int64_t rows = 2048;
    auto root = model->newArray(rows);
    for (int64_t i = 0; i < rows; ++i) {
        auto object = model->newObject(3);
        auto values = model->newArray(1);
        values->append(i);
        REQUIRE(object->addField("values", values));
        REQUIRE(object->addField("reading", i));
        REQUIRE(object->addField("key", "reading"));
        root->append(object);
    }

    Environment env(model->strings());
    // Measure evaluation, not compilation. The last query uses only positional
    // access: column zero of each object is an array containing the same value.
    for (auto query : {"count(*.(reading >= 0))", "count(*.(_[key] >= 0))",
                       "count(*.values[0] >= 0)", "count(*.reading >= 0)",
                       "count(**.reading >= 0)", "count(*.(_[0][0] >= 0))"}) {
        auto ast = compile(env, query, false);
        REQUIRE(ast);
        BoundExpression bound(SharedAST(std::move(*ast)), env);
        auto result = bound.eval(*root);
        REQUIRE(result);
        REQUIRE(result->size() == 1);
        REQUIRE(result->front().as<ValueType::Int>() == rows);
        BENCHMARK(query) { return bound.eval(*root); };
    }
}

TEST_CASE("Big model query performance", "[perf.big-model-benchmark]") {
    if (RUNNING_ON_VALGRIND) {  // NOLINT
        SKIP("Skipping benchmarks when running under valgrind");
    }

    const auto model = generate_model(1000);

    BENCHMARK("Query typeof Recursive") {
        return result(model, "count(typeof ** == 'notatype')");
    };

    BENCHMARK("Query field id Recursive") {
        return result(model, "count(**.id == 25)");
    };

    BENCHMARK("Query field id") {
        return result(model, "count(*.id == 25)");
    };

    BENCHMARK("Query field keys recursive") {
        return result(model, "count(keys(**))");
    };
}

#define REQUIRE_RESULT(query, result) \
    REQUIRE(joined_result(model, query) == (result))

TEST_CASE("Big model queries", "[perf.big-model-queries]") {
    const auto model = generate_model(1000);

    CALLGRIND_START_INSTRUMENTATION;
    REQUIRE_RESULT("count(typeof ** == 'notatype')", "0");
    REQUIRE_RESULT("count(**.id == 250)", "1");
    REQUIRE_RESULT("count(*.id == 250)", "1");
    CALLGRIND_STOP_INSTRUMENTATION;
}

TEST_CASE("Slow Compile Time Query", "[perf.slow-compile-time-query]") {
    if (RUNNING_ON_VALGRIND) {
        SKIP("Skipping benchmarks when running under valgrind");
    }

    const auto model = generate_model(1);

    BENCHMARK("Find Primes") {
        auto value = result(model, "count(range(1,1000)...{count((_ % range(1,_)...) == 0) == 2})");
        REQUIRE(value);
        REQUIRE(value->front().template as<ValueType::Int>() == 168);
        return value;
    };
}
