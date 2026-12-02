#pragma once

#include <tl/expected.hpp>
#include <memory>
#include <type_traits>
#include <variant>
#include <functional>
#include <utility>

#include "arena.h"
#include "scalar-value.h"
#include "string-pool.h"
#include "simfil/byte-array.h"
#include "simfil/error.h"

#include <sfl/small_vector.hpp>

#if defined(SIMFIL_WITH_MODEL_JSON)
#  include "nlohmann/json.hpp"
#endif

namespace bitsery {
    // Pre-declare bitsery protected member accessor.
    class Access;
}

namespace simfil
{

class Value;
class ModelPool;
class Model;
struct ModelNode;
struct Environment;
class Diagnostics;
class AST;
class Expr;

template<typename>
struct model_ptr;

using ModelConstPtr = std::shared_ptr<const Model>;
using ModelPoolConstPtr = std::shared_ptr<const ModelPool>;
using ModelPoolPtr = std::shared_ptr<ModelPool>;

namespace detail
{
// Passkey for ModelNode construction: ModelNode types take this in their constructors so only
// model_ptr (and ModelPool via a shared key instance) can default/in-place construct them.
// This avoids per-node friendship and keeps IDEs happy across library boundaries.
struct mp_key
{
    mp_key() = delete;
private:
    explicit mp_key(int) {}
    template<typename> friend struct ::simfil::model_ptr;
    friend class ::simfil::Model;
    friend class ::simfil::ModelPool;
};
}

/**
 * Why is model_ptr's value on the stack?
 *
 * All ModelNode types are actually pointers into a ModelPool, via their
 * nested ModelNodeAddress. They keep the ModelPool which they reference
 * alive. The model_ptr wrapper ensures that the user has
 * a better sense of the object they are dealing with. Only model_ptr
 * is allowed to copy ModelNodes - so e.g. `auto node = *nodePtr` is not possible.
 */
template<typename T>
struct model_ptr
{
    template<typename> friend struct model_ptr;

    model_ptr(std::nullptr_t) : data_(detail::mp_key{0}) {}  // NOLINT
    model_ptr(T&& modelNode) : data_(std::move(modelNode)) {}  // NOLINT
    explicit model_ptr(T const& modelNode) : data_(modelNode) {}  // NOLINT

    model_ptr() : data_(detail::mp_key{0}) {}
    model_ptr(const model_ptr&) = default;
    model_ptr(model_ptr&&) = default;

    model_ptr& operator=(model_ptr const&) = default;
    model_ptr& operator=(model_ptr&&) = default;

    template<typename OtherT>
    requires std::derived_from<OtherT, T>
    model_ptr(model_ptr<OtherT> const& other) : data_(static_cast<T const&>(other.data_)) {}  // NOLINT

    template<typename OtherT>
    requires std::derived_from<OtherT, T>
    model_ptr(model_ptr<OtherT>&& other) : data_(static_cast<T const&>(other.data_)) {}  // NOLINT

    template<typename OtherT>
    requires std::derived_from<OtherT, T>
    model_ptr& operator= (model_ptr<OtherT> const& other) {
        data_ = static_cast<T const&>(other.data_);
        return *this;
    }

    template<typename OtherT>
    requires std::derived_from<OtherT, T>
    model_ptr& operator= (model_ptr<OtherT>&& other) {
        data_ = static_cast<T const&>(other.data_);
        return *this;
    }

    template<typename... Args>
    explicit model_ptr(std::in_place_t, Args&&... args)
        // Append the passkey so only model_ptr can call node constructors.
        : data_(std::forward<Args>(args)..., detail::mp_key{0}) {}

    static_assert(std::is_base_of_v<ModelNode, T>, "T must inherit from ModelNode.");

    template<typename... Args>
    static model_ptr<T> make(Args&&... args) {
        return model_ptr(std::in_place, std::forward<Args>(args)...);
    }

    inline T& operator* () {
        assert(data_.isResolved());
        return data_;
    }

    inline T* operator-> () {
        assert(data_.isResolved());
        return &data_;
    }

    inline T const& operator* () const {
        assert(data_.isResolved());
        return data_;
    }

    inline T const* operator-> () const {
        assert(data_.isResolved());
        return &data_;
    }

    inline operator bool () const {return data_.addr_;}  // NOLINT (allow implicit bool cast)

private:
    T data_;
};

/**
 * Unique address of a ModelNode within a Pool.
 * Consists of an 8b column id and 24b index within a column.
 * An addressed column supports at most 2^24 (16.8M) entries.
 *
 * Some special cases apply for small scalar types:
 * - String: The index is interpreted directly as a string ID.
 * - UInt16|Int16|Bool: The index is interpreted as the integer value.
 * - Null: The index value is ignored.
 */
struct ModelNodeAddress
{
    MODEL_COLUMN_TYPE(4);

    ModelNodeAddress() = default;

    uint32_t value_ = 0;

    /** Compare full column/index identity, not the implicit presence conversion. */
    bool operator==(ModelNodeAddress const&) const = default;

    /** Validate once at the owning column's allocation boundary. */
    [[nodiscard]] static constexpr bool checkIndex(size_t idx) noexcept {
        return idx <= 0xffffffU;
    }

    /** Pack an already validated index; the precondition is asserted in debug builds. */
    ModelNodeAddress(uint8_t const& col, size_t idx = 0) {  // NOLINT
        assert(checkIndex(idx));
        value_ = (static_cast<uint32_t>(idx) << 8) | col;
    }

    [[nodiscard]] uint8_t column() const {
        return static_cast<uint8_t>(value_ & 0xff);
    }

    void setColumn(uint8_t const& col) {
        value_ = (value_ & 0xffffff00) | col;
    }

    [[nodiscard]] uint32_t index() const {
        return value_ >> 8;
    }

    [[nodiscard]] uint16_t uint16() const {
        return (value_ >> 8) & 0xffff;
    }

    [[nodiscard]] int16_t int16() const {
        return static_cast<int16_t>((value_ >> 8) & 0xffff);
    }

    [[nodiscard]] operator bool() const {  // NOLINT (allow implicit bool cast)
        return value_ != 0;
    }

    template<typename S>
    void serialize(S& s) {
        s.value4b(value_);
    }
};

namespace detail
{
// Shared storage entry for object fields across all BaseObject instantiations.
// Keeps the underlying ArrayArena type identical regardless of ModelType while
// storing names and node addresses in split columns without padding bytes.
using ObjectField = TwoPart<StringId, ModelNodeAddress>;

template <typename TField>
decltype(auto) objectFieldName(TField&& field)
{
    if constexpr (requires { std::forward<TField>(field).get(); }) {
        return objectFieldName(std::forward<TField>(field).get());
    } else {
        return std::forward<TField>(field).first();
    }
}

template <typename TField>
decltype(auto) objectFieldNode(TField&& field)
{
    if constexpr (requires { std::forward<TField>(field).get(); }) {
        return objectFieldNode(std::forward<TField>(field).get());
    } else {
        return std::forward<TField>(field).second();
    }
}
}

/**
 * Semantic view onto a particular node in a model.
 *
 * Address wrapper retaining its owning model. Base accessors dispatch through
 * Model::resolve; concrete implementations derive from ModelNodeBase to stop
 * that dispatch. Missing children are empty pointers. Accessors without an
 * error result retain their default result if resolution fails.
 */
struct ModelNode
{
    using Ptr = model_ptr<ModelNode>;

    template<typename> friend struct model_ptr;
    friend class ModelPool;
    friend class Model;
    friend class OverlayNode;
    friend auto eval(Environment& env, const AST& ast, const ModelNode& node, Diagnostics*) -> tl::expected<std::vector<Value>, Error>;

    /// Get the node's scalar value if it has one
    [[nodiscard]] virtual ScalarValueType value() const;

    /// Get the node's abstract model type
    [[nodiscard]] virtual ValueType type() const;

    /// Get the first child with this dictionary-local field ID, or an empty pointer.
    [[nodiscard]] virtual Ptr get(StringId const& f) const;

    /// Get a child by zero-based index, or an empty pointer when out of range.
    [[nodiscard]] virtual Ptr at(int64_t i) const;

    /// Get an Object model's field names
    [[nodiscard]] virtual StringId keyAt(int64_t i) const;

    /// Get the schema id for a bound container or explicitly typed scalar.
    [[nodiscard]] virtual TypeId schema() const;

    /**
     * Retain this node's explicit schema. A plain leaf has none; its inherited
     * type must be obtained separately from its parent's schema edge.
     */
    [[nodiscard]] auto schemaType() const -> SchemaType;

    /// Get the number of children
    [[nodiscard]] virtual uint32_t size() const;

    /// Get the node's address
    [[nodiscard]] inline ModelNodeAddress addr() const {return addr_;}

    /// Get raw runtime payload attached to this node without triggering resolution.
    [[nodiscard]] inline ScalarValueType const& runtimeData() const {return data_;}

    /// True if an owner and nonzero address are present; does not validate stored indices.
    [[nodiscard]] inline bool isResolved() const {return model_ && addr_;}

    /// Return the model that owns this node address.
    [[nodiscard]] inline ModelConstPtr owningModel() const {return model_;}

    /** Borrow the owner already retained by this node, without touching its ownership counter. */
    [[nodiscard]] auto borrowedModel() const noexcept -> Model const* { return model_.get(); }

    /// Virtual destructor to allow polymorphism
    virtual ~ModelNode() = default;

    /**
     * Synchronous traversal of child nodes. Return false to stop; the
     * referenced wrapper is valid only during the callback. Retain a model_ptr
     * copy when a child must outlive that call.
     */
    struct IterCallback
    {
        virtual ~IterCallback() = default;
        virtual bool operator() (ModelNode const& resolved) const = 0;
    };
    template<typename T>
    struct IterLambda final : public IterCallback
    {
        IterLambda(T const& fn) : fn_(fn) {}  // NOLINT
        bool operator() (ModelNode const& resolved) const override {return fn_(resolved);};
        T fn_;
    };

    /** Return true on complete traversal, false when a callback requests a stop. */
    virtual bool iterate(IterCallback const& cb) const; // NOLINT (allow discard)

    /**
     * Visit the results of one named query lookup. By default get(field)
     * supplies zero or one child; an array is one result, not a result stream.
     * A virtual field may yield several children in source order, including
     * equal values. Yield nothing for a missing field. Stop as soon as cb
     * returns false and propagate that false; otherwise return true.
     *
     * Child views are borrowed for the synchronous call. This hook does not
     * change structural access through get(), at(), iterate() or JSON export.
     */
    virtual bool iterateField(StringId const& field, IterCallback const& cb) const;

    /// Iterator Support
    /// * `fieldNames()`: Returns range object which supports `for(StringId const& f: node.fieldNames())`
    /// * `fields()`: Returns range object which supports `for(auto const& [fieldId, value] : node.fields())`
    /// * Normal `begin()`/`end()`: Supports `for(ModelNode::Ptr child : node)`
    /// Ranges and iterators borrow this wrapper; keep it alive and do not mutate
    /// its collection during traversal. Compare iterators from the same range.

    // Implement fieldNames() by creating an iterator for StringId
    class StringIdIterator
    {
        int64_t index;
        ModelNode const* parent;
    public:
        using iterator_category = std::input_iterator_tag;
        using value_type = StringId;
        using difference_type = std::ptrdiff_t;
        using pointer = StringId*;
        using reference = StringId&;
        StringIdIterator(int64_t idx, ModelNode const* p) : index(idx), parent(p) {}
        StringIdIterator& operator++() { ++index; return *this; }
        bool operator==(const StringIdIterator& other) const { return index == other.index; }
        bool operator!=(const StringIdIterator& other) const { return index != other.index; }
        StringId operator*() const { return parent->keyAt(index); }
    };
    class StringIdRange
    {
        ModelNode const* node;
    public:
        explicit StringIdRange(ModelNode const* const n) : node(n) {}
        [[nodiscard]] StringIdIterator begin() const { return node->fieldNamesBegin(); }
        [[nodiscard]] StringIdIterator end() const { return node->fieldNamesEnd(); }
    };
    [[nodiscard]] StringIdIterator fieldNamesBegin() const { return {0, this}; }
    [[nodiscard]] StringIdIterator fieldNamesEnd() const { return {size(), this}; }
    [[nodiscard]] auto fieldNames() const { return StringIdRange{this}; }

    // Implement fields() by creating an iterator for field-value pairs
    class FieldIterator
    {
        int64_t index;
        ModelNode const* parent;
    public:
        using iterator_category = std::input_iterator_tag;
        using value_type = std::pair<StringId, Ptr>;
        using difference_type = std::ptrdiff_t;
        using pointer = value_type*;
        using reference = value_type&;
        FieldIterator(int64_t const idx, ModelNode const* const p) : index(idx), parent(p) {}
        FieldIterator& operator++() { ++index; return *this; }
        bool operator==(const FieldIterator& other) const { return index == other.index; }
        bool operator!=(const FieldIterator& other) const { return index != other.index; }
        std::pair<StringId, Ptr> operator*() const { return std::make_pair(parent->keyAt(index), parent->at(index)); }
    };
    class FieldRange
    {
        ModelNode const* node;
    public:
        explicit FieldRange(ModelNode const* const n) : node(n) {}
        [[nodiscard]] FieldIterator begin() const { return node->fieldsBegin(); }
        [[nodiscard]] FieldIterator end() const { return node->fieldsEnd(); }
    };
    [[nodiscard]] FieldIterator fieldsBegin() const { return {0, this}; }
    [[nodiscard]] FieldIterator fieldsEnd() const { return {size(), this}; }
    [[nodiscard]] auto fields() const { return FieldRange(this); }

    // Implement the normal begin()/end() for ModelNode::Ptr
    class ChildIterator
    {
        int64_t index;
        ModelNode const* parent;
    public:
        using iterator_category = std::input_iterator_tag;
        using value_type = Ptr;
        using difference_type = std::ptrdiff_t;
        using pointer = value_type*;
        using reference = value_type&;
        ChildIterator(int64_t const idx, ModelNode const* const p) : index(idx), parent(p) {}
        ChildIterator& operator++() { ++index; return *this; }
        bool operator==(const ChildIterator& other) const { return index == other.index; }
        bool operator!=(const ChildIterator& other) const { return index != other.index; }
        Ptr operator*() const { return parent->at(index); }
    };
    [[nodiscard]] ChildIterator begin() const { return {0, this}; }
    [[nodiscard]] ChildIterator end() const { return {size(), this}; }

#if defined(SIMFIL_WITH_MODEL_JSON)
    [[nodiscard]] virtual nlohmann::json toJson() const;
#endif

public:
    // Passkey constructor: ModelNode instances are created through model_ptr.
    explicit ModelNode(detail::mp_key) : data_(), model_(), addr_() {}
    ModelNode(ModelConstPtr, ModelNodeAddress, detail::mp_key);
    ModelNode(ModelConstPtr, ModelNodeAddress, ScalarValueType data, detail::mp_key);

protected:
    ModelNode(ModelNode const&) = default;
    ModelNode(ModelNode&&) = default;
    ModelNode& operator= (ModelNode const&) = default;

    /// Extra data for the node
    ScalarValueType data_;

    /// Reference to the model which controls this node
    ModelConstPtr model_;

    /// Address of the model pool node which this object references
    ModelNodeAddress addr_;
};

/**
 * ModelNode with default interface implementations.
 * All other ModelNode types should derive from this
 * interface. This is to ensure, that there is never
 * an infinite call-chain due to the ModelNode's pool::resolve
 * calls, when the derived class does not overload one
 * of the methods.
 */
struct ModelNodeBase : public ModelNode
{
    friend class Model;

    [[nodiscard]] ScalarValueType value() const override;
    [[nodiscard]] ValueType type() const override;
    [[nodiscard]] ModelNode::Ptr get(const StringId&) const override;
    bool iterateField(StringId const& field, IterCallback const& cb) const override;
    [[nodiscard]] ModelNode::Ptr at(int64_t) const override;
    [[nodiscard]] StringId keyAt(int64_t) const override;
    [[nodiscard]] TypeId schema() const override;
    [[nodiscard]] uint32_t size() const override;
    bool iterate(IterCallback const&) const override {return true;}  // NOLINT (allow discard)

#if defined(SIMFIL_WITH_MODEL_JSON)
    /** Default structural/scalar export after resolution; special nodes may override it. */
    [[nodiscard]] nlohmann::json toJson() const override;
#endif

public:
    explicit ModelNodeBase(detail::mp_key key) : ModelNode(key) {}
    ModelNodeBase(ModelConstPtr, ModelNodeAddress, detail::mp_key key);
    ModelNodeBase(ModelConstPtr, ModelNodeAddress, ScalarValueType data, detail::mp_key key);  // NOLINT
    ModelNodeBase(ModelNode const&, detail::mp_key key);  // NOLINT

protected:
    ModelNodeBase() = delete;
};

/** A payload-free native undefined value; its scalar storage is not JSON null. */
struct UndefinedNode final : public ModelNodeBase
{
    /** Bind the trivial column address to its owning model. */
    UndefinedNode(ModelConstPtr model, ModelNodeAddress address, detail::mp_key key)
        : ModelNodeBase(std::move(model), address, key) {}

    /** Preserve undefined through the ordinary runtime node protocol. */
    [[nodiscard]] ValueType type() const override { return ValueType::Undef; }
};

/**
 * Through the data_ member, a ModelNode can store an arbitrary value.
 */
struct ValueNode final : public ModelNodeBase
{
    explicit ValueNode(ScalarValueType const& value, detail::mp_key key);
    explicit ValueNode(ScalarValueType const& value, ModelConstPtr const& p, detail::mp_key key);
    explicit ValueNode(ModelNode const&, detail::mp_key key);
    [[nodiscard]] ValueType type() const override;
};

/**
 * ModelNode base class which provides a model() method that returns
 * a reference to a Model-derived pool type.
 * @tparam ModelType Model-derived type.
 */
template<class ModelTypeT>
struct MandatoryDerivedModelNodeBase : public ModelNodeBase
{
    using ModelType = ModelTypeT;

    inline ModelTypeT& model() const {return *modelPtr<ModelTypeT>();}  // NOLINT

protected:
    template<class ModelType_ = ModelTypeT>
    inline ModelType_* modelPtr() const {
        return static_cast<ModelType_*>(const_cast<Model*>(model_.get()));
    }

    explicit MandatoryDerivedModelNodeBase(detail::mp_key key) : ModelNodeBase(key) {}
    MandatoryDerivedModelNodeBase(ModelConstPtr p, ModelNodeAddress a, detail::mp_key key)  // NOLINT
        : ModelNodeBase(std::move(p), a, key) {}

    MandatoryDerivedModelNodeBase(ModelConstPtr p, ModelNodeAddress a, ScalarValueType data, detail::mp_key key)  // NOLINT
        : ModelNodeBase(std::move(p), a, std::move(data), key) {}

    MandatoryDerivedModelNodeBase(ModelNode const& n, detail::mp_key key) : ModelNodeBase(n, key) {}  // NOLINT
    MandatoryDerivedModelNodeBase() = delete;
};

using MandatoryModelPoolNodeBase = MandatoryDerivedModelNodeBase<ModelPool>;

namespace detail
{
    // Columns need to use some page size in their
    // underlying segmented vectors for efficient allocation.
    // We define this here, because some nodes need to keep
    // a reference to their array storages. The storage type
    // has the page size as a template parameter.
    constexpr auto ColumnPageSize = 8192;
}

/**
 * Model Node for a UInt16/Int16/Bool.
 * The value is stored directly in the ModelNodeAddress index bits.
 */
template<typename T>
struct SmallValueNode final : public ModelNodeBase
{
    friend class Model;
    [[nodiscard]] ScalarValueType value() const override;
    [[nodiscard]] ValueType type() const override;

public:
    explicit SmallValueNode(detail::mp_key key) : ModelNodeBase(key) {}
    SmallValueNode(ModelConstPtr, ModelNodeAddress, detail::mp_key key);

protected:
    SmallValueNode() = delete;
};

template<> [[nodiscard]] ScalarValueType SmallValueNode<int16_t>::value() const;
template<> [[nodiscard]] ValueType SmallValueNode<int16_t>::type() const;
template<>
SmallValueNode<int16_t>::SmallValueNode(ModelConstPtr, ModelNodeAddress, detail::mp_key);
template<> [[nodiscard]] ScalarValueType SmallValueNode<uint16_t>::value() const;
template<> [[nodiscard]] ValueType SmallValueNode<uint16_t>::type() const;
template<>
SmallValueNode<uint16_t>::SmallValueNode(ModelConstPtr, ModelNodeAddress, detail::mp_key);
template<> [[nodiscard]] ScalarValueType SmallValueNode<bool>::value() const;
template<> [[nodiscard]] ValueType SmallValueNode<bool>::type() const;
template<>
SmallValueNode<bool>::SmallValueNode(ModelConstPtr, ModelNodeAddress, detail::mp_key);

/** Model Node for an array from which typed/untyped arrays may be derived. */

template <class ModelType, class ModelNodeType>
struct BaseArray : public MandatoryDerivedModelNodeBase<ModelType>
{
    using Storage = ArrayArena<ModelNodeAddress, detail::ColumnPageSize*2>;

    friend class ModelPool;

public:
    explicit BaseArray(detail::mp_key key) : MandatoryDerivedModelNodeBase<ModelType>(key) {}
    BaseArray(ModelConstPtr pool, ModelNodeAddress, detail::mp_key key);

    /** Append an existing, nonempty node from this model; does not copy foreign storage. */
    template<class OtherModelNodeType>
    requires std::derived_from<OtherModelNodeType, ModelNodeType>
    BaseArray& append(model_ptr<OtherModelNodeType> const& value) {
        return appendInternal(static_cast<ModelNode::Ptr>(value));
    }

    /** Typed synchronous iteration with the same lifetime and stop contract as iterate(). */
    bool forEach(std::function<bool(ModelNodeType const&)> const& callback) const;

    [[nodiscard]] TypeId schema() const override;

    /** Attach a model-local schema ID; does not validate elements against the schema. */
    auto setSchema(TypeId schemaId) -> tl::expected<void, Error>;

    [[nodiscard]] ValueType type() const override;
    [[nodiscard]] ModelNode::Ptr at(int64_t) const override;
    [[nodiscard]] uint32_t size() const override;
    bool iterate(ModelNode::IterCallback const& cb) const override;  // NOLINT (allow discard)

protected:
    BaseArray& appendInternal(ModelNode::Ptr const& value={});
    BaseArray() = delete;

    using ModelNode::model_;
    using MandatoryDerivedModelNodeBase<ModelType>::model;

    Storage* storage_ = nullptr;
    ArrayIndex members_ = InvalidArrayIndex;
};

/** Model Node for a mixed-type array. */

struct Array : public BaseArray<ModelPool, ModelNode>
{
    friend class ModelPool;

    using BaseArray::append;

    Array& append(bool value);
    Array& append(uint16_t value);
    Array& append(int16_t value);
    Array& append(int64_t const& value);
    Array& append(double const& value);
    Array& append(std::string_view const& value);

    /**
     * Append all elements from `other` to this array.
     * Both arrays must belong to the same model: this copies child addresses.
     * Children remain shared; an error may leave already appended elements.
     */
    tl::expected<void, Error> extend(model_ptr<Array> const& other);

public:
    explicit Array(detail::mp_key key) : BaseArray<ModelPool, ModelNode>(key) {}
    using BaseArray::BaseArray;

protected:
};

/** Model Node for an object from which typed/untyped objects may be derived. */

template <class ModelType, class ModelNodeType>
struct BaseObject : public MandatoryDerivedModelNodeBase<ModelType>
{
    friend class ModelPool;
    friend class bitsery::Access;

public:
    explicit BaseObject(detail::mp_key key) : MandatoryDerivedModelNodeBase<ModelType>(key) {}
    BaseObject(ModelConstPtr pool, ModelNodeAddress, detail::mp_key key);
    BaseObject(ArrayIndex members, ModelConstPtr pool, ModelNodeAddress, detail::mp_key key);

    /**
     * Append a named reference to an existing, nonempty node from this model.
     * Duplicate names remain separate entries; get() returns the first one.
     */
    template<class OtherModelNodeType>
    requires std::derived_from<OtherModelNodeType, ModelNodeType>
    tl::expected<std::reference_wrapper<BaseObject<ModelType, ModelNodeType>>, Error>
    addField(std::string_view const& name, model_ptr<OtherModelNodeType> const& value) {
        return addFieldInternal(name, static_cast<ModelNode::Ptr>(value));
    }

    [[nodiscard]] TypeId schema() const override;

    /** Attach a model-local schema ID; does not validate fields against the schema. */
    auto setSchema(TypeId schemaId) -> tl::expected<void, Error>;

    [[nodiscard]] ValueType type() const override;
    [[nodiscard]] ModelNode::Ptr at(int64_t) const override;
    [[nodiscard]] uint32_t size() const override;
    [[nodiscard]] ModelNode::Ptr get(const StringId &) const override;
    [[nodiscard]] StringId keyAt(int64_t) const override;
    bool iterate(ModelNode::IterCallback const& cb) const override;  // NOLINT (allow discard)

protected:
    /**
     * Object fields are stored in the model's shared object-field arena.
     */
    using Storage = ArrayArena<detail::ObjectField, detail::ColumnPageSize*2>;
    using ModelNode::model_;
    using MandatoryDerivedModelNodeBase<ModelType>::model;

    BaseObject() = delete;

    tl::expected<std::reference_wrapper<BaseObject<ModelType, ModelNodeType>>, Error>
    addFieldInternal(std::string_view const& name, ModelNode::Ptr const& value={});

    Storage* storage_ = nullptr;
    ArrayIndex members_ = InvalidArrayIndex;
};

/** Model Node for an object. */

struct Object : public BaseObject<ModelPool, ModelNode>
{
    friend class ModelPool;
    friend class bitsery::Access;

    using BaseObject<ModelPool, ModelNode>::get;
    using BaseObject<ModelPool, ModelNode>::addField;

    tl::expected<void, Error> addBool(std::string_view const& name, bool value);
    tl::expected<void, Error> addField(std::string_view const& name, uint16_t value);
    tl::expected<void, Error> addField(std::string_view const& name, int16_t value);
    tl::expected<void, Error> addField(std::string_view const& name, int64_t const& value);
    tl::expected<void, Error> addField(std::string_view const& name, double const& value);
    tl::expected<void, Error> addField(std::string_view const& name, std::string_view const& value);

    [[nodiscard]] tl::expected<ModelNode::Ptr, Error> get(std::string_view const& fieldName) const;

    /**
     * Append fields from `other`, which must belong to the same model.
     * Preserve duplicate names and share child addresses. An error may leave
     * fields already appended; this operation does not deep-copy values.
     */
    tl::expected<void, Error> extend(model_ptr<Object> const& other);

public:
    explicit Object(detail::mp_key key) : BaseObject<ModelPool, ModelNode>(key) {}
    using BaseObject<ModelPool, ModelNode>::BaseObject;

protected:
};

/**
 * Object with extra procedural fields.
 *
 * Object whose computed fields precede its stored fields in lookup and traversal.
 * Getters run on every access and must return a nonempty node. MaxProceduralFields
 * is inline storage capacity, not a hard limit on the number of computed fields.
 */

template<uint16_t MaxProceduralFields, class LambdaThisType=Object, class ModelPoolDerivedModel=ModelPool>
class ProceduralObject : public Object
{
public:
    using ModelType = ModelPoolDerivedModel;

    [[nodiscard]] ModelNode::Ptr at(int64_t i) const override {
        if (i < fields_.size())
            return fields_[i].second(static_cast<LambdaThisType const&>(*this));
        if (members_ != InvalidArrayIndex)
            return Object::at(i - fields_.size());
        return {};
    }

    [[nodiscard]] uint32_t size() const override {
        return fields_.size() + (members_ != InvalidArrayIndex ? Object::size() : 0);
    }

    [[nodiscard]] ModelNode::Ptr get(const StringId & field) const override {
        for (auto const& [k, v] : fields_)
            if (k == field)
                return v(static_cast<LambdaThisType const&>(*this));
        if (members_ != InvalidArrayIndex)
            return Object::get(field);
        return {};
    }

    [[nodiscard]] StringId keyAt(int64_t i) const override {
        if (i < fields_.size())
            return fields_[i].first;
        if (members_ != InvalidArrayIndex)
            return Object::keyAt(i - fields_.size());
        return StringPool::Empty;
    }

    bool iterate(IterCallback const& cb) const override {  // NOLINT (allow discard)
        for (auto const& [k, v] : fields_) {
            auto vv = v(static_cast<LambdaThisType const&>(*this));
            if (!cb(*vv))
                return false;
        }
        if (members_ != InvalidArrayIndex)
            return Object::iterate(cb);
        return true;
    }

    inline ModelPoolDerivedModel& model() const {return *modelPtr<ModelPoolDerivedModel>();}  // NOLINT

public:
    explicit ProceduralObject(detail::mp_key key) : Object(key) {}
    ProceduralObject(ArrayIndex i, ModelConstPtr pool, ModelNodeAddress a, detail::mp_key key)
        : Object(i, std::move(pool), a, key) {}

    ProceduralObject(ModelConstPtr pool, ModelNodeAddress a, detail::mp_key key)
        : Object(InvalidArrayIndex, std::move(pool), a, key) {}

protected:
    ProceduralObject() = delete;

    sfl::small_vector<
        std::pair<StringId, std::function<ModelNode::Ptr(LambdaThisType const&)>>,
        MaxProceduralFields> fields_;
};

}
