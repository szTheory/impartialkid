/* SPDX-License-Identifier: Apache-2.0 */
#include <libfuturo/libfuturo.h>

#include "impartialkid/machine.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define IK_LF_PROFILE_ID "channelf-ntsc-diagnostic"
#define IK_LF_CONFIGURATION_ID "channelf-ntsc-diagnostic-default"
#define IK_LF_CORE_ID "impartialkid-channel-f"
#define IK_LF_BUILD_ID "impartialkid-native-machine-v1"
#define IK_LF_GUEST_CYCLE_CEILING UINT64_C(100000)

typedef struct ik_lf_state {
    lf_allocate_fn allocate;
    lf_deallocate_fn deallocate;
    void *allocator_context;
    ik_machine *machine;
    uint32_t pending_buttons;
    uint64_t completed_frames;
    int loaded;
} ik_lf_state;

static void *machine_allocate(void *context, size_t size)
{
    ik_lf_state *state = context;
    return state->allocate(state->allocator_context, size);
}

static void machine_deallocate(void *context, void *allocation)
{
    ik_lf_state *state = context;
    state->deallocate(state->allocator_context, allocation);
}

static int valid_configuration(const char *requested_configuration)
{
    return requested_configuration == NULL ||
           strcmp(requested_configuration, IK_LF_CONFIGURATION_ID) == 0;
}

int ik_libfuturo_is_profile(const char *candidate)
{
    return candidate != NULL && strcmp(candidate, IK_LF_PROFILE_ID) == 0;
}

lf_status ik_libfuturo_query_profile(const char *candidate,
                                     const char *requested_configuration,
                                     lf_profile *out)
{
    if (out == NULL || out->struct_size != sizeof(*out)) {
        return LF_INVALID_ARGUMENT;
    }
    if (!ik_libfuturo_is_profile(candidate)) {
        return LF_INVALID_ARGUMENT;
    }
    if (!valid_configuration(requested_configuration)) {
        return LF_UNSUPPORTED;
    }

    *out = (lf_profile){
        .struct_size = sizeof(*out),
        .profile_id = IK_LF_PROFILE_ID,
        .core_id = IK_LF_CORE_ID,
        .build_id = IK_LF_BUILD_ID,
        .api_revision = 1U,
        .behavior_revision = 1U,
        .input_mask = IK_INPUT_BUTTON_MASK,
        .max_work_units = 1U,
        .max_guest_units = (uint32_t)IK_LF_GUEST_CYCLE_CEILING,
        .atomic_quantum_units = 1U,
        .max_overshoot_units = 0U,
        .time_unit = LF_TIME_FRAME,
        .input_sampling = LF_INPUT_AT_ADVANCE_START,
        .video_format = LF_VIDEO_RGB24,
        .audio_encoding = LF_AUDIO_S16_NATIVE,
        .audio_layout = LF_AUDIO_INTERLEAVED,
        .video_width = IK_VIDEO_WIDTH,
        .video_height = IK_VIDEO_HEIGHT,
        .video_bytes_per_pixel = IK_VIDEO_BYTES_PER_PIXEL,
        .audio_rate_numerator = IK_AUDIO_SAMPLE_RATE,
        .audio_rate_denominator = 1U,
        .audio_channels = IK_AUDIO_CHANNELS,
        .min_video_stride_bytes = IK_VIDEO_PITCH,
        .max_audio_samples_per_call = IK_AUDIO_MAX_SAMPLES_PER_FRAME,
        .media_extent_bytes = 0U,
        .max_content_bytes = IK_IMAGE_SIZE,
        .effective_configuration_id = IK_LF_CONFIGURATION_ID,
        .frame_rate_numerator = 60000U,
        .frame_rate_denominator = 1001U,
    };
    return LF_OK;
}

lf_status ik_libfuturo_get_capability(const char *candidate,
                                      const char *requested_configuration,
                                      lf_capability capability,
                                      uint32_t *supported)
{
    lf_profile profile = {.struct_size = sizeof(profile)};
    lf_status status;

    if (supported == NULL) {
        return LF_INVALID_ARGUMENT;
    }
    *supported = 0U;
    status = ik_libfuturo_query_profile(candidate, requested_configuration,
                                        &profile);
    if (status != LF_OK) {
        return status;
    }
    switch (capability) {
    case LF_CAP_LOGICAL_INPUT:
    case LF_CAP_BOUNDED_EXECUTION:
    case LF_CAP_SOFTWARE_VIDEO:
    case LF_CAP_AUDIO:
        *supported = 1U;
        return LF_OK;
    case LF_CAP_IN_MEMORY_MEDIA_COPY:
    case LF_CAP_SNAPSHOT:
    case LF_CAP_HARDWARE_VIDEO:
    case LF_CAP_CONCURRENT_USE:
        return LF_UNSUPPORTED;
    }
    return LF_INVALID_ARGUMENT;
}

lf_status ik_libfuturo_create(lf_allocate_fn allocate,
                              lf_deallocate_fn deallocate,
                              void *allocator_context, void **out_state)
{
    ik_lf_state *state;
    ik_allocator machine_allocator;
    ik_status machine_status;

    if (allocate == NULL || deallocate == NULL || out_state == NULL) {
        return LF_INVALID_ARGUMENT;
    }
    *out_state = NULL;
    state = allocate(allocator_context, sizeof(*state));
    if (state == NULL) {
        return LF_RESOURCE_EXHAUSTED;
    }
    memset(state, 0, sizeof(*state));
    state->allocate = allocate;
    state->deallocate = deallocate;
    state->allocator_context = allocator_context;
    machine_allocator = (ik_allocator){
        .allocate = machine_allocate,
        .release = machine_deallocate,
        .context = state,
    };
    machine_status = ik_machine_create(&state->machine, machine_allocator);
    if (machine_status != IK_STATUS_OK) {
        deallocate(allocator_context, state);
        return machine_status == IK_STATUS_OUT_OF_MEMORY
                   ? LF_RESOURCE_EXHAUSTED
                   : LF_INVALID_ARGUMENT;
    }
    *out_state = state;
    return LF_OK;
}

void ik_libfuturo_destroy(void **owned_state)
{
    ik_lf_state *state;

    if (owned_state == NULL || *owned_state == NULL) {
        return;
    }
    state = *owned_state;
    *owned_state = NULL;
    ik_machine_destroy(state->machine);
    state->machine = NULL;
    state->deallocate(state->allocator_context, state);
}

lf_status ik_libfuturo_set_input(void *opaque_state, const lf_input *input)
{
    ik_lf_state *state = opaque_state;

    if (state == NULL || input == NULL || input->struct_size != sizeof(*input) ||
        (input->buttons & ~IK_INPUT_BUTTON_MASK) != 0U) {
        return LF_INVALID_ARGUMENT;
    }
    state->pending_buttons = input->buttons;
    return LF_OK;
}

lf_status ik_libfuturo_load(void *opaque_state,
                            const lf_load_request *request,
                            lf_load_result *out)
{
    ik_lf_state *state = opaque_state;
    ik_status machine_status;

    if (out == NULL || out->struct_size != sizeof(*out)) {
        return LF_INVALID_ARGUMENT;
    }
    *out = (lf_load_result){.struct_size = sizeof(*out)};
    if (state == NULL || request == NULL ||
        request->struct_size != sizeof(*request) ||
        request->content_data == NULL) {
        return LF_INVALID_ARGUMENT;
    }
    if (!valid_configuration(request->configuration_id) ||
        request->content_size_bytes != IK_IMAGE_SIZE ||
        memcmp(request->content_data, "IKD1", IK_IMAGE_HEADER_SIZE) != 0) {
        return LF_UNSUPPORTED;
    }

    machine_status = ik_machine_load(state->machine, request->content_data,
                                     request->content_size_bytes);
    if (machine_status == IK_STATUS_OK) {
        machine_status = ik_machine_cold_reset(state->machine);
    }
    if (machine_status != IK_STATUS_OK) {
        return machine_status == IK_STATUS_OUT_OF_MEMORY
                   ? LF_RESOURCE_EXHAUSTED
                   : LF_UNSUPPORTED;
    }
    state->pending_buttons = 0U;
    state->completed_frames = 0U;
    state->loaded = 1;
    *out = (lf_load_result){
        .struct_size = sizeof(*out),
        .loaded = 1U,
        .content_size_bytes = IK_IMAGE_SIZE,
        .effective_configuration_id = IK_LF_CONFIGURATION_ID,
    };
    return LF_OK;
}

static void fill_run_metadata(lf_run_result *out)
{
    out->time_unit = LF_TIME_FRAME;
    out->video_format = LF_VIDEO_RGB24;
    out->audio_encoding = LF_AUDIO_S16_NATIVE;
    out->audio_layout = LF_AUDIO_INTERLEAVED;
    out->video_width = IK_VIDEO_WIDTH;
    out->video_height = IK_VIDEO_HEIGHT;
    out->audio_rate_numerator = IK_AUDIO_SAMPLE_RATE;
    out->audio_rate_denominator = 1U;
    out->audio_channels = IK_AUDIO_CHANNELS;
    out->video_stride_bytes = IK_VIDEO_PITCH;
}

lf_status ik_libfuturo_advance(void *opaque_state,
                               const lf_run_request *request,
                               lf_run_result *out)
{
    ik_lf_state *state = opaque_state;
    uint8_t native_pixels[IK_VIDEO_BUFFER_SIZE];
    int16_t native_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info native_video_info;
    ik_audio_info native_audio_info;
    ik_run_result native_result;
    ik_status machine_status;
    size_t row_bytes = IK_VIDEO_PITCH;
    size_t video_extent;
    size_t row;

    if (out == NULL || out->struct_size != sizeof(*out)) {
        return LF_INVALID_ARGUMENT;
    }
    *out = (lf_run_result){
        .struct_size = sizeof(*out),
        .stop_reason = LF_STOP_REJECTED,
    };
    fill_run_metadata(out);
    if (state != NULL) {
        out->cumulative_units = state->completed_frames;
    }
    if (state == NULL || request == NULL ||
        request->struct_size != sizeof(*request)) {
        return LF_INVALID_ARGUMENT;
    }
    if (!state->loaded) {
        return LF_INVALID_ARGUMENT;
    }
    if (request->work_units != 1U || request->video_data == NULL ||
        request->audio_data == NULL ||
        request->video_stride_bytes < row_bytes ||
        request->audio_capacity_samples < IK_AUDIO_MAX_SAMPLES_PER_FRAME) {
        return request->video_stride_bytes < row_bytes ||
                       request->audio_capacity_samples < IK_AUDIO_MAX_SAMPLES_PER_FRAME
                   ? LF_BUFFER_TOO_SMALL
                   : LF_INVALID_ARGUMENT;
    }
    if (request->video_stride_bytes >
        (SIZE_MAX - row_bytes) / (IK_VIDEO_HEIGHT - 1U)) {
        return LF_LIMIT_EXCEEDED;
    }
    video_extent = request->video_stride_bytes * (IK_VIDEO_HEIGHT - 1U) + row_bytes;
    if (request->video_capacity_bytes < video_extent) {
        return LF_BUFFER_TOO_SMALL;
    }

    machine_status = ik_machine_set_input(state->machine,
                                          (uint8_t)state->pending_buttons);
    if (machine_status == IK_STATUS_OK) {
        machine_status = ik_machine_run(state->machine,
                                        IK_LF_GUEST_CYCLE_CEILING,
                                        &native_result);
    }
    if (machine_status != IK_STATUS_OK) {
        return machine_status == IK_STATUS_OUT_OF_MEMORY
                   ? LF_RESOURCE_EXHAUSTED
                   : LF_INVALID_ARGUMENT;
    }
    if (native_result.stop_reason != IK_STOP_FRAME) {
        out->stop_reason = LF_STOP_CORE_HALTED;
        return LF_OK;
    }
    machine_status = ik_machine_video(state->machine, native_pixels,
                                       sizeof(native_pixels),
                                       &native_video_info);
    if (machine_status == IK_STATUS_OK) {
        machine_status = ik_machine_audio(state->machine, native_audio,
                                          IK_AUDIO_MAX_SAMPLES_PER_FRAME,
                                          &native_audio_info);
    }
    if (machine_status != IK_STATUS_OK ||
        native_video_info.width != IK_VIDEO_WIDTH ||
        native_video_info.height != IK_VIDEO_HEIGHT ||
        native_video_info.pitch != IK_VIDEO_PITCH ||
        native_audio_info.sample_count > IK_AUDIO_MAX_SAMPLES_PER_FRAME) {
        return LF_UNSUPPORTED;
    }

    for (row = 0U; row < IK_VIDEO_HEIGHT; ++row) {
        memcpy(request->video_data + row * request->video_stride_bytes,
               native_pixels + row * IK_VIDEO_PITCH, row_bytes);
    }
    memcpy(request->audio_data, native_audio,
           native_audio_info.sample_count * sizeof(native_audio[0]));
    state->completed_frames += 1U;
    out->requested_units = request->work_units;
    out->actual_units = 1U;
    out->overshoot_units = 0U;
    out->sampled_buttons = state->pending_buttons;
    out->video_valid = 1U;
    out->audio_valid = 1U;
    out->cumulative_units = state->completed_frames;
    out->core_ticks_valid = 0U;
    out->cumulative_core_ticks = 0U;
    out->time_unit = LF_TIME_FRAME;
    out->stop_reason = LF_STOP_BUDGET_REACHED;
    out->video_stride_bytes = request->video_stride_bytes;
    out->video_extent_bytes = video_extent;
    out->audio_produced_samples = native_audio_info.sample_count;
    return LF_OK;
}
