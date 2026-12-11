/* SPDX-License-Identifier: Apache-2.0 */
#include <libfuturo/libfuturo.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PROFILE_ID "channelf-ntsc-diagnostic"
#define IMAGE_SIZE 4100U
#define VIDEO_BYTES (128U * 64U * 3U)
#define AUDIO_SAMPLES 801U

static int fail(const char *message)
{
    fprintf(stderr, "ASSERT_FAIL: %s\n", message);
    return 1;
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

static lf_status attempt_single_span(lf_instance *instance,
                                     const uint8_t *bytes, size_t extent,
                                     lf_load_result *out)
{
    const lf_load_request request = {
        .struct_size = sizeof(request),
        .content_data = bytes,
        .content_size_bytes = extent,
        .configuration_id = NULL,
    };
    return lf_load(instance, &request, out);
}

int main(int argc, char **argv)
{
    uint8_t firmware_slot_a[2048];
    uint8_t firmware_slot_b[2048];
    uint8_t cartridge_role[2048];
    uint8_t image[IMAGE_SIZE];
    uint8_t halted_image[IMAGE_SIZE];
    uint8_t video[VIDEO_BYTES];
    int16_t audio[AUDIO_SAMPLES];
    lf_instance *instance = NULL;
    lf_instance *halted_instance = NULL;
    lf_load_result load_result = {.struct_size = sizeof(load_result)};
    lf_run_request request;
    lf_run_result run_result = {.struct_size = sizeof(run_result)};
    lf_status status_a;
    lf_status status_b;
    lf_status status_cart;
    size_t index;

    if (argc != 2 || !read_fixture(argv[1], image)) {
        return fail("combined generated diagnostic fixture was unavailable");
    }
    for (index = 0U; index < sizeof(firmware_slot_a); ++index) {
        firmware_slot_a[index] = (uint8_t)(0xf0U ^ (uint8_t)index);
        firmware_slot_b[index] = (uint8_t)(0x80U + (uint8_t)index);
        cartridge_role[index] = (uint8_t)(0xc0U - (uint8_t)index);
    }
    if (lf_create(PROFILE_ID, NULL, &instance) != LF_OK || instance == NULL) {
        return fail("profile could not be created");
    }

    status_a = attempt_single_span(instance, firmware_slot_a,
                                   sizeof(firmware_slot_a), &load_result);
    if (status_a != LF_UNSUPPORTED || load_result.loaded != 0U) {
        (void)lf_destroy(&instance);
        return fail("separate firmware role A was not refused as unqualified content");
    }
    status_b = attempt_single_span(instance, firmware_slot_b,
                                   sizeof(firmware_slot_b), &load_result);
    if (status_b != LF_UNSUPPORTED || load_result.loaded != 0U) {
        (void)lf_destroy(&instance);
        return fail("separate firmware role B was not refused as unqualified content");
    }
    status_cart = attempt_single_span(instance, cartridge_role,
                                      sizeof(cartridge_role), &load_result);
    if (status_cart != LF_UNSUPPORTED || load_result.loaded != 0U) {
        (void)lf_destroy(&instance);
        return fail("separate cartridge role was not refused as unqualified content");
    }

    memset(video, 0xa5, sizeof(video));
    memset(audio, 0x5a, sizeof(audio));
    request = (lf_run_request){
        .struct_size = sizeof(request),
        .work_units = 1U,
        .video_data = video,
        .video_capacity_bytes = sizeof(video),
        .video_stride_bytes = 128U * 3U,
        .audio_data = audio,
        .audio_capacity_samples = AUDIO_SAMPLES,
    };
    if (lf_advance(instance, &request, &run_result) != LF_INVALID_ARGUMENT ||
        video[0] != 0xa5U || audio[0] != INT16_C(0x5a5a)) {
        (void)lf_destroy(&instance);
        return fail("separate role blobs unexpectedly established a session");
    }

    {
        const lf_load_request combined = {
            .struct_size = sizeof(combined),
            .content_data = image,
            .content_size_bytes = sizeof(image),
            .configuration_id = NULL,
        };
        status_a = lf_load(instance, &combined, &load_result);
    }
    if (status_a != LF_OK || load_result.loaded != 1U) {
        (void)lf_destroy(&instance);
        return fail("combined diagnostic positive control was not accepted");
    }

    status_b = attempt_single_span(instance, firmware_slot_a,
                                   sizeof(firmware_slot_a), &load_result);
    if (status_b != LF_UNSUPPORTED || load_result.loaded != 0U) {
        (void)lf_destroy(&instance);
        return fail("invalid separate load was not refused after combined load");
    }
    if (lf_advance(instance, &request, &run_result) != LF_OK ||
        run_result.actual_units != 1U || run_result.cumulative_units != 1U ||
        run_result.stop_reason != LF_STOP_BUDGET_REACHED ||
        video[3U * (128U * 3U) + 2U * 3U] != 0U ||
        video[3U * (128U * 3U) + 2U * 3U + 1U] != 0U ||
        video[3U * (128U * 3U) + 2U * 3U + 2U] != 255U) {
        (void)lf_destroy(&instance);
        return fail("rejected separate load changed the active diagnostic session");
    }

    memcpy(halted_image, image, sizeof(halted_image));
    halted_image[4U + 2048U] = 0x26U;
    if (lf_create(PROFILE_ID, NULL, &halted_instance) != LF_OK ||
        attempt_single_span(halted_instance, halted_image,
                            sizeof(halted_image), &load_result) != LF_OK) {
        (void)lf_destroy(&instance);
        (void)lf_destroy(&halted_instance);
        return fail("typed-stop witness image could not be loaded");
    }
    memset(video, 0xa5, sizeof(video));
    memset(audio, 0x5a, sizeof(audio));
    if (lf_advance(halted_instance, &request, &run_result) != LF_OK ||
        run_result.stop_reason != LF_STOP_CORE_HALTED ||
        run_result.actual_units != 0U || run_result.video_valid != 0U ||
        run_result.audio_valid != 0U || run_result.cumulative_units != 0U ||
        video[0] != 0xa5U || audio[0] != INT16_C(0x5a5a)) {
        (void)lf_destroy(&instance);
        (void)lf_destroy(&halted_instance);
        return fail("native illegal-opcode stop did not map to CORE_HALTED without output");
    }

    (void)lf_destroy(&instance);
    (void)lf_destroy(&halted_instance);
    puts("libfuturo-content-contract: firmware-A=unsupported firmware-B=unsupported cartridge=unsupported combined=loaded preservation=pass stop=core-halted result=pass");
    return 0;
}
