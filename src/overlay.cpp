#include "simfil/overlay.h"

namespace simfil
{

std::optional<std::string_view> OverlayNodeStorage::lookupStringId(StringId id) const
{
    auto node = value_.node();
    auto owner = node ? node->owningModel() : nullptr;
    return owner ? owner->lookupStringId(id) : std::nullopt;
}

tl::expected<void, Error> OverlayNodeStorage::resolve(ModelNode const& n, ResolveFn const& cb) const
{
    if (n.addr().column() < Model::FirstNontrivialColumnId)
        return Model::resolve(n, cb);
    auto node = model_ptr<OverlayNode>::make(n);
    cb(*node);
    return {};
}

auto OverlayNodeStorage::resolveSchemaType(ModelNode const& node) const -> SchemaType
{
    if (node.addr().column() != Model::Scalar)
        return value_.schemaType();
    auto found = overlayChildren_.find(static_cast<StringId>(node.addr().index()));
    return found == overlayChildren_.end() ? SchemaType{} : found->second.schemaType();
}

OverlayNode::OverlayNode(Value const& val, detail::mp_key key)
    : MandatoryDerivedModelNodeBase<OverlayNodeStorage>(
          std::make_shared<OverlayNodeStorage>(val),
          {ModelPool::Objects, 0},
          key)
{}

OverlayNode::OverlayNode(ModelNode const& n, detail::mp_key key)
    : MandatoryDerivedModelNodeBase<OverlayNodeStorage>(n, key)
{}

auto OverlayNode::set(StringId const& key, Value const& child) -> void
{
    model().overlayChildren_.insert_or_assign(key, child);
}

[[nodiscard]] ScalarValueType OverlayNode::value() const
{
    return model().value_.getScalar();
}

[[nodiscard]] ValueType OverlayNode::type() const
{
    return ValueType::Object;
}

auto OverlayNode::overrideNode(StringId key, Value const& value) const -> ModelNode::Ptr
{
    if (auto node = value.nodePtr())
        return *node;
    if (value.type == ValueType::Undef)
        return ModelNode::Ptr::make(model_, ModelNodeAddress{Model::Undefined});
    return ModelNode::Ptr::make(model_, ModelNodeAddress{Model::Scalar, key}, value.getScalar());
}

[[nodiscard]] ModelNode::Ptr OverlayNode::get(const StringId& key) const
{
    auto iter = model().overlayChildren_.find(key);
    if (iter != model().overlayChildren_.end())
        return overrideNode(key, iter->second);
    auto wrapped = model().value_.node();
    return wrapped ? wrapped->get(key) : ModelNode::Ptr{};
}

bool OverlayNode::iterateField(StringId const& key, IterCallback const& cb) const
{
    auto iter = model().overlayChildren_.find(key);
    if (iter != model().overlayChildren_.end()) {
        auto child = overrideNode(key, iter->second);
        return !child || cb(*child);
    }
    auto wrapped = model().value_.node();
    return !wrapped || wrapped->iterateField(key, cb);
}

[[nodiscard]] ModelNode::Ptr OverlayNode::at(int64_t i) const
{
    auto wrapped = model().value_.node();
    return wrapped ? wrapped->at(i) : ModelNode::Ptr{};
}

[[nodiscard]] StringId OverlayNode::keyAt(int64_t i) const
{
    auto wrapped = model().value_.node();
    return wrapped ? wrapped->keyAt(i) : StringPool::Empty;
}

[[nodiscard]] uint32_t OverlayNode::size() const
{
    auto wrapped = model().value_.node();
    return wrapped ? wrapped->size() : 0;
}

[[nodiscard]] bool OverlayNode::iterate(IterCallback const& cb) const {
    auto wrapped = model().value_.node();
    return !wrapped || wrapped->iterate(cb);
}

}
