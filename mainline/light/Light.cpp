/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.light@2.0-service.oppo_a37"

#include <android/hardware/light/2.0/ILight.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <dirent.h>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace android {
namespace hardware {
namespace light {
namespace V2_0 {
namespace implementation {

using ::android::hardware::Return;
using ::android::hardware::Void;
using ::android::hardware::hidl_vec;

namespace {

static std::string findBacklightBase() {
    const std::string preferred = "/sys/class/backlight/lcd-backlight";
    std::ifstream probe(preferred + "/brightness");
    if (probe.good()) {
        return preferred;
    }

    DIR* dir = opendir("/sys/class/backlight");
    if (!dir) {
        return preferred;
    }
    struct dirent* ent;
    while ((ent = readdir(dir)) != nullptr) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        std::string candidate = std::string("/sys/class/backlight/") + ent->d_name;
        std::ifstream test(candidate + "/brightness");
        if (test.good()) {
            closedir(dir);
            return candidate;
        }
    }
    closedir(dir);
    return preferred;
}

static uint32_t readUint(const std::string& path, uint32_t fallback) {
    std::ifstream f(path);
    uint32_t val = fallback;
    if (f >> val && val > 0) {
        return val;
    }
    return fallback;
}

static bool writeUint(const std::string& path, uint32_t val) {
    std::ofstream f(path);
    if (!f.is_open()) {
        return false;
    }
    f << val;
    f.flush();
    return f.good();
}

static uint32_t rgbToBrightness(uint32_t color) {
    uint32_t r = (color >> 16) & 0xff;
    uint32_t g = (color >> 8) & 0xff;
    uint32_t b = color & 0xff;
    return ((77 * r) + (150 * g) + (29 * b)) >> 8;
}

}  // namespace

class Light : public ILight {
  public:
    Light() {
        mBacklightBase = findBacklightBase();
        mMaxBrightness = readUint(mBacklightBase + "/max_brightness", 255);
        ALOGI("Using backlight path %s (max_brightness=%u)",
              mBacklightBase.c_str(), mMaxBrightness);
    }

    Return<Status> setLight(Type type, const LightState& state) override {
        if (type != Type::BACKLIGHT) {
            return Status::LIGHT_NOT_SUPPORTED;
        }

        uint32_t brightness = rgbToBrightness(state.color);
        uint32_t scaled = (brightness * mMaxBrightness) / 255;

        std::lock_guard<std::mutex> lock(mLock);
        if (!writeUint(mBacklightBase + "/brightness", scaled)) {
            ALOGE("Failed writing backlight brightness %u", scaled);
            return Status::UNKNOWN;
        }
        return Status::SUCCESS;
    }

    Return<void> getSupportedTypes(getSupportedTypes_cb _hidl_cb) override {
        std::vector<Type> types = {Type::BACKLIGHT};
        _hidl_cb(hidl_vec<Type>(types));
        return Void();
    }

  private:
    std::mutex mLock;
    std::string mBacklightBase;
    uint32_t mMaxBrightness = 255;
};

}  // namespace implementation
}  // namespace V2_0
}  // namespace light
}  // namespace hardware
}  // namespace android

using android::hardware::configureRpcThreadpool;
using android::hardware::joinRpcThreadpool;
using android::hardware::light::V2_0::ILight;
using android::hardware::light::V2_0::implementation::Light;

int main() {
    configureRpcThreadpool(1, true /* callerWillJoin */);
    android::sp<ILight> light = new Light();
    if (light->registerAsService() != android::OK) {
        ALOGE("Failed to register ILight HIDL service");
        return 1;
    }
    joinRpcThreadpool();
    return 1;
}
