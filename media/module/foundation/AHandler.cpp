/*
 * Copyright (C) 2010 The Android Open Source Project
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

//#define LOG_NDEBUG 0
#define LOG_TAG "AHandler"
#include <utils/Log.h>

#include <media/stagefright/foundation/AHandler.h>
#include <media/stagefright/foundation/AMessage.h>

#include <dlfcn.h>

#include <atomic>
#include <mutex>
#include <unordered_set>

namespace android {

namespace {

// Registry of AHandler instances constructed by this copy of the library.
//
// Modules that were compiled against an older AHandler header keep an inline
// constructor and never reach this out-of-line one, so their objects stay
// unregistered. Such objects were allocated with the old, smaller layout
// (0x58 bytes instead of 0x98) and have neither mLock nor the delivery status
// fields nor mMessageCounter; they must be delivered through the compatibility
// path in deliverMessage().
//
// The registry is intentionally leaked: handlers can be destroyed during
// static destruction, after a function-local static would already be gone.
class HandlerRegistry {
public:
    void add(const AHandler *handler) {
        std::lock_guard<std::mutex> lock(mMutex);
        mHandlers.insert(handler);
    }

    void remove(const AHandler *handler) {
        std::lock_guard<std::mutex> lock(mMutex);
        mHandlers.erase(handler);
    }

    bool contains(const AHandler *handler) const {
        std::lock_guard<std::mutex> lock(mMutex);
        return mHandlers.count(handler) != 0;
    }

    size_t size() const {
        std::lock_guard<std::mutex> lock(mMutex);
        return mHandlers.size();
    }

private:
    mutable std::mutex mMutex;
    std::unordered_set<const AHandler *> mHandlers;
};

HandlerRegistry &registry() {
    static HandlerRegistry *sRegistry = new HandlerRegistry();
    return *sRegistry;
}

#if defined(AHANDLER_ENABLE_TEST_HOOKS)
// Only changed by tests that need to simulate handlers built against an older
// header. The symbol is compiled out of production builds.
std::atomic<bool> sRegistrationEnabled{true};

bool registrationEnabled() {
    return sRegistrationEnabled.load(std::memory_order_relaxed);
}
#else
constexpr bool registrationEnabled() {
    return true;
}
#endif

// Logs once per process which copy of the library actually serves legacy
// handlers, so a device run can confirm the loaded path.
void logLegacyCompatPathOnce(const AHandler *handler) {
    static std::atomic<bool> sLogged{false};
    if (sLogged.exchange(true, std::memory_order_relaxed)) {
        return;
    }
    Dl_info info = {};
    const char *library = "unknown";
    if (dladdr(reinterpret_cast<void *>(&logLegacyCompatPathOnce), &info) != 0 &&
            info.dli_fname != nullptr) {
        library = info.dli_fname;
    }
    ALOGI("legacy AHandler on compat delivery path; handler=%p library=%s",
            reinterpret_cast<const void *>(handler), library);
}

}  // namespace

AHandler::AHandler()
    : mID(0),
      mVerboseStats(false),
      mMessageCounter(0),
      mDeliveringMessage(false),
      mCurrentMessageWhat(0),
      mCurrentMessageStartTimeUs(0) {
    if (registrationEnabled()) {
        registry().add(this);
    }
}

AHandler::~AHandler() {
    registry().remove(this);
}

bool AHandler::isManagedHandler(const AHandler *handler) {
    return registry().contains(handler);
}

#if defined(AHANDLER_ENABLE_TEST_HOOKS)
void AHandler::setRegistrationEnabledForTest(bool enabled) {
    sRegistrationEnabled.store(enabled, std::memory_order_relaxed);
}

size_t AHandler::registeredHandlerCountForTest() {
    return registry().size();
}

bool AHandler::isManagedHandlerForTest(const AHandler *handler) {
    return isManagedHandler(handler);
}
#endif

void AHandler::deliverMessage(const sp<AMessage> &msg) {
    if (!isManagedHandler(this)) {
        // This handler was built by a module compiled against the
        // pre-Android-14 AHandler layout. Its object is smaller, has no mLock
        // and no delivery status fields, and its mMessages/mMessageCounter
        // live at different offsets. Deliver the message exactly like the old
        // implementation did, without touching any of those members.
        logLegacyCompatPathOnce(this);
        onMessageReceived(msg);
        return;
    }

    setDeliveryStatus(true, msg->what(), ALooper::GetNowUs());
    onMessageReceived(msg);
    mMessageCounter++;
    setDeliveryStatus(false, 0, 0);

    if (mVerboseStats) {
        uint32_t what = msg->what();
        ssize_t idx = mMessages.indexOfKey(what);
        if (idx < 0) {
            mMessages.add(what, 1);
        } else {
            mMessages.editValueAt(idx)++;
        }
    }
}

void AHandler::setDeliveryStatus(bool delivering, uint32_t what, int64_t startUs) {
    if (!isManagedHandler(this)) {
        return;
    }
    AutoMutex autoLock(mLock);
    mDeliveringMessage = delivering;
    mCurrentMessageWhat = what;
    mCurrentMessageStartTimeUs = startUs;
}

void AHandler::getDeliveryStatus(bool& delivering, uint32_t& what, int64_t& durationUs) {
    if (!isManagedHandler(this)) {
        delivering = false;
        what = 0;
        durationUs = 0;
        return;
    }
    AutoMutex autoLock(mLock);
    delivering = mDeliveringMessage;
    what = mCurrentMessageWhat;
    durationUs = mCurrentMessageStartTimeUs == 0 ?
            0 : ALooper::GetNowUs() - mCurrentMessageStartTimeUs;
}

}  // namespace android
