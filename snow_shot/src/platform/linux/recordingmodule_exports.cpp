// SPDX-License-Identifier: GPL-3.0-or-later
// Forces the linker to extract every snow-recording-c translation unit from
// the PIC static archive and export its C ABI from libsnow_shot_recording.so.
// snow_recording_session_create / snow_recording_session_stop_and_export are
// legacy-capture APIs and are not compiled with NO_DEFAULT_FEATURES.
#include "snow_recording.h"

#include <QtGlobal>

namespace {

using ApiFunction = void (*)(void);

ApiFunction const kApiSymbols[] = {
    reinterpret_cast<ApiFunction>(&snow_recording_clip_open),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_destroy),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_info),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_boundary),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_seek),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_set_speed),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_set_presentation),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_acquire),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_frame_destroy),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_error),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_start),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_start_with_speed),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_can_reuse_source),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_start_with_options),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_prepare_export),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_plan_reuses_source),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_plan_is_preset_upgrade),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_plan_matches),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_plan_start),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_plan_deliver),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_plan_deliver_original),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_plan_destroy),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_poll),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_result),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_result_reuses_source),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_result_matches),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_result_destroy),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_error),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_source_changed),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_cancel),
    reinterpret_cast<ApiFunction>(&snow_recording_clip_export_destroy),
    reinterpret_cast<ApiFunction>(&snow_recording_session_create_deferred),
    reinterpret_cast<ApiFunction>(&snow_recording_session_finalize_deferred),
    reinterpret_cast<ApiFunction>(&snow_recording_prepare_mp4_upgrade),
    reinterpret_cast<ApiFunction>(&snow_recording_source_verify_original),
    reinterpret_cast<ApiFunction>(&snow_recording_source_render_start),
    reinterpret_cast<ApiFunction>(&snow_recording_source_path),
    reinterpret_cast<ApiFunction>(&snow_recording_source_discard),
    reinterpret_cast<ApiFunction>(&snow_recording_source_destroy),
    reinterpret_cast<ApiFunction>(&snow_recording_render_task_poll),
    reinterpret_cast<ApiFunction>(&snow_recording_render_task_cancel),
    reinterpret_cast<ApiFunction>(&snow_recording_render_task_error),
    reinterpret_cast<ApiFunction>(&snow_recording_render_task_source_changed),
    reinterpret_cast<ApiFunction>(&snow_recording_render_task_output_path),
    reinterpret_cast<ApiFunction>(&snow_recording_render_task_destroy),
    reinterpret_cast<ApiFunction>(&snow_recording_region_output_dimensions),
    reinterpret_cast<ApiFunction>(&snow_recording_output_dimensions),
    reinterpret_cast<ApiFunction>(&snow_recording_session_create_direct),
    reinterpret_cast<ApiFunction>(&snow_recording_session_destroy),
    reinterpret_cast<ApiFunction>(&snow_recording_session_start),
    reinterpret_cast<ApiFunction>(&snow_recording_session_pause),
    reinterpret_cast<ApiFunction>(&snow_recording_session_resume),
    reinterpret_cast<ApiFunction>(&snow_recording_session_state),
    reinterpret_cast<ApiFunction>(&snow_recording_session_request_stop),
    reinterpret_cast<ApiFunction>(&snow_recording_session_stop),
    reinterpret_cast<ApiFunction>(&snow_recording_gpu_probe),
    reinterpret_cast<ApiFunction>(&snow_recording_session_live_count),
    reinterpret_cast<ApiFunction>(&snow_recording_session_set_audio_gain),
    reinterpret_cast<ApiFunction>(&snow_recording_session_set_audio_metering),
    reinterpret_cast<ApiFunction>(&snow_recording_session_take_audio_levels),
    reinterpret_cast<ApiFunction>(&snow_recording_audio_monitor_create),
    reinterpret_cast<ApiFunction>(&snow_recording_audio_monitor_cancel),
    reinterpret_cast<ApiFunction>(&snow_recording_audio_monitor_destroy),
    reinterpret_cast<ApiFunction>(&snow_recording_audio_monitor_set_gain),
    reinterpret_cast<ApiFunction>(&snow_recording_audio_monitor_set_metering),
    reinterpret_cast<ApiFunction>(&snow_recording_audio_monitor_take_levels),
    reinterpret_cast<ApiFunction>(&snow_recording_session_capture_viewport),
    reinterpret_cast<ApiFunction>(&snow_recording_session_follow_snapshot),
    reinterpret_cast<ApiFunction>(&snow_recording_session_request_exclusions),
    reinterpret_cast<ApiFunction>(&snow_recording_session_exclusion_status),
    reinterpret_cast<ApiFunction>(&snow_recording_last_error_message),
    reinterpret_cast<ApiFunction>(&snow_recording_last_audio_input_error),
    reinterpret_cast<ApiFunction>(&snow_recording_last_error_status),
};

} // namespace

extern "C" {

// Exported anchor: keeping this table reachable retains every Rust object
// (and therefore every C ABI symbol above) in the shared object.
Q_DECL_EXPORT ApiFunction snow_shot_recording_api_symbol(unsigned index) {
    constexpr unsigned count = sizeof(kApiSymbols) / sizeof(kApiSymbols[0]);
    return index < count ? kApiSymbols[index] : nullptr;
}

Q_DECL_EXPORT unsigned snow_shot_recording_api_symbol_count() {
    return sizeof(kApiSymbols) / sizeof(kApiSymbols[0]);
}

} // extern "C"
