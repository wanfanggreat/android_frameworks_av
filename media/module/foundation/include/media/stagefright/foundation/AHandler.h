#ifndef A_HANDLER_H_

#define A_HANDLER_H_

#include <stddef.h>

#include <media/stagefright/foundation/ALooper.h>
#include <utils/KeyedVector.h>
#include <utils/RefBase.h>

namespace android {

struct AMessage;

struct AHandler : public RefBase {
    AHandler();

    virtual ~AHandler();

    ALooper::handler_id id() const {
        return mID;
    }

    sp<ALooper> looper() const {
        return mLooper.promote();
    }

    wp<ALooper> getLooper() const {
        return mLooper;
    }

    wp<AHandler> getHandler() const {
        // allow getting a weak reference to a const handler
        return const_cast<AHandler *>(this);
    }

#if defined(AHANDLER_ENABLE_TEST_HOOKS)
    // Visible for testing only. Production builds of this library do not
    // define AHANDLER_ENABLE_TEST_HOOKS, so these symbols do not exist there
    // and registration can never be disabled in a shipped image.
    static void setRegistrationEnabledForTest(bool enabled);
    static size_t registeredHandlerCountForTest();
    static bool isManagedHandlerForTest(const AHandler *handler);
#endif

protected:
    virtual void onMessageReceived(const sp<AMessage> &msg) = 0;

private:
    friend struct AMessage;      // deliverMessage()
    friend struct ALooperRoster; // setID()

    // True for handlers constructed by this copy of the library. Handlers
    // built by prebuilt modules that were compiled against an older header
    // never run this constructor and are therefore unregistered; they lack
    // mLock and the delivery status fields and must take the compatibility
    // delivery path.
    static bool isManagedHandler(const AHandler *handler);

    ALooper::handler_id mID;
    wp<ALooper> mLooper;

    inline void setID(ALooper::handler_id id, const wp<ALooper> &looper) {
        mID = id;
        mLooper = looper;
    }

    bool mVerboseStats;
    uint64_t mMessageCounter;
    KeyedVector<uint32_t, uint32_t> mMessages;

    Mutex mLock;
    bool mDeliveringMessage;
    uint32_t  mCurrentMessageWhat;
    int64_t mCurrentMessageStartTimeUs;

    void deliverMessage(const sp<AMessage> &msg);

    void setDeliveryStatus(bool, uint32_t, int64_t);
    void getDeliveryStatus(bool&, uint32_t&, int64_t&);


    DISALLOW_EVIL_CONSTRUCTORS(AHandler);
};

}  // namespace android

#endif  // A_HANDLER_H_
