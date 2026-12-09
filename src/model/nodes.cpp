#include "simfil/model/model.h"
#include "simfil/model/string-pool.h"
#include "simfil/value.h"
#include "simfil/model/nodes.h"

#include "../expected.h"
#include "tl/expected.hpp"

#include <fmt/format.h>

namespace simfil
{

auto ModelNode::schemaType() const -> SchemaType
{
    return model_ ? model_->resolveSchemaType(*this) : SchemaType{};
}

/// Create a ModelNode from a model pool which serves as its
/// Virtual Function Table, and a ModelNodeAddress.
// Resolution is delegated to the owning model rather than stored per address.
ModelNode::ModelNode(ModelConstPtr pool, ModelNodeAddress addr, detail::mp_key)
    // Address-only wrappers need the default null payload, not a moved scalar variant.
    : model_(std::move(pool)), addr_(addr)
{}

ModelNode::ModelNode(ModelConstPtr pool, ModelNodeAddress addr, ScalarValueType data, detail::mp_key)
    : model_(std::move(pool)), addr_(addr), data_(std::move(data))
{}

/// Get the node's scalar value if it has one
ScalarValueType ModelNode::value() const {
    ScalarValueType result;
    if (model_)
        model_->resolve(*this, Model::Lambda([&](auto&& resolved) { result = resolved.value(); }));
    return result;
}

/// Get the node's abstract model type
ValueType ModelNode::type() const {
    return model_ ? model_->type(*this) : ValueType::Null;
}

/// Get a child by name
ModelNode::Ptr ModelNode::get(const StringId& field) const {
    ModelNode::Ptr result;
    if (model_)
        model_
            ->resolve(*this, Model::Lambda([&](auto&& resolved) { result = resolved.get(field); }));
    return result;
}

/// Get a child by index
ModelNode::Ptr ModelNode::at(int64_t index) const {
    ModelNode::Ptr result;
    if (model_)
        model_
            ->resolve(*this, Model::Lambda([&](auto&& resolved) { result = resolved.at(index); }));
    return result;
}

/// Get an Object model's field names
StringId ModelNode::keyAt(int64_t i) const {
    StringId result = 0;
    if (model_)
        model_->resolve(*this, Model::Lambda([&](auto&& resolved) { result = resolved.keyAt(i); }));
    return result;
}

TypeId ModelNode::schema() const {
    return model_ ? model_->schema(*this) : NoTypeId;
}

/// Get the number of children
uint32_t ModelNode::size() const {
    uint32_t result = 0;
    if (model_)
        model_->resolve(*this, Model::Lambda([&](auto&& resolved) { result = resolved.size(); }));
    return result;
}

/// Fast iteration
bool ModelNode::iterate(const IterCallback& cb) const {
    bool result = true;
    if (model_)
        model_->resolve(*this, Model::Lambda([&](auto&& resolved) { result = resolved.iterate(cb); }));
    return result;
}

bool ModelNode::iterateField(StringId const& field, IterCallback const& cb) const
{
    bool complete = true;
    if (model_)
        model_->resolve(*this, Model::Lambda([&](auto const& resolved) {
            complete = resolved.iterateField(field, cb);
        }));
    return complete;
}

#if defined(SIMFIL_WITH_MODEL_JSON)
nlohmann::json ModelNode::toJson() const
{
    nlohmann::json result;
    if (model_) {
        // Like collection access, export must dispatch to the resolved node's
        // protocol. ModelNodeBase supplies the non-dispatching default below.
        auto status = model_->resolve(*this, Model::Lambda([&](auto const& resolved) {
            result = resolved.toJson();
        }));
        if (!status)
            throw std::runtime_error(status.error().message);
    }
    return result;
}

nlohmann::json ModelNodeBase::toJson() const
{
    if (type() == ValueType::Undef) {
        // Output metadata only: an application object with this key is still an object on import.
        return nlohmann::json{{"_undefined", true}};
    }
    if (type() == ValueType::Object) {
        auto j = nlohmann::json::object();
        auto isMultiMap = false;
        for (const auto& [fieldId, childNode] : fields()) {
            if (auto resolvedField = model_->lookupStringId(fieldId)) {
                // As soon as we find the first duplicate key,
                // change all existing values to arrays.
                if (!isMultiMap && j.contains(*resolvedField)) {
                    isMultiMap = true;
                    for (auto&& [key, value] : j.items()) {
                        j[std::move(key)] = nlohmann::json::array({std::move(value)});
                    }
                }

                if (isMultiMap) {
                    if (!j.contains(*resolvedField))
                        j[*resolvedField] = nlohmann::json::array({childNode->toJson()});
                    else
                        j[*resolvedField].push_back(childNode->toJson());
                } else {
                    j[*resolvedField] = childNode->toJson();
                }
            }
        }

        if (isMultiMap)
            j["_multimap"] = true;
        return j;
    }
    else if (type() == ValueType::Array) {
        auto j = nlohmann::json::array();
        for (const auto& i : *this) {
            j.push_back(i->toJson());
        }
        return j;
    }
    else {
        auto j = nlohmann::json{};
        std::visit(
            [&j](auto&& v)
            {
                using T = decltype(v);
                if constexpr (std::is_same_v<std::decay_t<T>, Bitmask>) {
                    j = v.toJson();
                } else if constexpr (std::is_same_v<std::decay_t<T>, ByteArray>) {
                    auto bytes = nlohmann::json::object();
                    bytes["_bytes"] = true;
                    if (auto decoded = v.decodeBigEndianI64())
                        bytes["number"] = *decoded;
                    else
                        bytes["number"] = nullptr;
                    bytes["hex"] = v.toHex(false);
                    j = std::move(bytes);
                } else if constexpr (!std::is_same_v<std::decay_t<T>, std::monostate>) {
                    j = std::forward<T>(v);
                } else {
                    j = nullptr;
                }
            }, value());
        return j;
    }
}
#endif

/** Model Node Base Impl. */

ModelNodeBase::ModelNodeBase(ModelConstPtr pool, ModelNodeAddress addr, detail::mp_key key)
    : ModelNode(std::move(pool), addr, key)
{
}

ModelNodeBase::ModelNodeBase(ModelConstPtr pool, ModelNodeAddress addr, ScalarValueType data, detail::mp_key key)
    : ModelNode(std::move(pool), addr, std::move(data), key)
{
}

ModelNodeBase::ModelNodeBase(const ModelNode& n, detail::mp_key /*key*/)
    : ModelNode(n)
{
}

ScalarValueType ModelNodeBase::value() const
{
    return data_;
}

ValueType ModelNodeBase::type() const
{
    return ValueType::Null;
}

ModelNode::Ptr ModelNodeBase::get(const StringId&) const
{
    return nullptr;
}

bool ModelNodeBase::iterateField(StringId const& field, IterCallback const& cb) const
{
    auto child = get(field);
    return !child || cb(*child);
}

ModelNode::Ptr ModelNodeBase::at(int64_t) const
{
    return nullptr;
}

StringId ModelNodeBase::keyAt(int64_t) const
{
    return 0;
}

TypeId ModelNodeBase::schema() const
{
    return NoTypeId;
}

uint32_t ModelNodeBase::size() const
{
    return 0;
}

/** Model Node impls. for arbitrary self-contained value storage. */

ValueNode::ValueNode(ScalarValueType const& value, detail::mp_key key)
    : ModelNodeBase(std::make_shared<Model>(), Model::Scalar, value, key)
{}

ValueNode::ValueNode(const ScalarValueType& value, const ModelConstPtr& p, detail::mp_key key)
    : ModelNodeBase(p, Model::Scalar, value, key)
{}

ValueNode::ValueNode(ModelNode const& n, detail::mp_key key) : ModelNodeBase(n, key) {}

ValueType ValueNode::type() const {
    ValueType result;
    std::visit([&result](auto&& v){
        result = ValueType4CType<std::decay_t<decltype(v)>>::Type;
    }, data_);
    return result;
}

/** Model Node impls. for SmallValueNode */

template<> ScalarValueType SmallValueNode<int16_t>::value() const {
    return static_cast<int64_t>(addr_.int16());
}

template<> ValueType SmallValueNode<int16_t>::type() const {
    return ValueType::Int;
}

template<>
SmallValueNode<int16_t>::SmallValueNode(ModelConstPtr p, ModelNodeAddress a, detail::mp_key key)
    : ModelNodeBase(std::move(p), a, key)
{}

template<> ScalarValueType SmallValueNode<uint16_t>::value() const {
    return static_cast<int64_t>(addr_.uint16());
}

template<> ValueType SmallValueNode<uint16_t>::type() const {
    return ValueType::Int;
}

template<>
SmallValueNode<uint16_t>::SmallValueNode(ModelConstPtr p, ModelNodeAddress a, detail::mp_key key)
    : ModelNodeBase(std::move(p), a, key)
{}

template<> ScalarValueType SmallValueNode<bool>::value() const {
    return addr_.uint16() != 0;
}

template<> ValueType SmallValueNode<bool>::type() const {
    return ValueType::Bool;
}

template<>
SmallValueNode<bool>::SmallValueNode(ModelConstPtr p, ModelNodeAddress a, detail::mp_key key)
    : ModelNodeBase(std::move(p), a, key)
{}

/** Model Node impls for an array. */

Array& Array::append(bool value) {
    appendInternal(model().newSmallValue(value));
    return *this;
}

Array& Array::append(uint16_t value) {
    appendInternal(model().newSmallValue(value));
    return *this;
}

Array& Array::append(int16_t value) {
    appendInternal(model().newSmallValue(value));
    return *this;
}

Array& Array::append(int64_t const& value) {
    appendInternal(model().newValue(value));
    return *this;
}

Array& Array::append(double const& value) {
    appendInternal(model().newValue(value));
    return *this;
}

Array& Array::append(std::string_view const& value) {
    appendInternal(model().newValue(value));
    return *this;
}

tl::expected<void, Error> Array::extend(model_ptr<Array> const& other) {
    if (model().frozen())
        return tl::unexpected(Error{Error::RuntimeError, "Cannot extend a frozen array"});
    auto otherSize = other->size();
    for (auto i = 0u; i < otherSize; ++i) {
        auto value = storage_->at(other->members_, i);
        TRY_EXPECTED(value);
        storage_->push_back(members_, *value);
    }
    return {};
}

/** Model Node impls for an object. */

tl::expected<ModelNode::Ptr, Error> Object::get(std::string_view const& fieldName) const {
    auto fieldId = model().strings()->get(fieldName);
    auto field = fieldId != StringPool::Empty || fieldName.empty() ? get(fieldId) : ModelNode::Ptr{};
    if (!field)
        return tl::unexpected<Error>(Error::FieldNotFound, fmt::format("No such field {}", fieldName));
    return field;
}

tl::expected<void, Error> Object::addBool(std::string_view const& name, bool value) {
    if (model().frozen())
        return tl::unexpected(Error{Error::RuntimeError, "Cannot add a field to a frozen object"});
    auto fieldId = model().strings()->emplace(name);
    TRY_EXPECTED(fieldId);
    storage_->emplace_back(members_, *fieldId, model().newSmallValue(value)->addr());
    return {};
}

tl::expected<void, Error> Object::addField(std::string_view const& name, uint16_t value) {
    if (model().frozen())
        return tl::unexpected(Error{Error::RuntimeError, "Cannot add a field to a frozen object"});
    auto fieldId = model().strings()->emplace(name);
    TRY_EXPECTED(fieldId);
    storage_->emplace_back(members_, *fieldId, model().newSmallValue(value)->addr());
    return {};
}

tl::expected<void, Error> Object::addField(std::string_view const& name, int16_t value) {
    if (model().frozen())
        return tl::unexpected(Error{Error::RuntimeError, "Cannot add a field to a frozen object"});
    auto fieldId = model().strings()->emplace(name);
    TRY_EXPECTED(fieldId);
    storage_->emplace_back(members_, *fieldId, model().newSmallValue(value)->addr());
    return {};
}

tl::expected<void, Error> Object::addField(std::string_view const& name, int64_t const& value) {
    if (model().frozen())
        return tl::unexpected(Error{Error::RuntimeError, "Cannot add a field to a frozen object"});
    auto fieldId = model().strings()->emplace(name);
    TRY_EXPECTED(fieldId);
    storage_->emplace_back(members_, *fieldId, model().newValue(value)->addr());
    return {};
}

tl::expected<void, Error> Object::addField(std::string_view const& name, double const& value) {
    if (model().frozen())
        return tl::unexpected(Error{Error::RuntimeError, "Cannot add a field to a frozen object"});
    auto fieldId = model().strings()->emplace(name);
    TRY_EXPECTED(fieldId);
    storage_->emplace_back(members_, *fieldId, model().newValue(value)->addr());
    return {};
}

tl::expected<void, Error> Object::addField(std::string_view const& name, std::string_view const& value) {
    if (model().frozen())
        return tl::unexpected(Error{Error::RuntimeError, "Cannot add a field to a frozen object"});
    auto fieldId = model().strings()->emplace(name);
    TRY_EXPECTED(fieldId);
    storage_->emplace_back(members_, *fieldId, model().newValue(value)->addr());
    return {};
}

tl::expected<void, Error> Object::extend(model_ptr<Object> const& other)
{
    if (model().frozen())
        return tl::unexpected(Error{Error::RuntimeError, "Cannot extend a frozen object"});
    auto otherSize = other->size();
    for (auto i = 0u; i < otherSize; ++i) {
        auto value = storage_->at(other->members_, i);
        TRY_EXPECTED(value);
        storage_->push_back(members_, value->to_value());
    }
    return {};
}

}
