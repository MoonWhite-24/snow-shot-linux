#include "snow_shot/proxyconfiguration.h"
#include "snow_shot/app/edition.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/diagnostics/processdiagnostics.h"
#include "snow_shot/update/updateservice.h"
#include "snow_shot/update/relaunchintent.h"
#include "snow_shot/app/distribution.h"

#include <QAbstractEventDispatcher>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QProcess>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QSysInfo>
#include <QThread>
#include <QTimer>
#include <optional>
#include <utility>
#ifdef Q_OS_LINUX
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkProxyFactory>
#include <QNetworkProxyQuery>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QVersionNumber>
#endif

namespace snow_shot::update {
namespace {
constexpr int kProtocolVersion = 2;
constexpr qsizetype kMaximumFrameBytes = kMaximumUpdateFrameBytes;
constexpr qsizetype kMaximumDiagnosticBytes = diagnostics::ChildDiagnosticLines::maximumBytes;
const auto kDiagnosticsCategory = QStringLiteral("snow_shot.update");

QJsonObject progressTexts() {
    return {
        {QStringLiteral("title"), QCoreApplication::translate("UpdateProgress", "Updating %1")
                                      .arg(app::edition::productName())},
        {QStringLiteral("downloading"),
         QCoreApplication::translate("UpdateProgress", "Downloading update")},
        {QStringLiteral("verifying"),
         QCoreApplication::translate("UpdateProgress", "Verifying update")},
        {QStringLiteral("preparing"),
         QCoreApplication::translate("UpdateProgress", "Preparing update")},
        {QStringLiteral("waiting"),
         QCoreApplication::translate("UpdateProgress", "Waiting for %1 to close")
             .arg(app::edition::productName())},
        {QStringLiteral("extracting"),
         QCoreApplication::translate("UpdateProgress", "Extracting update")},
        {QStringLiteral("backingUp"),
         QCoreApplication::translate("UpdateProgress", "Backing up application files")},
        {QStringLiteral("installing"),
         QCoreApplication::translate("UpdateProgress", "Installing update")},
        {QStringLiteral("probing"),
         QCoreApplication::translate("UpdateProgress", "Checking the updated application")},
        {QStringLiteral("restoring"),
         QCoreApplication::translate("UpdateProgress", "Restoring the previous version")},
        {QStringLiteral("complete"),
         QCoreApplication::translate("UpdateProgress", "Update complete")},
        {QStringLiteral("ready"), QCoreApplication::translate("UpdateProgress", "Update ready")},
        {QStringLiteral("failed"), QCoreApplication::translate("UpdateProgress", "Update failed")},
        {QStringLiteral("bytes"), QCoreApplication::translate("UpdateProgress", "%1 / %2 bytes")},
        {QStringLiteral("files"), QCoreApplication::translate("UpdateProgress", "%1 / %2 files")}};
}

UpdateState stateFromName(const QString& name, bool* valid) {
    static const QHash<QString, UpdateState> states{
        {QStringLiteral("Unavailable"), UpdateState::Unavailable},
        {QStringLiteral("Idle"), UpdateState::Idle},
        {QStringLiteral("Checking"), UpdateState::Checking},
        {QStringLiteral("Available"), UpdateState::Available},
        {QStringLiteral("Downloading"), UpdateState::Downloading},
        {QStringLiteral("Verifying"), UpdateState::Verifying},
        {QStringLiteral("Ready"), UpdateState::Ready},
        {QStringLiteral("Applying"), UpdateState::Applying},
        {QStringLiteral("Failed"), UpdateState::Failed},
    };
    const auto found = states.constFind(name);
    *valid = found != states.cend();
    return *valid ? *found : UpdateState::Unavailable;
}

QString translatedError(const QJsonObject& object) {
    const QByteArray source = object.value(QStringLiteral("message")).toString().toUtf8();
    return source.isEmpty() ? QString()
                            : QCoreApplication::translate("UpdateErrors", source.constData());
}

QJsonObject errorFields(const QJsonObject& error) {
    static const QRegularExpression identifier(QStringLiteral("\\A[a-z0-9_]{1,80}\\z"));
    const auto code = error.value(QStringLiteral("code")).toString();
    return identifier.match(code).hasMatch() ? QJsonObject{{QStringLiteral("code"), code}}
                                             : QJsonObject{};
}

enum class Operation { None, Probe, Check, Download, Apply };
enum class Trigger { Startup, Periodic, User, PolicyChange };
enum class Lifecycle { Stopped, Starting, Running, ExpectedExit };

QString operationName(Operation operation) {
    switch (operation) {
    case Operation::Probe:
        return QStringLiteral("probe");
    case Operation::Check:
        return QStringLiteral("check");
    case Operation::Download:
        return QStringLiteral("download");
    case Operation::Apply:
        return QStringLiteral("apply");
    case Operation::None:
        return {};
    }
    return {};
}

QString triggerName(Trigger trigger) {
    switch (trigger) {
    case Trigger::Startup:
        return QStringLiteral("startup");
    case Trigger::Periodic:
        return QStringLiteral("periodic");
    case Trigger::User:
        return QStringLiteral("user");
    case Trigger::PolicyChange:
        return QStringLiteral("policyChange");
    }
    return {};
}

int operationPriority(Operation operation) {
    switch (operation) {
    case Operation::Apply:
        return 4;
    case Operation::Download:
        return 3;
    case Operation::Check:
        return 2;
    case Operation::Probe:
        return 1;
    case Operation::None:
        return 0;
    }
    return 0;
}

#ifdef Q_OS_LINUX
constexpr auto kLinuxReleasesApiUrl =
    "https://api.github.com/repos/MoonWhite-24/snow-shot-linux/releases/latest";
constexpr auto kLinuxUserAgent = "snow-shot-linux";
constexpr auto kLinuxUpdateApiEnvironment = "SNOW_SHOT_LINUX_UPDATE_API";

QString normalizedVersion(QString version) {
    version = version.trimmed();
    if (version.startsWith(u'v', Qt::CaseInsensitive))
        version.remove(0, 1);
    return version;
}

QString linuxInstalledVersion() {
#ifdef SNOW_SHOT_LINUX_PORT_VERSION
    return QStringLiteral(SNOW_SHOT_LINUX_PORT_VERSION);
#else
    return QCoreApplication::applicationVersion();
#endif
}

// Compares the upstream version first and the Debian-style port revision second,
// so 1.8.3-3 is newer than 1.8.3-2 and 1.8.4-1 is newer than 1.8.3-9.
int compareLinuxVersions(const QString& candidate, const QString& installed) {
    const auto split = [](const QString& value) {
        const QString normalized = normalizedVersion(value);
        const qsizetype dash = normalized.indexOf(u'-');
        if (dash < 0)
            return std::pair{normalized, QStringLiteral("0")};
        return std::pair{normalized.left(dash), normalized.mid(dash + 1)};
    };
    const auto [candidateBase, candidateRevision] = split(candidate);
    const auto [installedBase, installedRevision] = split(installed);
    const int base = QVersionNumber::compare(QVersionNumber::fromString(candidateBase),
                                             QVersionNumber::fromString(installedBase));
    if (base != 0)
        return base;
    return QVersionNumber::compare(QVersionNumber::fromString(candidateRevision),
                                   QVersionNumber::fromString(installedRevision));
}

QUrl linuxReleasesUrl() {
    const QString override = qEnvironmentVariable(kLinuxUpdateApiEnvironment).trimmed();
    return QUrl(override.isEmpty() ? QString::fromLatin1(kLinuxReleasesApiUrl) : override);
}

QString linuxDebArchitecture() {
    const QString arch = QSysInfo::currentCpuArchitecture();
    if (arch == QLatin1String("x86_64"))
        return QStringLiteral("amd64");
    if (arch == QLatin1String("arm64"))
        return QStringLiteral("arm64");
    if (arch == QLatin1String("i386"))
        return QStringLiteral("i386");
    if (arch == QLatin1String("arm"))
        return QStringLiteral("armhf");
    if (arch == QLatin1String("ppc64le"))
        return QStringLiteral("ppc64el");
    if (arch == QLatin1String("riscv64"))
        return QStringLiteral("riscv64");
    if (arch == QLatin1String("s390x"))
        return QStringLiteral("s390x");
    return arch;
}
#endif
} // namespace

struct UpdateService::Impl {
    Impl(UpdateService& owner, Options value)
        : q(owner), options(std::move(value)), process(new QProcess(&owner)),
          handshakeTimeout(&owner), scheduleTimer(&owner) {
        process->setProcessChannelMode(QProcess::SeparateChannels);
        handshakeTimeout.setSingleShot(true);
        handshakeTimeout.setInterval(10000);
        scheduleTimer.setSingleShot(true);
        scheduleTimer.setTimerType(Qt::CoarseTimer);
        QObject::connect(&scheduleTimer, &QTimer::timeout, &q, [this] {
            automaticCheckDue = true;
#ifdef Q_OS_LINUX
            requestLinuxCheck(Trigger::Periodic);
#else
            request(Operation::Check, Trigger::Periodic);
#endif
        });
        QObject::connect(&handshakeTimeout, &QTimer::timeout, &q, [this] {
            if (!handshakeComplete) {
                const QPointer<UpdateService> lifetime(&q);
                logProcessEvent(QtWarningMsg, QStringLiteral("updater.handshake_timeout"));
                stopProcess();
                if (lifetime) {
                    unavailable(QCoreApplication::translate(
                        "UpdateErrors", "Could not contact the update coordinator"));
                }
            }
        });
        QObject::connect(process, &QProcess::started, &q, [this] {
            childPid = process->processId();
            logProcessEvent(QtInfoMsg, QStringLiteral("updater.process_start"));
        });
        QObject::connect(process, &QProcess::readyReadStandardOutput, &q,
                         [this] { readProtocol(); });
        QObject::connect(process, &QProcess::readyReadStandardError, &q,
                         [this] { readDiagnostics(); });
#ifdef Q_OS_LINUX
        network = new QNetworkAccessManager(&q);
#endif
        QObject::connect(
            process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), &q,
            [this](int exitCode, QProcess::ExitStatus exitStatus) {
                const QPointer<UpdateService> lifetime(&q);
                readDiagnostics(true);
                readProtocol();
                if (!lifetime)
                    return;
                if (!stdoutBuffer.isEmpty() && !preserveStatusOnExit) {
                    protocolFailure(
                        QCoreApplication::translate(
                            "UpdateErrors", "The update service protocol message is invalid"),
                        QStringLiteral("incomplete_message"));
                    if (!lifetime)
                        return;
                }
                const Operation finishedOperation = activeOperation;
                const Trigger finishedTrigger = activeTrigger;
                const bool intentional = stopping || handoffCommittedReported ||
                                         preserveStatusOnExit ||
                                         lifecycle == Lifecycle::ExpectedExit;
                recordExit(exitCode, exitStatus, intentional);
                handshakeTimeout.stop();
                handshakeComplete = false;
                stdoutBuffer.clear();
                lifecycle = Lifecycle::Stopped;
                if (intentional) {
                    activeOperation = Operation::None;
                    launchPending();
                    return;
                }
                if (status.state == UpdateState::Checking ||
                    status.state == UpdateState::Downloading ||
                    status.state == UpdateState::Verifying ||
                    status.state == UpdateState::Applying) {
                    fail(QCoreApplication::translate("UpdateErrors",
                                                     "Application coordinator disconnected"));
                } else {
                    unavailable(QCoreApplication::translate(
                        "UpdateErrors", "Could not contact the update coordinator"));
                }
                if (!lifetime)
                    return;
                activeOperation = Operation::None;
                scheduleAfterFailure(finishedOperation, finishedTrigger);
                launchPending();
            });
        QObject::connect(
            process, &QProcess::errorOccurred, &q, [this](QProcess::ProcessError error) {
                if (error != QProcess::FailedToStart) {
                    if (error != QProcess::Crashed && !stopRequests.kill && !stopping) {
                        logProcessEvent(QtWarningMsg, QStringLiteral("updater.process_error"),
                                        {{QStringLiteral("code"), static_cast<int>(error)}});
                    }
                    return;
                }
                logProcessEvent(
                    QtWarningMsg, QStringLiteral("updater.process_start_failed"),
                    {{QStringLiteral("code"), static_cast<int>(error)},
                     {QStringLiteral("program_exists"), QFileInfo(process->program()).isFile()},
                     {QStringLiteral("working_directory_exists"),
                      QFileInfo(process->workingDirectory()).isDir()}});
                if (stopping || preserveStatusOnExit)
                    return;

                const QPointer<UpdateService> lifetime(&q);
                handshakeTimeout.stop();
                const Operation failedOperation = activeOperation;
                const Trigger failedTrigger = activeTrigger;
                lifecycle = Lifecycle::Stopped;
                unavailable(QCoreApplication::translate(
                    "UpdateErrors", "Could not launch the application update helper"));
                if (!lifetime)
                    return;
                activeOperation = Operation::None;
                scheduleAfterFailure(failedOperation, failedTrigger);
                launchPending();
            });
    }

    ~Impl() {
#ifdef Q_OS_LINUX
        if (linuxDownloadReply) {
            linuxDownloadCancelled = true;
            linuxDownloadReply->abort();
        }
        if (linuxDownloadFile.isOpen())
            linuxDownloadFile.close();
        if (!linuxDownloadPartPath.isEmpty())
            QFile::remove(linuxDownloadPartPath);
#endif
        stopping = true;
        if (process->state() == QProcess::Starting)
            process->waitForStarted(250);
        if (!childPid)
            childPid = process->processId();
        if (process->state() != QProcess::NotRunning && handshakeComplete) {
            // Teardown never dispatches protocol failures or observer callbacks.
            send(QStringLiteral("shutdown"));
            process->waitForFinished(250);
        }
        if (process->state() != QProcess::NotRunning) {
            stopRequests.terminate = true;
            process->terminate();
            if (!process->waitForFinished(250) && process->state() != QProcess::NotRunning) {
                stopRequests.kill = true;
                process->kill();
                process->waitForFinished(1000);
            }
        }
        if (!exitRecorded && childPid && process->state() == QProcess::NotRunning) {
            readDiagnostics(true);
            recordExit(process->exitCode(), process->exitStatus(), true);
        }
        // An observer can destroy the service from a QProcess signal. Let the sender unwind.
        process->setParent(QAbstractEventDispatcher::instance());
        process->deleteLater();
    }

    void recordExit(int code, QProcess::ExitStatus exitStatus, bool expected) {
        if (exitRecorded)
            return;
        exitRecorded = true;
        auto fields = diagnostics::childExitFields(code, exitStatus);
        if (!fatalReason.isEmpty())
            fields.insert(QStringLiteral("reason"), fatalReason);
        QString outcome;
        QtMsgType level = QtWarningMsg;
        switch (diagnostics::classifyChildExit(code, exitStatus, fatalReason, stopRequests)) {
        case diagnostics::ChildExit::Crash:
        case diagnostics::ChildExit::Terminated:
            outcome = QStringLiteral("crash");
            level = QtCriticalMsg;
            break;
        case diagnostics::ChildExit::StoppedByParent:
            outcome = QStringLiteral("stopped_by_parent");
            level = QtInfoMsg;
            break;
        case diagnostics::ChildExit::Nonzero:
            outcome = QStringLiteral("nonzero_exit");
            break;
        case diagnostics::ChildExit::Clean:
            outcome =
                expected ? QStringLiteral("expected_exit") : QStringLiteral("unexpected_exit");
            level = expected ? QtInfoMsg : QtWarningMsg;
            break;
        }
        fields.insert(QStringLiteral("outcome"), outcome);
        logProcessEvent(level, QStringLiteral("updater.process_exit"), fields);
        if (level != QtInfoMsg)
            diagnostics::DiagnosticsService::instance().requestMaintenance();
    }

    QString executablePath() const {
        return QDir(options.applicationDirectory).filePath(app::edition::updaterName());
    }

    void logProcessEvent(QtMsgType level, const QString& event, QJsonObject fields = {},
                         const QString& message = {}) const {
        fields.insert(QStringLiteral("operation"), operationName(activeOperation));
        fields.insert(QStringLiteral("stage"), handshakeComplete ? QStringLiteral("operation")
                                                                 : QStringLiteral("handshake"));
        if (childPid > 0)
            fields.insert(QStringLiteral("child_pid"), childPid);
        if (processTime.isValid())
            fields.insert(QStringLiteral("duration_ms"), processTime.elapsed());
        diagnostics::DiagnosticsService::instance().record(level, kDiagnosticsCategory, event,
                                                           message, fields);
    }

    bool automaticEnabled() const {
        return mode != u"manual";
    }

    bool automaticDownloadEnabled() const {
        return mode == u"download" || mode == u"next_launch";
    }

    void notifyReady() {
        if (mode != u"next_launch" && status.state == UpdateState::Ready &&
            !status.version.isEmpty() && notifiedVersion != status.version) {
            notifiedVersion = status.version;
            emit q.updateReady();
        }
    }

    void armStartupCheck() {
        if (!storeManaged && started && automaticEnabled()) {
            automaticCheckDue = false;
            scheduleTimer.start(options.startupCheckDelay);
        }
    }

    void armAutomaticInterval() {
        if (!storeManaged && started && automaticEnabled()) {
            automaticCheckDue = false;
            scheduleTimer.start(options.automaticCheckInterval);
        }
    }

    void queueDueAutomaticCheck() {
        if (automaticCheckDue && automaticEnabled() && pendingOperation == Operation::None) {
            pendingOperation = Operation::Check;
            pendingTrigger = Trigger::Periodic;
        }
    }

#ifdef Q_OS_LINUX
    QString linuxNotificationPath() const {
        return options.cacheDirectory.isEmpty()
                   ? QString()
                   : QDir(options.cacheDirectory)
                         .filePath(QStringLiteral("linux-notified-version"));
    }

    bool linuxNotificationAlreadyShown(const QString& version) const {
        const QString path = linuxNotificationPath();
        if (path.isEmpty())
            return false;
        QFile file(path);
        return file.open(QIODevice::ReadOnly) &&
               QString::fromUtf8(file.readAll()).trimmed() == version;
    }

    void rememberLinuxNotification(const QString& version) const {
        const QString path = linuxNotificationPath();
        if (path.isEmpty())
            return;
        QDir().mkpath(options.cacheDirectory);
        QFile file(path);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            static_cast<void>(file.write(version.toUtf8()));
    }

    void requestLinuxCheck(Trigger trigger) {
        if (!started || linuxCheckInFlight)
            return;
        if ((status.state == UpdateState::Available || status.state == UpdateState::Ready) &&
            trigger != Trigger::User) {
            // Keep an already discovered (or downloaded) update visible.
            armAutomaticInterval();
            return;
        }
        linuxCheckInFlight = true;
        status.state = UpdateState::Checking;
        status.error.clear();
        emit q.statusChanged();

        QNetworkRequest request(linuxReleasesUrl());
        request.setHeader(QNetworkRequest::UserAgentHeader, QString::fromLatin1(kLinuxUserAgent));
        request.setRawHeader("Accept", "application/vnd.github+json");
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setTransferTimeout(15000);
        applyLinuxNetworkProxy(request);
        QNetworkReply* reply = network->get(request);
        linuxReply = reply;
        QObject::connect(reply, &QNetworkReply::finished, &q,
                         [this, reply, trigger] { finishLinuxCheck(trigger, reply); });
    }

    void applyLinuxNetworkProxy(QNetworkRequest& request) {
        if (systemProxy) {
            const auto proxies =
                QNetworkProxyFactory::systemProxyForQuery(QNetworkProxyQuery(request.url()));
            network->setProxy(proxies.isEmpty() ? QNetworkProxy(QNetworkProxy::NoProxy)
                                                : proxies.constFirst());
        } else if (!httpProxy.isEmpty()) {
            const QUrl proxyUrl(httpProxy);
            QNetworkProxy proxy(QNetworkProxy::HttpProxy, proxyUrl.host(),
                                static_cast<quint16>(proxyUrl.port(8080)));
            if (!proxyUrl.userName().isEmpty())
                proxy.setUser(proxyUrl.userName());
            if (!proxyUrl.password().isEmpty())
                proxy.setPassword(proxyUrl.password());
            network->setProxy(proxy);
        } else {
            network->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
        }
    }

    void finishLinuxCheck(Trigger trigger, QNetworkReply* reply) {
        if (linuxReply != reply)
            return;
        linuxReply = nullptr;
        linuxCheckInFlight = false;
        const QByteArray payload = reply->readAll();
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError networkError = reply->error();
        const QString networkErrorText = reply->errorString();
        reply->deleteLater();

        if (networkError != QNetworkReply::NoError && httpStatus == 0) {
            linuxCheckFailed(trigger, httpStatus, networkErrorText);
            return;
        }
        if (httpStatus == 404) {
            // A repository without a published release is not an error.
            linuxCheckUpToDate(trigger, httpStatus);
            return;
        }
        if (networkError != QNetworkReply::NoError || httpStatus < 200 || httpStatus >= 300) {
            linuxCheckFailed(trigger, httpStatus, networkErrorText);
            return;
        }
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            linuxCheckFailed(trigger, httpStatus, QStringLiteral("invalid release response"));
            return;
        }
        const QJsonObject release = document.object();
        const QString tag = release.value(QStringLiteral("tag_name")).toString().trimmed();
        const QString version = normalizedVersion(tag);
        QString page = release.value(QStringLiteral("html_url")).toString().trimmed();
        if (page.isEmpty() && !tag.isEmpty()) {
            page = QStringLiteral("https://github.com/MoonWhite-24/snow-shot-linux/releases/tag/") +
                   tag;
        }
        if (page.isEmpty())
            page = QStringLiteral("https://github.com/MoonWhite-24/snow-shot-linux/releases");
        if (version.isEmpty()) {
            linuxCheckFailed(trigger, httpStatus, QStringLiteral("incomplete release response"));
            return;
        }
        if (compareLinuxVersions(version, linuxInstalledVersion()) <= 0) {
            linuxCheckUpToDate(trigger, httpStatus);
            return;
        }
        QUrl assetUrl;
        QString assetName;
        qint64 assetSize = 0;
        const QString archSuffix =
            QStringLiteral("_") + linuxDebArchitecture() + QStringLiteral(".deb");
        const QJsonArray assets = release.value(QStringLiteral("assets")).toArray();
        for (const QJsonValue& value : assets) {
            const QJsonObject asset = value.toObject();
            const QString name = asset.value(QStringLiteral("name")).toString();
            if (!name.endsWith(archSuffix))
                continue;
            const QString url = asset.value(QStringLiteral("browser_download_url")).toString();
            if (url.isEmpty())
                continue;
            assetName = name;
            assetUrl = QUrl(url);
            assetSize = static_cast<qint64>(asset.value(QStringLiteral("size")).toDouble());
            break;
        }
        linuxAssetUrl = assetUrl;
        linuxAssetName = assetName;
        linuxAssetSize = assetSize;
        status.state = UpdateState::Available;
        status.version = version;
        status.downloadUrl = QUrl(page);
        status.downloadedPath.clear();
        status.error.clear();
        status.received = 0;
        status.total = 0;
        emit q.statusChanged();
        emit q.operationFinished(QStringLiteral("check"), QStringLiteral("success"));
        if (trigger != Trigger::User && mode != u"manual" && announcedVersion != version &&
            !linuxNotificationAlreadyShown(version)) {
            announcedVersion = version;
            rememberLinuxNotification(version);
            emit q.automaticUpdateAvailable(version);
        }
        diagnostics::logEvent(kDiagnosticsCategory, QStringLiteral("updater.linux_check"),
                              {{QStringLiteral("trigger"), triggerName(trigger)},
                               {QStringLiteral("outcome"), QStringLiteral("available")},
                               {QStringLiteral("http_status"), httpStatus},
                               {QStringLiteral("version"), version}});
        if (trigger != Trigger::User)
            armAutomaticInterval();
    }

    void linuxCheckUpToDate(Trigger trigger, int httpStatus) {
        linuxAssetUrl.clear();
        linuxAssetName.clear();
        linuxAssetSize = 0;
        status.state = UpdateState::Idle;
        status.version = linuxInstalledVersion();
        status.downloadUrl.clear();
        status.downloadedPath.clear();
        status.error.clear();
        status.received = 0;
        status.total = 0;
        emit q.statusChanged();
        emit q.operationFinished(QStringLiteral("check"), QStringLiteral("success"));
        diagnostics::logEvent(kDiagnosticsCategory, QStringLiteral("updater.linux_check"),
                              {{QStringLiteral("trigger"), triggerName(trigger)},
                               {QStringLiteral("outcome"), QStringLiteral("up_to_date")},
                               {QStringLiteral("http_status"), httpStatus},
                               {QStringLiteral("version"), status.version}});
        if (trigger != Trigger::User)
            armAutomaticInterval();
    }

    void linuxCheckFailed(Trigger trigger, int httpStatus, const QString& detail) {
        if (trigger == Trigger::User) {
            status.state = UpdateState::Failed;
            status.error =
                QCoreApplication::translate("UpdateErrors", "Could not check for updates");
            emit q.statusChanged();
            emit q.operationFinished(QStringLiteral("check"), QStringLiteral("failed"));
        } else {
            if (status.state != UpdateState::Available) {
                status.state = UpdateState::Idle;
                status.error.clear();
                emit q.statusChanged();
            }
            armAutomaticInterval();
        }
        diagnostics::logEvent(kDiagnosticsCategory, QStringLiteral("updater.linux_check"),
                              {{QStringLiteral("trigger"), triggerName(trigger)},
                               {QStringLiteral("outcome"), QStringLiteral("failed")},
                               {QStringLiteral("http_status"), httpStatus},
                               {QStringLiteral("detail"), detail.left(kMaximumDiagnosticBytes)}},
                              QtWarningMsg);
    }

    void failLinuxDownload(const QString& error) {
        status.state = UpdateState::Failed;
        status.error = error;
        emit q.statusChanged();
        emit q.operationFinished(QStringLiteral("download"), QStringLiteral("failed"));
    }

    void requestLinuxDownload() {
        if (linuxDownloadInFlight || linuxCheckInFlight)
            return;
        if (status.state != UpdateState::Available) {
            emit q.operationFinished(QStringLiteral("download"), QStringLiteral("unsupported"));
            return;
        }
        if (linuxAssetUrl.isEmpty() || linuxAssetName.isEmpty()) {
            failLinuxDownload(QCoreApplication::translate(
                "UpdateErrors", "No update package matches this installation"));
            return;
        }
        QString directory = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        if (directory.isEmpty())
            directory = QDir::homePath();
        if (!QDir().mkpath(directory)) {
            failLinuxDownload(
                QCoreApplication::translate("UpdateErrors", "Could not download update"));
            return;
        }
        linuxDownloadTargetPath = QDir(directory).filePath(linuxAssetName);
        linuxDownloadPartPath = linuxDownloadTargetPath + QStringLiteral(".part");
        linuxDownloadFile.setFileName(linuxDownloadPartPath);
        if (!linuxDownloadFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            linuxDownloadPartPath.clear();
            failLinuxDownload(
                QCoreApplication::translate("UpdateErrors", "Could not download update"));
            return;
        }
        linuxDownloadCancelled = false;
        linuxDownloadInFlight = true;
        status.state = UpdateState::Downloading;
        status.received = 0;
        status.total = linuxAssetSize;
        status.downloadedPath.clear();
        status.error.clear();
        emit q.statusChanged();

        QNetworkRequest request(linuxAssetUrl);
        request.setHeader(QNetworkRequest::UserAgentHeader, QString::fromLatin1(kLinuxUserAgent));
        request.setRawHeader("Accept", "application/octet-stream");
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setTransferTimeout(30000);
        applyLinuxNetworkProxy(request);
        QNetworkReply* reply = network->get(request);
        linuxDownloadReply = reply;
        QObject::connect(reply, &QNetworkReply::readyRead, &q, [this, reply] {
            if (linuxDownloadReply == reply && linuxDownloadFile.isOpen())
                linuxDownloadFile.write(reply->readAll());
        });
        QObject::connect(reply, &QNetworkReply::downloadProgress, &q,
                         [this, reply](qint64 received, qint64 total) {
                             if (linuxDownloadReply != reply)
                                 return;
                             status.received = received;
                             if (total > 0)
                                 status.total = total;
                             emit q.statusChanged();
                         });
        QObject::connect(reply, &QNetworkReply::finished, &q,
                         [this, reply] { finishLinuxDownload(reply); });
    }

    void finishLinuxDownload(QNetworkReply* reply) {
        if (linuxDownloadReply != reply)
            return;
        linuxDownloadReply = nullptr;
        linuxDownloadInFlight = false;
        const bool cancelled = linuxDownloadCancelled;
        linuxDownloadCancelled = false;
        const QNetworkReply::NetworkError networkError = reply->error();
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString networkErrorText = reply->errorString();
        if (linuxDownloadFile.isOpen()) {
            if (networkError == QNetworkReply::NoError)
                linuxDownloadFile.write(reply->readAll());
            linuxDownloadFile.close();
        }
        reply->deleteLater();
        const QString partPath = std::exchange(linuxDownloadPartPath, QString());
        const QString targetPath = std::exchange(linuxDownloadTargetPath, QString());
        if (cancelled || networkError == QNetworkReply::OperationCanceledError) {
            if (!partPath.isEmpty())
                QFile::remove(partPath);
            status.state = UpdateState::Available;
            status.received = 0;
            status.total = 0;
            emit q.statusChanged();
            emit q.operationFinished(QStringLiteral("download"), QStringLiteral("cancelled"));
            return;
        }
        if (networkError != QNetworkReply::NoError ||
            (httpStatus != 0 && (httpStatus < 200 || httpStatus >= 300))) {
            if (!partPath.isEmpty())
                QFile::remove(partPath);
            diagnostics::logEvent(
                kDiagnosticsCategory, QStringLiteral("updater.linux_download"),
                {{QStringLiteral("outcome"), QStringLiteral("failed")},
                 {QStringLiteral("http_status"), httpStatus},
                 {QStringLiteral("detail"), networkErrorText.left(kMaximumDiagnosticBytes)}},
                QtWarningMsg);
            failLinuxDownload(
                QCoreApplication::translate("UpdateErrors", "Could not download update"));
            return;
        }
        if (QFile::exists(targetPath) && !QFile::remove(targetPath)) {
            if (!partPath.isEmpty())
                QFile::remove(partPath);
            failLinuxDownload(
                QCoreApplication::translate("UpdateErrors", "Could not download update"));
            return;
        }
        if (!QFile::rename(partPath, targetPath)) {
            if (!partPath.isEmpty())
                QFile::remove(partPath);
            failLinuxDownload(
                QCoreApplication::translate("UpdateErrors", "Could not download update"));
            return;
        }
        status.state = UpdateState::Ready;
        status.downloadedPath = targetPath;
        const qint64 size = QFileInfo(targetPath).size();
        status.received = size;
        status.total = size;
        status.error.clear();
        emit q.statusChanged();
        emit q.operationFinished(QStringLiteral("download"), QStringLiteral("success"));
        diagnostics::logEvent(kDiagnosticsCategory, QStringLiteral("updater.linux_download"),
                              {{QStringLiteral("outcome"), QStringLiteral("success")},
                               {QStringLiteral("bytes"), size},
                               {QStringLiteral("version"), status.version}});
    }
#endif

    void request(Operation operation, Trigger trigger) {
        if (operation == Operation::None) {
            return;
        }
        if (storeManaged) {
            emit q.operationFinished(operationName(operation), QStringLiteral("unsupported"));
            return;
        }
        // A completion observer can request a retry while the failed operation is still owned.
        if (process->state() != QProcess::NotRunning || lifecycle != Lifecycle::Stopped ||
            activeOperation != Operation::None) {
            if (operationPriority(operation) > operationPriority(pendingOperation) ||
                (operation == pendingOperation && trigger == Trigger::User)) {
                pendingOperation = operation;
                pendingTrigger = trigger;
            }
            return;
        }
        activeOperation = operation;
        activeTrigger = trigger;
        if (operation == Operation::Check && trigger == Trigger::Periodic) {
            automaticCheckDue = false;
        }
        lifecycle = Lifecycle::Starting;
        spawn();
    }

    void launchPending() {
        if (stopping || process->state() != QProcess::NotRunning ||
            pendingOperation == Operation::None) {
            return;
        }
        const Operation operation = pendingOperation;
        const Trigger trigger = pendingTrigger;
        pendingOperation = Operation::None;
        QTimer::singleShot(0, &q, [this, operation, trigger] { request(operation, trigger); });
    }

    void completeOperation(const QString& outcome) {
        const QPointer<UpdateService> lifetime(&q);
        if (outcome == u"success" && mode == u"check" &&
            (activeOperation == Operation::Probe ||
             (activeOperation == Operation::Check && activeTrigger != Trigger::User)) &&
            status.state == UpdateState::Available && !status.version.isEmpty() &&
            announcedVersion != status.version) {
            announcedVersion = status.version;
            emit q.automaticUpdateAvailable(status.version);
            if (!lifetime)
                return;
        }
        if (activeOperation == Operation::Probe && status.state == UpdateState::Unavailable) {
            scheduleTimer.stop();
            automaticCheckDue = false;
            if (pendingTrigger != Trigger::User) {
                pendingOperation = Operation::None;
            }
        }
        notifyReady();
        if (!lifetime)
            return;
        if (activeOperation == Operation::Check &&
            (activeTrigger == Trigger::Startup || activeTrigger == Trigger::Periodic)) {
            armAutomaticInterval();
        } else if (activeOperation == Operation::Check && activeTrigger == Trigger::User &&
                   outcome == u"success") {
            if (pendingOperation == Operation::Check &&
                (pendingTrigger == Trigger::Startup || pendingTrigger == Trigger::Periodic)) {
                pendingOperation = Operation::None;
            }
            armAutomaticInterval();
        } else if (activeOperation == Operation::Download &&
                   activeTrigger == Trigger::PolicyChange) {
            armAutomaticInterval();
        }
        if ((activeOperation == Operation::Check ||
             (activeOperation == Operation::Apply && activeTrigger != Trigger::Startup)) &&
            automaticDownloadEnabled() && status.state == UpdateState::Available) {
            pendingOperation = Operation::Download;
            pendingTrigger = Trigger::PolicyChange;
        }
        if (activeOperation == Operation::Download && activeTrigger != Trigger::User &&
            outcome == u"cancelled" && resumePolicyCancelledDownload &&
            automaticDownloadEnabled() && status.state == UpdateState::Available &&
            pendingOperation == Operation::None) {
            pendingOperation = Operation::Download;
            pendingTrigger = Trigger::PolicyChange;
        }
        policyDownloadCancellation = false;
        resumePolicyCancelledDownload = false;
        queueDueAutomaticCheck();
        lifecycle = Lifecycle::ExpectedExit;
        reportCompletion(outcome);
    }

    void spawn() {
        if (process->state() != QProcess::NotRunning) {
            return;
        }
        stopping = false;
        handedOff = false;
        operationFinishedReported = false;
        preserveStatusOnExit = false;
        lifecycle = Lifecycle::Starting;
        handshakeComplete = false;
        helloSeen = false;
        cancelWhenRunning = false;
        policyDownloadCancellation = false;
        resumePolicyCancelledDownload = false;
        pendingHandoffRequestId = 0;
        pendingRelaunchRequestIds.clear();
        handoffCommittedReported = false;
        stdoutBuffer.clear();
        stderrLines = {};
        fatalReason.clear();
        reportedFailureCode.reset();
        exitRecorded = false;
        stopRequests = {};
        childPid = 0;
        QStringList arguments{
            QStringLiteral("--service"),
            QStringLiteral("--target"),
            options.root,
            QStringLiteral("--cache"),
            options.cacheDirectory,
            QStringLiteral("--github-api-url"),
            options.githubApiUrl.toString(QUrl::FullyEncoded),
            QStringLiteral("--gitee-api-url"),
            options.giteeApiUrl.toString(QUrl::FullyEncoded),
            QStringLiteral("--parent"),
            QString::number(QCoreApplication::applicationPid()),
        };
        if (options.allowLocalHttp) {
            arguments.append(QStringLiteral("--allow-local-http"));
        }
        process->setProgram(executablePath());
        process->setArguments(arguments);
        process->setWorkingDirectory(options.root);
        process->setProcessEnvironment(
            diagnostics::DiagnosticsService::instance().childProcessEnvironment());
        processTime.start();
        handshakeTimeout.start();
        process->start(QIODevice::ReadWrite);
    }

    void stopProcess() {
        if (process->state() != QProcess::NotRunning) {
            stopRequests.kill = true;
            process->kill();
            process->waitForFinished(500);
        }
    }

    quint64 send(const QString& command, QJsonObject payload = {}) {
        if (!handshakeComplete || process->state() != QProcess::Running) {
            return 0;
        }
        const quint64 requestId = nextRequestId++;
        payload.insert(QStringLiteral("protocol"), kProtocolVersion);
        payload.insert(QStringLiteral("id"), static_cast<qint64>(requestId));
        payload.insert(QStringLiteral("command"), command);
        QByteArray frame = QJsonDocument(payload).toJson(QJsonDocument::Compact);
        if (frame.size() > kMaximumFrameBytes) {
            protocolFailure();
            return 0;
        }
        frame.append('\n');
        if (process->write(frame) != frame.size()) {
            if (stopping)
                return 0;
            logProcessEvent(QtWarningMsg, QStringLiteral("updater.protocol_write_failed"));
            fail(QCoreApplication::translate("UpdateErrors", "Could not send updater status"));
            return 0;
        }
        return requestId;
    }

    QJsonObject progressConfiguration() const {
        return {{QStringLiteral("mode"), mode},
                {QStringLiteral("progressTexts"), progressTexts()},
                {QStringLiteral("progressAppearance"), progressAppearance}};
    }

    void configureProgress() {
        send(QStringLiteral("configure"), progressConfiguration());
    }

    void readProtocol() {
        const QPointer<UpdateService> lifetime(&q);
        const auto data = process->readAllStandardOutput();
        if (preserveStatusOnExit)
            return;
        stdoutBuffer.append(data);
        if (stdoutBuffer.size() > kMaximumFrameBytes && !stdoutBuffer.contains('\n')) {
            protocolFailure(
                QCoreApplication::translate(
                    "UpdateErrors", "The update service sent an oversized protocol message"),
                QStringLiteral("oversized_message"));
            return;
        }
        qsizetype newline = -1;
        while ((newline = stdoutBuffer.indexOf('\n')) >= 0) {
            if (newline > kMaximumFrameBytes) {
                protocolFailure(
                    QCoreApplication::translate(
                        "UpdateErrors", "The update service sent an oversized protocol message"),
                    QStringLiteral("oversized_message"));
                return;
            }
            QByteArray frame = stdoutBuffer.left(newline);
            stdoutBuffer.remove(0, newline + 1);
            if (frame.endsWith('\r')) {
                frame.chop(1);
            }
            QJsonParseError error;
            const auto document = QJsonDocument::fromJson(frame, &error);
            if (error.error != QJsonParseError::NoError || !document.isObject()) {
                protocolFailure();
                return;
            }
            handleEvent(document.object());
            if (!lifetime || preserveStatusOnExit)
                return;
        }
        if (stdoutBuffer.size() > kMaximumFrameBytes) {
            protocolFailure(
                QCoreApplication::translate(
                    "UpdateErrors", "The update service sent an oversized protocol message"),
                QStringLiteral("oversized_message"));
        }
    }

    void readDiagnostics(bool finished = false) {
        stderrLines.consume(
            process->readAllStandardError(), finished,
            [this](const QByteArray& line, bool oversized) {
                if (oversized) {
                    logProcessEvent(QtWarningMsg, QStringLiteral("updater.stderr_oversized"));
                    return;
                }
                const QString message = QString::fromUtf8(line);
                if (const auto registration = diagnostics::childCrashRegistrationStatus(message);
                    !registration.isEmpty()) {
                    logProcessEvent(registration == u"registered" ? QtInfoMsg : QtWarningMsg,
                                    QStringLiteral("updater.crash_capture"),
                                    {{QStringLiteral("status"), registration.toString()}});
                } else if (const auto reason = diagnostics::childFatalReason(message);
                           !reason.isEmpty()) {
                    fatalReason = reason.toString();
                    logProcessEvent(QtCriticalMsg, QStringLiteral("updater.process_fatal"),
                                    {{QStringLiteral("reason"), fatalReason}});
                } else if (!message.isEmpty()) {
                    logProcessEvent(QtWarningMsg, QStringLiteral("updater.stderr"), {}, message);
                }
            });
    }

    void handleEvent(const QJsonObject& event) {
        if (event.value(QStringLiteral("protocol")).toInt(-1) != kProtocolVersion) {
            protocolFailure(
                QCoreApplication::translate("UpdateErrors",
                                            "The update service protocol version is unsupported"),
                QStringLiteral("unsupported_version"));
            return;
        }
        const QString type = event.value(QStringLiteral("type")).toString();
        if (!helloSeen) {
            if (type != u"hello" ||
                event.value(QStringLiteral("updaterVersion")).toString().isEmpty()) {
                protocolFailure();
                return;
            }
            helloSeen = true;
            handshakeComplete = true;
            lifecycle = Lifecycle::Running;
            handshakeTimeout.stop();
            QJsonObject command = progressConfiguration();
            command.insert(QStringLiteral("operation"), operationName(activeOperation));
            command.insert(QStringLiteral("trigger"), triggerName(activeTrigger));
            command.insert(QStringLiteral("systemProxy"), systemProxy);
            command.insert(QStringLiteral("httpProxy"), httpProxy);
            const QPointer<UpdateService> lifetime(&q);
            send(QStringLiteral("execute"), command);
            if (lifetime && cancelWhenRunning) {
                cancelWhenRunning = false;
                send(QStringLiteral("cancel"));
            }
            return;
        }
        if (type == u"status") {
            applyStatus(event.value(QStringLiteral("status")).toObject());
        } else if (type == u"update_ready") {
            notifyReady();
        } else if (type == u"operation_complete") {
            const QString outcome = event.value(QStringLiteral("outcome")).toString();
            if (lifecycle != Lifecycle::Running ||
                event.value(QStringLiteral("operation")).toString() !=
                    operationName(activeOperation) ||
                (outcome != u"success" && outcome != u"failed" && outcome != u"cancelled")) {
                protocolFailure();
                return;
            }
            const QPointer<UpdateService> lifetime(&q);
            applyStatus(event.value(QStringLiteral("status")).toObject());
            if (lifetime && !preserveStatusOnExit)
                completeOperation(outcome);
        } else if (type == u"handoff_ready") {
            const QPointer<UpdateService> lifetime(&q);
            bool proceed = false;
            try {
                const auto approval = handoffApproval;
                proceed = approval && approval();
            } catch (...) {
                // The helper has not been allowed to proceed, so the application can recover.
                proceed = false;
            }
            if (!lifetime)
                return;
            proceed = proceed && status.state == UpdateState::Applying;
            if (proceed) {
                try {
                    setHandoffPending(true);
                    if (!lifetime)
                        return;
                    const auto validation = handoffValidation;
                    proceed = validation && validation();
                } catch (...) {
                    // Suspension observers and final validation are still reversible.
                    proceed = false;
                }
                if (!lifetime)
                    return;
                proceed = proceed && handoffPending && status.state == UpdateState::Applying;
            }
            if (!proceed && status.state == UpdateState::Applying) {
                q.reportBlocked(QCoreApplication::translate(
                    "UpdateErrors", "The application cancelled the update handoff"));
            }
            if (!lifetime)
                return;
            if (!proceed) {
                setHandoffPending(false);
                return;
            }
            QJsonObject decision{{QStringLiteral("proceed"), true}};
            if (relaunchArguments.has_value()) {
                decision.insert(QStringLiteral("relaunchArguments"),
                                QJsonArray::fromStringList(*relaunchArguments));
            }
            pendingHandoffRequestId = send(QStringLiteral("handoff_decision"), decision);
        } else if (type == u"fatal") {
            const auto error = event.value(QStringLiteral("error")).toObject();
            logProcessEvent(QtWarningMsg, QStringLiteral("updater.reported_fatal"),
                            errorFields(error));
            stopAfterFailure(translatedError(error));
        } else if (type != u"command_result") {
            protocolFailure();
        } else if (pendingHandoffRequestId != 0 &&
                   event.value(QStringLiteral("id")).toInteger(-1) ==
                       static_cast<qint64>(pendingHandoffRequestId)) {
            pendingHandoffRequestId = 0;
            if (!event.value(QStringLiteral("ok")).toBool(false)) {
                fail(translatedError(event.value(QStringLiteral("error")).toObject()));
                return;
            }
            handedOff = true;
            commitHandoffIfReady();
        } else if (pendingRelaunchRequestIds.remove(
                       static_cast<quint64>(event.value(QStringLiteral("id")).toInteger(0)))) {
            if (!event.value(QStringLiteral("ok")).toBool(false)) {
                fail(translatedError(event.value(QStringLiteral("error")).toObject()));
                return;
            }
            commitHandoffIfReady();
        } else if (!event.value(QStringLiteral("ok")).toBool(true)) {
            const auto error = event.value(QStringLiteral("error")).toObject();
            const QString detail = error.value(QStringLiteral("detail")).toString();
            if (!detail.isEmpty()) {
                qWarning().noquote() << "snow-shot-updater command failed:"
                                     << error.value(QStringLiteral("code")).toString()
                                     << detail.left(kMaximumDiagnosticBytes);
            }
        }
    }

    void applyStatus(const QJsonObject& object) {
        bool valid = false;
        const UpdateState state =
            stateFromName(object.value(QStringLiteral("state")).toString(), &valid);
        if (!valid) {
            protocolFailure();
            return;
        }
        const auto error = object.value(QStringLiteral("error")).toObject();
        if (state == UpdateState::Failed) {
            const auto fields = errorFields(error);
            const auto code = fields.value(QStringLiteral("code")).toString();
            if (!reportedFailureCode || (!code.isEmpty() && *reportedFailureCode != code)) {
                logProcessEvent(QtWarningMsg, QStringLiteral("updater.operation_failed"), fields);
                reportedFailureCode = code;
            }
        } else {
            reportedFailureCode.reset();
        }
        status.state = state;
        status.version = object.value(QStringLiteral("version")).toString();
        status.received = object.value(QStringLiteral("received")).toVariant().toLongLong();
        status.total = object.value(QStringLiteral("total")).toVariant().toLongLong();
        errorSource = error.value(QStringLiteral("message")).toString().toUtf8();
        status.error = translatedError(error);
        const QString detail = error.value(QStringLiteral("detail")).toString();
        if (!detail.isEmpty()) {
            qWarning().noquote() << "snow-shot-updater:"
                                 << error.value(QStringLiteral("code")).toString()
                                 << detail.left(kMaximumDiagnosticBytes);
        }
        emit q.statusChanged();
    }

    void protocolFailure(const QString& error = QCoreApplication::translate(
                             "UpdateErrors", "The update service protocol message is invalid"),
                         const QString& reason = QStringLiteral("invalid_message")) {
        logProcessEvent(QtWarningMsg, QStringLiteral("updater.protocol_failed"),
                        {{QStringLiteral("reason"), reason}});
        stopAfterFailure(error);
    }

    void stopAfterFailure(const QString& error) {
        const QPointer<UpdateService> lifetime(&q);
        preserveStatusOnExit = true;
        scheduleAfterFailure(activeOperation, activeTrigger);
        if (handshakeComplete)
            fail(error);
        else
            unavailable(error);
        if (lifetime)
            stopProcess();
    }

    void scheduleAfterFailure(Operation operation, Trigger trigger) {
        if (operation == Operation::Probe) {
            scheduleTimer.stop();
            automaticCheckDue = false;
            if (pendingTrigger != Trigger::User) {
                pendingOperation = Operation::None;
            }
        }
        if (operation == Operation::Check &&
            (trigger == Trigger::Startup || trigger == Trigger::Periodic)) {
            armAutomaticInterval();
        }
        queueDueAutomaticCheck();
    }

    void reportCompletion(const QString& outcome) {
        if (stopping || activeOperation == Operation::None || operationFinishedReported) {
            return;
        }
        operationFinishedReported = true;
        const QPointer<UpdateService> lifetime(&q);
        setHandoffPending(false);
        if (lifetime)
            emit q.operationFinished(operationName(activeOperation), outcome);
    }

    void setHandoffPending(bool pending) {
        if (handoffPending == pending)
            return;
        handoffPending = pending;
        emit q.handoffPendingChanged(pending);
    }

    void commitHandoffIfReady() {
        if (handedOff && handoffPending && !handoffCommittedReported &&
            pendingRelaunchRequestIds.isEmpty()) {
            handoffCommittedReported = true;
            emit q.handoffCommitted();
        }
    }

    void fail(const QString& error) {
        const QPointer<UpdateService> lifetime(&q);
        errorSource.clear();
        status.state = UpdateState::Failed;
        status.error = error;
        emit q.statusChanged();
        if (lifetime)
            reportCompletion(QStringLiteral("failed"));
    }

    void unavailable(const QString& error) {
        const QPointer<UpdateService> lifetime(&q);
        errorSource.clear();
        status.state = UpdateState::Unavailable;
        status.error = error;
        emit q.statusChanged();
        if (lifetime)
            reportCompletion(QStringLiteral("failed"));
    }

    UpdateService& q;
    Options options;
    const bool storeManaged = options.storeManaged.value_or(app::distribution::isStoreManaged());
    QProcess* const process;
#ifdef Q_OS_LINUX
    QNetworkAccessManager* network = nullptr;
    QPointer<QNetworkReply> linuxReply;
    QPointer<QNetworkReply> linuxDownloadReply;
    QFile linuxDownloadFile;
    QString linuxDownloadPartPath;
    QString linuxDownloadTargetPath;
    QUrl linuxAssetUrl;
    QString linuxAssetName;
    qint64 linuxAssetSize = 0;
    bool linuxCheckInFlight = false;
    bool linuxDownloadInFlight = false;
    bool linuxDownloadCancelled = false;
#endif
    QTimer handshakeTimeout;
    QTimer scheduleTimer;
    QElapsedTimer processTime;
    qint64 childPid = 0;
    UpdateStatus status;
    QByteArray stdoutBuffer;
    diagnostics::ChildDiagnosticLines stderrLines;
    QString fatalReason;
    std::optional<QString> reportedFailureCode;
    bool exitRecorded = false;
    diagnostics::ChildStopRequests stopRequests;
    QByteArray errorSource;
    QString mode = QStringLiteral("next_launch");
    QJsonObject progressAppearance;
    QString notifiedVersion;
    QString announcedVersion;
    quint64 nextRequestId = 1;
    quint64 pendingHandoffRequestId = 0;
    QSet<quint64> pendingRelaunchRequestIds;
    std::optional<QStringList> relaunchArguments;
    std::function<bool()> handoffApproval;
    std::function<bool()> handoffValidation;
    Operation activeOperation = Operation::None;
    Trigger activeTrigger = Trigger::Startup;
    Operation pendingOperation = Operation::None;
    Trigger pendingTrigger = Trigger::Periodic;
    bool systemProxy = false;
    QString httpProxy;
    bool started = false;
    bool handshakeComplete = false;
    bool helloSeen = false;
    bool stopping = false;
    bool handedOff = false;
    bool operationFinishedReported = false;
    bool preserveStatusOnExit = false;
    bool cancelWhenRunning = false;
    bool handoffPending = false;
    bool handoffCommittedReported = false;
    bool policyDownloadCancellation = false;
    bool resumePolicyCancelledDownload = false;
    bool automaticCheckDue = false;
    Lifecycle lifecycle = Lifecycle::Stopped;
};

UpdateService::UpdateService(Options options, QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>(*this, std::move(options))) {
    setObjectName(QStringLiteral("snowShotUpdateService"));
}

UpdateService::~UpdateService() {
    // Reaping the helper can dispatch its last frames. Observers must not receive
    // callbacks from a service whose dependent application objects are tearing down.
    QObject::disconnect(this, nullptr, nullptr, nullptr);
    QObject::disconnect(m_impl->process, nullptr, this, nullptr);
    m_impl.reset();
}

bool UpdateService::event(QEvent* event) {
    if (event->type() == QEvent::LanguageChange) {
        if (!m_impl->errorSource.isEmpty()) {
            m_impl->status.error =
                QCoreApplication::translate("UpdateErrors", m_impl->errorSource.constData());
            emit statusChanged();
        }
        m_impl->configureProgress();
    }
    return QObject::event(event);
}

const UpdateStatus& UpdateService::status() const {
    return m_impl->status;
}
UpdateCapabilities UpdateService::capabilities() const {
#ifdef Q_OS_LINUX
    // The Linux port downloads the release .deb in-process; installation is left
    // to the distribution package manager.
    return {!managedByStore(), !managedByStore(), false};
#else
    return {!managedByStore(), !managedByStore(), !managedByStore()};
#endif
}

void UpdateService::setHandoffApproval(QObject* context, std::function<bool()> approval) {
    Q_ASSERT(QThread::currentThread() == thread());
    Q_ASSERT(!context || context->thread() == thread());
    if (!approval) {
        m_impl->handoffApproval = {};
        return;
    }
    m_impl->handoffApproval = [context = QPointer<QObject>(context),
                               approval = std::move(approval)] {
        if (!context)
            return false;
        const bool accepted = approval();
        return context && accepted;
    };
}
void UpdateService::setHandoffValidation(QObject* context, std::function<bool()> validation) {
    Q_ASSERT(QThread::currentThread() == thread());
    Q_ASSERT(!context || context->thread() == thread());
    if (!validation) {
        m_impl->handoffValidation = {};
        return;
    }
    m_impl->handoffValidation = [context = QPointer<QObject>(context),
                                 validation = std::move(validation)] {
        if (!context)
            return false;
        const bool accepted = validation();
        return context && accepted;
    };
}
bool UpdateService::managedByStore() const {
    return m_impl->storeManaged;
}
bool UpdateService::busy() const {
#ifdef Q_OS_LINUX
    return m_impl->linuxCheckInFlight || m_impl->linuxDownloadInFlight;
#else
    return m_impl->process->state() != QProcess::NotRunning ||
           m_impl->lifecycle != Lifecycle::Stopped || m_impl->pendingOperation != Operation::None;
#endif
}

bool UpdateService::canCheck() const {
    return capabilities().check && !busy() && !handoffPending();
}
bool UpdateService::canCancel() const {
    return status().state == UpdateState::Downloading;
}
bool UpdateService::installsOnQuit() const {
    return false;
}

bool UpdateService::handoffPending() const {
    return m_impl->handoffPending;
}

void UpdateService::start() {
    if (m_impl->started || managedByStore()) {
        return;
    }
    m_impl->started = true;
#ifdef Q_OS_LINUX
    m_impl->status.state = UpdateState::Idle;
    m_impl->status.error.clear();
    emit statusChanged();
    m_impl->armStartupCheck();
#else
    m_impl->request(Operation::Probe, Trigger::Startup);
    m_impl->armStartupCheck();
#endif
}

void UpdateService::setMode(const QString& mode) {
    if (managedByStore()) {
        return;
    }
    if (mode != u"manual" && mode != u"check" && mode != u"download" && mode != u"next_launch") {
        return;
    }
    const QString previous = m_impl->mode;
    m_impl->mode = mode;
    m_impl->configureProgress();
#ifdef Q_OS_LINUX
    Q_UNUSED(previous);
    if (!m_impl->started) {
        return;
    }
    if (mode == u"manual") {
        m_impl->scheduleTimer.stop();
        m_impl->automaticCheckDue = false;
    } else {
        m_impl->armStartupCheck();
    }
    return;
#endif
    if (!m_impl->started) {
        return;
    }
    if (mode == u"manual") {
        m_impl->scheduleTimer.stop();
        m_impl->automaticCheckDue = false;
        if (m_impl->pendingTrigger != Trigger::User) {
            m_impl->pendingOperation = Operation::None;
        }
        if (m_impl->activeOperation == Operation::Download &&
            m_impl->activeTrigger != Trigger::User) {
            if (m_impl->handshakeComplete) {
                m_impl->policyDownloadCancellation = m_impl->send(QStringLiteral("cancel")) != 0;
            } else {
                m_impl->policyDownloadCancellation = true;
                m_impl->cancelWhenRunning = true;
            }
        }
        return;
    }
    if (!m_impl->automaticDownloadEnabled() && m_impl->activeOperation == Operation::Download &&
        m_impl->activeTrigger != Trigger::User) {
        if (m_impl->handshakeComplete) {
            m_impl->policyDownloadCancellation = m_impl->send(QStringLiteral("cancel")) != 0;
        } else {
            m_impl->policyDownloadCancellation = true;
            m_impl->cancelWhenRunning = true;
        }
    } else if (m_impl->automaticDownloadEnabled() && m_impl->policyDownloadCancellation) {
        if (m_impl->cancelWhenRunning) {
            // A queued policy cancellation can still be withdrawn before the handshake.
            m_impl->cancelWhenRunning = false;
            m_impl->policyDownloadCancellation = false;
        } else {
            // A sent cancellation cannot be withdrawn; resume after its completion instead.
            m_impl->resumePolicyCancelledDownload = true;
        }
    }
    if (!m_impl->automaticDownloadEnabled() && m_impl->pendingOperation == Operation::Download &&
        m_impl->pendingTrigger != Trigger::User) {
        m_impl->pendingOperation = Operation::None;
    }
    if (m_impl->automaticDownloadEnabled() && m_impl->status.state == UpdateState::Available &&
        (m_impl->activeOperation != Operation::Download ||
         m_impl->lifecycle == Lifecycle::ExpectedExit) &&
        m_impl->pendingOperation != Operation::Download) {
        m_impl->scheduleTimer.stop();
        m_impl->request(Operation::Download, Trigger::PolicyChange);
    } else if (previous == u"manual") {
        m_impl->armStartupCheck();
    }
}

void UpdateService::setSystemProxy(bool enabled) {
    setProxyConfiguration(enabled ? QStringLiteral("system") : QStringLiteral("none"), {});
}

void UpdateService::setProxyConfiguration(const QString& mode, const QString& address) {
    m_impl->systemProxy = mode == QStringLiteral("system");
    m_impl->httpProxy = mode == QStringLiteral("manual")
                            ? normalizedHttpProxyUrl(address).value_or(QString())
                            : QString();
}

void UpdateService::setProgressAppearance(const QJsonObject& appearance) {
    if (m_impl->progressAppearance == appearance) {
        return;
    }
    // Cosmetic configuration must leave room for the operation and translated
    // progress text rather than invalidate the updater's protocol connection.
    if (QJsonDocument(appearance).toJson(QJsonDocument::Compact).size() > kMaximumFrameBytes / 2) {
        return;
    }
    m_impl->progressAppearance = appearance;
    m_impl->configureProgress();
}

void UpdateService::check(bool manual) {
#ifdef Q_OS_LINUX
    m_impl->requestLinuxCheck(manual ? Trigger::User : Trigger::Periodic);
#else
    m_impl->request(Operation::Check, manual ? Trigger::User : Trigger::Periodic);
#endif
}

void UpdateService::download() {
#ifdef Q_OS_LINUX
    m_impl->requestLinuxDownload();
#else
    m_impl->request(Operation::Download, Trigger::User);
#endif
}

void UpdateService::cancel() {
#ifdef Q_OS_LINUX
    if (m_impl->linuxDownloadReply) {
        m_impl->linuxDownloadCancelled = true;
        m_impl->linuxDownloadReply->abort();
    }
    if (m_impl->linuxReply)
        m_impl->linuxReply->abort();
    return;
#else
    m_impl->policyDownloadCancellation = false;
    m_impl->resumePolicyCancelledDownload = false;
    if (m_impl->activeOperation == Operation::None) {
        return;
    }
    if (m_impl->handshakeComplete) {
        m_impl->send(QStringLiteral("cancel"));
    } else {
        m_impl->cancelWhenRunning = true;
    }
#endif
}

void UpdateService::requestRestart() {
    if (managedByStore()) {
        return;
    }
#ifdef Q_OS_LINUX
    // Linux updates are installed by the package manager; there is no restart-and-apply flow.
    return;
#else
    emit restartRequested();
#endif
}

void UpdateService::beginApply() {
#ifdef Q_OS_LINUX
    emit operationFinished(QStringLiteral("apply"), QStringLiteral("unsupported"));
#else
    m_impl->request(Operation::Apply, Trigger::User);
#endif
}

void UpdateService::applyAtStartup() {
#ifdef Q_OS_LINUX
    emit operationFinished(QStringLiteral("apply"), QStringLiteral("unsupported"));
#else
    m_impl->request(Operation::Apply, Trigger::Startup);
#endif
}

bool UpdateService::acceptsRelaunchArguments(const QStringList& arguments) const {
    if (m_impl->handoffCommittedReported)
        return false;
    const QString executable =
        QDir(m_impl->options.root)
            .filePath(QStringLiteral("bin/") + app::edition::executableName());
    return relaunchIntentFits(arguments, executable);
}

bool UpdateService::setRelaunchArguments(const QStringList& arguments) {
    if (!acceptsRelaunchArguments(arguments))
        return false;
    if (m_impl->relaunchArguments == arguments)
        return true;
    m_impl->relaunchArguments = arguments;
    if (m_impl->pendingHandoffRequestId != 0 || (m_impl->handedOff && m_impl->handoffPending)) {
        const quint64 requestId = m_impl->send(
            QStringLiteral("relaunch_arguments"),
            {{QStringLiteral("relaunchArguments"), QJsonArray::fromStringList(arguments)}});
        if (requestId != 0)
            m_impl->pendingRelaunchRequestIds.insert(requestId);
        else
            return false;
    }
    return true;
}

void UpdateService::clearRelaunchArguments() {
    m_impl->relaunchArguments.reset();
}

void UpdateService::reportBlocked(const QString& reason) {
    const QPointer<UpdateService> lifetime(this);
    m_impl->errorSource.clear();
    if (m_impl->status.state == UpdateState::Applying) {
        m_impl->status.state = UpdateState::Ready;
        m_impl->status.error = reason;
        emit statusChanged();
        if (!lifetime)
            return;
        m_impl->send(QStringLiteral("handoff_decision"),
                     {{QStringLiteral("proceed"), false}, {QStringLiteral("reason"), reason}});
    } else {
        m_impl->status.error = reason;
        emit statusChanged();
    }
}
} // namespace snow_shot::update
