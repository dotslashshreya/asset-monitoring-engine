#pragma once

#include <concepts>
#include <cstddef>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace assetd {

/// Fixed-capacity circular buffer. When it is full, push() overwrites the oldest element.
///
/// Storage is one raw allocation made in the constructor. Elements are built in place with
/// std::construct_at and torn down with std::destroy_at, so:
///   * T needs no default constructor (slots past size() hold no object at all);
///   * nothing is allocated after construction, which suits a hot ingest path;
///   * the class owns raw memory, so it defines all five special members (rule of five).
///
/// Index 0 is always the oldest element and size() - 1 the newest.
template <typename T>
class RingBuffer {
    template <bool IsConst>
    class Iterator;

public:
    using value_type = T;
    using size_type = std::size_t;
    using reference = T&;
    using const_reference = const T&;
    using iterator = Iterator<false>;
    using const_iterator = Iterator<true>;

    explicit RingBuffer(size_type capacity) {
        if (capacity == 0) {
            throw std::invalid_argument("RingBuffer capacity must be at least 1");
        }
        data_ = std::allocator<T>{}.allocate(capacity);
        capacity_ = capacity;
    }

    ~RingBuffer() {
        destroy_all();
        deallocate();
    }

    /// Deep copy, laid out oldest-first. If copying an element throws, the copies made so
    /// far are destroyed and the memory freed before the exception escapes. (The destructor
    /// does not run for an object whose constructor threw, so this cleanup is manual.)
    RingBuffer(const RingBuffer& other)
        requires std::copy_constructible<T>
    {
        if (other.capacity_ == 0) {
            return;  // copying a moved-from buffer gives another empty one
        }
        data_ = std::allocator<T>{}.allocate(other.capacity_);
        capacity_ = other.capacity_;
        try {
            for (size_type i = 0; i < other.size_; ++i) {
                std::construct_at(data_ + i, other[i]);
                ++size_;
            }
        } catch (...) {
            destroy_all();
            deallocate();
            throw;
        }
    }

    /// Copy-and-swap: build the copy first, then swap it in. If the copy throws, *this is
    /// untouched (strong guarantee). Self-assignment needs no special case to be correct.
    RingBuffer& operator=(const RingBuffer& other)
        requires std::copy_constructible<T>
    {
        RingBuffer copy(other);
        swap(copy);
        return *this;
    }

    /// Steals the allocation. noexcept matters: containers such as std::vector only move
    /// elements during reallocation if the move constructor cannot throw.
    RingBuffer(RingBuffer&& other) noexcept
        : data_(std::exchange(other.data_, nullptr)),
          capacity_(std::exchange(other.capacity_, 0)),
          head_(std::exchange(other.head_, 0)),
          size_(std::exchange(other.size_, 0)) {}

    RingBuffer& operator=(RingBuffer&& other) noexcept {
        if (this != &other) {
            destroy_all();
            deallocate();
            data_ = std::exchange(other.data_, nullptr);
            capacity_ = std::exchange(other.capacity_, 0);
            head_ = std::exchange(other.head_, 0);
            size_ = std::exchange(other.size_, 0);
        }
        return *this;
    }

    void swap(RingBuffer& other) noexcept {
        std::swap(data_, other.data_);
        std::swap(capacity_, other.capacity_);
        std::swap(head_, other.head_);
        std::swap(size_, other.size_);
    }
    friend void swap(RingBuffer& a, RingBuffer& b) noexcept { a.swap(b); }

    void push(const T& value) { emplace(value); }
    void push(T&& value) { emplace(std::move(value)); }

    /// Appends a new newest element, overwriting the oldest one if the buffer is full.
    template <typename... Args>
    T& emplace(Args&&... args) {
        if (capacity_ == 0) {
            throw std::logic_error("RingBuffer has no storage (was it moved from?)");
        }
        if (size_ < capacity_) {
            T* slot = data_ + physical(size_);
            std::construct_at(slot, std::forward<Args>(args)...);
            ++size_;
            return *slot;
        }
        // Full. Build the new value before dropping the oldest one: the arguments may refer
        // to that very element (rb.push(rb.front())), and if T's constructor throws here
        // nothing has changed yet.
        T incoming(std::forward<Args>(args)...);
        std::destroy_at(data_ + head_);
        head_ = (head_ + 1) % capacity_;
        --size_;
        // The freed slot is now the back. If this move throws, the buffer has simply lost
        // its oldest element, which still leaves it valid (basic guarantee).
        T* slot = data_ + physical(size_);
        std::construct_at(slot, std::move(incoming));
        ++size_;
        return *slot;
    }

    /// Removes the oldest element.
    void pop_front() {
        if (size_ == 0) {
            throw std::out_of_range("pop_front on an empty RingBuffer");
        }
        std::destroy_at(data_ + head_);
        head_ = (head_ + 1) % capacity_;
        --size_;
    }

    void clear() noexcept { destroy_all(); }

    /// Unchecked access; 0 is the oldest element.
    [[nodiscard]] T& operator[](size_type i) noexcept { return data_[physical(i)]; }
    [[nodiscard]] const T& operator[](size_type i) const noexcept { return data_[physical(i)]; }

    [[nodiscard]] T& at(size_type i) {
        check_index(i);
        return (*this)[i];
    }
    [[nodiscard]] const T& at(size_type i) const {
        check_index(i);
        return (*this)[i];
    }

    [[nodiscard]] T& front() noexcept { return (*this)[0]; }
    [[nodiscard]] const T& front() const noexcept { return (*this)[0]; }
    [[nodiscard]] T& back() noexcept { return (*this)[size_ - 1]; }
    [[nodiscard]] const T& back() const noexcept { return (*this)[size_ - 1]; }

    [[nodiscard]] size_type size() const noexcept { return size_; }
    [[nodiscard]] size_type capacity() const noexcept { return capacity_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] bool full() const noexcept { return capacity_ != 0 && size_ == capacity_; }

    [[nodiscard]] iterator begin() noexcept { return iterator(this, 0); }
    [[nodiscard]] iterator end() noexcept { return iterator(this, size_); }
    [[nodiscard]] const_iterator begin() const noexcept { return const_iterator(this, 0); }
    [[nodiscard]] const_iterator end() const noexcept { return const_iterator(this, size_); }
    [[nodiscard]] const_iterator cbegin() const noexcept { return begin(); }
    [[nodiscard]] const_iterator cend() const noexcept { return end(); }

private:
    /// Forward iterator in logical (oldest to newest) order.
    template <bool IsConst>
    class Iterator {
        using Owner = std::conditional_t<IsConst, const RingBuffer, RingBuffer>;

    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = T;
        using difference_type = std::ptrdiff_t;
        using pointer = std::conditional_t<IsConst, const T*, T*>;
        using reference = std::conditional_t<IsConst, const T&, T&>;

        Iterator() = default;
        Iterator(Owner* owner, size_type index) noexcept : owner_(owner), index_(index) {}

        reference operator*() const noexcept { return (*owner_)[index_]; }
        pointer operator->() const noexcept { return &(*owner_)[index_]; }

        Iterator& operator++() noexcept {
            ++index_;
            return *this;
        }
        Iterator operator++(int) noexcept {
            Iterator before = *this;
            ++index_;
            return before;
        }

        friend bool operator==(const Iterator& a, const Iterator& b) noexcept {
            return a.owner_ == b.owner_ && a.index_ == b.index_;
        }

    private:
        Owner* owner_ = nullptr;
        size_type index_ = 0;
    };

    [[nodiscard]] size_type physical(size_type logical) const noexcept {
        return (head_ + logical) % capacity_;
    }

    void check_index(size_type i) const {
        if (i >= size_) {
            throw std::out_of_range("RingBuffer index out of range");
        }
    }

    void destroy_all() noexcept {
        for (size_type i = 0; i < size_; ++i) {
            std::destroy_at(data_ + physical(i));
        }
        size_ = 0;
        head_ = 0;
    }

    void deallocate() noexcept {
        if (data_ != nullptr) {
            std::allocator<T>{}.deallocate(data_, capacity_);
            data_ = nullptr;
        }
        capacity_ = 0;
    }

    T* data_ = nullptr;
    size_type capacity_ = 0;
    size_type head_ = 0;  // physical index of the oldest element
    size_type size_ = 0;
};

}  // namespace assetd
