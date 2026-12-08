#pragma once
#include "nodes.h"
#include "tl/expected.hpp"
#include <functional>

namespace simfil
{

template <class ModelType, class ModelNodeType>
BaseArray<ModelType, ModelNodeType>::BaseArray(ModelConstPtr pool_, ModelNodeAddress a, detail::mp_key key)
    : MandatoryDerivedModelNodeBase<ModelType>(std::move(pool_), a, key),
      storage_(nullptr),
      members_((ArrayIndex)a.index())
{
    storage_ = &model().arrayMemberStorage();
}

template <class ModelType, class ModelNodeType>
ValueType BaseArray<ModelType, ModelNodeType>::type() const
{
    return ValueType::Array;
}

template <class ModelType, class ModelNodeType>
TypeId BaseArray<ModelType, ModelNodeType>::schema() const
{
    return model().arraySchemaId(members_);
}

template <class ModelType, class ModelNodeType>
auto BaseArray<ModelType, ModelNodeType>::setSchema(TypeId schemaId) -> tl::expected<void, Error>
{
    return model().setArraySchemaId(members_, schemaId);
}

template <class ModelType, class ModelNodeType>
ModelNode::Ptr BaseArray<ModelType, ModelNodeType>::at(int64_t i) const
{
    if (i < 0 || i >= (int64_t)storage_->size(members_))
        return {};
    if (auto value = storage_->at(members_, i); value)
        return ModelNode::Ptr::make(model_, value->get());
    return {};
}

template <class ModelType, class ModelNodeType>
uint32_t BaseArray<ModelType, ModelNodeType>::size() const
{
    return (uint32_t)storage_->size(members_);
}

template <class ModelType, class ModelNodeType>
bool BaseArray<ModelType, ModelNodeType>::iterate(const ModelNode::IterCallback& cb) const
{
    auto cont = true;
    auto resolveAndCb = Model::Lambda([&cb, &cont](auto&& node) { cont = cb(node); });
    storage_->iterate(
        members_,
        [&, this](auto&& member)
        {
            (*model_).resolve(*ModelNode::Ptr::make(model_, member), resolveAndCb);
            return cont;
        });
    return cont;
}

template <class ModelType, class ModelNodeType>
bool BaseArray<ModelType, ModelNodeType>::forEach(
    std::function<bool(ModelNodeType const&)> const& callback) const
{
    return iterate(ModelNode::IterLambda(
        [&callback](auto&& node) { return callback(static_cast<ModelNodeType const&>(node)); }));
}

template <class ModelType, class ModelNodeType>
BaseArray<ModelType, ModelNodeType>&
BaseArray<ModelType, ModelNodeType>::appendInternal(ModelNode::Ptr const& value)
{
    model().requireMutable();
    storage_->push_back(members_, value->addr());
    return *this;
}

template <class ModelType, class ModelNodeType>
BaseObject<ModelType, ModelNodeType>::BaseObject(ModelConstPtr pool_, ModelNodeAddress a, detail::mp_key key)
    : MandatoryDerivedModelNodeBase<ModelType>(std::move(pool_), a, key),
      storage_(nullptr),
      members_((ArrayIndex)a.index())
{
    storage_ = &model().objectMemberStorage();
}

template <class ModelType, class ModelNodeType>
BaseObject<ModelType, ModelNodeType>::BaseObject(
    ArrayIndex members,
    ModelConstPtr pool_,
    ModelNodeAddress a,
    detail::mp_key key)
    : MandatoryDerivedModelNodeBase<ModelType>(std::move(pool_), a, key),
      storage_(nullptr),
      members_(members)
{
    storage_ = &model().objectMemberStorage();
}

template <class ModelType, class ModelNodeType>
ValueType BaseObject<ModelType, ModelNodeType>::type() const
{
    return ValueType::Object;
}

template <class ModelType, class ModelNodeType>
TypeId BaseObject<ModelType, ModelNodeType>::schema() const
{
    return model().objectSchemaId(members_);
}

template <class ModelType, class ModelNodeType>
auto BaseObject<ModelType, ModelNodeType>::setSchema(TypeId schemaId) -> tl::expected<void, Error>
{
    return model().setObjectSchemaId(members_, schemaId);
}

template <class ModelType, class ModelNodeType>
ModelNode::Ptr BaseObject<ModelType, ModelNodeType>::at(int64_t i) const
{
    if (i < 0 || i >= (int64_t)storage_->size(members_))
        return {};
    if (auto value = storage_->at(members_, i); value)
        return ModelNode::Ptr::make(model_, detail::objectFieldNode(value.value()));
    return {};
}

template <class ModelType, class ModelNodeType>
StringId BaseObject<ModelType, ModelNodeType>::keyAt(int64_t i) const
{
    if (i < 0 || i >= (int64_t)storage_->size(members_))
        return {};
    if (auto value = storage_->at(members_, i); value)
        return detail::objectFieldName(value.value());
    return {};
}

template <class ModelType, class ModelNodeType>
uint32_t BaseObject<ModelType, ModelNodeType>::size() const
{
    return (uint32_t)storage_->size(members_);
}

template <class ModelType, class ModelNodeType>
ModelNode::Ptr BaseObject<ModelType, ModelNodeType>::get(const StringId& field) const
{
    ModelNodeAddress address;
    storage_->iterate(
        members_,
        [&field, &address](auto&& member)
        {
            if (detail::objectFieldName(member) == field) {
                address = detail::objectFieldNode(member);
                return false;
            }
            return true;
        });
    // Materialize the owning wrapper only once, after finding the first match.
    return address ? ModelNode::Ptr::make(model_, address) : ModelNode::Ptr{};
}

template <class ModelType, class ModelNodeType>
bool BaseObject<ModelType, ModelNodeType>::iterate(const ModelNode::IterCallback& cb) const
{
    auto cont = true;
    auto resolveAndCb = Model::Lambda([&cb, &cont](auto&& node) { cont = cb(node); });
    storage_->iterate(
        members_,
        [&, this](auto&& member)
        {
            (*model_).resolve(*ModelNode::Ptr::make(model_, detail::objectFieldNode(member)), resolveAndCb);
            return cont;
        });
    return cont;
}

template <class ModelType, class ModelNodeType>
tl::expected<std::reference_wrapper<BaseObject<ModelType, ModelNodeType>>, Error> BaseObject<ModelType, ModelNodeType>::addFieldInternal(
    std::string_view const& name,
    ModelNode::Ptr const& value)
{
    if (model().frozen())
        return tl::unexpected(Error{Error::RuntimeError, "Cannot add a field to a frozen object"});
    auto fieldId = model().strings()->emplace(name);
    if (!fieldId)
        return tl::unexpected<Error>(std::move(fieldId.error()));
    storage_->emplace_back(members_, *fieldId, value->addr());
    return std::ref(*this);
}

}  // namespace simfil
