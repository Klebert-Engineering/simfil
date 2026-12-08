#include "simfil/value.h"
#include "simfil/token.h"
#include "simfil/model/model.h"
#include "simfil/model/schema-pool.h"
#include <fmt/format.h>
#include <cmath>
#include <limits>

namespace simfil
{

auto impl::ValueToString::operator()(const Bitmask& value) const -> std::string
{
    return fmt::format("0x{:016x}", value.bits);
}

#if defined(SIMFIL_WITH_MODEL_JSON)
auto Bitmask::toJson() const -> nlohmann::json
{
    if (!type || !type.isBitmask() || !type.bitWidth() || type.bitWidth() > 64 ||
        (type.bitWidth() < 64 && (bits >> type.bitWidth())))
        throw std::invalid_argument("Cannot serialize a bitmask without a valid schema type");
    if (type.pool()->identity().empty())
        throw std::invalid_argument("Cannot serialize a bitmask with an anonymous schema pool");
    return {{"_bitmask", true}, {"bits", fmt::format("0x{:016x}", bits)},
            {"schema", type.pool()->identity()}, {"typeId", type.id()}};
}
#endif

auto Value::schemaType() const -> SchemaType
{
    if (auto scalar = std::get_if<TypedScalar>(&value))
        return scalar->type;
    if (auto mask = std::get_if<Bitmask>(&value))
        return mask->type;
    if (auto source = node())
        return source->schemaType();
    return {};
}

auto Value::toModelNode(ModelConstPtr const& owner, uint32_t scalarIndex) const -> ModelNode::Ptr
{
    if (auto existing = nodePtr())
        return *existing;
    if (!owner)
        throw std::invalid_argument("A scalar or undefined node needs an owning model");
    if (type == ValueType::Undef)
        return ModelNode::Ptr::make(owner, ModelNodeAddress{Model::Undefined});
    if (!ModelNodeAddress::checkIndex(scalarIndex))
        throw std::out_of_range("Scalar index exceeds the model node address range");

    auto payload = getScalar();
    if (auto borrowed = std::get_if<std::string_view>(&payload))
        payload = std::string(*borrowed);
    return ModelNode::Ptr::make(owner, ModelNodeAddress{Model::Scalar, scalarIndex}, std::move(payload));
}

auto Value::queryLiteral() const -> tl::expected<std::string, Error>
{
    if (schemaType())
        return tl::unexpected<Error>(Error::InvalidType, "A query literal cannot retain a model schema type");
    switch (type) {
    case ValueType::Null: return "null"s;
    case ValueType::Bool: return as<ValueType::Bool>() ? "true"s : "false"s;
    case ValueType::Int: {
        auto n = as<ValueType::Int>();
        if (n == std::numeric_limits<int64_t>::min())
            return "(-9223372036854775807 - 1)"s;
        return n < 0 ? fmt::format("({})", n) : fmt::format("{}", n);
    }
    case ValueType::Float: {
        auto n = as<ValueType::Float>();
        if (!std::isfinite(n))
            return tl::unexpected<Error>(Error::InvalidType, "A query literal requires a finite number");
        auto str = fmt::format("{}", n);
        if (str.find_first_of(".eE") == std::string::npos)
            str += ".0";
        return std::signbit(n) ? "(" + str + ")" : str;
    }
    case ValueType::String: return quoteStringLiteral(stringView());
    case ValueType::Bytes: return as<ValueType::Bytes>().toLiteral();
    default: return tl::unexpected<Error>(Error::InvalidType, "This value has no SIMFIL source literal");
    }
}

auto Value::withSchemaType(SchemaType typeRef) const -> Value
{
    // Flags are intrinsically typed, so annotation cannot change their interpretation.
    if (type == ValueType::Bitmask) {
        if (typeRef && typeRef != as<ValueType::Bitmask>().type)
            throw std::invalid_argument("Cannot rebind a bitmask to a different type");
        return *this;
    }
    if (!typeRef || type == ValueType::Null || type == ValueType::Undef ||
        type == ValueType::Object || type == ValueType::Array || type == ValueType::TransientObject)
        return *this;
    return fromScalar(getScalar(), std::move(typeRef));
}

auto Value::namedValue(std::string_view name) const -> tl::expected<Value, Error>
{
    auto typeRef = schemaType();
    if (!typeRef)
        return tl::unexpected(Error{Error::InvalidOperands, "Symbol requires an exact scalar type: " + std::string(name)});
    auto named = typeRef.namedValue(name);
    if (!named)
        return tl::unexpected(Error{Error::InvalidOperands, "Unknown symbol in scalar type: " + std::string(name)});
    return std::visit([&](auto raw) -> tl::expected<Value, Error> {
        using T = decltype(raw);
        if constexpr (std::is_same_v<T, std::uint64_t> || std::is_same_v<T, std::int64_t>) {
            if (named->role == SchemaType::NamedValue::Role::Flag) {
                if constexpr (std::is_same_v<T, std::int64_t>)
                    if (raw < 0)
                        return tl::unexpected(Error{Error::InvalidOperands, "Negative flag declaration"});
                if (!typeRef.isBitmask() || !typeRef.bitWidth() || typeRef.bitWidth() > 64 ||
                    (typeRef.bitWidth() < 64 && (std::uint64_t(raw) >> typeRef.bitWidth())))
                    return tl::unexpected(Error{Error::InvalidOperands, "Flag exceeds its type encoding"});
                return Value::make(Bitmask{std::uint64_t(raw), typeRef});
            }
            if constexpr (std::is_same_v<T, std::uint64_t>)
                if (raw > std::uint64_t(std::numeric_limits<std::int64_t>::max()))
                    return tl::unexpected(Error{Error::InvalidOperands, "Unsigned symbol exceeds signed scalar representation"});
            return Value::make(std::int64_t(raw));
        }
        else if constexpr (std::is_same_v<T, std::string_view>)
            return Value::make(std::string(raw));
        else
            return Value::make(raw);
    }, named->value);
}

auto Value::fieldType(ModelNode const& parent, StringId field) -> SchemaType
{
    auto parentType = parent.schemaType();
    if (parentType) {
        auto owner = parent.owningModel();
        auto name = owner ? owner->lookupStringId(field) : std::nullopt;
        if (name) {
            auto id = parentType.pool()->dictionary().get(*name);
            // Missing names must not alias a declared empty field.
            if (id != StringPool::Empty || name->empty())
                return parentType.fieldType(id);
        }
    }
    return {};
}

auto Value::at(ModelNode const& parent, ModelNode const& child, std::int64_t index) -> Value
{
    // Object indexes have actual keys; avoid scalarizing the child twice.
    if (parent.type() == ValueType::Object)
        return field(parent, child, parent.keyAt(index));
    return field(child, [&]() -> SchemaType {
        auto parentType = parent.schemaType();
        return parentType.itemType();
    });
}

auto TypeFlags::types() const -> std::vector<ValueType>
{
    std::vector<ValueType> result;
    for (uint32_t bit = 0; bit < flags.size(); ++bit)
        if (flags.test(bit))
            result.push_back(static_cast<ValueType>(bit));

    return result;
}

auto TypeFlags::typeNames() const -> std::vector<std::string_view>
{
    auto values = types();

    std::vector<std::string_view> names;
    names.resize(values.size());
    std::transform(values.begin(), values.end(), names.begin(), [](auto value) {
        return valueType2String(value);
    });

    return names;
}

}
