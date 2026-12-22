#include "assetd/blocking_queue.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <numeric>
#include <thread>
#include <vector>

using assetd::BlockingQueue;
using namespace std::chrono_literals;

TEST(BlockingQueue, IsFifoOnOneThread) {
    BlockingQueue<int> q(4);
    EXPECT_TRUE(q.push(1));
    EXPECT_TRUE(q.push(2));
    EXPECT_TRUE(q.push(3));
    EXPECT_EQ(q.size(), 3u);
    EXPECT_EQ(q.pop(), 1);
    EXPECT_EQ(q.pop(), 2);
    EXPECT_EQ(q.try_pop(), 3);
    EXPECT_EQ(q.try_pop(), std::nullopt);
}

TEST(BlockingQueue, PopWaitsForAnItem) {
    BlockingQueue<int> q(1);
    std::optional<int> received;
    std::thread consumer([&] { received = q.pop(); });

    std::this_thread::sleep_for(20ms);
    EXPECT_FALSE(received.has_value());  // still blocked (no data race: join comes later)
    ASSERT_TRUE(q.push(7));
    consumer.join();
    EXPECT_EQ(received, 7);
}

TEST(BlockingQueue, PushBlocksWhileFull) {
    BlockingQueue<int> q(2);
    ASSERT_TRUE(q.push(1));
    ASSERT_TRUE(q.push(2));

    std::atomic<bool> pushed{false};
    std::thread producer([&] {
        q.push(3);
        pushed = true;
    });

    std::this_thread::sleep_for(50ms);
    EXPECT_FALSE(pushed) << "push() must wait for space (back-pressure)";
    EXPECT_EQ(q.pop(), 1);
    producer.join();
    EXPECT_TRUE(pushed);
    EXPECT_EQ(q.pop(), 2);
    EXPECT_EQ(q.pop(), 3);
}

TEST(BlockingQueue, CloseWakesEveryWaitingConsumer) {
    BlockingQueue<int> q(4);
    std::atomic<int> finished{0};
    std::vector<std::thread> consumers;
    for (int i = 0; i < 3; ++i) {
        consumers.emplace_back([&] {
            if (!q.pop().has_value()) {
                ++finished;
            }
        });
    }
    std::this_thread::sleep_for(20ms);
    q.close();
    for (auto& t : consumers) {
        t.join();
    }
    EXPECT_EQ(finished, 3);
}

TEST(BlockingQueue, CloseWakesABlockedProducer) {
    BlockingQueue<int> q(1);
    ASSERT_TRUE(q.push(1));
    std::atomic<bool> result{true};
    std::thread producer([&] { result = q.push(2); });
    std::this_thread::sleep_for(20ms);
    q.close();
    producer.join();
    EXPECT_FALSE(result) << "a push woken by close() reports failure";
}

TEST(BlockingQueue, AfterCloseConsumersDrainThenGetNullopt) {
    BlockingQueue<int> q(4);
    q.push(1);
    q.push(2);
    q.close();
    EXPECT_TRUE(q.closed());
    EXPECT_FALSE(q.push(3));
    EXPECT_EQ(q.pop(), 1);
    EXPECT_EQ(q.pop(), 2);
    EXPECT_EQ(q.pop(), std::nullopt);
}

TEST(BlockingQueue, CarriesMoveOnlyValues) {
    BlockingQueue<std::unique_ptr<int>> q(2);
    q.push(std::make_unique<int>(5));
    auto value = q.pop();
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(**value, 5);
}

TEST(BlockingQueue, ManyProducersAndConsumersDeliverEachItemExactlyOnce) {
    constexpr int kProducers = 4;
    constexpr int kConsumers = 3;
    constexpr int kPerProducer = 5000;
    constexpr int kTotal = kProducers * kPerProducer;

    BlockingQueue<int> q(16);  // small, so producers really do block
    std::vector<std::vector<int>> received(kConsumers);

    std::vector<std::thread> consumers;
    for (int c = 0; c < kConsumers; ++c) {
        consumers.emplace_back([&q, &mine = received[static_cast<std::size_t>(c)]] {
            while (auto v = q.pop()) {
                mine.push_back(*v);
            }
        });
    }
    std::vector<std::thread> producers;
    for (int p = 0; p < kProducers; ++p) {
        producers.emplace_back([&q, p] {
            for (int i = 0; i < kPerProducer; ++i) {
                q.push(p * kPerProducer + i);
            }
        });
    }
    for (auto& t : producers) {
        t.join();
    }
    q.close();
    for (auto& t : consumers) {
        t.join();
    }

    std::vector<int> seen(kTotal, 0);
    for (const auto& batch : received) {
        for (const int v : batch) {
            ASSERT_GE(v, 0);
            ASSERT_LT(v, kTotal);
            ++seen[static_cast<std::size_t>(v)];
        }
    }
    for (int v = 0; v < kTotal; ++v) {
        ASSERT_EQ(seen[static_cast<std::size_t>(v)], 1) << "value " << v;
    }
}
