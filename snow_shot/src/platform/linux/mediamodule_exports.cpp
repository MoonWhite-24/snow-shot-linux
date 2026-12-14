// SPDX-License-Identifier: GPL-3.0-or-later
// C entry points of libsnow_shot_media.so. The application resolves these with
// QLibrary and never links against FFmpeg.
#include "snow_shot/presentation/recording/recordingtrimjob.h"
#include "snow_shot/presentation/recording/screenrecordingencoder.h"
#include "snow_shot/presentation/recording/webcamcapture.h"

#include "snow_shot/diagnostics/ffmpegdiagnostics.h"

#include <QtGlobal>

using namespace snow_shot::presentation::recording;

extern "C" {

Q_DECL_EXPORT void* snow_shot_media_create_encoder(QObject* callbackContext) {
    return detail::createScreenRecordingEncoderImpl(callbackContext).release();
}

Q_DECL_EXPORT void* snow_shot_media_create_webcam() {
    return detail::createWebcamCaptureImpl().release();
}

Q_DECL_EXPORT void* snow_shot_media_create_trim_job(QObject* callbackContext) {
    return detail::createRecordingTrimJobImpl(callbackContext).release();
}

Q_DECL_EXPORT qint64 snow_shot_media_trim_duration_ms(const char* path) {
    return detail::recordingTrimDurationMsImpl(QString::fromUtf8(path));
}

Q_DECL_EXPORT int snow_shot_media_trim_has_video(const char* path) {
    return detail::recordingTrimHasVideoStreamImpl(QString::fromUtf8(path)) ? 1 : 0;
}

Q_DECL_EXPORT int snow_shot_media_trim_has_audio(const char* path) {
    return detail::recordingTrimHasAudioStreamImpl(QString::fromUtf8(path)) ? 1 : 0;
}

Q_DECL_EXPORT void
snow_shot_media_install_ffmpeg_diagnostics(snow_shot::diagnostics::FfmpegLogSink sink) {
    snow_shot::diagnostics::setFfmpegLogSink(sink);
    snow_shot::diagnostics::installFfmpegDiagnostics();
}

Q_DECL_EXPORT void snow_shot_media_stop_ffmpeg_diagnostics() {
    snow_shot::diagnostics::stopFfmpegDiagnostics();
}

} // extern "C"
