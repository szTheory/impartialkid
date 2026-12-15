/* SPDX-License-Identifier: Apache-2.0 */
#include <libfuturo/libfuturo.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PROFILE_ID "channelf-ntsc-diagnostic"
#define CONFIGURATION_ID "channelf-ntsc-diagnostic-default"
#define IMAGE_SIZE 4100U
#define VIDEO_WIDTH 128U
#define VIDEO_HEIGHT 64U
#define VIDEO_ROW_BYTES (VIDEO_WIDTH * 3U)
#define VIDEO_BYTES (VIDEO_ROW_BYTES * VIDEO_HEIGHT)
#define AUDIO_CAPACITY 801U
#define BUTTON_MASK UINT32_C(0x3f)

typedef struct counted_allocator {
    size_t calls;
    size_t releases;
    size_t refuse_call;
} counted_allocator;

static int fail(const char *message)
{
    fprintf(stderr, "ASSERT_FAIL: %s\n", message);
    return 1;
}

static void *counted_allocate(void *context, size_t bytes)
{
    counted_allocator *counter = context;
    counter->calls += 1U;
    if (counter->calls == counter->refuse_call) {
        return NULL;
    }
    return malloc(bytes);
}

static void counted_release(void *context, void *allocation)
{
    counted_allocator *counter = context;
    counter->releases += 1U;
    free(allocation);
}

static int read_fixture(const char *path, uint8_t image[IMAGE_SIZE])
{
    FILE *file = fopen(path, "rb");
    long extent;
    size_t count;

    if (file == NULL || fseek(file, 0L, SEEK_END) != 0 ||
        (extent = ftell(file)) != (long)IMAGE_SIZE ||
        fseek(file, 0L, SEEK_SET) != 0) {
        if (file != NULL) {
            (void)fclose(file);
        }
        return 0;
    }
    count = fread(image, 1U, IMAGE_SIZE, file);
    if (ferror(file) || fclose(file) != 0 || count != IMAGE_SIZE ||
        memcmp(image, "IKD1", 4U) != 0) {
        return 0;
    }
    return 1;
}

static const uint8_t *pixel_at(const uint8_t *pixels, size_t stride,
                               size_t x, size_t y)
{
    return pixels + y * stride + x * 3U;
}

static int capability_is(const char *name, lf_capability capability,
                         int expected_supported)
{
    uint32_t supported = 0U;
    const lf_status status = lf_get_capability(PROFILE_ID, NULL,
                                                capability, &supported);
    if (expected_supported) {
        if (status != LF_OK || supported != 1U) {
            fprintf(stderr, "ASSERT_FAIL: capability %s expected supported\n", name);
            return 0;
        }
    } else if (status != LF_UNSUPPORTED || supported != 0U) {
        fprintf(stderr, "ASSERT_FAIL: capability %s expected unsupported\n", name);
        return 0;
    }
    return 1;
}

static int write_record(const char *path, const lf_run_result *result,
                        const uint8_t *pixels, const int16_t *samples,
                        size_t sample_count, const uint8_t *pressed_pixel)
{
    FILE *file = fopen(path, "wb");
    size_t i;

    if (file == NULL) {
        return 0;
    }
    if (fprintf(file,
                "libfuturo-diagnostic-result-v1\n"
                "profile=%s\nconfiguration=%s\n"
                "work=%u,%u,%u,%llu,%u\n"
                "stop=%u,time=%u,core_ticks_valid=%u\n"
                "video=rgb24,%u,%u,%zu,%zu\n"
                "audio=s16-native,interleaved,%u/1,1,%zu\n"
                "pressed-pixel=%02x%02x%02x\nvideo-hex=",
                PROFILE_ID, CONFIGURATION_ID,
                result->requested_units, result->actual_units,
                result->overshoot_units,
                (unsigned long long)result->cumulative_units,
                result->sampled_buttons, (unsigned)result->stop_reason,
                (unsigned)result->time_unit, result->core_ticks_valid,
                result->video_width, result->video_height,
                result->video_stride_bytes, result->video_extent_bytes,
                result->audio_rate_numerator, result->audio_produced_samples,
                pressed_pixel[0], pressed_pixel[1], pressed_pixel[2]) < 0) {
        (void)fclose(file);
        return 0;
    }
    for (i = 0U; i < VIDEO_BYTES; ++i) {
        if (fprintf(file, "%02x", pixels[i]) < 0) {
            (void)fclose(file);
            return 0;
        }
    }
    if (fputs("\naudio-s16=", file) == EOF) {
        (void)fclose(file);
        return 0;
    }
    for (i = 0U; i < sample_count; ++i) {
        if (fprintf(file, "%s%d", i == 0U ? "" : ",", (int)samples[i]) < 0) {
            (void)fclose(file);
            return 0;
        }
    }
    if (fputc('\n', file) == EOF || fclose(file) != 0) {
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    uint8_t image[IMAGE_SIZE];
    uint8_t invalid_image[IMAGE_SIZE];
    uint8_t pixels[VIDEO_BYTES];
    uint8_t pressed_pixels[VIDEO_BYTES];
    int16_t samples[AUDIO_CAPACITY];
    int16_t pressed_samples[AUDIO_CAPACITY];
    lf_profile profile = {.struct_size = sizeof(profile)};
    lf_create_options options;
    lf_instance *instance = NULL;
    lf_instance *pressed_instance = NULL;
    lf_load_request load_request;
    lf_load_result load_result = {.struct_size = sizeof(load_result)};
    lf_input input = {.struct_size = sizeof(input), .buttons = 0U};
    lf_run_request request;
    lf_run_result result = {.struct_size = sizeof(result)};
    lf_run_result pressed_result = {.struct_size = sizeof(pressed_result)};
    counted_allocator counter = {0U, 0U, 2U};
    lf_status status;
    const uint8_t *pixel;
    const uint8_t *pressed_pixel;
    int exit_code = 1;
    lf_profile malformed_profile = {.struct_size = sizeof(profile) - 1U};

    if (argc != 3 || !read_fixture(argv[1], image)) {
        return fail("fixture arguments, extent or IKD1 magic were invalid");
    }
    if (lf_get_profile(PROFILE_ID, NULL, &profile) != LF_OK ||
        strcmp(profile.profile_id, PROFILE_ID) != 0 ||
        strcmp(profile.effective_configuration_id, CONFIGURATION_ID) != 0 ||
        profile.time_unit != LF_TIME_FRAME ||
        profile.input_sampling != LF_INPUT_AT_ADVANCE_START ||
        profile.input_mask != BUTTON_MASK || profile.max_work_units != 1U ||
        profile.max_guest_units != 100000U || profile.max_overshoot_units != 0U ||
        profile.video_format != LF_VIDEO_RGB24 || profile.video_width != VIDEO_WIDTH ||
        profile.video_height != VIDEO_HEIGHT || profile.video_bytes_per_pixel != 3U ||
        profile.audio_encoding != LF_AUDIO_S16_NATIVE ||
        profile.audio_layout != LF_AUDIO_INTERLEAVED ||
        profile.audio_rate_numerator != 48000U ||
        profile.audio_rate_denominator != 1U || profile.audio_channels != 1U ||
        profile.min_video_stride_bytes != VIDEO_ROW_BYTES ||
        profile.max_audio_samples_per_call != AUDIO_CAPACITY ||
        profile.frame_rate_numerator != 60000U ||
        profile.frame_rate_denominator != 1001U) {
        return fail("profile/configuration or declared bounds differ from literals");
    }
    if (lf_get_profile(PROFILE_ID, "wrong-configuration", &profile) != LF_UNSUPPORTED ||
        !capability_is("logical-input", LF_CAP_LOGICAL_INPUT, 1) ||
        !capability_is("bounded-execution", LF_CAP_BOUNDED_EXECUTION, 1) ||
        !capability_is("software-video", LF_CAP_SOFTWARE_VIDEO, 1) ||
        !capability_is("audio", LF_CAP_AUDIO, 1) ||
        !capability_is("media-copy", LF_CAP_IN_MEMORY_MEDIA_COPY, 0) ||
        !capability_is("snapshot", LF_CAP_SNAPSHOT, 0) ||
        !capability_is("hardware-video", LF_CAP_HARDWARE_VIDEO, 0) ||
        !capability_is("concurrent-use", LF_CAP_CONCURRENT_USE, 0)) {
        return fail("capability or configuration refusal differed from contract");
    }
    if (lf_get_profile(PROFILE_ID, NULL, &malformed_profile) != LF_INVALID_ARGUMENT) {
        return fail("wrong profile struct size was accepted");
    }

    options = (lf_create_options){
        .struct_size = sizeof(options),
        .allocate = counted_allocate,
        .deallocate = counted_release,
        .allocator_context = &counter,
    };
    options.struct_size -= 1U;
    if (lf_create(PROFILE_ID, &options, &instance) != LF_INVALID_ARGUMENT ||
        instance != NULL || counter.calls != 0U || counter.releases != 0U) {
        return fail("wrong create-options struct size was accepted");
    }
    options.struct_size = sizeof(options);
    status = lf_create(PROFILE_ID, &options, &instance);
    if (status != LF_RESOURCE_EXHAUSTED || instance != NULL ||
        counter.calls != 2U || counter.releases != 1U) {
        fprintf(stderr, "ASSERT_FAIL: allocation refusal status=%d calls=%zu releases=%zu instance=%p\n",
                (int)status, counter.calls, counter.releases, (void *)instance);
        return fail("deterministic profile allocation refusal leaked ownership");
    }
    counter = (counted_allocator){0U, 0U, 0U};
    if (lf_create(PROFILE_ID, &options, &instance) != LF_OK || instance == NULL ||
        lf_destroy(&instance) != LF_OK || instance != NULL ||
        counter.calls != counter.releases) {
        return fail("custom allocator create/destroy ownership did not balance");
    }

    if (lf_create(PROFILE_ID, NULL, &instance) != LF_OK || instance == NULL) {
        return fail("profile create failed");
    }
    memset(pixels, 0xa5, sizeof(pixels));
    memset(samples, 0x5a, sizeof(samples));
    request = (lf_run_request){
        .struct_size = sizeof(request),
        .work_units = 1U,
        .video_data = pixels,
        .video_capacity_bytes = sizeof(pixels),
        .video_stride_bytes = VIDEO_ROW_BYTES,
        .audio_data = samples,
        .audio_capacity_samples = AUDIO_CAPACITY,
    };
    if (lf_advance(instance, &request, &result) != LF_INVALID_ARGUMENT ||
        result.stop_reason != LF_STOP_REJECTED || pixels[0] != 0xa5U ||
        samples[0] != INT16_C(0x5a5a)) {
        (void)lf_destroy(&instance);
        return fail("advance before load was not rejected without writes");
    }

    load_request = (lf_load_request){
        .struct_size = sizeof(load_request),
        .content_data = image,
        .content_size_bytes = IMAGE_SIZE - 1U,
        .configuration_id = NULL,
    };
    load_request.struct_size -= 1U;
    if (lf_load(instance, &load_request, &load_result) != LF_INVALID_ARGUMENT ||
        load_result.loaded != 0U) {
        (void)lf_destroy(&instance);
        return fail("wrong load-request struct size was accepted");
    }
    load_request.struct_size = sizeof(load_request);
    if (lf_load(instance, &load_request, &load_result) != LF_UNSUPPORTED ||
        load_result.loaded != 0U) {
        (void)lf_destroy(&instance);
        return fail("wrong content size did not receive a typed refusal");
    }
    load_request.content_size_bytes = IMAGE_SIZE;
    load_request.configuration_id = "wrong-configuration";
    if (lf_load(instance, &load_request, &load_result) != LF_UNSUPPORTED ||
        load_result.loaded != 0U) {
        (void)lf_destroy(&instance);
        return fail("wrong load configuration did not receive a typed refusal");
    }
    load_request.configuration_id = NULL;
    memcpy(invalid_image, image, sizeof(image));
    invalid_image[0] = 'X';
    load_request.content_data = invalid_image;
    if (lf_load(instance, &load_request, &load_result) != LF_UNSUPPORTED ||
        load_result.loaded != 0U) {
        (void)lf_destroy(&instance);
        return fail("wrong image magic did not receive a typed refusal");
    }
    input.struct_size -= 1U;
    if (lf_set_input(instance, &input) != LF_INVALID_ARGUMENT) {
        (void)lf_destroy(&instance);
        return fail("wrong input struct size was accepted");
    }
    input.struct_size = sizeof(input);
    input.buttons = BUTTON_MASK + 1U;
    if (lf_set_input(instance, &input) != LF_INVALID_ARGUMENT) {
        (void)lf_destroy(&instance);
        return fail("unknown input bits were accepted");
    }

    input.buttons = 0U;
    if (lf_set_input(instance, &input) != LF_OK) {
        (void)lf_destroy(&instance);
        return fail("valid released input was rejected");
    }
    load_request.content_data = image;
    if (lf_load(instance, &load_request, &load_result) != LF_OK ||
        load_result.loaded != 1U || load_result.content_size_bytes != IMAGE_SIZE ||
        strcmp(load_result.effective_configuration_id, CONFIGURATION_ID) != 0) {
        (void)lf_destroy(&instance);
        return fail("generated combined diagnostic did not load");
    }

    request.audio_capacity_samples = AUDIO_CAPACITY - 1U;
    memset(pixels, 0xa5, sizeof(pixels));
    memset(samples, 0x5a, sizeof(samples));
    result.struct_size = sizeof(result);
    if (lf_advance(instance, &request, &result) != LF_BUFFER_TOO_SMALL ||
        result.cumulative_units != 0U || pixels[0] != 0xa5U ||
        samples[0] != INT16_C(0x5a5a)) {
        (void)lf_destroy(&instance);
        return fail("short audio buffer advanced or wrote output");
    }
    request.audio_capacity_samples = AUDIO_CAPACITY;
    request.work_units = 2U;
    if (lf_advance(instance, &request, &result) != LF_INVALID_ARGUMENT ||
        result.cumulative_units != 0U || pixels[0] != 0xa5U ||
        samples[0] != INT16_C(0x5a5a)) {
        (void)lf_destroy(&instance);
        return fail("over-limit work request advanced or wrote output");
    }
    request.work_units = 1U;
    request.struct_size -= 1U;
    if (lf_advance(instance, &request, &result) != LF_INVALID_ARGUMENT ||
        result.cumulative_units != 0U || pixels[0] != 0xa5U ||
        samples[0] != INT16_C(0x5a5a)) {
        (void)lf_destroy(&instance);
        return fail("wrong run-request struct size advanced or wrote output");
    }
    request.struct_size = sizeof(request);
    request.video_capacity_bytes = sizeof(pixels) - 1U;
    if (lf_advance(instance, &request, &result) != LF_BUFFER_TOO_SMALL ||
        result.cumulative_units != 0U || pixels[0] != 0xa5U) {
        (void)lf_destroy(&instance);
        return fail("short video buffer advanced or wrote output");
    }
    request.video_capacity_bytes = sizeof(pixels);
    request.video_stride_bytes = VIDEO_ROW_BYTES - 1U;
    if (lf_advance(instance, &request, &result) != LF_BUFFER_TOO_SMALL ||
        result.cumulative_units != 0U || pixels[0] != 0xa5U) {
        (void)lf_destroy(&instance);
        return fail("short video stride advanced or wrote output");
    }
    request.video_stride_bytes = VIDEO_ROW_BYTES;
    if (lf_advance(instance, &request, &result) != LF_OK ||
        result.requested_units != 1U || result.actual_units != 1U ||
        result.overshoot_units != 0U || result.cumulative_units != 1U ||
        result.stop_reason != LF_STOP_BUDGET_REACHED || result.video_valid != 1U ||
        result.audio_valid != 1U || result.sampled_buttons != 0U ||
        result.time_unit != LF_TIME_FRAME || result.core_ticks_valid != 0U ||
        result.video_format != LF_VIDEO_RGB24 || result.video_width != VIDEO_WIDTH ||
        result.video_height != VIDEO_HEIGHT || result.video_stride_bytes != VIDEO_ROW_BYTES ||
        result.video_extent_bytes != VIDEO_BYTES ||
        result.audio_encoding != LF_AUDIO_S16_NATIVE ||
        result.audio_layout != LF_AUDIO_INTERLEAVED ||
        result.audio_rate_numerator != 48000U || result.audio_rate_denominator != 1U ||
        result.audio_channels != 1U || result.audio_produced_samples != 800U) {
        (void)lf_destroy(&instance);
        return fail("first bounded frame metadata or stop result differed from literals");
    }
    pixel = pixel_at(pixels, VIDEO_ROW_BYTES, 2U, 3U);
    if (pixel[0] != 0U || pixel[1] != 0U || pixel[2] != 255U) {
        (void)lf_destroy(&instance);
        return fail("blue VRAM literal differed at (2,3)");
    }
    pixel = pixel_at(pixels, VIDEO_ROW_BYTES, 3U, 3U);
    if (pixel[0] != 0U || pixel[1] != 0U || pixel[2] != 0U) {
        (void)lf_destroy(&instance);
        return fail("untouched black pixel literal differed at (3,3)");
    }
    pixel = pixel_at(pixels, VIDEO_ROW_BYTES, 127U, 63U);
    if (pixel[0] != 255U || pixel[1] != 255U || pixel[2] != 255U) {
        (void)lf_destroy(&instance);
        return fail("white edge pixel literal differed at (127,63)");
    }
    pixel = pixel_at(pixels, VIDEO_ROW_BYTES, 10U, 10U);
    if (pixel[0] != 255U || pixel[1] != 0U || pixel[2] != 0U ||
        samples[0] != 0 || samples[9] != 0 || samples[10] != 0 ||
        samples[11] != 8192 || samples[63] != 8192 || samples[64] != -8192 ||
        samples[139] != 8192) {
        (void)lf_destroy(&instance);
        return fail("released red pixel or signed PCM witnesses differed from literals");
    }
    if (lf_destroy(&instance) != LF_OK || instance != NULL) {
        return fail("profile destroy did not clear the owned handle");
    }

    if (lf_create(PROFILE_ID, NULL, &pressed_instance) != LF_OK ||
        lf_load(pressed_instance, &load_request, &load_result) != LF_OK) {
        (void)lf_destroy(&pressed_instance);
        return fail("input comparison instance did not load");
    }
    input.buttons = 1U;
    if (lf_set_input(pressed_instance, &input) != LF_OK) {
        (void)lf_destroy(&pressed_instance);
        return fail("pressed input was rejected");
    }
    memset(pressed_pixels, 0, sizeof(pressed_pixels));
    memset(pressed_samples, 0, sizeof(pressed_samples));
    request.video_data = pressed_pixels;
    request.video_capacity_bytes = sizeof(pressed_pixels);
    request.audio_data = pressed_samples;
    request.audio_capacity_samples = AUDIO_CAPACITY;
    if (lf_advance(pressed_instance, &request, &pressed_result) != LF_OK ||
        pressed_result.sampled_buttons != 1U) {
        (void)lf_destroy(&pressed_instance);
        return fail("pressed input did not reach the advance-start sample");
    }
    pressed_pixel = pixel_at(pressed_pixels, VIDEO_ROW_BYTES, 10U, 10U);
    if (pressed_pixel[0] != 255U || pressed_pixel[1] != 255U ||
        pressed_pixel[2] != 255U ||
        memcmp(pixel_at(pixels, VIDEO_ROW_BYTES, 10U, 10U), pressed_pixel, 3U) == 0) {
        (void)lf_destroy(&pressed_instance);
        return fail("input did not change the diagnostic pixel from red to white");
    }
    if (!write_record(argv[2], &result, pixels, samples, 800U, pressed_pixel)) {
        (void)lf_destroy(&pressed_instance);
        return fail("canonical, path-free consumer result record could not be written");
    }
    if (lf_destroy(&pressed_instance) != LF_OK || pressed_instance != NULL) {
        return fail("pressed profile destroy did not clear the owned handle");
    }

    printf("libfuturo-consumer: profile=%s frame=%llu samples=%zu input-change=pass result=pass\n",
           PROFILE_ID, (unsigned long long)result.cumulative_units,
           result.audio_produced_samples);
    exit_code = 0;
    return exit_code;
}
