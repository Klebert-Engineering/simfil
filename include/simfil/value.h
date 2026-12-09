#pragma once

#include <variant>
#include <string>
#include <cstdint>
#include <cassert>
#include <bitset>
#include <type_traits>
#include <stdexcept>

#include "model/nodes.h"
#include "simfil/byte-array.h"
#include "transient.h"

namespace simfil
{

using namespace std::string_literals;

/**
 * Special type to represent undefined values.
 */
struct UndefinedType {};

/**
 * Special type to represent null values.
 */
struct NullType {};

namespace impl
{
struct ValueToString
{
    auto operator()(UndefinedType) const
    {
        return "undef"s;
    }

    auto operator()(NullType) const
    {
        return "null"s;
    }

    auto operator()(bool v) const
    {
        return v ? "true"s : "false"s;
    }

    auto operator()(int64_t v) const
    {
        return std::to_string(v);
    }

    auto operator()(double v) const
    {
        return std::to_string(v);
    }

    auto operator()(const std::string& v) const
    {
        return v;
    }

    auto operator()(const ByteArray& v) const
    {
        return v.toLiteral();
    }

    /** Render raw bits losslessly; symbolic labels are a separate schema-aware presentation. */
    auto operator()(const Bitmask& value) const -> std::string;

    auto operator()(const TransientObject&) const
    {
        return "<transient>"s;
    }

    auto operator()([[maybe_unused]] const ModelNode& node) const
    {
#if defined(SIMFIL_WITH_MODEL_JSON)
        return nlohmann::to_string(node.toJson());
#else
        return "<model>"s;
#endif
    }
};
}


/** Name a runtime category; the terminal enum sentinel is not a value type. */
inline auto valueType2String(ValueType t) -> const char*
{
    switch (t) {
    case ValueType::Undef:  return "undef";
    case ValueType::Null:   return "null";
    case ValueType::Bool:   return "bool";
    case ValueType::Int:    return "int";
    case ValueType::Float:  return "float";
    case ValueType::String: return "string";
    case ValueType::Bytes:  return "bytes";
    case ValueType::Bitmask: return "bitmask";
    case ValueType::TransientObject: return "transient";
    case ValueType::Object: return "object";
    case ValueType::Array:  return "array";
    case ValueType::LAST_: break;
    }
    assert(0 && "unreachable"); return "unknown"; // GCOVR_EXCL_LINE
}


/**
 * Bitset of ValueTypes
 */
struct TypeFlags
{
    std::bitset<static_cast<size_t>(static_cast<std::underlying_type_t<ValueType>>(ValueType::LAST_))> flags;

    auto test(ValueType type) const
    {
        return flags.test(static_cast<size_t>(static_cast<std::underlying_type_t<ValueType>>(type)));
    }

    auto test(TypeFlags other) const
    {
        return flags & other.flags;
    }

    auto set(ValueType type, bool value = true)
    {
        flags.set(static_cast<std::underlying_type_t<ValueType>>(type), value);
    }

    auto set(TypeFlags other)
    {
        flags |= other.flags;
    }

    auto types() const -> std::vector<ValueType>;
    auto typeNames() const -> std::vector<std::string_view>;
};

class Value;

template <class>
struct ValueType4CType;

template <>
struct ValueType4CType<std::monostate> {
    static constexpr ValueType Type = ValueType::Null;
};

template <>
struct ValueType4CType<bool> {
    static constexpr ValueType Type = ValueType::Bool;
};

template <>
struct ValueType4CType<int64_t> {
    static constexpr ValueType Type = ValueType::Int;
};

template <>
struct ValueType4CType<double> {
    static constexpr ValueType Type = ValueType::Float;
};

template <>
struct ValueType4CType<std::string> {
    static constexpr ValueType Type = ValueType::String;
};

template <>
struct ValueType4CType<std::string_view> {
    static constexpr ValueType Type = ValueType::String;
};

template <>
struct ValueType4CType<ByteArray> {
    static constexpr ValueType Type = ValueType::Bytes;
};

template <>
struct ValueType4CType<Bitmask> {
    static constexpr ValueType Type = ValueType::Bitmask;
};

template <>
struct ValueType4CType<TransientObject> {
    static constexpr ValueType Type = ValueType::TransientObject;
};

template <>
struct ValueType4CType<ModelNode> {
    static constexpr ValueType Type = ValueType::Object;
};

template <>
struct ValueType4CType<ModelNode::Ptr> {
    static constexpr ValueType Type = ValueType::Object;
};

template <ValueType>
struct ValueTypeInfo;

template <>
struct ValueTypeInfo<ValueType::Null> {
    using Type = void;
};

template <>
struct ValueTypeInfo<ValueType::Bool> {
    using Type = bool;
};

template <>
struct ValueTypeInfo<ValueType::Int> {
    using Type = int64_t;
};

template <>
struct ValueTypeInfo<ValueType::Float> {
    using Type = double;
};

template <>
struct ValueTypeInfo<ValueType::String> {
    using Type = std::string;
};

template <>
struct ValueTypeInfo<ValueType::Bytes> {
    using Type = ByteArray;
};

template <>
struct ValueTypeInfo<ValueType::Bitmask> {
    using Type = Bitmask;
};

template <>
struct ValueTypeInfo<ValueType::TransientObject> {
    using Type = TransientObject;
};

template <>
struct ValueTypeInfo<ValueType::Object> {
    using Type = ModelNode::Ptr;
};

template <>
struct ValueTypeInfo<ValueType::Array> {
    using Type = ModelNode::Ptr;
};

template <ValueType ArgType>
struct ValueAs
{
    template <class VariantType>
    static inline auto get(const VariantType& v) noexcept -> decltype(auto)
    {
        return std::get<typename ValueTypeInfo<ArgType>::Type>(v);
    }
};

template <>
struct ValueAs<ValueType::String>
{
    template <class VariantType>
    static auto get(const VariantType& v) -> std::string
    {
        if (auto str = std::get_if<std::string>(&v))
            return *str;
        if (auto str = std::get_if<std::string_view>(&v))
            return std::string(*str);
        return ""s;
    }
};

template <>
struct ValueAs<ValueType::Bytes>
{
    template <class VariantType>
    static inline auto get(const VariantType& v) noexcept -> decltype(auto)
    {
        return std::get<ByteArray>(v);
    }
};

template <>
struct ValueAs<ValueType::Object>
{
    template <class VariantType>
    static auto get(const VariantType& v) -> ModelNode::Ptr
    {
        if (auto nodePtr = std::get_if<ModelNode::Ptr>(&v))
            return *nodePtr;
        return {};
    }
};

template <>
struct ValueAs<ValueType::Array>
{
    template <class VariantType>
    static auto get(const VariantType& v) -> ModelNode::Ptr
    {
        if (auto nodePtr = std::get_if<ModelNode::Ptr>(&v))
            return *nodePtr;
        return {};
    }
};

/**
 * Query result payload with an explicit runtime category. Compound values retain
 * their model; typed primitives retain their schema. Plain string_view payloads
 * borrow external bytes, while field() copies scalar strings out of model storage.
 * Keep type and value consistent when using the low-level constructors.
 */
class Value
{
public:
    /**
     * A primitive payload with its exact schema; string payloads own their bytes.
     * Keep the annotation inside a variant alternative instead of adding a
     * separate schema member to every Value.
     */
    struct TypedScalar {
        ScalarValueType value;
        SchemaType type;

        TypedScalar() = default;

        /** Escaping scalar values retain the graph, preserving an existing local owner group. */
        TypedScalar(ScalarValueType value, SchemaType type)
            : value(std::move(value)), type(type.ownsPool() ? std::move(type) : type.retain())
        {
            if (auto text = std::get_if<std::string_view>(&this->value))
                this->value = std::string(*text);
        }
    };

    /** Return this value's exact retained type, including intrinsic mask identity. */
    auto schemaType() const -> SchemaType;

    /** Return a SIMFIL source literal for a plain scalar, retaining its type on reparse. */
    [[nodiscard]] auto queryLiteral() const -> tl::expected<std::string, Error>;

    /** Resolve a symbolic literal from this value's exact type, never from its raw numeric code. */
    auto namedValue(std::string_view name) const -> tl::expected<Value, Error>;

    /** Attach known primitive provenance; null/undefined never inherit a caller's type. */
    auto withSchemaType(SchemaType typeRef) const -> Value;

    /** Extract a child using the actual parent's schema field edge before scalarization. */
    static auto field(ModelNode const& parent, ModelNode const& child, StringId field) -> Value
    {
        return Value::field(child, [&] { return fieldType(parent, field); });
    }

    /** Extract a child, inferring a type only for primitives without intrinsic provenance. */
    template <class TypeFn>
    static auto field(ModelNode const& child, TypeFn&& typeRef) -> Value
    {
        const auto type = child.type();
        if (type == ValueType::Undef)
            return Value::undef();
        // Compound values already retain their model and its schema. No scalar
        // annotation or owning type lookup is needed while following paths.
        if (type == ValueType::Object || type == ValueType::Array)
            return {type, model_ptr<ModelNode>(child)};
        return scalarNode(child, std::forward<TypeFn>(typeRef));
    }

    /** Extract an indexed child; object indexes use their actual key, arrays use the element type. */
    static auto at(ModelNode const& parent, ModelNode const& child, std::int64_t index) -> Value;
    static auto t() -> Value
    {
        return {ValueType::Bool, true};
    }

    static auto f() -> Value
    {
        return {ValueType::Bool, false};
    }

    static auto null() -> Value
    {
        return {ValueType::Null};
    }

    static auto undef() -> Value
    {
        return {ValueType::Undef};
    }

    static auto model() -> Value
    {
        return {ValueType::Object};
    }

    /** Borrow text without copying; the caller keeps the backing bytes alive for every Value copy. */
    static auto strref(std::string_view sv) -> Value
    {
        return Value::make(sv);
    }

    template <class CType>
    static auto make(CType&& value) -> Value
    {
        return {ValueType4CType<std::decay_t<CType>>::Type, std::forward<CType>(value)};
    }

    static auto field(const ModelNode& node) -> Value
    {
        return field(node, [] { return SchemaType{}; });
    }

    static auto field(ModelNode&& node) -> Value
    {
        const auto type = node.type();
        if (type == ValueType::Undef)
            return Value::undef();
        if (type == ValueType::Object || type == ValueType::Array) {
            return {type, model_ptr<ModelNode>(std::move(node))};
        } else {
            return scalarNode(node, [] { return SchemaType{}; });
        }
    }

    template <class ModelNodeT>
    static auto field(const model_ptr<ModelNodeT>& node) -> Value
    {
        const auto type = node->type();
        if (type == ValueType::Undef)
            return Value::undef();
        if (type == ValueType::Object || type == ValueType::Array) {
            return {type, model_ptr<ModelNode>(node)};
        } else {
            return scalarNode(*node, [] { return SchemaType{}; });
        }
    }

    Value(ValueType type)  // NOLINT
        : type(type)
    {}

    template <class ArgType>
    Value(ValueType type, ArgType&& value)
        : type(type)
          , value(std::forward<ArgType>(value))
    {}


    Value(ScalarValueType&& value_)  // NOLINT
    {
        std::visit([this](auto&& v){
            type = ValueType4CType<std::decay_t<decltype(v)>>::Type;
            value = std::forward<decltype(v)>(v);
        }, value_);
    }

    Value(const Value&) = default;
    Value(Value&&) = default;
    Value& operator=(const Value&) = default;
    Value& operator=(Value&&) = default;

    [[nodiscard]] auto isa(ValueType test) const noexcept
    {
        return type == test;
    }
    
    [[nodiscard]] bool asBool() const noexcept {
        if (auto scalar = std::get_if<TypedScalar>(&value))
            return std::get<bool>(scalar->value);
        return std::get<bool>(value);
    }
    
    /** Access the known payload category; this is not a checked cast or query-language conversion. */
    template <ValueType ArgType>
    [[nodiscard]] auto as() const -> decltype(auto)
    {
        if constexpr (ArgType == ValueType::Bool || ArgType == ValueType::Int ||
                      ArgType == ValueType::Float || ArgType == ValueType::String ||
                      ArgType == ValueType::Bytes || ArgType == ValueType::Bitmask) {
            if (auto scalar = std::get_if<TypedScalar>(&value))
                return ValueAs<ArgType>::get(scalar->value);
        }
        return ValueAs<ArgType>::get(value);
    }

    [[nodiscard]] auto isBool(bool v) const noexcept
    {
        return type == ValueType::Bool && asBool() == v;
    }

    /** Visit the typed payload, preserving the undefined fallback for invalid tags. */
    template <class Visitor>
    [[nodiscard]] auto visit(Visitor fn) const
    {
        switch (type) {
        case ValueType::Undef:
            return fn(UndefinedType{});
        case ValueType::Null:
            return fn(NullType{});
        case ValueType::Bool:
            return fn(asBool());
        case ValueType::Int:
            return fn(this->template as<ValueType::Int>());
        case ValueType::Float:
            return fn(this->template as<ValueType::Float>());
        case ValueType::String:
            return fn(this->template as<ValueType::String>());
        case ValueType::Bytes:
            return fn(this->template as<ValueType::Bytes>());
        case ValueType::Bitmask:
            return fn(this->template as<ValueType::Bitmask>());
        case ValueType::TransientObject:
            return fn(this->template as<ValueType::TransientObject>());
        case ValueType::Object:
        case ValueType::Array:
            if (auto nodePtr = std::get_if<ModelNode::Ptr>(&value); nodePtr && *nodePtr) [[likely]]
                return fn(**nodePtr);
            else
                return fn(NullType{});
        // Name the sentinel explicitly so newly added runtime categories still warn.
        case ValueType::LAST_:
            break;
        }
        return fn(UndefinedType{});
    }

    [[nodiscard]] auto toString() const
    {
        if (isa(ValueType::TransientObject)) {
            const auto& obj = std::get<TransientObject>(value);
            if (obj.meta) {
                if (auto vv = obj.meta->unaryOp("string", obj); vv && vv->isa(ValueType::String))
                    return vv->template as<ValueType::String>();
                return "<"s + obj.meta->ident + ">"s;
            }
        }
        return visit(impl::ValueToString());
    }

    /** Copy a primitive payload without its ordinary schema annotation; compound/undefined values yield monostate. */
    [[nodiscard]] auto getScalar() const noexcept
    {
        struct {
            void operator() (std::monostate const& v) {result = v;}
            void operator() (bool const& v) {result = v;}
            void operator() (int64_t const& v) {result = v;}
            void operator() (double const& v) {result = v;}
            void operator() (std::string const& v) {result = v;}
            void operator() (std::string_view const& v) {result = v;}
            void operator() (ByteArray const& v) {result = v;}
            void operator() (Bitmask const& v) {result = v;}
            void operator() (TypedScalar const& v) {result = v.value;}
            void operator() (TransientObject const&) {}
            void operator() (ModelNode::Ptr const&) {}
            ScalarValueType result;
        } scalarVisitor;
        std::visit(scalarVisitor, value);
        return scalarVisitor.result;
    }

    std::string_view const* stringViewValue() noexcept
    {
        if (auto scalar = std::get_if<TypedScalar>(&value))
            return std::get_if<std::string_view>(&scalar->value);
        return std::get_if<std::string_view>(&value);
    }

    /** Borrow a string's bytes for bounded consumers without copying or discarding its schema. */
    auto stringView() const noexcept -> std::string_view
    {
        auto view = [](auto const& payload) -> std::string_view {
            if (auto string = std::get_if<std::string>(&payload))
                return *string;
            if (auto string = std::get_if<std::string_view>(&payload))
                return *string;
            return {};
        };
        if (auto scalar = std::get_if<TypedScalar>(&value))
            return view(scalar->value);
        return view(value);
    }

    ModelNode::Ptr const* nodePtr() const noexcept
    {
        return std::get_if<ModelNode::Ptr>(&value);
    }

    /**
     * Expose an evaluation result through the model's structural read API.
     * Objects and arrays retain their original node and owner. For a primitive,
     * the caller provides the owner and scalar index used to resolve its schema.
     * For example, an overlay uses the field's StringId to recover its annotation.
     * The node copies borrowed string bytes, so it can outlive the source text.
     * Undefined has its own node. Transient expression objects have no model
     * payload and use the same null representation as getScalar().
     */
    [[nodiscard]] auto toModelNode(ModelConstPtr const& owner, uint32_t scalarIndex) const -> ModelNode::Ptr;

    ModelNode const* node() const noexcept
    {
        if (auto ptr = nodePtr(); ptr)
            return &**ptr;
        return nullptr;
    }

    ValueType type;
    std::variant<
        std::monostate,
        bool,
        int64_t,
        double,
        std::string,
        std::string_view,
        ByteArray,
        Bitmask,
        TransientObject,
        ModelNode::Ptr,
        TypedScalar> value;

private:
    /** Construct a primitive once, retaining its type and any borrowed string bytes. */
    static auto fromScalar(ScalarValueType scalar, SchemaType typeRef) -> Value
    {
        if (auto view = std::get_if<std::string_view>(&scalar))
            scalar = std::string(*view);
        if (auto mask = std::get_if<Bitmask>(&scalar)) {
            if (typeRef && typeRef != mask->type)
                throw std::invalid_argument("Cannot rebind a bitmask to a different type");
            if (!mask->type.ownsPool())
                mask->type = mask->type.retain();
        }
        else if (typeRef && !std::holds_alternative<std::monostate>(scalar)) {
            auto type = std::visit([](auto const& raw) {
                return ValueType4CType<std::decay_t<decltype(raw)>>::Type;
            }, scalar);
            return {type, TypedScalar{std::move(scalar), std::move(typeRef)}};
        }
        return Value{std::move(scalar)};
    }

    /** Scalarize a known primitive without repeating its virtual type lookup. */
    template <class TypeFn>
    static auto scalarNode(ModelNode const& node, TypeFn&& inferType) -> Value
    {
        auto scalar = node.value();
        auto typeRef = node.schemaType();
        if (auto mask = std::get_if<Bitmask>(&scalar); mask && !typeRef)
            typeRef = mask->type;
        if (!typeRef && !std::holds_alternative<std::monostate>(scalar))
            typeRef = inferType();
        return fromScalar(std::move(scalar), std::move(typeRef));
    }

    /** Resolve a parent's declared field type without constructing an intermediate Value. */
    static auto fieldType(ModelNode const& parent, StringId field) -> SchemaType;
};

/** Read int/float payloads using a C++ cast; false means nonnumeric, not an out-of-range conversion. */
template <typename ResultT, typename ValueT>
auto getNumeric(const ValueT& v) -> std::pair<bool, ResultT>
{
    if constexpr (std::is_same_v<std::decay_t<ValueT>, Value>) {
        if (v.isa(ValueType::Int))
            return {true, (ResultT)v.template as<ValueType::Int>()};
        if (v.isa(ValueType::Float))
            return {true, (ResultT)v.template as<ValueType::Float>()};
    }
    else {
        if (std::holds_alternative<double>(v)) {
            return {true, (ResultT)std::get<double>(v)};
        }
        else if (std::holds_alternative<int64_t>(v)) {
            return {true, (ResultT)std::get<int64_t>(v)};
        }
    }
    return {false, {}};
}

}
