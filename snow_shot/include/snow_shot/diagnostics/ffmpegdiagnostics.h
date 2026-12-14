#ifndef SNOW_SHOT_DIAGNOSTICS_FFMPEGDIAGNOSTICS_H
#define SNOW_SHOT_DIAGNOSTICS_FFMPEGDIAGNOSTICS_H

namespace snow_shot::diagnostics {
// FFmpeg log lines forwarded by a shared media module built without the
// diagnostics service (Linux). The callback runs on FFmpeg's logging thread.
using FfmpegLogSink = void (*)(const char* message);
void setFfmpegLogSink(FfmpegLogSink sink);
// Install once at application startup, before media workers are created.
void installFfmpegDiagnostics();
// Stop forwarding before the application logger shuts down. Native console logging continues.
void stopFfmpegDiagnostics();
} // namespace snow_shot::diagnostics

#endif
