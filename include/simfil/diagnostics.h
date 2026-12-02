// Copyright (c) Navigation Data Standard e.V. - See "LICENSE" file.

#pragma once

#include "simfil/sourcelocation.h"
#include "simfil/value.h"
#include "simfil/error.h"
#include "simfil/expression.h"

#include <limits>
#include <tl/expected.hpp>
#include <optional>
#include <vector>
#include <string>
#include <cstdlib>

namespace simfil
{

class AST;
struct Environment;
struct ModelNode;

/**
 * Query diagnostics.
 *
 * Field-hit and comparison counters for one AST. Use a separate instance per
 * concurrent evaluation, then append results whose indices came from that AST.
 * Counter updates through get() are unsynchronized; append/read/write lock storage.
 */
class Diagnostics
{
    static constexpr std::uint32_t InvalidIndex = std::numeric_limits<std::uint32_t>::max();
public:
    struct FieldExprData
    {
        SourceLocation location;
        /** Successful lookups, not emitted values: a multi-valued field still hits once per parent. */
        std::uint32_t hits = 0;
        std::uint32_t evaluations = 0;
        std::string name;
    };


    struct ComparisonExprData
    {
        SourceLocation location;
        TypeFlags leftTypes;
        TypeFlags rightTypes;
        std::uint32_t evaluations = 0u;
        std::uint32_t falseResults = 0u;
        std::uint32_t trueResults = 0u;
    };

    struct Message
    {
        /* User message */
        std::string message;

        /* Location the message refers to */
        SourceLocation location;

        /* Optional query string that applies this fix */
        std::optional<std::string> fix;
    };

    Diagnostics();
    Diagnostics(Diagnostics&&) noexcept;
    ~Diagnostics();

    /**
     * Get mutable counters for an expression of the corresponding diagnostics type.
     * Prepare indices first when instances will later be merged; this access may
     * allocate and does not lock against another writer.
     */
    template <class DiagnosticsDataType>
    auto get(const Expr& expr) -> DiagnosticsDataType&;

    /**
     * Merge counters from the same AST/index layout. The source remains unchanged;
     * appending an instance to itself does nothing.
     */
    Diagnostics& append(const Diagnostics& other);

    /**
     * Serialize/deserialize diagnostics data to/from binary streams using bitsery.
     */
    auto write(std::ostream& stream) const -> tl::expected<void, Error>;
    auto read(std::istream& stream) -> tl::expected<void, Error>;

    /**
     * Assign stable per-kind storage indices before evaluating the AST. Preparing
     * the same AST in each worker allows counters to be merged by array position.
     */
    auto prepareIndices(const Expr& ast) -> void;

    /** ExprId to diagnostics data index mapping. */
    std::vector<std::uint32_t> exprIndex_;

    /** FieldExpr diagnostics data. */
    std::vector<FieldExprData> fieldData_;

    /** ComparisonExpr diagnostics data. */
    std::vector<ComparisonExprData> comparisonData_;

private:
    friend auto diagnostics(const Diagnostics& diag) -> tl::expected<std::vector<Message>, Error>;

    /**
     * Explain observed missing fields and comparisons whose operand types do not overlap.
     */
    auto buildMessages() const -> std::vector<Message>;

    mutable std::mutex mtx_;
};

namespace detail
{

template <class T>
struct DiagnosticsStorage;

template <>
struct DiagnosticsStorage<Diagnostics::FieldExprData>
{
    static auto get(Diagnostics& diag)
    {
        return &diag.fieldData_;
    }
};

template <>
struct DiagnosticsStorage<Diagnostics::ComparisonExprData>
{
    static auto get(Diagnostics& diag)
    {
        return &diag.comparisonData_;
    }
};

}

/**
 * Get typed diagnostics data for a single Expr.
 */
template <class DiagnosticsDataType>
auto Diagnostics::get(const Expr& expr) -> DiagnosticsDataType&
{
    auto* data = detail::DiagnosticsStorage<DiagnosticsDataType>::get(*this);

    const auto id = expr.id();
    if (exprIndex_.size() <= id) [[unlikely]] {
        exprIndex_.resize(id + 1u, Diagnostics::InvalidIndex);
        exprIndex_[id] = data->size();
    }

    auto index = exprIndex_[id];
    if (index == Diagnostics::InvalidIndex) {
        exprIndex_[id] = data->size();
        index = exprIndex_[id];
    }

    if (data->size() <= index) {
        data->resize(index + 1u);
    }

    return (*data)[index];
}

}
