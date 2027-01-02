#pragma once
#include "decoder.hpp"
#include <algorithm>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
namespace regml {
struct ArrayValue;
struct PackageString {
    std::string_view value;
    bool operator==(const PackageString &) const = default;
};
struct FunctionReference {
    std::uint32_t symbol_id = 0;
};
struct StructValue;
// GML structs are owned and copied by the VM thread. A small intrusive pointer
// avoids atomic shared_ptr refcounts in the Wii U runtime.
class StructPtr {
  public:
    StructPtr() = default;
    explicit StructPtr(StructValue *value) noexcept : value_(value) {}
    StructPtr(const StructPtr &other) noexcept;
    StructPtr(StructPtr &&other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    ~StructPtr();
    StructPtr &operator=(StructPtr other) noexcept {
        std::swap(value_, other.value_);
        return *this;
    }
    StructValue *get() const noexcept { return value_; }
    StructValue &operator*() const noexcept { return *value_; }
    StructValue *operator->() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ != nullptr; }

  private:
    StructValue *value_ = nullptr;
};
struct CallableValue;
// GML callables are created, copied, and invoked by the VM thread only.
// Keep their reference count non-atomic for console targets where atomic
// shared_ptr increments are not reliably emulated.
class CallablePtr {
  public:
    CallablePtr() = default;
    explicit CallablePtr(CallableValue *value) noexcept : value_(value) {}
    CallablePtr(const CallablePtr &other) noexcept;
    CallablePtr(CallablePtr &&other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    ~CallablePtr();
    CallablePtr &operator=(CallablePtr other) noexcept {
        std::swap(value_, other.value_);
        return *this;
    }
    CallableValue *get() const noexcept { return value_; }
    CallableValue &operator*() const noexcept { return *value_; }
    CallableValue *operator->() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ != nullptr; }

  private:
    CallableValue *value_ = nullptr;
};
// not thread safe; the VM thread owns the arrays
class ArrayPtr {
  public:
    ArrayPtr() = default;
    explicit ArrayPtr(ArrayValue *value) noexcept;
    ArrayPtr(const ArrayPtr &other) noexcept;
    ArrayPtr(ArrayPtr &&other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    ~ArrayPtr();
    ArrayPtr &operator=(ArrayPtr other) noexcept {
        std::swap(value_, other.value_);
        return *this;
    }
    ArrayValue *get() const noexcept { return value_; }
    ArrayValue *operator->() const noexcept { return value_; }
    ArrayValue &operator*() const noexcept { return *value_; }
    explicit operator bool() const noexcept { return value_ != nullptr; }
    std::size_t use_count() const noexcept;

  private:
    ArrayValue *value_ = nullptr;
};
// GML strings are immutable values that get copied a lot (every variable read
// pushes a copy). Share one heap buffer with a plain refcount and copy only on
// write, so reading a dialogue line no longer allocates and copies it.
class GmlString {
    struct Rep {
        std::size_t references = 1;
        std::string text;
    };

  public:
    GmlString() : rep_(nullptr) {}
    GmlString(std::string text) : rep_(make(std::string_view(text))) {
        if (!rep_)
            rep_ = new Rep{1, std::move(text)};
    }
    GmlString(std::string_view text) : rep_(make(text)) {
        if (!rep_)
            rep_ = new Rep{1, std::string(text)};
    }
    GmlString(const char *text) : GmlString(std::string_view(text)) {}
    GmlString(const GmlString &other) noexcept : rep_(other.rep_) {
        if (rep_)
            ++rep_->references;
    }
    GmlString(GmlString &&other) noexcept : rep_(std::exchange(other.rep_, nullptr)) {}
    GmlString &operator=(GmlString other) noexcept {
        std::swap(rep_, other.rep_);
        return *this;
    }
    ~GmlString() {
        if (rep_ && --rep_->references == 0)
            delete rep_;
    }
    const std::string &str() const noexcept { return rep_ ? rep_->text : empty_string(); }
    operator const std::string &() const noexcept { return str(); }
    operator std::string_view() const noexcept { return str(); }
    // Unshares the buffer before handing out a mutable reference.
    std::string &mut() {
        if (!rep_)
            rep_ = new Rep{};
        else if (rep_->references > 1) {
            auto *copy = new Rep{1, rep_->text};
            --rep_->references;
            rep_ = copy;
        }
        return rep_->text;
    }
    std::size_t size() const noexcept { return str().size(); }
    std::size_t length() const noexcept { return str().size(); }
    bool empty() const noexcept { return str().empty(); }
    const char *data() const noexcept { return str().data(); }
    const char *c_str() const noexcept { return str().c_str(); }
    char operator[](std::size_t index) const noexcept { return str()[index]; }
    auto begin() const noexcept { return str().begin(); }
    auto end() const noexcept { return str().end(); }
    char back() const noexcept { return str().back(); }
    friend bool operator==(const GmlString &a, const GmlString &b) noexcept {
        return a.rep_ == b.rep_ || a.str() == b.str();
    }
    friend bool operator==(const GmlString &a, std::string_view b) noexcept { return a.str() == b; }
    friend bool operator==(const GmlString &a, const char *b) noexcept { return a.str() == b; }
    friend bool operator==(const GmlString &a, const std::string &b) noexcept { return a.str() == b; }

  private:
    // Empty and one-byte strings (string_char_at, chr, ...) come from a shared
    // table instead of the heap. The table keeps one reference forever.
    static Rep *make(std::string_view text) {
        if (text.size() > 1)
            return nullptr;
        static Rep *const table = [] {
            auto *reps = new Rep[257];
            for (int i = 0; i < 256; ++i)
                reps[i].text.assign(1, static_cast<char>(i));
            return reps;
        }();
        Rep *rep = text.empty() ? &table[256] : &table[static_cast<unsigned char>(text[0])];
        ++rep->references;
        return rep;
    }
    static const std::string &empty_string() noexcept {
        static const std::string empty;
        return empty;
    }
    Rep *rep_;
};
using Value = std::variant<std::int32_t,
                           double,
                           bool,
                           GmlString,
                           PackageString,
                           std::monostate,
                           ArrayPtr,
                           FunctionReference,
                           CallablePtr,
                           StructPtr>;
struct CallableValue {
    std::size_t references = 1;
    std::function<Value(std::span<const Value>, std::optional<int>)> invoke;
    std::uint32_t symbol_id = Instruction::no_symbol;
    StructPtr bound_struct;
    StructPtr properties;
    bool bound = false;
};
inline CallablePtr::CallablePtr(const CallablePtr &other) noexcept : value_(other.value_) {
    if (value_)
        ++value_->references;
}
inline CallablePtr::~CallablePtr() {
    if (value_ && --value_->references == 0)
        delete value_;
}
inline CallablePtr make_callable() {
    return CallablePtr{new CallableValue};
}
inline bool value_is_string(const Value &value) noexcept {
    return std::holds_alternative<GmlString>(value) || std::holds_alternative<PackageString>(value);
}
inline std::string_view value_string_view(const Value &value) noexcept {
    if (const auto *string = std::get_if<GmlString>(&value))
        return *string;
    if (const auto *string = std::get_if<PackageString>(&value))
        return string->value;
    return {};
}
struct ArrayValue {
    ArrayValue() = default;
    ArrayValue(const ArrayValue &other) : elements(other.elements), row_lengths(other.row_lengths) {}
    ArrayValue &operator=(const ArrayValue &other) {
        if (this != &other) {
            elements = other.elements;
            elements.note_structure_change();
            row_lengths = other.row_lengths;
        }
        return *this;
    }
    class Elements {
      public:
        // Changes whenever an element is added or removed or the dense storage moves, so pointers
        // from find() stay good while it holds (and the array is the same, see serial()).
        std::uint32_t structure() const noexcept { return structure_; }
        void note_structure_change() noexcept { ++structure_; }
        Value *find(std::int32_t index) noexcept {
            if (index >= 0 && static_cast<std::size_t>(index) < dense_.size()) {
                const auto position = static_cast<std::size_t>(index);
                return present_[position] != 0 ? &dense_[position] : nullptr;
            }
            const auto found = sparse_.find(index);
            return found == sparse_.end() ? nullptr : &found->second;
        }
        const Value *find(std::int32_t index) const noexcept {
            if (index >= 0 && static_cast<std::size_t>(index) < dense_.size()) {
                const auto position = static_cast<std::size_t>(index);
                return present_[position] != 0 ? &dense_[position] : nullptr;
            }
            const auto found = sparse_.find(index);
            return found == sparse_.end() ? nullptr : &found->second;
        }
        Value &operator[](std::int32_t index) {
            if (dense_candidate(index)) {
                const auto position = static_cast<std::size_t>(index);
                if (position >= dense_.size()) {
                    dense_.resize(position + 1);
                    present_.resize(position + 1);
                    ++structure_;
                }
                if (present_[position] == 0) {
                    present_[position] = 1;
                    ++dense_count_;
                }
                return dense_[position];
            }
            const auto [found, inserted] = sparse_.try_emplace(index);
            if (inserted)
                ++structure_;
            return found->second;
        }
        Value &at(std::int32_t index) {
            if (auto *value = find(index))
                return *value;
            throw std::out_of_range("array element not found");
        }
        const Value &at(std::int32_t index) const {
            if (const auto *value = find(index))
                return *value;
            throw std::out_of_range("array element not found");
        }
        void emplace(std::int32_t index, const Value &value) {
            if (!find(index))
                (*this)[index] = value;
        }
        bool contains(std::int32_t index) const noexcept { return find(index) != nullptr; }
        std::size_t size() const noexcept { return dense_count_ + sparse_.size(); }
        void erase(std::int32_t index) {
            ++structure_;
            if (index >= 0 && static_cast<std::size_t>(index) < dense_.size()) {
                const auto position = static_cast<std::size_t>(index);
                if (present_[position] != 0) {
                    dense_[position] = std::monostate{};
                    present_[position] = 0;
                    --dense_count_;
                }
                return;
            }
            sparse_.erase(index);
        }
        void reserve_dense(std::size_t count) {
            const auto reserved = std::min(count, dense_index_limit_);
            ++structure_;
            dense_.reserve(reserved);
            present_.reserve(reserved);
        }
        template <class Function> void for_each(Function &&function) const {
            for (std::size_t i = 0; i < dense_.size(); ++i)
                if (present_[i])
                    function(static_cast<std::int32_t>(i), dense_[i]);
            for (const auto &[index, value] : sparse_)
                function(index, value);
        }

      private:
#if REGML_WII || REGML_DSI || REGML_LOW_MEMORY
        static constexpr std::size_t dense_index_limit_ = 262144;
#else
        static constexpr std::size_t dense_index_limit_ = 1'000'000;
#endif
        std::vector<Value> dense_;
        std::vector<std::uint8_t> present_;
        std::unordered_map<std::int32_t, Value> sparse_;
        std::size_t dense_count_ = 0;
        std::uint32_t structure_ = 0;

        bool dense_candidate(std::int32_t index) const noexcept {
            return index >= 0 && static_cast<std::size_t>(index) < dense_index_limit_ &&
                   static_cast<std::size_t>(index) <= dense_.size() + 1024;
        }
    } elements;
    std::unordered_map<std::int32_t, std::int32_t> row_lengths;

    // Different for every array made (copies too), so a cached pointer to one is not taken
    // for a later array at the same address.
    std::uint32_t serial() const noexcept { return serial_; }

  private:
    friend class ArrayPtr;
    std::size_t references_ = 0;
    static std::uint32_t next_serial() noexcept {
        static std::uint32_t counter = 0;
        return ++counter;
    }
    std::uint32_t serial_ = next_serial();
};
inline ArrayPtr::ArrayPtr(ArrayValue *value) noexcept : value_(value) {
    if (value_)
        ++value_->references_;
}
inline ArrayPtr::ArrayPtr(const ArrayPtr &other) noexcept : ArrayPtr(other.value_) {}
inline ArrayPtr::~ArrayPtr() {
    if (value_ && --value_->references_ == 0)
        delete value_;
}
inline std::size_t ArrayPtr::use_count() const noexcept {
    return value_ ? value_->references_ : 0;
}
struct VariableStoreHash {
    using is_transparent = void;
    // FNV-1a over the bytes, folded so the low bits (the power-of-two bucket) see the high ones.
    // Variable names are short; libstdc++'s hash reads 4-byte words through memcpy calls, about
    // 2500 a frame in busy rooms on the DSi.
    [[nodiscard]] std::size_t operator()(std::string_view value) const noexcept {
        std::uint32_t hash = 2166136261u;
        for (const char c : value)
            hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;
        return static_cast<std::size_t>(hash ^ (hash >> 15));
    }
};
// Where the DSi keeps every variable. A node of the table below was 40 bytes in a block of its own
// of 48, and its value lay across two lines of the cache as often as not; half of a busy frame was
// waiting for main RAM. Here a node is 32 bytes, a line of the cache, with no block header: from
// slabs of 2 KB, given back to the heap when nothing is left in one.
#if REGML_DSI || defined(REGML_VARIABLE_POOL)
#define REGML_POOLED_VARIABLES 1
} // namespace regml
template <> struct std::__detail::_Hash_node_value<std::pair<const std::string_view, regml::Value>, true>
    : std::__detail::_Hash_node_code_cache<true> {
    // The library's, with the hash next to the link instead of after the value. Aligned as the
    // two are, so that nothing is left between: the slabs align the whole.
    using value_type = std::pair<const std::string_view, regml::Value>;
    alignas(std::size_t) unsigned char storage[sizeof(value_type)];
    [[gnu::always_inline]] value_type *_M_valptr() noexcept { return reinterpret_cast<value_type *>(storage); }
    [[gnu::always_inline]] const value_type *_M_valptr() const noexcept {
        return reinterpret_cast<const value_type *>(storage);
    }
    [[gnu::always_inline]] value_type &_M_v() noexcept { return *_M_valptr(); }
    [[gnu::always_inline]] const value_type &_M_v() const noexcept { return *_M_valptr(); }
};
namespace regml {
void *variable_slab_new();                 // kVariableSlab bytes less a heap header, aligned to kVariableSlab
void variable_slab_delete(void *) noexcept;
constexpr std::size_t kVariableSlab = 2048;
template <std::size_t Size> class VariablePool {
    static_assert(Size % alignof(void *) == 0);
    struct Slab {
        Slab *previous, *next; // of those with room
        void *freed;
        std::uint16_t used, fresh; // nodes in use; nodes given out at least once
    };
    static constexpr std::size_t kFirst = (sizeof(Slab) + 31) & ~std::size_t{31};
    static constexpr unsigned kNodes = static_cast<unsigned>((kVariableSlab - 16 - kFirst) / Size);
    static inline Slab *open_ = nullptr;
    static inline unsigned empty_ = 0; // slabs with nothing in them, kept
    static void link(Slab *slab) noexcept {
        slab->previous = nullptr;
        slab->next = open_;
        if (open_)
            open_->previous = slab;
        open_ = slab;
    }
    static void unlink(Slab *slab) noexcept {
        (slab->previous ? slab->previous->next : open_) = slab->next;
        if (slab->next)
            slab->next->previous = slab->previous;
    }

  public:
    [[gnu::noinline]] static void *take() {
        if (!open_) {
            auto *const slab = static_cast<Slab *>(variable_slab_new());
            slab->freed = nullptr;
            slab->used = slab->fresh = 0;
            link(slab);
            ++empty_;
        }
        Slab *const slab = open_;
        void *node = slab->freed;
        if (node)
            slab->freed = *static_cast<void **>(node);
        else
            node = reinterpret_cast<unsigned char *>(slab) + kFirst + slab->fresh++ * Size;
        if (slab->used++ == 0)
            --empty_;
        if (slab->used == kNodes)
            unlink(slab);
        return node;
    }
    [[gnu::noinline]] static void give(void *node) noexcept {
        auto *const slab = reinterpret_cast<Slab *>(reinterpret_cast<std::uintptr_t>(node) & ~(kVariableSlab - 1));
        *static_cast<void **>(node) = slab->freed;
        slab->freed = node;
        if (slab->used-- == kNodes)
            link(slab);
        if (slab->used == 0) {
            if (empty_ >= 2) {
                unlink(slab);
                variable_slab_delete(slab);
            } else {
                ++empty_;
            }
        }
    }
};
template <class T> struct VariableAllocator {
    using value_type = T;
    using is_always_equal = std::true_type;
    using propagate_on_container_move_assignment = std::true_type;
    VariableAllocator() = default;
    template <class U> VariableAllocator(const VariableAllocator<U> &) noexcept {}
    T *allocate(std::size_t count) {
        if constexpr (sizeof(T) > sizeof(void *))
            if (count == 1)
                return static_cast<T *>(VariablePool<sizeof(T)>::take());
        return static_cast<T *>(::operator new(count * sizeof(T)));
    }
    void deallocate(T *at, std::size_t count) noexcept {
        if constexpr (sizeof(T) > sizeof(void *))
            if (count == 1)
                return VariablePool<sizeof(T)>::give(at);
        ::operator delete(at);
    }
    template <class U> bool operator==(const VariableAllocator<U> &) const noexcept { return true; }
};
#else
template <class T> using VariableAllocator = std::allocator<T>;
#endif
// The unordered_map's own table, with power-of-two buckets: a mask finds the bucket where the
// usual prime count needs a division, a library call on the DSi's ARM9 (2 ms a frame in rainy
// rooms, every variable lookup pays it).
#ifdef __GLIBCXX__
using VariableStoreTable =
    std::_Hashtable<std::string_view, std::pair<const std::string_view, Value>,
                    VariableAllocator<std::pair<const std::string_view, Value>>, std::__detail::_Select1st,
                    std::equal_to<>, VariableStoreHash, std::__detail::_Mask_range_hashing,
                    std::__detail::_Default_ranged_hash, std::__detail::_Power2_rehash_policy,
                    std::__detail::_Hashtable_traits<true, false, true>>;
#else // other standard libraries (the PC tool on macOS) have no such knobs
using VariableStoreTable =
    std::unordered_map<std::string_view, Value, VariableStoreHash, std::equal_to<>,
                       VariableAllocator<std::pair<const std::string_view, Value>>>;
#endif
#if REGML_DSI
static_assert(sizeof(std::__detail::_Hash_node<std::pair<const std::string_view, Value>, true>) == 32);
#endif
class VariableStore : public VariableStoreTable {
    using Base = VariableStoreTable;
    // callers can copy stores out of a session, so keep the shared key strings
    // around until the program exits
    static const std::string &intern(std::string_view key) {
        static std::unordered_set<std::string, ::regml::VariableStoreHash, std::equal_to<>> keys;
        static std::mutex keys_mutex;
        const std::lock_guard lock(keys_mutex);
        const auto found = keys.find(std::string(key));
        return found == keys.end() ? *keys.emplace(key).first : *found;
    }

    // Every store has a serial number that changes whenever it drops or gives
    // away nodes (clear, erase, assignment, move, swap). The VM caches Value
    // pointers into stores together with the serial, so a cached pointer is
    // only used while the store still holds that node. A new store at a reused
    // address gets a fresh serial too.
    static inline std::uint32_t next_serial_ = 0;
    std::uint32_t serial_ = ++next_serial_;
    void touch() noexcept { serial_ = ++next_serial_; }

  public:
    using Base::Base;
    using mapped_type = Value;
    VariableStore() = default;
    VariableStore(std::initializer_list<value_type> list) : Base(list) {}
    template <class... Args> std::pair<iterator, bool> try_emplace(std::string_view key, Args &&...args) {
        const auto found = this->find(key);
        if (found != this->end())
            return {found, false};
        return Base::emplace(std::piecewise_construct, std::forward_as_tuple(key),
                             std::forward_as_tuple(std::forward<Args>(args)...));
    }
    template <class V> std::pair<iterator, bool> insert_or_assign(std::string_view key, V &&value) {
        const auto found = this->find(key);
        if (found != this->end()) {
            found->second = std::forward<V>(value);
            return {found, false};
        }
        return Base::emplace(key, std::forward<V>(value));
    }
    [[nodiscard]] bool contains(std::string_view key) const { return this->find(key) != this->end(); }
    VariableStore(const VariableStore &other) : Base(other) {}
    VariableStore(VariableStore &&other) noexcept : Base(std::move(static_cast<Base &>(other))) { other.touch(); }
    VariableStore &operator=(const VariableStore &other) {
        touch();
        Base::operator=(other);
        return *this;
    }
    VariableStore &operator=(VariableStore &&other) noexcept {
        touch();
        other.touch();
        Base::operator=(std::move(static_cast<Base &>(other)));
        return *this;
    }
    ~VariableStore() = default;
    [[nodiscard]] std::uint32_t serial() const noexcept { return serial_; }
    void clear() noexcept {
        touch();
        Base::clear();
    }
    template <class Key> size_type erase(const Key &key) {
        touch();
        return Base::erase(key);
    }
    iterator erase(const_iterator position) {
        touch();
        return Base::erase(position);
    }
    iterator erase(iterator position) {
        touch();
        return Base::erase(position);
    }
    iterator erase(const_iterator first, const_iterator last) {
        touch();
        return Base::erase(first, last);
    }
    void swap(VariableStore &other) noexcept {
        touch();
        other.touch();
        Base::swap(other);
    }

    Value &at(std::string_view key) {
        const auto found = this->find(key);
        if (found == this->end())
            throw std::out_of_range("variable not found");
        return found->second;
    }
    const Value &at(std::string_view key) const {
        const auto found = this->find(key);
        if (found == this->end())
            throw std::out_of_range("variable not found");
        return found->second;
    }
    Value &at(const char *key) { return at(std::string_view(key)); }
    const Value &at(const char *key) const { return at(std::string_view(key)); }

    Value &operator[](std::string_view key) {
        const auto found = this->find(key);
        if (found != this->end())
            return found->second;
        return this->try_emplace(intern(key)).first->second;
    }
    Value &operator[](const char *key) { return (*this)[std::string_view(key)]; }
    std::pair<iterator, bool> emplace(std::string_view key, Value value) {
        return this->try_emplace(intern(key), std::move(value));
    }
};
struct StructValue {
    std::size_t references = 1;
    VariableStore variables;
    StructPtr static_parent;
};
inline StructPtr::StructPtr(const StructPtr &other) noexcept : value_(other.value_) {
    if (value_)
        ++value_->references;
}
inline StructPtr::~StructPtr() {
    if (value_ && --value_->references == 0)
        delete value_;
}
inline StructPtr make_struct() {
    return StructPtr{new StructValue};
}
enum class VariableScope { local, self, global };
struct VariableBinding {
    VariableScope scope;
    std::string name;
};
// these offsets point to instructions, not words in the occurrence chain
struct VmBindings {
    std::unordered_map<std::size_t, VariableBinding> variables;
    std::unordered_map<std::size_t, std::string> functions;
    std::unordered_map<std::uint32_t, std::string> strings;
};
struct ExecutionContext {
    const VmBindings *bindings = nullptr;
    VariableStore locals;
    VariableStore *self = nullptr;
    VariableStore *globals = nullptr;
    std::function<Value(std::string_view, std::span<const Value>)> call_builtin;
};
struct VmOptions {
    std::size_t instruction_budget = 100'000;
    std::size_t max_stack_values = 4096;
    std::function<void(const Instruction &, std::span<const Value>)> trace;
};
struct VmResult {
    std::optional<Value> returned;
    std::size_t instructions_executed = 0;
    std::size_t peak_stack_values = 0;
};
VmResult execute_numeric(const Program &program, VmOptions options = {});
VmResult execute(const Program &program, ExecutionContext &context, VmOptions options = {});
double value_number(const Value &value);
bool value_truthy(const Value &value);
std::string value_text(const Value &value);
bool compare_numbers(double left, double right, std::uint8_t kind, double epsilon = 0.00001);
std::vector<std::uint8_t> demo_bytecode();
} // namespace regml
