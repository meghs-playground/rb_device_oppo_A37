/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.bluetooth@1.0-service.oppo_a37"

#include <android/hardware/bluetooth/1.0/IBluetoothHci.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <errno.h>
#include <mutex>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#ifndef BTPROTO_HCI
#define BTPROTO_HCI 1
#endif
#ifndef HCI_CHANNEL_USER
#define HCI_CHANNEL_USER 1
#endif
#ifndef HCIDEVDOWN
#define HCIDEVDOWN _IOW('H', 202, int)
#endif

struct sockaddr_hci {
    sa_family_t hci_family;
    unsigned short hci_dev;
    unsigned short hci_channel;
};

namespace android {
namespace hardware {
namespace bluetooth {
namespace V1_0 {
namespace implementation {

using ::android::hardware::Return;
using ::android::hardware::Void;
using ::android::hardware::hidl_vec;

static constexpr uint8_t kHciTypeCommand = 0x01;
static constexpr uint8_t kHciTypeAcl = 0x02;
static constexpr uint8_t kHciTypeSco = 0x03;
static constexpr uint8_t kHciTypeEvent = 0x04;

class BluetoothHci : public IBluetoothHci {
  public:
    BluetoothHci() = default;
    ~BluetoothHci() override {
        closeInternal();
    }

    Return<void> initialize(const sp<IBluetoothHciCallbacks>& callback) override {
        if (callback == nullptr) {
            ALOGE("initialize called with null callback");
            return Void();
        }

        closeInternal();

        std::lock_guard<std::mutex> lock(mLock);
        mCallback = callback;

        int fd = openUserChannel();
        if (fd < 0) {
            ALOGE("Failed to open Bluetooth HCI user channel");
            mCallback->initializationComplete(Status::INITIALIZATION_ERROR);
            mCallback.clear();
            return Void();
        }

        if (pipe2(mWakePipe, O_CLOEXEC | O_NONBLOCK) < 0) {
            ALOGE("pipe2 failed: %s", strerror(errno));
            ::close(fd);
            mCallback->initializationComplete(Status::INITIALIZATION_ERROR);
            mCallback.clear();
            return Void();
        }

        mSockFd = fd;
        mRunning.store(true);
        mReaderThread = std::thread(&BluetoothHci::readerLoop, this);
        mCallback->initializationComplete(Status::SUCCESS);
        return Void();
    }

    Return<void> sendHciCommand(const hidl_vec<uint8_t>& command) override {
        sendPacket(kHciTypeCommand, command);
        return Void();
    }

    Return<void> sendAclData(const hidl_vec<uint8_t>& data) override {
        sendPacket(kHciTypeAcl, data);
        return Void();
    }

    Return<void> sendScoData(const hidl_vec<uint8_t>& data) override {
        sendPacket(kHciTypeSco, data);
        return Void();
    }

    Return<void> close() override {
        closeInternal();
        return Void();
    }

  private:
    int openUserChannel() {
        for (int attempt = 0; attempt < 40; ++attempt) {
            int ctl = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
            if (ctl >= 0) {
                ioctl(ctl, HCIDEVDOWN, 0);
                ::close(ctl);
            }

            int fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
            if (fd < 0) {
                ALOGE("socket(AF_BLUETOOTH) failed: %s", strerror(errno));
                return -1;
            }

            struct sockaddr_hci addr {};
            addr.hci_family = AF_BLUETOOTH;
            addr.hci_dev = 0;
            addr.hci_channel = HCI_CHANNEL_USER;

            if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0) {
                ALOGI("Bound HCI_CHANNEL_USER on hci0 (attempt %d)", attempt);
                return fd;
            }

            int err = errno;
            ::close(fd);
            if (err != EBUSY && err != ENODEV && err != EAGAIN) {
                ALOGE("bind(HCI_CHANNEL_USER) failed: %s", strerror(err));
                return -1;
            }
            usleep(50000);
        }
        return -1;
    }

    void sendPacket(uint8_t type, const hidl_vec<uint8_t>& payload) {
        std::lock_guard<std::mutex> lock(mWriteLock);
        if (mSockFd < 0 || payload.size() == 0) {
            return;
        }
        std::vector<uint8_t> frame;
        frame.reserve(payload.size() + 1);
        frame.push_back(type);
        frame.insert(frame.end(), payload.begin(), payload.end());

        ssize_t written = TEMP_FAILURE_RETRY(::write(mSockFd, frame.data(), frame.size()));
        if (written < 0) {
            ALOGE("Failed writing HCI packet type %u: %s", type, strerror(errno));
        }
    }

    void readerLoop() {
        std::vector<uint8_t> buf(4096);
        while (mRunning.load()) {
            struct pollfd fds[2];
            fds[0].fd = mSockFd;
            fds[0].events = POLLIN;
            fds[0].revents = 0;
            fds[1].fd = mWakePipe[0];
            fds[1].events = POLLIN;
            fds[1].revents = 0;

            int ret = TEMP_FAILURE_RETRY(poll(fds, 2, -1));
            if (ret < 0) {
                ALOGE("poll() failed: %s", strerror(errno));
                break;
            }
            if (fds[1].revents & POLLIN) {
                break;
            }
            if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                ALOGW("HCI socket closed/error revents=0x%x", fds[0].revents);
                break;
            }
            if (!(fds[0].revents & POLLIN)) {
                continue;
            }

            ssize_t len = TEMP_FAILURE_RETRY(::read(mSockFd, buf.data(), buf.size()));
            if (len <= 1) {
                if (len < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    continue;
                }
                ALOGW("HCI read returned %zd (%s)", len, len < 0 ? strerror(errno) : "eof");
                break;
            }

            sp<IBluetoothHciCallbacks> cb;
            {
                std::lock_guard<std::mutex> lock(mLock);
                cb = mCallback;
            }
            if (cb == nullptr) {
                continue;
            }

            hidl_vec<uint8_t> packet;
            packet.setToExternal(buf.data() + 1, static_cast<size_t>(len - 1));
            switch (buf[0]) {
                case kHciTypeEvent:
                    cb->hciEventReceived(packet);
                    break;
                case kHciTypeAcl:
                    cb->aclDataReceived(packet);
                    break;
                case kHciTypeSco:
                    cb->scoDataReceived(packet);
                    break;
                default:
                    ALOGW("Ignoring unknown HCI packet type 0x%02x", buf[0]);
                    break;
            }
        }
    }

    void closeInternal() {
        mRunning.store(false);
        if (mWakePipe[1] >= 0) {
            uint8_t byte = 1;
            TEMP_FAILURE_RETRY(::write(mWakePipe[1], &byte, 1));
        }
        if (mReaderThread.joinable()) {
            mReaderThread.join();
        }
        std::lock_guard<std::mutex> lock(mLock);
        std::lock_guard<std::mutex> wlock(mWriteLock);
        if (mSockFd >= 0) {
            ::close(mSockFd);
            mSockFd = -1;
        }
        for (int i = 0; i < 2; ++i) {
            if (mWakePipe[i] >= 0) {
                ::close(mWakePipe[i]);
                mWakePipe[i] = -1;
            }
        }
        mCallback.clear();
    }

    std::mutex mLock;
    std::mutex mWriteLock;
    sp<IBluetoothHciCallbacks> mCallback;
    int mSockFd = -1;
    int mWakePipe[2] = {-1, -1};
    std::atomic<bool> mRunning{false};
    std::thread mReaderThread;
};

}  // namespace implementation
}  // namespace V1_0
}  // namespace bluetooth
}  // namespace hardware
}  // namespace android

using android::hardware::configureRpcThreadpool;
using android::hardware::joinRpcThreadpool;
using android::hardware::bluetooth::V1_0::IBluetoothHci;
using android::hardware::bluetooth::V1_0::implementation::BluetoothHci;

int main() {
    configureRpcThreadpool(5, true /* callerWillJoin */);
    android::sp<IBluetoothHci> hci = new BluetoothHci();
    if (hci->registerAsService() != android::OK) {
        ALOGE("Failed to register IBluetoothHci HIDL service");
        return 1;
    }
    joinRpcThreadpool();
    return 1;
}
