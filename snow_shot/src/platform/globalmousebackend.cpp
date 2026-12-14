#include "snow_shot/presentation/globalmousemanager.h"

namespace snow_shot::presentation {

#ifdef Q_OS_WIN
std::unique_ptr<GlobalMouseBackend> createWindowsGlobalMouseBackend();
#endif
#ifdef Q_OS_MACOS
std::unique_ptr<GlobalMouseBackend> createMacOSGlobalMouseBackend();
#endif
#ifdef Q_OS_LINUX
std::unique_ptr<GlobalMouseBackend> createLinuxGlobalMouseBackend();
#endif

namespace {
class UnsupportedGlobalMouseBackend final : public GlobalMouseBackend {
  public:
    void start(Handler, FailureHandler) override {
        // No low-level global mouse hook exists on this platform. The permission
        // state already reports Unavailable; raising a failure here would show a
        // startup notification for an optional feature.
    }
    void stop() override {}
    void configure(const GlobalMouseConfiguration&) override {}
    void cancel(quint64) override {}
    void beginButtonDrag(settings::SettingsGlobalMouseAction) override {}
    GlobalMousePermissionState permissionState() const override {
        return {GlobalMousePermissionState::Status::Unavailable};
    }
};
} // namespace

std::unique_ptr<GlobalMouseBackend> createGlobalMouseBackend() {
#ifdef Q_OS_WIN
    return createWindowsGlobalMouseBackend();
#elif defined(Q_OS_MACOS)
    return createMacOSGlobalMouseBackend();
#elif defined(Q_OS_LINUX)
    return createLinuxGlobalMouseBackend();
#else
    return std::make_unique<UnsupportedGlobalMouseBackend>();
#endif
}

} // namespace snow_shot::presentation
