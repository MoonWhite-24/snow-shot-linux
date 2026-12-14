// SPDX-License-Identifier: GPL-3.0-or-later
// End-to-end test for the Linux basic screen recorder: a fake KWin ScreenShot2
// service writes synthetic frames through the real D-Bus pipe protocol, and the
// recorder must encode them into a playable H.264/MP4 file.
#include "snow_shot/presentation/recording/linuxscreenrecording.h"

#include "snow_shot/presentation/recording/screenrecordingencoder.h"
#include "snow_shot/media/mediamodule.h"
#include "snow_shot/presentation/recording/webcamcapture.h"

#include <QApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QGuiApplication>
#include <QDBusUnixFileDescriptor>
#include <QDBusVirtualObject>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QScreen>
#include <QTemporaryDir>
#include <QTimer>
#include <QVariantMap>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

extern "C" {
#include <libavformat/avformat.h>
}

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

qint64 mediaDurationMs(const QString& path) {
    AVFormatContext* context = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    if (avformat_open_input(&context, encodedPath.constData(), nullptr, nullptr) < 0)
        return -1;
    qint64 durationMs = -1;
    if (avformat_find_stream_info(context, nullptr) >= 0 && context->duration > 0)
        durationMs = context->duration * 1000 / AV_TIME_BASE;
    avformat_close_input(&context);
    return durationMs;
}

int audioStreamCount(const QString& path) {
    int count = 0;
    AVFormatContext* context = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    if (avformat_open_input(&context, encodedPath.constData(), nullptr, nullptr) < 0)
        return 0;
    if (avformat_find_stream_info(context, nullptr) >= 0) {
        for (unsigned index = 0; index < context->nb_streams; ++index) {
            if (context->streams[index]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
                ++count;
        }
    }
    avformat_close_input(&context);
    return count;
}

// Minimal org.kde.KWin.ScreenShot2 implementation. It accepts CaptureScreen
// calls, writes a solid frame into the caller's pipe and returns the metadata
// dictionary KWin would produce.
class FakeKWinScreenshotService final : public QDBusVirtualObject {
  public:
    explicit FakeKWinScreenshotService(QObject* parent = nullptr) : QDBusVirtualObject(parent) {}

    QString introspect(const QString&) const override {
        return QStringLiteral(
            "<interface name=\"org.kde.KWin.ScreenShot2\">"
            "<method name=\"CaptureScreen\">"
            "<arg name=\"screen\" type=\"s\" direction=\"in\"/>"
            "<arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>"
            "<arg name=\"pipe\" type=\"h\" direction=\"in\"/>"
            "<arg name=\"metadata\" type=\"a{sv}\" direction=\"out\"/>"
            "</method>"
            "<method name=\"CaptureWindow\">"
            "<arg name=\"handle\" type=\"s\" direction=\"in\"/>"
            "<arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>"
            "<arg name=\"pipe\" type=\"h\" direction=\"in\"/>"
            "<arg name=\"metadata\" type=\"a{sv}\" direction=\"out\"/>"
            "</method>"
            "<property name=\"Version\" type=\"u\" access=\"read\"/>"
            "</interface>");
    }

    int areaCalls = 0;
    int windowCalls = 0;

    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override {
        if (message.interface() == QStringLiteral("org.freedesktop.DBus.Properties") &&
            message.member() == QStringLiteral("Get")) {
            const QStringList arguments = message.arguments().isEmpty()
                                              ? QStringList{}
                                              : QStringList{message.arguments().value(0).toString(),
                                                            message.arguments().value(1).toString()};
            if (arguments.value(0) == QStringLiteral("org.kde.KWin.ScreenShot2") &&
                arguments.value(1) == QStringLiteral("Version")) {
                connection.send(message.createReply(
                    {QVariant::fromValue(QDBusVariant(QVariant::fromValue(uint(4))))}));
                return true;
            }
        }
        const bool screenCall = message.member() == QStringLiteral("CaptureScreen");
        const bool areaCall = message.member() == QStringLiteral("CaptureArea");
        const bool windowCall = message.member() == QStringLiteral("CaptureWindow");
        if (message.interface() != QStringLiteral("org.kde.KWin.ScreenShot2") ||
            (!screenCall && !areaCall && !windowCall)) {
            return false;
        }
        const QList<QVariant> arguments = message.arguments();
        if (arguments.size() < 3) {
            connection.send(message.createErrorReply(
                QStringLiteral("org.kde.KWin.ScreenShot2.Error"), QStringLiteral("bad arguments")));
            return true;
        }
        if (areaCall)
            ++areaCalls;
        if (windowCall)
            ++windowCalls;
        const QVariant descriptorValue = arguments.constLast();
        const QDBusUnixFileDescriptor descriptor =
            descriptorValue.value<QDBusUnixFileDescriptor>();
        QImage frame(320, 240, QImage::Format_ARGB32);
        frame.fill(QColor::fromHsv(++m_frameCount * 17 % 360, 180, 220));
        const qint64 expected = static_cast<qint64>(frame.bytesPerLine()) * frame.height();
        const char* data = reinterpret_cast<const char*>(frame.constBits());
        qint64 written = 0;
        while (written < expected) {
            const ssize_t count = ::write(descriptor.fileDescriptor(), data + written,
                                          static_cast<size_t>(expected - written));
            if (count < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            written += count;
        }
        QVariantMap metadata;
        metadata.insert(QStringLiteral("width"), frame.width());
        metadata.insert(QStringLiteral("height"), frame.height());
        metadata.insert(QStringLiteral("stride"), frame.bytesPerLine());
        metadata.insert(QStringLiteral("format"), static_cast<uint>(QImage::Format_ARGB32));
        metadata.insert(QStringLiteral("scale"), 1.0);
        connection.send(message.createReply(metadata));
        return true;
    }

  private:
    int m_frameCount = 0;
};

bool recordOnce(const QTemporaryDir& directory, const QString& name, int stopAfterMs,
                qint64* fileSize, const QRect& region = {}, bool withAudio = false,
                const QString& windowHandle = {}, int pauseAfterMs = -1, int pauseForMs = 0,
                bool audioOnly = false, bool separateAudio = false, bool webcam = false) {
    using namespace snow_shot::presentation::recording;
    const QString path = directory.filePath(name);
    LinuxScreenRecorder recorder;
    bool started = false;
    bool stopped = false;
    QString failure;
    QEventLoop loop;
    QObject::connect(&recorder, &LinuxScreenRecorder::started, &loop,
                     [&](const QString&, QScreen* screen) {
                         started = screen != nullptr || audioOnly;
                     });
    QObject::connect(&recorder, &LinuxScreenRecorder::stopped, &loop, [&](const QString& stoppedPath) {
        stopped = stoppedPath == path;
        loop.quit();
    });
    QObject::connect(&recorder, &LinuxScreenRecorder::failed, &loop, [&](const QString& message) {
        failure = message;
        loop.quit();
    });
    QTimer stopTimer;
    stopTimer.setSingleShot(true);
    QObject::connect(&stopTimer, &QTimer::timeout, &recorder, &LinuxScreenRecorder::stop);
    QTimer watchdog;
    watchdog.setSingleShot(true);
    QObject::connect(&watchdog, &QTimer::timeout, &loop, &QEventLoop::quit);

    LinuxScreenRecorder::Options options;
    options.outputPath = path;
    options.fps = 15;
    options.includeCursor = true;
    options.region = region;
    options.windowHandle = windowHandle;
    options.audioOnly = audioOnly;
    options.separateAudioTracks = separateAudio;
    options.webcamEnabled = webcam;
    if (withAudio || audioOnly) {
        options.captureSystemAudio = true;
        options.audioBitrate = 128000;
    }
    if (separateAudio)
        options.captureMicrophone = true;
    require(recorder.start(options), "recorder starts against the fake KWin service");
    stopTimer.start(stopAfterMs);
    watchdog.start(15000);
    if (pauseAfterMs >= 0) {
        QTimer::singleShot(pauseAfterMs, &recorder, &LinuxScreenRecorder::pause);
        if (pauseForMs > 0)
            QTimer::singleShot(pauseAfterMs + pauseForMs, &recorder,
                               &LinuxScreenRecorder::resume);
    }
    loop.exec();
    if (!stopped && failure.isEmpty()) {
        failure = QStringLiteral("recorder timed out");
    }
    if (!failure.isEmpty()) {
        std::fprintf(stderr, "recorder failed: %s\n", failure.toUtf8().constData());
        return false;
    }
    require(started, "recorder reports the captured screen");
    const QFileInfo info(path);
    require(info.exists() && info.size() > 1024, "recorder writes a non-empty MP4 file");
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "recording file opens");
    const QByteArray contents = file.readAll();
    require(contents.mid(4, 4) == QByteArrayLiteral("ftyp"), "recording has an MP4 header");
    require(contents.contains(QByteArrayLiteral("moov")), "recording has an MP4 trailer");
    if (withAudio)
        require(contents.contains(QByteArrayLiteral("mp4a")),
                "recording carries the mixed AAC audio track");
    if (separateAudio)
        require(audioStreamCount(path) == 2,
                "separate audio mode writes a track per source");
    if (audioOnly) {
        require(contents.contains(QByteArrayLiteral("mp4a")) &&
                    !contents.contains(QByteArrayLiteral("avc1")),
                "audio-only recording is M4A audio without a video track");
    }
    if (fileSize)
        *fileSize = info.size();
    return true;
}
} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    require(QGuiApplication::primaryScreen() != nullptr, "offscreen platform provides a screen");

    {
        using namespace snow_shot::presentation::recording;
        snow_shot::media::Factories factories;
        factories.encoder = [](QObject* context) {
            return detail::createScreenRecordingEncoderImpl(context);
        };
        factories.webcam = [] { return detail::createWebcamCaptureImpl(); };
        snow_shot::media::setFactoriesForTesting(std::move(factories));
    }

    QDBusConnection bus = QDBusConnection::sessionBus();
    require(bus.isConnected(), "test D-Bus session is available");
    // SNOW_SHOT_REAL_KWIN runs the same recorder against the live compositor;
    // the test binary then needs a desktop entry authorising ScreenShot2.
    const bool realKWin = qEnvironmentVariableIsSet("SNOW_SHOT_REAL_KWIN");
    FakeKWinScreenshotService service;
    if (!realKWin) {
        require(bus.registerVirtualObject(QStringLiteral("/org/kde/KWin/ScreenShot2"), &service,
                                          QDBusConnection::SingleNode),
                "fake ScreenShot2 object registers");
        require(bus.registerService(QStringLiteral("org.kde.KWin.ScreenShot2")),
                "fake ScreenShot2 service registers");
    } else {
        require(bus.interface()->isServiceRegistered(QStringLiteral("org.kde.KWin.ScreenShot2"))
                    .value(),
                "the live KWin ScreenShot2 service is available");
    }

    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory is available");
    qint64 firstSize = 0;
    require(recordOnce(directory, QStringLiteral("basic.mp4"),
                       realKWin ? 600 : 1200, &firstSize),
            "basic recording completes");
    qint64 quickSize = 0;
    require(recordOnce(directory, QStringLiteral("quick-stop.mp4"), 0, &quickSize),
            "stopping immediately after the first capture completes");
    qint64 regionSize = 0;
    require(recordOnce(directory, QStringLiteral("region.mp4"), 900, &regionSize,
                       QRect(100, 80, 320, 240)),
            "region recording completes through CaptureArea");
    if (!realKWin)
        require(service.areaCalls > 0, "region recording uses the CaptureArea D-Bus method");

    // Audio uses PulseAudio's parec; provide synthetic pactl/parec executables
    // so the test stays deterministic and never records the user's devices.
    QTemporaryDir toolDirectory;
    require(toolDirectory.isValid(), "temporary tool directory is available");
    const auto writeTool = [&toolDirectory](const QString& name, const QByteArray& body) {
        QFile tool(toolDirectory.filePath(name));
        require(tool.open(QIODevice::WriteOnly), "audio helper tool opens for writing");
        require(tool.write(body) == body.size(), "audio helper tool is written");
        tool.close();
        require(tool.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                    QFileDevice::ExeOwner | QFileDevice::ReadGroup |
                                    QFileDevice::ExeGroup | QFileDevice::ReadOther |
                                    QFileDevice::ExeOther),
                "audio helper tool is executable");
    };
    writeTool(QStringLiteral("pactl"), QByteArrayLiteral("#!/bin/sh\necho testsink\n"));
    writeTool(QStringLiteral("parec"),
              QByteArrayLiteral("#!/bin/sh\nwhile :; do head -c 3840 /dev/zero; "
                                "sleep 0.02; done\n"));
    const QByteArray previousPath = qgetenv("PATH");
    qputenv("PATH", toolDirectory.path().toUtf8() + ':' + previousPath);
    qint64 audioSize = 0;
    require(recordOnce(directory, QStringLiteral("audio.mp4"), 900, &audioSize, {}, true),
            "recording with system audio completes");
    const qint64 audioDurationMs = mediaDurationMs(directory.filePath("audio.mp4"));
    qint64 pausedSize = 0;
    require(recordOnce(directory, QStringLiteral("paused.mp4"), 1200, &pausedSize, {}, true, {},
                       200, 700),
            "recording with a pause completes");
    const qint64 pausedDurationMs = mediaDurationMs(directory.filePath("paused.mp4"));
    require(audioDurationMs > 0 && pausedDurationMs > 0 &&
                pausedDurationMs + 300 < audioDurationMs,
            "paused time is excluded from the encoded timeline");
    require(recordOnce(directory, QStringLiteral("separate.mp4"), 800, nullptr, {}, true, {}, -1,
                       0, false, true),
            "recording with separate audio tracks completes");
    require(recordOnce(directory, QStringLiteral("audio-only.m4a"), 700, nullptr, {}, false, {},
                       -1, 0, true),
            "audio-only M4A recording completes");
    qputenv("PATH", previousPath);
    if (!realKWin) {
        require(recordOnce(directory, QStringLiteral("window.mp4"), 700, nullptr, {},
                           false, QStringLiteral("fake-window-123")),
                "window recording completes");
        require(service.windowCalls > 0, "window recording uses CaptureWindow");
    }
    const QString webcamPath = directory.filePath(QStringLiteral("webcam.png"));
    QImage webcamFixture(160, 120, QImage::Format_ARGB32);
    webcamFixture.fill(Qt::green);
    require(webcamFixture.save(webcamPath), "webcam fixture is written");
    qputenv("SNOW_SHOT_WEBCAM_SOURCE", webcamPath.toUtf8());
    require(recordOnce(directory, QStringLiteral("webcam.mp4"), 700, nullptr, {}, false, {}, -1,
                       0, false, false, true),
            "recording with a webcam overlay completes");
    qunsetenv("SNOW_SHOT_WEBCAM_SOURCE");
    std::printf("linux screen recording tests passed (%lld, %lld, %lld, %lld bytes)\n",
                static_cast<long long>(firstSize), static_cast<long long>(quickSize),
                static_cast<long long>(regionSize), static_cast<long long>(audioSize));
    return 0;
}
