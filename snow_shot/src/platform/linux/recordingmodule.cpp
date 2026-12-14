// SPDX-License-Identifier: GPL-3.0-or-later
// Lazy C ABI proxy for libsnow_shot_recording.so (Rust recording engine).
// The main executable links no Rust recording/FFmpeg code; the first call
// loads the module and forwards to its exported symbols.
#include "snow_recording.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QString>
#include <QStringList>

#include <mutex>

namespace snow_shot::recording {
namespace {

QLibrary g_library;
std::once_flag g_loadOnce;
bool g_loaded = false;

QStringList libraryCandidates(const QString& baseName) {
    const QString appDir = QCoreApplication::applicationDirPath();
    QStringList candidates;
    const auto appendDirectory = [&candidates, &baseName](const QDir& directory) {
        if (!directory.exists())
            return;
        const QString direct = directory.filePath(baseName);
        if (QFileInfo::exists(direct))
            candidates.append(direct);
    };
    appendDirectory(QDir(appDir));
    const QDir libDir(appDir + QStringLiteral("/../lib"));
    appendDirectory(libDir);
    for (const QString& entry : libDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        appendDirectory(QDir(libDir.filePath(entry)));
    return candidates;
}

void loadModule() {
    g_library.setLoadHints(QLibrary::PreventUnloadHint);
    const QString baseName = QStringLiteral("libsnow_shot_recording.so");
    QStringList errors;
    const QStringList candidates = libraryCandidates(baseName);
    for (const QString& candidate : candidates) {
        g_library.setFileName(candidate);
        if (g_library.load()) {
            g_loaded = true;
            return;
        }
        errors.append(QStringLiteral("%1: %2").arg(candidate, g_library.errorString()));
    }
    g_library.setFileName(baseName);
    if (g_library.load()) {
        g_loaded = true;
        return;
    }
    errors.append(QStringLiteral("%1: %2").arg(baseName, g_library.errorString()));
    qWarning().noquote() << QStringLiteral("Could not load the recording engine module (%1)")
                                .arg(errors.join(QStringLiteral("; ")));
}

template <typename Fn> Fn resolve(const char* symbol) {
    std::call_once(g_loadOnce, loadModule);
    if (!g_loaded)
        return nullptr;
    return reinterpret_cast<Fn>(g_library.resolve(symbol));
}

} // namespace

const char* unavailableMessage() {
    return "The recording engine module (libsnow_shot_recording.so) is not available.";
}

} // namespace snow_shot::recording

extern "C" SnowRecordingClip* snow_recording_clip_open(const char* a0,
                                                       const SnowRecordingClipOptions* a1) {
    using Fn = decltype(&::snow_recording_clip_open);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_open");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" void snow_recording_clip_destroy(SnowRecordingClip* a0) {
    using Fn = decltype(&::snow_recording_clip_destroy);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_destroy");
    if (fn == nullptr)
        return;
    fn(a0);
}

extern "C" uint8_t snow_recording_clip_info(const SnowRecordingClip* a0,
                                            SnowRecordingClipInfo* a1) {
    using Fn = decltype(&::snow_recording_clip_info);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_info");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" uint64_t snow_recording_clip_boundary(const SnowRecordingClip* a0, uint64_t a1) {
    using Fn = decltype(&::snow_recording_clip_boundary);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_boundary");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" uint64_t snow_recording_clip_seek(SnowRecordingClip* a0, uint64_t a1, uint64_t a2,
                                             uint8_t a3) {
    using Fn = decltype(&::snow_recording_clip_seek);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_seek");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2, a3);
}

extern "C" uint64_t snow_recording_clip_set_speed(SnowRecordingClip* a0, uint32_t a1) {
    using Fn = decltype(&::snow_recording_clip_set_speed);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_set_speed");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" uint64_t snow_recording_clip_set_presentation(SnowRecordingClip* a0, uint32_t a1,
                                                         uint32_t a2) {
    using Fn = decltype(&::snow_recording_clip_set_presentation);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_set_presentation");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2);
}

extern "C" SnowRecordingClipFrame* snow_recording_clip_acquire(const SnowRecordingClip* a0,
                                                               SnowRecordingClipPreview* a1) {
    using Fn = decltype(&::snow_recording_clip_acquire);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_acquire");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" void snow_recording_clip_frame_destroy(SnowRecordingClipFrame* a0) {
    using Fn = decltype(&::snow_recording_clip_frame_destroy);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_frame_destroy");
    if (fn == nullptr)
        return;
    fn(a0);
}

extern "C" size_t snow_recording_clip_error(const SnowRecordingClip* a0, char* a1, size_t a2) {
    using Fn = decltype(&::snow_recording_clip_error);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_error");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2);
}

extern "C" SnowRecordingClipExport* snow_recording_clip_export_start(const SnowRecordingClip* a0,
                                                                     uint64_t a1, uint64_t a2,
                                                                     const char* a3) {
    using Fn = decltype(&::snow_recording_clip_export_start);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_export_start");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2, a3);
}

extern "C" SnowRecordingClipExport*
snow_recording_clip_export_start_with_speed(const SnowRecordingClip* a0, uint64_t a1, uint64_t a2,
                                            const char* a3, uint32_t a4) {
    using Fn = decltype(&::snow_recording_clip_export_start_with_speed);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_start_with_speed");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2, a3, a4);
}

extern "C" uint8_t snow_recording_clip_can_reuse_source(const SnowRecordingClip* a0, uint64_t a1,
                                                        uint64_t a2,
                                                        const SnowRecordingClipExportOptions* a3) {
    using Fn = decltype(&::snow_recording_clip_can_reuse_source);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_can_reuse_source");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2, a3);
}

extern "C" SnowRecordingClipExport*
snow_recording_clip_export_start_with_options(const SnowRecordingClip* a0, uint64_t a1, uint64_t a2,
                                              const char* a3,
                                              const SnowRecordingClipExportOptions* a4) {
    using Fn = decltype(&::snow_recording_clip_export_start_with_options);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_start_with_options");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2, a3, a4);
}

extern "C" SnowRecordingClipExportPlan*
snow_recording_clip_prepare_export(const SnowRecordingClip* a0, uint64_t a1, uint64_t a2,
                                   const SnowRecordingClipExportOptions* a3) {
    using Fn = decltype(&::snow_recording_clip_prepare_export);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_prepare_export");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2, a3);
}

extern "C" uint8_t
snow_recording_clip_export_plan_reuses_source(const SnowRecordingClipExportPlan* a0) {
    using Fn = decltype(&::snow_recording_clip_export_plan_reuses_source);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_plan_reuses_source");
    if (fn == nullptr)
        return {};
    return fn(a0);
}

extern "C" uint8_t
snow_recording_clip_export_plan_is_preset_upgrade(const SnowRecordingClipExportPlan* a0) {
    using Fn = decltype(&::snow_recording_clip_export_plan_is_preset_upgrade);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_plan_is_preset_upgrade");
    if (fn == nullptr)
        return {};
    return fn(a0);
}

extern "C" uint8_t snow_recording_clip_export_plan_matches(const SnowRecordingClipExportPlan* a0,
                                                           const SnowRecordingClipExportPlan* a1) {
    using Fn = decltype(&::snow_recording_clip_export_plan_matches);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_plan_matches");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" SnowRecordingClipExport*
snow_recording_clip_export_plan_start(const SnowRecordingClipExportPlan* a0, const char* a1) {
    using Fn = decltype(&::snow_recording_clip_export_plan_start);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_export_plan_start");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" SnowRecordingClipExport*
snow_recording_clip_export_plan_deliver(const SnowRecordingClipExportPlan* a0, const char* a1,
                                        uint8_t a2) {
    using Fn = decltype(&::snow_recording_clip_export_plan_deliver);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_plan_deliver");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2);
}

extern "C" SnowRecordingClipExport*
snow_recording_clip_export_plan_deliver_original(const SnowRecordingClipExportPlan* a0,
                                                 const char* a1) {
    using Fn = decltype(&::snow_recording_clip_export_plan_deliver_original);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_plan_deliver_original");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" void snow_recording_clip_export_plan_destroy(SnowRecordingClipExportPlan* a0) {
    using Fn = decltype(&::snow_recording_clip_export_plan_destroy);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_plan_destroy");
    if (fn == nullptr)
        return;
    fn(a0);
}

extern "C" uint32_t snow_recording_clip_export_poll(const SnowRecordingClipExport* a0, float* a1) {
    using Fn = decltype(&::snow_recording_clip_export_poll);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_export_poll");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" SnowRecordingClipExportResult*
snow_recording_clip_export_result(const SnowRecordingClipExport* a0) {
    using Fn = decltype(&::snow_recording_clip_export_result);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_export_result");
    if (fn == nullptr)
        return {};
    return fn(a0);
}

extern "C" uint8_t
snow_recording_clip_export_result_reuses_source(const SnowRecordingClipExportResult* a0) {
    using Fn = decltype(&::snow_recording_clip_export_result_reuses_source);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_result_reuses_source");
    if (fn == nullptr)
        return {};
    return fn(a0);
}

extern "C" uint8_t
snow_recording_clip_export_result_matches(const SnowRecordingClipExportResult* a0,
                                          const SnowRecordingClipExportPlan* a1) {
    using Fn = decltype(&::snow_recording_clip_export_result_matches);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_result_matches");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" void snow_recording_clip_export_result_destroy(SnowRecordingClipExportResult* a0) {
    using Fn = decltype(&::snow_recording_clip_export_result_destroy);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_result_destroy");
    if (fn == nullptr)
        return;
    fn(a0);
}

extern "C" size_t snow_recording_clip_export_error(const SnowRecordingClipExport* a0, char* a1,
                                                   size_t a2) {
    using Fn = decltype(&::snow_recording_clip_export_error);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_export_error");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2);
}

extern "C" uint8_t snow_recording_clip_export_source_changed(const SnowRecordingClipExport* a0) {
    using Fn = decltype(&::snow_recording_clip_export_source_changed);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_clip_export_source_changed");
    if (fn == nullptr)
        return {};
    return fn(a0);
}

extern "C" void snow_recording_clip_export_cancel(SnowRecordingClipExport* a0) {
    using Fn = decltype(&::snow_recording_clip_export_cancel);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_export_cancel");
    if (fn == nullptr)
        return;
    fn(a0);
}

extern "C" void snow_recording_clip_export_destroy(SnowRecordingClipExport* a0) {
    using Fn = decltype(&::snow_recording_clip_export_destroy);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_clip_export_destroy");
    if (fn == nullptr)
        return;
    fn(a0);
}

extern "C" SnowRecordingResult
snow_recording_session_create_deferred(const SnowCaptureDirectRecordingConfig* a0,
                                       const SnowRecordingDeferredOptions* a1,
                                       SnowRecordingSession** a2) {
    using Fn = decltype(&::snow_recording_session_create_deferred);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_session_create_deferred");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0, a1, a2);
}

extern "C" SnowRecordingResult snow_recording_session_finalize_deferred(SnowRecordingSession* a0,
                                                                        SnowRecordingSource** a1) {
    using Fn = decltype(&::snow_recording_session_finalize_deferred);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_session_finalize_deferred");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0, a1);
}

extern "C" SnowRecordingResult
snow_recording_prepare_mp4_upgrade(const char* a0, const SnowRecordingClipOptions* a1, uint32_t a2,
                                   SnowRecordingSource** a3) {
    using Fn = decltype(&::snow_recording_prepare_mp4_upgrade);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_prepare_mp4_upgrade");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0, a1, a2, a3);
}

extern "C" SnowRecordingResult
snow_recording_source_verify_original(const SnowRecordingSource* a0) {
    using Fn = decltype(&::snow_recording_source_verify_original);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_source_verify_original");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0);
}

extern "C" SnowRecordingResult snow_recording_source_render_start(SnowRecordingSource* a0,
                                                                  SnowRecordingRenderTask** a1) {
    using Fn = decltype(&::snow_recording_source_render_start);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_source_render_start");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0, a1);
}

extern "C" size_t snow_recording_source_path(const SnowRecordingSource* a0, char* a1, size_t a2) {
    using Fn = decltype(&::snow_recording_source_path);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_source_path");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2);
}

extern "C" SnowRecordingResult snow_recording_source_discard(SnowRecordingSource* a0) {
    using Fn = decltype(&::snow_recording_source_discard);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_source_discard");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0);
}

extern "C" void snow_recording_source_destroy(SnowRecordingSource* a0) {
    using Fn = decltype(&::snow_recording_source_destroy);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_source_destroy");
    if (fn == nullptr)
        return;
    fn(a0);
}

extern "C" SnowRecordingResult snow_recording_render_task_poll(const SnowRecordingRenderTask* a0,
                                                               SnowRecordingRenderProgress* a1) {
    using Fn = decltype(&::snow_recording_render_task_poll);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_render_task_poll");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0, a1);
}

extern "C" SnowRecordingResult snow_recording_render_task_cancel(SnowRecordingRenderTask* a0) {
    using Fn = decltype(&::snow_recording_render_task_cancel);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_render_task_cancel");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0);
}

extern "C" size_t snow_recording_render_task_error(const SnowRecordingRenderTask* a0, char* a1,
                                                   size_t a2) {
    using Fn = decltype(&::snow_recording_render_task_error);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_render_task_error");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2);
}

extern "C" uint8_t snow_recording_render_task_source_changed(const SnowRecordingRenderTask* a0) {
    using Fn = decltype(&::snow_recording_render_task_source_changed);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_render_task_source_changed");
    if (fn == nullptr)
        return {};
    return fn(a0);
}

extern "C" size_t snow_recording_render_task_output_path(const SnowRecordingRenderTask* a0,
                                                         char* a1, size_t a2) {
    using Fn = decltype(&::snow_recording_render_task_output_path);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_render_task_output_path");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2);
}

extern "C" void snow_recording_render_task_destroy(SnowRecordingRenderTask* a0) {
    using Fn = decltype(&::snow_recording_render_task_destroy);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_render_task_destroy");
    if (fn == nullptr)
        return;
    fn(a0);
}

extern "C" int32_t snow_recording_region_output_dimensions(int32_t a0, int32_t a1, uint32_t a2,
                                                           uint32_t a3, uint32_t a4, uint32_t a5,
                                                           uint32_t a6, uint32_t* a7,
                                                           uint32_t* a8) {
    using Fn = decltype(&::snow_recording_region_output_dimensions);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_region_output_dimensions");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2, a3, a4, a5, a6, a7, a8);
}

extern "C" SnowRecordingSession* snow_recording_session_create(const SnowRecordingConfig* a0) {
    using Fn = decltype(&::snow_recording_session_create);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_session_create");
    if (fn == nullptr)
        return {};
    return fn(a0);
}

extern "C" int32_t snow_recording_output_dimensions(uint32_t a0, uint32_t a1, uint32_t a2,
                                                    uint32_t a3, uint32_t a4, uint32_t* a5,
                                                    uint32_t* a6) {
    using Fn = decltype(&::snow_recording_output_dimensions);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_output_dimensions");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2, a3, a4, a5, a6);
}

extern "C" SnowRecordingResult
snow_recording_session_create_direct(const SnowCaptureDirectRecordingConfig* a0,
                                     SnowRecordingSession** a1) {
    using Fn = decltype(&::snow_recording_session_create_direct);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_session_create_direct");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0, a1);
}

extern "C" void snow_recording_session_destroy(SnowRecordingSession* a0) {
    using Fn = decltype(&::snow_recording_session_destroy);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_session_destroy");
    if (fn == nullptr)
        return;
    fn(a0);
}

extern "C" uint8_t snow_recording_session_start(SnowRecordingSession* a0) {
    using Fn = decltype(&::snow_recording_session_start);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_session_start");
    if (fn == nullptr)
        return {};
    return fn(a0);
}

extern "C" uint8_t snow_recording_session_pause(SnowRecordingSession* a0) {
    using Fn = decltype(&::snow_recording_session_pause);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_session_pause");
    if (fn == nullptr)
        return {};
    return fn(a0);
}

extern "C" uint8_t snow_recording_session_resume(SnowRecordingSession* a0) {
    using Fn = decltype(&::snow_recording_session_resume);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_session_resume");
    if (fn == nullptr)
        return {};
    return fn(a0);
}

extern "C" uint8_t snow_recording_session_state(const SnowRecordingSession* a0,
                                                SnowRecordingState* a1) {
    using Fn = decltype(&::snow_recording_session_state);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_session_state");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" uint8_t snow_recording_session_stop_and_export(SnowRecordingSession* a0,
                                                          const SnowRecordingExportConfig* a1) {
    using Fn = decltype(&::snow_recording_session_stop_and_export);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_session_stop_and_export");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" SnowRecordingResult snow_recording_session_request_stop(SnowRecordingSession* a0) {
    using Fn = decltype(&::snow_recording_session_request_stop);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_session_request_stop");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0);
}

extern "C" SnowRecordingResult snow_recording_session_stop(SnowRecordingSession* a0) {
    using Fn = decltype(&::snow_recording_session_stop);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_session_stop");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0);
}

extern "C" SnowRecordingResult snow_recording_gpu_probe(const SnowCaptureDirectRecordingConfig* a0,
                                                        uint32_t a1) {
    using Fn = decltype(&::snow_recording_gpu_probe);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_gpu_probe");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0, a1);
}

extern "C" size_t snow_recording_session_live_count() {
    using Fn = decltype(&::snow_recording_session_live_count);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_session_live_count");
    if (fn == nullptr)
        return {};
    return fn();
}

extern "C" uint8_t snow_recording_session_set_audio_gain(SnowRecordingSession* a0, uint32_t a1,
                                                         int32_t a2) {
    using Fn = decltype(&::snow_recording_session_set_audio_gain);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_session_set_audio_gain");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2);
}

extern "C" uint8_t snow_recording_session_set_audio_metering(SnowRecordingSession* a0,
                                                             uint32_t a1) {
    using Fn = decltype(&::snow_recording_session_set_audio_metering);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_session_set_audio_metering");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" uint8_t snow_recording_session_take_audio_levels(const SnowRecordingSession* a0,
                                                            SnowRecordingAudioLevels* a1) {
    using Fn = decltype(&::snow_recording_session_take_audio_levels);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_session_take_audio_levels");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" SnowRecordingResult snow_recording_audio_monitor_create(uint32_t a0, int32_t a1,
                                                                   SnowRecordingAudioMonitor** a2) {
    using Fn = decltype(&::snow_recording_audio_monitor_create);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_audio_monitor_create");
    if (fn == nullptr)
        return SNOW_RECORDING_RESULT_INTERNAL_ERROR;
    return fn(a0, a1, a2);
}

extern "C" void snow_recording_audio_monitor_cancel(SnowRecordingAudioMonitor* a0) {
    using Fn = decltype(&::snow_recording_audio_monitor_cancel);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_audio_monitor_cancel");
    if (fn == nullptr)
        return;
    fn(a0);
}

extern "C" void snow_recording_audio_monitor_destroy(SnowRecordingAudioMonitor* a0) {
    using Fn = decltype(&::snow_recording_audio_monitor_destroy);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_audio_monitor_destroy");
    if (fn == nullptr)
        return;
    fn(a0);
}

extern "C" uint8_t snow_recording_audio_monitor_set_gain(SnowRecordingAudioMonitor* a0,
                                                         int32_t a1) {
    using Fn = decltype(&::snow_recording_audio_monitor_set_gain);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_audio_monitor_set_gain");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" uint8_t snow_recording_audio_monitor_set_metering(SnowRecordingAudioMonitor* a0,
                                                             uint8_t a1) {
    using Fn = decltype(&::snow_recording_audio_monitor_set_metering);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_audio_monitor_set_metering");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" uint8_t snow_recording_audio_monitor_take_levels(const SnowRecordingAudioMonitor* a0,
                                                            SnowRecordingAudioLevels* a1) {
    using Fn = decltype(&::snow_recording_audio_monitor_take_levels);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_audio_monitor_take_levels");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" uint8_t snow_recording_session_capture_viewport(const SnowRecordingSession* a0,
                                                           SnowRecordingCaptureViewport* a1) {
    using Fn = decltype(&::snow_recording_session_capture_viewport);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_session_capture_viewport");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" uint8_t snow_recording_session_follow_snapshot(const SnowRecordingSession* a0,
                                                          SnowRecordingFollowSnapshot* a1) {
    using Fn = decltype(&::snow_recording_session_follow_snapshot);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_session_follow_snapshot");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" uint8_t snow_recording_session_request_exclusions(SnowRecordingSession* a0,
                                                             const SnowCaptureExclusions* a1,
                                                             const uint32_t* a2, uint32_t a3,
                                                             uint64_t* a4) {
    using Fn = decltype(&::snow_recording_session_request_exclusions);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_session_request_exclusions");
    if (fn == nullptr)
        return {};
    return fn(a0, a1, a2, a3, a4);
}

extern "C" uint8_t snow_recording_session_exclusion_status(const SnowRecordingSession* a0,
                                                           SnowRecordingExclusionStatus* a1) {
    using Fn = decltype(&::snow_recording_session_exclusion_status);
    static const Fn fn =
        snow_shot::recording::resolve<Fn>("snow_recording_session_exclusion_status");
    if (fn == nullptr)
        return {};
    return fn(a0, a1);
}

extern "C" const char* snow_recording_last_error_message() {
    using Fn = decltype(&::snow_recording_last_error_message);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_last_error_message");
    if (fn == nullptr)
        return snow_shot::recording::unavailableMessage();
    return fn();
}

extern "C" uint8_t snow_recording_last_audio_input_error(SnowRecordingAudioInputError* a0) {
    using Fn = decltype(&::snow_recording_last_audio_input_error);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_last_audio_input_error");
    if (fn == nullptr)
        return {};
    return fn(a0);
}

extern "C" SnowRecordingErrorStatus snow_recording_last_error_status() {
    using Fn = decltype(&::snow_recording_last_error_status);
    static const Fn fn = snow_shot::recording::resolve<Fn>("snow_recording_last_error_status");
    if (fn == nullptr)
        return {};
    return fn();
}
