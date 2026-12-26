/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.vibrator@1.0-service.oppo_a37"

#include <android/hardware/vibrator/1.0/IVibrator.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <cstdint>
#include <cstring>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <mutex>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>

#define BITS_TO_LONGS(x) (((x) + 8 * sizeof(unsigned long) - 1) / (8 * sizeof(unsigned long)))
#define TEST_BIT(bit, arr) (((arr)[(bit) / (8 * sizeof(unsigned long))] >> ((bit) % (8 * sizeof(unsigned long)))) & 1UL)

namespace android {
namespace hardware {
namespace vibrator {
namespace V1_0 {
namespace implementation {

using ::android::hardware::Return;
using ::android::hardware::Void;

class Vibrator : public IVibrator {
  public:
    Vibrator() {
        openDeviceLocked();
    }

    ~Vibrator() override {
        if (mFd >= 0) {
            close(mFd);
            mFd = -1;
        }
    }

    Return<Status> on(uint32_t timeoutMs) override {
        std::lock_guard<std::mutex> lock(mLock);
        return playRumbleLocked(timeoutMs, mMagnitude);
    }

    Return<Status> off() override {
        std::lock_guard<std::mutex> lock(mLock);
        if (mFd < 0 && !openDeviceLocked()) {
            return Status::UNSUPPORTED_OPERATION;
        }
        if (mEffectId < 0) {
            return Status::OK;
        }
        struct input_event ev {};
        ev.type = EV_FF;
        ev.code = static_cast<uint16_t>(mEffectId);
        ev.value = 0;
        if (write(mFd, &ev, sizeof(ev)) < 0) {
            ALOGE("Failed stopping vibrator effect: %s", strerror(errno));
            return Status::UNKNOWN_ERROR;
        }
        return Status::OK;
    }

    Return<bool> supportsAmplitudeControl() override {
        return true;
    }

    Return<Status> setAmplitude(uint8_t amplitude) override {
        if (amplitude == 0) {
            return Status::BAD_VALUE;
        }
        std::lock_guard<std::mutex> lock(mLock);
        mMagnitude = static_cast<uint16_t>((static_cast<uint32_t>(amplitude) * 0xFFFFU) / 255U);
        return Status::OK;
    }

    Return<void> perform(Effect effect, EffectStrength strength, perform_cb _hidl_cb) override {
        uint32_t durationMs = 0;
        switch (effect) {
            case Effect::CLICK:
                durationMs = 25;
                break;
            case Effect::DOUBLE_CLICK:
                durationMs = 50;
                break;
            default:
                _hidl_cb(Status::UNSUPPORTED_OPERATION, 0);
                return Void();
        }

        uint16_t mag = 0xAAAA;
        switch (strength) {
            case EffectStrength::LIGHT:
                mag = 0x5555;
                break;
            case EffectStrength::MEDIUM:
                mag = 0xAAAA;
                break;
            case EffectStrength::STRONG:
                mag = 0xFFFF;
                break;
            default:
                _hidl_cb(Status::UNSUPPORTED_OPERATION, 0);
                return Void();
        }

        std::lock_guard<std::mutex> lock(mLock);
        Status status = playRumbleLocked(durationMs, mag);
        _hidl_cb(status, status == Status::OK ? durationMs : 0);
        return Void();
    }

  private:
    bool openDeviceLocked() {
        if (mFd >= 0) {
            return true;
        }
        DIR* dir = opendir("/dev/input");
        if (!dir) {
            return false;
        }
        struct dirent* ent;
        while ((ent = readdir(dir)) != nullptr) {
            if (strncmp(ent->d_name, "event", 5) != 0) {
                continue;
            }
            std::string path = std::string("/dev/input/") + ent->d_name;
            int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
            if (fd < 0) {
                continue;
            }
            unsigned long ffBits[BITS_TO_LONGS(FF_CNT)] = {};
            if (ioctl(fd, EVIOCGBIT(EV_FF, sizeof(ffBits)), ffBits) >= 0 &&
                TEST_BIT(FF_RUMBLE, ffBits)) {
                mFd = fd;
                mEffectId = -1;
                ALOGI("Using FF_RUMBLE vibrator device: %s", path.c_str());
                closedir(dir);
                return true;
            }
            close(fd);
        }
        closedir(dir);
        ALOGW("No FF_RUMBLE vibrator input device found");
        return false;
    }

    Status playRumbleLocked(uint32_t timeoutMs, uint16_t magnitude) {
        if (mFd < 0 && !openDeviceLocked()) {
            return Status::UNSUPPORTED_OPERATION;
        }
        if (timeoutMs == 0) {
            return Status::OK;
        }
        uint16_t lengthMs = timeoutMs > 0x7FFF ? 0x7FFF : static_cast<uint16_t>(timeoutMs);

        struct ff_effect effect {};
        effect.type = FF_RUMBLE;
        effect.id = mEffectId;
        effect.u.rumble.strong_magnitude = magnitude;
        effect.u.rumble.weak_magnitude = magnitude;
        effect.replay.length = lengthMs;
        effect.replay.delay = 0;

        if (ioctl(mFd, EVIOCSFF, &effect) < 0) {
            ALOGE("EVIOCSFF failed: %s", strerror(errno));
            close(mFd);
            mFd = -1;
            mEffectId = -1;
            return Status::UNKNOWN_ERROR;
        }
        mEffectId = effect.id;

        struct input_event ev {};
        ev.type = EV_FF;
        ev.code = static_cast<uint16_t>(mEffectId);
        ev.value = 1;
        if (write(mFd, &ev, sizeof(ev)) < 0) {
            ALOGE("write(EV_FF) failed: %s", strerror(errno));
            return Status::UNKNOWN_ERROR;
        }
        return Status::OK;
    }

    std::mutex mLock;
    int mFd = -1;
    int16_t mEffectId = -1;
    uint16_t mMagnitude = 0xFFFF;
};

}  // namespace implementation
}  // namespace V1_0
}  // namespace vibrator
}  // namespace hardware
}  // namespace android

using android::hardware::configureRpcThreadpool;
using android::hardware::joinRpcThreadpool;
using android::hardware::vibrator::V1_0::IVibrator;
using android::hardware::vibrator::V1_0::implementation::Vibrator;

int main() {
    configureRpcThreadpool(1, true /* callerWillJoin */);
    android::sp<IVibrator> vib = new Vibrator();
    if (vib->registerAsService() != android::OK) {
        ALOGE("Failed to register IVibrator HIDL service");
        return 1;
    }
    joinRpcThreadpool();
    return 1;
}
