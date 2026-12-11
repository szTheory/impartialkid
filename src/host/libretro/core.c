/* SPDX-License-Identifier: Apache-2.0 */
#include "libretro.h"
#include "impartialkid/machine.h"

#include <string.h>

#define IK_LIBRETRO_FRAME_BUDGET UINT64_C(100000)
#define IK_LIBRETRO_STEREO_SAMPLES (2u * IK_AUDIO_MAX_SAMPLES_PER_FRAME)

typedef struct libretro_core {
    retro_environment_t environment;
    retro_video_refresh_t video_refresh;
    retro_audio_sample_t audio_sample;
    retro_audio_sample_batch_t audio_sample_batch;
    retro_input_poll_t input_poll;
    retro_input_state_t input_state;
    ik_machine *machine;
    int initialized;
    uint8_t rgb[IK_VIDEO_BUFFER_SIZE];
    uint32_t xrgb[IK_VIDEO_WIDTH * IK_VIDEO_HEIGHT];
    int16_t mono[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    int16_t stereo[IK_LIBRETRO_STEREO_SAMPLES];
} libretro_core;

static libretro_core core;

RETRO_API unsigned retro_api_version(void)
{
    return RETRO_API_VERSION;
}

RETRO_API void retro_set_environment(retro_environment_t callback)
{
    core.environment = callback;
}

RETRO_API void retro_set_video_refresh(retro_video_refresh_t callback)
{
    core.video_refresh = callback;
}

RETRO_API void retro_set_audio_sample(retro_audio_sample_t callback)
{
    core.audio_sample = callback;
}

RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t callback)
{
    core.audio_sample_batch = callback;
}

RETRO_API void retro_set_input_poll(retro_input_poll_t callback)
{
    core.input_poll = callback;
}

RETRO_API void retro_set_input_state(retro_input_state_t callback)
{
    core.input_state = callback;
}

RETRO_API void retro_init(void)
{
    core.initialized = 1;
}

RETRO_API void retro_deinit(void)
{
    ik_machine_destroy(core.machine);
    core.machine = NULL;
    core.initialized = 0;
    core.environment = NULL;
    core.video_refresh = NULL;
    core.audio_sample = NULL;
    core.audio_sample_batch = NULL;
    core.input_poll = NULL;
    core.input_state = NULL;
}

RETRO_API void retro_get_system_info(struct retro_system_info *info)
{
    static const struct retro_system_info system_info = {
        "Impartialkid Channel F", "0.1.0", "ikd", false, false
    };
    if (info != NULL) {
        *info = system_info;
    }
}

RETRO_API void retro_get_system_av_info(struct retro_system_av_info *info)
{
    if (info == NULL) {
        return;
    }
    info->geometry.base_width = IK_VIDEO_WIDTH;
    info->geometry.base_height = IK_VIDEO_HEIGHT;
    info->geometry.max_width = IK_VIDEO_WIDTH;
    info->geometry.max_height = IK_VIDEO_HEIGHT;
    info->geometry.aspect_ratio = (float)IK_VIDEO_WIDTH / (float)IK_VIDEO_HEIGHT;
    info->timing.fps = 60000.0 / 1001.0;
    info->timing.sample_rate = (double)IK_AUDIO_SAMPLE_RATE;
}

RETRO_API void retro_set_controller_port_device(unsigned port, unsigned device)
{
    (void)port;
    (void)device;
}

RETRO_API void retro_reset(void)
{
    if (core.machine != NULL) {
        (void)ik_machine_cold_reset(core.machine);
    }
}

RETRO_API void retro_run(void)
{
    ik_run_result result;
    ik_video_info video_info;
    ik_audio_info audio_info;
    uint8_t pressed = 0u;
    size_t sample;

    if (!core.initialized || core.machine == NULL) {
        return;
    }
    if (core.input_poll != NULL) {
        core.input_poll();
    }
    if (core.input_state != NULL &&
        core.input_state(0u, RETRO_DEVICE_JOYPAD, 0u,
                         RETRO_DEVICE_ID_JOYPAD_A) != 0) {
        pressed = 1u;
    }
    if (ik_machine_set_input(core.machine, pressed) != IK_STATUS_OK ||
        ik_machine_run(core.machine, IK_LIBRETRO_FRAME_BUDGET, &result) != IK_STATUS_OK ||
        result.stop_reason != IK_STOP_FRAME || !result.frame_completed ||
        ik_machine_video(core.machine, core.rgb, sizeof(core.rgb), &video_info) != IK_STATUS_OK ||
        ik_machine_audio(core.machine, core.mono, IK_AUDIO_MAX_SAMPLES_PER_FRAME,
                         &audio_info) != IK_STATUS_OK ||
        video_info.format != IK_PIXEL_FORMAT_RGB24 ||
        video_info.width != IK_VIDEO_WIDTH || video_info.height != IK_VIDEO_HEIGHT ||
        video_info.pitch < IK_VIDEO_PITCH || audio_info.sample_rate != IK_AUDIO_SAMPLE_RATE ||
        audio_info.channels != IK_AUDIO_CHANNELS ||
        audio_info.sample_count > IK_AUDIO_MAX_SAMPLES_PER_FRAME) {
        return;
    }

    for (sample = 0u; sample < IK_VIDEO_WIDTH * IK_VIDEO_HEIGHT; ++sample) {
        size_t offset = (sample / IK_VIDEO_WIDTH) * video_info.pitch +
                        (sample % IK_VIDEO_WIDTH) * IK_VIDEO_BYTES_PER_PIXEL;
        core.xrgb[sample] = ((uint32_t)core.rgb[offset] << 16) |
                            ((uint32_t)core.rgb[offset + 1u] << 8) |
                            (uint32_t)core.rgb[offset + 2u];
    }
    for (sample = 0u; sample < audio_info.sample_count; ++sample) {
        core.stereo[sample * 2u] = core.mono[sample];
        core.stereo[sample * 2u + 1u] = core.mono[sample];
    }

    if (core.video_refresh != NULL) {
        core.video_refresh(core.xrgb, IK_VIDEO_WIDTH, IK_VIDEO_HEIGHT,
                           IK_VIDEO_WIDTH * sizeof(core.xrgb[0]));
    }
    if (core.audio_sample_batch != NULL) {
        (void)core.audio_sample_batch(core.stereo, audio_info.sample_count);
    } else if (core.audio_sample != NULL) {
        for (sample = 0u; sample < audio_info.sample_count; ++sample) {
            core.audio_sample(core.stereo[sample * 2u], core.stereo[sample * 2u + 1u]);
        }
    }
}

RETRO_API bool retro_load_game(const struct retro_game_info *info)
{
    enum retro_pixel_format pixel_format = RETRO_PIXEL_FORMAT_XRGB8888;
    ik_allocator allocator = {0};
    ik_machine *candidate = NULL;
    ik_machine *previous;
    ik_status status;

    if (!core.initialized || info == NULL || info->data == NULL ||
        info->size != IK_IMAGE_SIZE || core.environment == NULL ||
        !core.environment(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &pixel_format)) {
        return false;
    }
    status = ik_machine_create(&candidate, allocator);
    if (status == IK_STATUS_OK) {
        status = ik_machine_load(candidate, (const uint8_t *)info->data, info->size);
    }
    if (status == IK_STATUS_OK) {
        status = ik_machine_cold_reset(candidate);
    }
    if (status != IK_STATUS_OK) {
        ik_machine_destroy(candidate);
        return false;
    }
    previous = core.machine;
    core.machine = candidate;
    ik_machine_destroy(previous);
    return true;
}

RETRO_API bool retro_load_game_special(unsigned type,
                                       const struct retro_game_info *info,
                                       size_t count)
{
    (void)type;
    (void)info;
    (void)count;
    return false;
}

RETRO_API void retro_unload_game(void)
{
    ik_machine_destroy(core.machine);
    core.machine = NULL;
}

RETRO_API unsigned retro_get_region(void)
{
    return RETRO_REGION_NTSC;
}

RETRO_API size_t retro_serialize_size(void)
{
    return 0u;
}

RETRO_API bool retro_serialize(void *data, size_t size)
{
    (void)data;
    (void)size;
    return false;
}

RETRO_API bool retro_unserialize(const void *data, size_t size)
{
    (void)data;
    (void)size;
    return false;
}

RETRO_API void retro_cheat_reset(void)
{
}

RETRO_API void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
    (void)index;
    (void)enabled;
    (void)code;
}

RETRO_API void *retro_get_memory_data(unsigned id)
{
    (void)id;
    return NULL;
}

RETRO_API size_t retro_get_memory_size(unsigned id)
{
    (void)id;
    return 0u;
}
