/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Tests for the AHandler compatibility path used by modules that were built
// against an older AHandler layout (no mLock/delivery status/mMessageCounter).

#include <gtest/gtest.h>

#include <media/stagefright/foundation/AHandler.h>
#include <media/stagefright/foundation/ALooper.h>
#include <media/stagefright/foundation/ALooperRoster.h>
#include <media/stagefright/foundation/AMessage.h>
#include <utils/Errors.h>
#include <utils/String16.h>
#include <utils/Vector.h>

#include <sys/types.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

namespace android {

// Defined in ALooper.cpp.
extern ALooperRoster gLooperRoster;

namespace {

constexpr int32_t kTestWhat = 1;

class TestHandler : public AHandler {
public:
    TestHandler() = default;

    int32_t delivered() const {
        return mDelivered.load();
    }

    bool waitForDelivery(int32_t count, std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mMutex);
        return mCondition.wait_for(
                lock, timeout, [this, count] { return mDelivered.load() >= count; });
    }

protected:
    void onMessageReceived(const sp<AMessage> &msg) override {
        (void)msg;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mDelivered.fetch_add(1);
        }
        mCondition.notify_all();
    }

private:
    std::atomic<int32_t> mDelivered{0};
    std::mutex mMutex;
    std::condition_variable mCondition;
};

// Makes handlers constructed inside the scope look like objects created by a
// module compiled against the older AHandler header: the base constructor does
// not register them.
class ScopedRegistrationDisabled {
public:
    ScopedRegistrationDisabled() {
        AHandler::setRegistrationEnabledForTest(false);
    }
    ~ScopedRegistrationDisabled() {
        AHandler::setRegistrationEnabledForTest(true);
    }
};

std::string dumpRoster() {
    int fds[2];
    EXPECT_EQ(0, pipe(fds));
    gLooperRoster.dump(fds[1], Vector<String16>());
    close(fds[1]);

    std::string result;
    char buffer[1024];
    ssize_t n;
    while ((n = read(fds[0], buffer, sizeof(buffer))) > 0) {
        result.append(buffer, n);
    }
    close(fds[0]);
    return result;
}

class AHandlerCompatTest : public ::testing::Test {
protected:
    void SetUp() override {
        mLooper = new ALooper;
        mLooper->setName("AHandlerCompatTest");
        mLooper->start(false /* allowNonCallbacks */, false /* requireCallbacks */, 0);
    }

    void TearDown() override {
        if (mLooper != nullptr) {
            mLooper->stop();
            mLooper.clear();
        }
    }

    bool postAndWait(const sp<TestHandler> &handler, int32_t expected) {
        sp<AMessage> msg = new AMessage(kTestWhat, handler);
        if (msg->post() != OK) {
            return false;
        }
        return handler->waitForDelivery(expected, std::chrono::seconds(5));
    }

    sp<ALooper> mLooper;
};

}  // namespace

// A handler constructed by this library must use the full delivery path: the
// virtual callback runs, the message counter is updated and dump() reports the
// statistics instead of the legacy marker.
TEST_F(AHandlerCompatTest, ManagedHandlerTakesFullPath) {
    const size_t base = AHandler::registeredHandlerCountForTest();

    sp<TestHandler> handler = new TestHandler;
    ASSERT_TRUE(AHandler::isManagedHandlerForTest(handler.get()));
    EXPECT_EQ(base + 1, AHandler::registeredHandlerCountForTest());

    const int32_t id = mLooper->registerHandler(handler);
    ASSERT_GE(id, 0);
    ASSERT_TRUE(postAndWait(handler, 1));
    EXPECT_EQ(1, handler->delivered());

    const std::string dump = dumpRoster();
    EXPECT_NE(std::string::npos, dump.find("AHandlerCompatTest"));
    EXPECT_NE(std::string::npos, dump.find("messages processed"));
    EXPECT_EQ(std::string::npos, dump.find("legacy handler"));

    mLooper->unregisterHandler(id);
    handler.clear();
    EXPECT_EQ(base, AHandler::registeredHandlerCountForTest());
}

// A handler that was not registered at construction (simulating a prebuilt
// module compiled against the old header) must still receive messages, but
// without touching the delivery status members.
TEST_F(AHandlerCompatTest, UnregisteredHandlerTakesCompatPath) {
    const size_t base = AHandler::registeredHandlerCountForTest();

    sp<TestHandler> handler;
    {
        ScopedRegistrationDisabled disabled;
        handler = new TestHandler;
    }
    ASSERT_FALSE(AHandler::isManagedHandlerForTest(handler.get()));
    EXPECT_EQ(base, AHandler::registeredHandlerCountForTest());

    const int32_t id = mLooper->registerHandler(handler);
    ASSERT_GE(id, 0);
    ASSERT_TRUE(postAndWait(handler, 1));
    EXPECT_EQ(1, handler->delivered());

    const std::string dump = dumpRoster();
    EXPECT_NE(std::string::npos, dump.find("legacy handler (stats unavailable)"));
    EXPECT_EQ(std::string::npos, dump.find("messages processed"));

    mLooper->unregisterHandler(id);
    handler.clear();
    EXPECT_EQ(base, AHandler::registeredHandlerCountForTest());
}

// Construction registers and destruction unregisters.
TEST(AHandlerCompatRegistryTest, TracksConstructionAndDestruction) {
    const size_t base = AHandler::registeredHandlerCountForTest();
    {
        sp<TestHandler> a = new TestHandler;
        sp<TestHandler> b = new TestHandler;
        EXPECT_EQ(base + 2, AHandler::registeredHandlerCountForTest());
        EXPECT_TRUE(AHandler::isManagedHandlerForTest(a.get()));
        EXPECT_TRUE(AHandler::isManagedHandlerForTest(b.get()));
    }
    EXPECT_EQ(base, AHandler::registeredHandlerCountForTest());
}

// Reusing the address of a destroyed managed handler for an unregistered
// object must not make the new object look managed.
TEST(AHandlerCompatRegistryTest, AddressReuseDoesNotMisclassify) {
    const size_t base = AHandler::registeredHandlerCountForTest();
    alignas(TestHandler) unsigned char storage[sizeof(TestHandler)];

    TestHandler *managed = new (storage) TestHandler;
    EXPECT_TRUE(AHandler::isManagedHandlerForTest(managed));
    EXPECT_EQ(base + 1, AHandler::registeredHandlerCountForTest());
    managed->~TestHandler();
    EXPECT_EQ(base, AHandler::registeredHandlerCountForTest());

    {
        ScopedRegistrationDisabled disabled;
        TestHandler *legacy = new (storage) TestHandler;
        EXPECT_EQ(managed, legacy);
        EXPECT_FALSE(AHandler::isManagedHandlerForTest(legacy));
        legacy->~TestHandler();
    }
    EXPECT_EQ(base, AHandler::registeredHandlerCountForTest());
}

// Concurrent delivery and construction/destruction must not corrupt the
// registry or change the path taken by a managed handler.
TEST_F(AHandlerCompatTest, ConcurrentDeliveryAndChurn) {
    const size_t base = AHandler::registeredHandlerCountForTest();

    sp<TestHandler> shared = new TestHandler;
    const int32_t id = mLooper->registerHandler(shared);
    ASSERT_GE(id, 0);

    constexpr int kProducers = 4;
    constexpr int kMessagesPerProducer = 100;
    constexpr int kChurners = 2;
    constexpr int kChurnIterations = 200;

    std::vector<std::thread> threads;
    for (int i = 0; i < kProducers; ++i) {
        threads.emplace_back([shared] {
            for (int j = 0; j < kMessagesPerProducer; ++j) {
                sp<AMessage> msg = new AMessage(kTestWhat, shared);
                msg->post();
            }
        });
    }
    for (int i = 0; i < kChurners; ++i) {
        threads.emplace_back([] {
            for (int j = 0; j < kChurnIterations; ++j) {
                sp<TestHandler> tmp = new TestHandler;
                (void)tmp;
            }
        });
    }
    for (auto &thread : threads) {
        thread.join();
    }

    ASSERT_TRUE(shared->waitForDelivery(
            kProducers * kMessagesPerProducer, std::chrono::seconds(10)));

    const std::string dump = dumpRoster();
    EXPECT_NE(std::string::npos, dump.find("messages processed"));
    EXPECT_EQ(std::string::npos, dump.find("legacy handler"));

    mLooper->unregisterHandler(id);
    shared.clear();
    EXPECT_EQ(base, AHandler::registeredHandlerCountForTest());
}

}  // namespace android
