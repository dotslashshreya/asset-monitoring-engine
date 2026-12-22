#include "assetd/ring_buffer.hpp"

#include <gtest/gtest.h>

#include <iterator>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

using assetd::RingBuffer;

namespace {

template <typename T>
std::vector<T> contents(const RingBuffer<T>& rb) {
    return {rb.begin(), rb.end()};
}

/// Counts live instances, so a test can prove every object built in the buffer is destroyed
/// exactly once: no leaks and no double destruction.
struct Tracked {
    static inline int live = 0;
    int value;

    explicit Tracked(int v) : value(v) { ++live; }
    Tracked(const Tracked& other) : value(other.value) { ++live; }
    Tracked(Tracked&& other) noexcept : value(other.value) { ++live; }
    Tracked& operator=(const Tracked&) = default;
    Tracked& operator=(Tracked&&) noexcept = default;
    ~Tracked() { --live; }
};

/// Copy constructor throws once a countdown reaches zero.
struct FragileCopy {
    static inline int live = 0;
    static inline int copies_before_throw = -1;  // -1: never throw
    int value;

    explicit FragileCopy(int v) : value(v) { ++live; }
    FragileCopy(const FragileCopy& other) : value(other.value) {
        if (copies_before_throw == 0) {
            throw std::runtime_error("copy failed");
        }
        if (copies_before_throw > 0) {
            --copies_before_throw;
        }
        ++live;
    }
    FragileCopy& operator=(const FragileCopy&) = default;
    ~FragileCopy() { --live; }
};

}  // namespace

// The type-level promises, checked at compile time.
static_assert(std::is_nothrow_move_constructible_v<RingBuffer<std::string>>);
static_assert(std::is_nothrow_move_assignable_v<RingBuffer<std::string>>);
static_assert(std::is_copy_constructible_v<RingBuffer<std::string>>);
static_assert(!std::is_copy_constructible_v<RingBuffer<std::unique_ptr<int>>>,
              "copy operations are constrained away when T itself cannot be copied");
static_assert(std::forward_iterator<RingBuffer<int>::iterator>);
static_assert(std::forward_iterator<RingBuffer<int>::const_iterator>);

TEST(RingBuffer, RejectsZeroCapacity) {
    EXPECT_THROW({ RingBuffer<int> rb(0); }, std::invalid_argument);
}

TEST(RingBuffer, FillsThenOverwritesOldest) {
    RingBuffer<int> rb(3);
    EXPECT_TRUE(rb.empty());
    rb.push(1);
    rb.push(2);
    rb.push(3);
    EXPECT_TRUE(rb.full());
    EXPECT_EQ(contents(rb), (std::vector<int>{1, 2, 3}));

    rb.push(4);
    rb.push(5);
    EXPECT_EQ(rb.size(), 3u);
    EXPECT_EQ(contents(rb), (std::vector<int>{3, 4, 5}));
    EXPECT_EQ(rb.front(), 3);
    EXPECT_EQ(rb.back(), 5);
}

TEST(RingBuffer, IndexZeroIsOldestAndAtChecksBounds) {
    RingBuffer<int> rb(2);
    rb.push(10);
    rb.push(20);
    rb.push(30);
    EXPECT_EQ(rb[0], 20);
    EXPECT_EQ(rb[1], 30);
    EXPECT_EQ(rb.at(1), 30);
    EXPECT_THROW((void)rb.at(2), std::out_of_range);
}

TEST(RingBuffer, PopFrontRemovesOldest) {
    RingBuffer<int> rb(3);
    rb.push(1);
    rb.push(2);
    rb.push(3);
    rb.push(4);  // wraps
    rb.pop_front();
    EXPECT_EQ(contents(rb), (std::vector<int>{3, 4}));
    rb.pop_front();
    rb.pop_front();
    EXPECT_TRUE(rb.empty());
    EXPECT_THROW(rb.pop_front(), std::out_of_range);
}

TEST(RingBuffer, IteratorsWorkWithStandardAlgorithms) {
    RingBuffer<double> rb(4);
    for (const double v : {1.0, 2.0, 3.0, 4.0, 5.0, 6.0}) {
        rb.push(v);
    }
    EXPECT_DOUBLE_EQ(std::accumulate(rb.begin(), rb.end(), 0.0) / static_cast<double>(rb.size()), 4.5);
}

TEST(RingBuffer, CopyIsDeepAndIndependent) {
    RingBuffer<std::string> original(3);
    original.push("a");
    original.push("b");
    original.push("c");
    original.push("d");  // head is no longer at slot 0

    RingBuffer<std::string> copy(original);
    original.push("e");
    original.front() = "changed";

    EXPECT_EQ(contents(copy), (std::vector<std::string>{"b", "c", "d"}));
    EXPECT_EQ(copy.capacity(), 3u);
    copy.push("x");  // the copy works on its own storage
    EXPECT_EQ(contents(copy), (std::vector<std::string>{"c", "d", "x"}));
}

TEST(RingBuffer, CopyAssignmentReplacesContentsAndSurvivesSelfAssignment) {
    RingBuffer<std::string> a(2);
    a.push("one");
    RingBuffer<std::string> b(5);
    b.push("x");
    b.push("y");
    b.push("z");

    b = a;
    EXPECT_EQ(b.capacity(), 2u);
    EXPECT_EQ(contents(b), (std::vector<std::string>{"one"}));

    RingBuffer<std::string>& alias = a;
    a = alias;
    EXPECT_EQ(contents(a), (std::vector<std::string>{"one"}));
}

TEST(RingBuffer, MoveConstructionStealsStorageAndEmptiesSource) {
    RingBuffer<std::string> source(2);
    source.push("long enough to live on the heap, not in the small-string buffer");
    const std::string* element = &source.front();

    RingBuffer<std::string> moved(std::move(source));
    EXPECT_EQ(&moved.front(), element) << "a move must not copy the elements";
    EXPECT_EQ(moved.size(), 1u);

    EXPECT_TRUE(source.empty());  // NOLINT(bugprone-use-after-move): checking the moved-from state
    EXPECT_EQ(source.capacity(), 0u);
    EXPECT_THROW(source.push("x"), std::logic_error);

    source = RingBuffer<std::string>(4);  // a moved-from buffer can be given new storage
    source.push("again");
    EXPECT_EQ(source.size(), 1u);
}

TEST(RingBuffer, MoveAssignmentReleasesPreviousContents) {
    Tracked::live = 0;
    {
        RingBuffer<Tracked> a(3);
        a.emplace(1);
        a.emplace(2);
        RingBuffer<Tracked> b(3);
        b.emplace(7);
        EXPECT_EQ(Tracked::live, 3);

        b = std::move(a);  // b's old element must be destroyed, a's two transferred
        EXPECT_EQ(Tracked::live, 2);
        EXPECT_EQ(b.front().value, 1);
    }
    EXPECT_EQ(Tracked::live, 0);
}

TEST(RingBuffer, EveryElementIsDestroyedExactlyOnce) {
    Tracked::live = 0;
    {
        RingBuffer<Tracked> rb(4);
        for (int i = 0; i < 10; ++i) {
            rb.emplace(i);  // overwrites destroy the evicted element
        }
        EXPECT_EQ(Tracked::live, 4);

        RingBuffer<Tracked> copy(rb);
        EXPECT_EQ(Tracked::live, 8);
        RingBuffer<Tracked> moved(std::move(copy));
        EXPECT_EQ(Tracked::live, 8);
        rb.pop_front();
        EXPECT_EQ(Tracked::live, 7);
        rb.clear();
        EXPECT_EQ(Tracked::live, 4);
    }
    EXPECT_EQ(Tracked::live, 0);
}

TEST(RingBuffer, CopyConstructorCleansUpWhenAnElementCopyThrows) {
    FragileCopy::live = 0;
    {
        RingBuffer<FragileCopy> rb(4);
        rb.emplace(1);
        rb.emplace(2);
        rb.emplace(3);
        ASSERT_EQ(FragileCopy::live, 3);

        FragileCopy::copies_before_throw = 2;  // the third element's copy throws
        EXPECT_THROW({ RingBuffer<FragileCopy> copy(rb); }, std::runtime_error);
        FragileCopy::copies_before_throw = -1;

        // The two partial copies were destroyed; AddressSanitizer would flag the leaked block.
        EXPECT_EQ(FragileCopy::live, 3);
    }
    EXPECT_EQ(FragileCopy::live, 0);
}

TEST(RingBuffer, CopyAssignmentGivesStrongGuarantee) {
    RingBuffer<FragileCopy> target(2);
    target.emplace(42);
    RingBuffer<FragileCopy> source(2);
    source.emplace(1);
    source.emplace(2);

    FragileCopy::copies_before_throw = 1;
    EXPECT_THROW(target = source, std::runtime_error);
    FragileCopy::copies_before_throw = -1;

    ASSERT_EQ(target.size(), 1u);  // untouched
    EXPECT_EQ(target.front().value, 42);
}

TEST(RingBuffer, PushingTheOldestElementWhileFullIsSafe) {
    // The new value must be built before the oldest slot is destroyed, or this would read a
    // destroyed string. Long strings make AddressSanitizer catch it if that ever regresses.
    RingBuffer<std::string> rb(2);
    rb.push(std::string(64, 'a'));
    rb.push(std::string(64, 'b'));
    rb.push(rb.front());
    EXPECT_EQ(contents(rb), (std::vector<std::string>{std::string(64, 'b'), std::string(64, 'a')}));
}

TEST(RingBuffer, HoldsMoveOnlyTypes) {
    RingBuffer<std::unique_ptr<int>> rb(2);
    rb.push(std::make_unique<int>(1));
    rb.push(std::make_unique<int>(2));
    rb.push(std::make_unique<int>(3));
    EXPECT_EQ(*rb.front(), 2);
    EXPECT_EQ(*rb.back(), 3);

    RingBuffer<std::unique_ptr<int>> moved(std::move(rb));
    EXPECT_EQ(*moved.front(), 2);
}

TEST(RingBuffer, DoesNotNeedADefaultConstructor) {
    struct NoDefault {
        explicit NoDefault(int v) : value(v) {}
        int value;
    };
    static_assert(!std::is_default_constructible_v<NoDefault>);
    RingBuffer<NoDefault> rb(2);
    rb.emplace(5);
    EXPECT_EQ(rb.front().value, 5);
}
