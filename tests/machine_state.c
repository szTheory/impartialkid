/* SPDX-License-Identifier: Apache-2.0 */
#include "impartialkid/machine.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IK_TEST_FRAME_BUDGET UINT64_C(100000)
#define IK_TEST_PROFILE_DIAGNOSTIC 0
#define IK_TEST_PROFILE_ORIGINAL 1
/* Dedicated exit code for the omitted-field negative control. */
#define TAP_FAILURE_STATE_FIELD 43

static int fail(const char *message)
{
    fprintf(stderr, "ASSERT_FAIL: %s\n", message);
    return 0;
}

typedef struct guest_program {
    uint8_t bytes[IK_CHANNEL_F_FIRMWARE_SIZE];
    size_t size;
} guest_program;

static int emit(guest_program *program, uint8_t byte)
{
    if (program->size >= sizeof(program->bytes)) return 0;
    program->bytes[program->size++] = byte;
    return 1;
}

static int emit_li(guest_program *program, uint8_t value)
{
    return emit(program, 0x20u) && emit(program, value);
}

static int emit_outs(guest_program *program, uint8_t port)
{
    return emit(program, (uint8_t)(0xb0u | port));
}

/* A generated guest that reads the controller every iteration and writes an
 * input-dependent VRAM cell, so a per-frame input change changes the picture.
 * It also keeps an original-profile tone active so audio is non-zero. The
 * same program runs on both profiles. */
static int build_state_program(guest_program *program)
{
    memset(program, 0, sizeof(*program));
    if (!emit(program, 0xa1u) ||           /* IN port 1 -> A */
        !emit_outs(program, 4u) ||         /* input mask selects the column */
        !emit_li(program, 0x35u) ||        /* row 10 (active-low pins) */
        !emit_outs(program, 5u) ||
        !emit_li(program, 0x80u) ||        /* active-low color 1 pins */
        !emit_outs(program, 1u) ||
        !emit_li(program, 0x20u) ||        /* RAM WRT strobe */
        !emit_outs(program, 0u) ||
        !emit_li(program, 0x00u) ||        /* release the strobe */
        !emit_outs(program, 0u) ||
        !emit_li(program, 0x40u) ||        /* row 0x3f plus tone selector 1 */
        !emit_outs(program, 5u)) {
        return 0;
    }
    return emit(program, 0x29u) && emit(program, 0x00u) && emit(program, 0x00u);
}

static int create_original_machine_spans(const uint8_t *program, size_t size,
                                         const uint8_t *cart, size_t cart_size,
                                         ik_machine **out_machine)
{
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    ik_channel_f_media media;
    ik_status status;

    if (out_machine == NULL || program == NULL || size > sizeof(psu1) ||
        (cart_size != 0u && cart == NULL)) {
        return fail("invalid generated program extent");
    }
    memset(psu1, 0, sizeof(psu1));
    memcpy(psu1, program, size);
    memset(psu2, 0, sizeof(psu2));
    media.psu1.data = psu1;
    media.psu1.size = sizeof(psu1);
    media.psu2.data = psu2;
    media.psu2.size = sizeof(psu2);
    media.cart.data = cart;
    media.cart.size = cart_size;

    status = ik_machine_create(out_machine, (ik_allocator){0});
    if (status == IK_STATUS_OK) {
        status = ik_machine_load_channel_f(*out_machine, &media);
    }
    if (status == IK_STATUS_OK) {
        status = ik_machine_cold_reset(*out_machine);
    }
    if (status != IK_STATUS_OK) {
        ik_machine_destroy(*out_machine);
        *out_machine = NULL;
        return fail("original-profile state fixture setup failed");
    }
    return 1;
}

static int create_original_machine(const uint8_t *program, size_t size,
                                   ik_machine **out_machine)
{
    return create_original_machine_spans(program, size, NULL, 0u, out_machine);
}

static int create_diagnostic_machine(const uint8_t *program, size_t size,
                                     ik_machine **out_machine)
{
    uint8_t image[IK_IMAGE_SIZE];
    ik_status status;

    if (out_machine == NULL || program == NULL ||
        size > IK_FIRMWARE_WINDOW_SIZE) {
        return fail("invalid diagnostic program extent");
    }
    memset(image, 0, sizeof(image));
    image[0] = (uint8_t)'I';
    image[1] = (uint8_t)'K';
    image[2] = (uint8_t)'D';
    image[3] = (uint8_t)'1';
    memcpy(image + IK_IMAGE_HEADER_SIZE, program, size);

    status = ik_machine_create(out_machine, (ik_allocator){0});
    if (status == IK_STATUS_OK) {
        status = ik_machine_load(*out_machine, image, sizeof(image));
    }
    if (status == IK_STATUS_OK) {
        status = ik_machine_cold_reset(*out_machine);
    }
    if (status != IK_STATUS_OK) {
        ik_machine_destroy(*out_machine);
        *out_machine = NULL;
        return fail("diagnostic-profile state fixture setup failed");
    }
    return 1;
}

static int create_profile_machine(int profile, const uint8_t *program,
                                  size_t size, ik_machine **out_machine)
{
    return profile == IK_TEST_PROFILE_DIAGNOSTIC ?
        create_diagnostic_machine(program, size, out_machine) :
        create_original_machine(program, size, out_machine);
}

static int set_original_input(ik_machine *machine, uint8_t mask)
{
    ik_channel_f_input input;

    input.panel_pressed = (uint8_t)(mask & 0x0fu);
    input.right_hand_pressed = mask;
    input.left_hand_pressed = (uint8_t)(mask ^ 0x3fu);
    return ik_machine_set_channel_f_input(machine, &input) == IK_STATUS_OK;
}

static int set_profile_input(int profile, ik_machine *machine, uint8_t mask)
{
    if (profile == IK_TEST_PROFILE_DIAGNOSTIC) {
        return ik_machine_set_input(
            machine, (uint8_t)(mask & IK_INPUT_BUTTON_MASK)) == IK_STATUS_OK;
    }
    return set_original_input(machine, mask);
}

static int run_frame(ik_machine *machine, ik_run_result *result,
                     uint8_t *video, ik_video_info *video_info,
                     int16_t *audio, ik_audio_info *audio_info)
{
    if (ik_machine_run(machine, IK_TEST_FRAME_BUDGET, result) != IK_STATUS_OK ||
        !result->frame_completed ||
        ik_machine_video(machine, video, IK_VIDEO_BUFFER_SIZE, video_info) !=
            IK_STATUS_OK ||
        ik_machine_audio(machine, audio, IK_AUDIO_MAX_SAMPLES_PER_FRAME,
                         audio_info) != IK_STATUS_OK) {
        return 0;
    }
    return 1;
}

static int frames_match(const ik_run_result *actual,
                        const ik_run_result *expected,
                        const uint8_t *actual_video,
                        const uint8_t *expected_video,
                        const ik_video_info *actual_video_info,
                        const ik_video_info *expected_video_info,
                        const int16_t *actual_audio,
                        const int16_t *expected_audio,
                        const ik_audio_info *actual_audio_info,
                        const ik_audio_info *expected_audio_info)
{
    return memcmp(actual, expected, sizeof(*actual)) == 0 &&
           actual_video_info->byte_count == expected_video_info->byte_count &&
           memcmp(actual_video, expected_video,
                  expected_video_info->byte_count) == 0 &&
           actual_audio_info->sample_count == expected_audio_info->sample_count &&
           memcmp(actual_audio, expected_audio,
                  expected_audio_info->sample_count *
                      sizeof(actual_audio[0])) == 0;
}

/* The shared mid-run equality case: save mid-frame after setting that frame's
 * distinct input, then prove a fresh load (first frame with no setter) and a
 * used machine both continue exactly like the reference. */
static int test_mid_run_equality(int profile)
{
    static const uint8_t masks[] = {0x04u, 0x08u, 0x10u, 0x20u};
    guest_program program;
    ik_machine *reference = NULL;
    ik_machine *fresh = NULL;
    ik_machine *used = NULL;
    uint8_t saved[IK_MACHINE_STATE_SIZE];
    uint8_t resaved[IK_MACHINE_STATE_SIZE];
    uint8_t final_reference[IK_MACHINE_STATE_SIZE];
    uint8_t final_side[IK_MACHINE_STATE_SIZE];
    uint8_t scratch_video[IK_VIDEO_BUFFER_SIZE];
    uint8_t reference_video[3][IK_VIDEO_BUFFER_SIZE];
    uint8_t side_video[IK_VIDEO_BUFFER_SIZE];
    int16_t scratch_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    int16_t reference_audio[3][IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    int16_t side_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info scratch_video_info;
    ik_video_info reference_video_info[3];
    ik_video_info side_video_info;
    ik_audio_info scratch_audio_info;
    ik_audio_info reference_audio_info[3];
    ik_audio_info side_audio_info;
    ik_run_result scratch_result;
    ik_run_result reference_result[3];
    ik_run_result side_result;
    ik_machine *side;
    size_t frame;
    int side_round;
    int ok = 0;

    if (!build_state_program(&program) ||
        !create_profile_machine(profile, program.bytes, program.size,
                                &reference) ||
        !create_profile_machine(profile, program.bytes, program.size, &fresh) ||
        !create_profile_machine(profile, program.bytes, program.size, &used)) {
        goto done;
    }

    /* Frame 0 completes under the first mask; frame 1 is then left in
     * progress with pending audio and that frame's distinct mask applied. */
    if (!set_profile_input(profile, reference, masks[0]) ||
        !run_frame(reference, &scratch_result, scratch_video, &scratch_video_info,
                   scratch_audio, &scratch_audio_info) ||
        !set_profile_input(profile, reference, masks[1]) ||
        ik_machine_run(reference, 1500u, &scratch_result) != IK_STATUS_OK ||
        scratch_result.frame_completed) {
        (void)fail("could not reach the mid-frame save point");
        goto done;
    }
    if (ik_machine_state_save(reference, saved, sizeof(saved)) != IK_STATUS_OK) {
        (void)fail("mid-frame save failed");
        goto done;
    }

    /* Continue three frames. The first must use the input captured in the
     * saved state; the rest set their own distinct masks. */
    for (frame = 0u; frame < 3u; ++frame) {
        if (frame > 0u && !set_profile_input(profile, reference,
                                             masks[frame + 1u])) {
            (void)fail("reference input setup failed");
            goto done;
        }
        if (!run_frame(reference, &reference_result[frame],
                       reference_video[frame], &reference_video_info[frame],
                       reference_audio[frame], &reference_audio_info[frame])) {
            (void)fail("reference continuation did not complete a frame");
            goto done;
        }
    }
    if (memcmp(reference_video[0], reference_video[1],
               reference_video_info[0].byte_count) == 0 ||
        memcmp(reference_video[1], reference_video[2],
               reference_video_info[1].byte_count) == 0) {
        (void)fail("reference picture did not change with the input mask");
        goto done;
    }

    /* A fresh machine and a used machine (different cycle count and input)
     * must both reproduce the continuation exactly. */
    for (side_round = 0; side_round < 2; ++side_round) {
        side = side_round == 0 ? fresh : used;
        if (side_round == 1 &&
            (ik_machine_run(used, 7000u, &scratch_result) != IK_STATUS_OK ||
             !set_profile_input(profile, used, 0x02u))) {
            (void)fail("could not dirty the used machine before loading");
            goto done;
        }
        if (ik_machine_state_load(side, saved, sizeof(saved)) != IK_STATUS_OK) {
            (void)fail("mid-frame state did not load into the destination");
            goto done;
        }
        if (ik_machine_state_save(side, resaved, sizeof(resaved)) !=
                IK_STATUS_OK ||
            memcmp(saved, resaved, sizeof(saved)) != 0) {
            (void)fail("save after load did not reproduce the original bytes");
            goto done;
        }
        for (frame = 0u; frame < 3u; ++frame) {
            if (frame > 0u && !set_profile_input(profile, side,
                                                 masks[frame + 1u])) {
                (void)fail("destination input setup failed");
                goto done;
            }
            if (!run_frame(side, &side_result, side_video, &side_video_info,
                           side_audio, &side_audio_info)) {
                (void)fail("destination continuation did not complete a frame");
                goto done;
            }
            if (!frames_match(&side_result, &reference_result[frame],
                              side_video, reference_video[frame],
                              &side_video_info, &reference_video_info[frame],
                              side_audio, reference_audio[frame],
                              &side_audio_info, &reference_audio_info[frame])) {
                (void)fail("loaded continuation diverged from the reference run");
                goto done;
            }
        }
        if (ik_machine_state_save(side, final_side, sizeof(final_side)) !=
                IK_STATUS_OK) {
            (void)fail("could not save the destination's final state");
            goto done;
        }
        if (ik_machine_state_save(reference, final_reference,
                                  sizeof(final_reference)) != IK_STATUS_OK ||
            memcmp(final_reference, final_side, sizeof(final_reference)) != 0) {
            (void)fail("final state bytes differ after the continuation");
            goto done;
        }
        /* Restore the reference for the next destination round. */
        if (ik_machine_state_load(reference, saved, sizeof(saved)) !=
            IK_STATUS_OK) {
            (void)fail("could not reload the reference state");
            goto done;
        }
        for (frame = 0u; frame < 3u; ++frame) {
            if (frame > 0u && !set_profile_input(profile, reference,
                                                 masks[frame + 1u])) {
                (void)fail("reference reload input setup failed");
                goto done;
            }
            if (!run_frame(reference, &reference_result[frame],
                           reference_video[frame], &reference_video_info[frame],
                           reference_audio[frame],
                           &reference_audio_info[frame])) {
                (void)fail("reference replay did not complete a frame");
                goto done;
            }
        }
    }
    ok = 1;

done:
    ik_machine_destroy(reference);
    ik_machine_destroy(fresh);
    ik_machine_destroy(used);
    return ok;
}

typedef enum save_point_kind {
    SAVE_POINT_PRE_FRAME,
    SAVE_POINT_FRAME_BOUNDARY,
    SAVE_POINT_ACTIVE_STROBE
} save_point_kind;

static int prepare_save_point(int profile, ik_machine *machine,
                              save_point_kind kind)
{
    ik_run_result result;
    uint8_t video[IK_VIDEO_BUFFER_SIZE];
    ik_video_info video_info;
    int16_t audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_audio_info audio_info;

    if (!set_profile_input(profile, machine, 0x04u)) return 0;
    switch (kind) {
    case SAVE_POINT_PRE_FRAME:
        return ik_machine_run(machine, 500u, &result) == IK_STATUS_OK &&
               !result.frame_completed;
    case SAVE_POINT_FRAME_BOUNDARY:
        return run_frame(machine, &result, video, &video_info, audio,
                         &audio_info);
    case SAVE_POINT_ACTIVE_STROBE:
        /* 86 Phi ends immediately after the strobe OUTS to port 0 retires. */
        return ik_machine_run(machine, 86u, &result) == IK_STATUS_OK &&
               result.stop_reason == IK_STOP_BUDGET &&
               result.last_opcode == 0xb0u;
    }
    return 0;
}

static int check_save_point(int profile, save_point_kind kind,
                            const char *label)
{
    static const uint8_t masks[] = {0x04u, 0x08u, 0x10u, 0x20u};
    guest_program program;
    ik_machine *reference = NULL;
    ik_machine *fresh = NULL;
    uint8_t saved[IK_MACHINE_STATE_SIZE];
    uint8_t resaved[IK_MACHINE_STATE_SIZE];
    uint8_t final_reference[IK_MACHINE_STATE_SIZE];
    uint8_t final_fresh[IK_MACHINE_STATE_SIZE];
    uint8_t reference_video[IK_VIDEO_BUFFER_SIZE];
    uint8_t fresh_video[IK_VIDEO_BUFFER_SIZE];
    int16_t reference_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    int16_t fresh_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info reference_video_info;
    ik_video_info fresh_video_info;
    ik_audio_info reference_audio_info;
    ik_audio_info fresh_audio_info;
    ik_run_result reference_result;
    ik_run_result fresh_result;
    size_t frame;
    int ok = 0;

    if (!build_state_program(&program) ||
        !create_profile_machine(profile, program.bytes, program.size,
                                &reference) ||
        !create_profile_machine(profile, program.bytes, program.size, &fresh) ||
        !prepare_save_point(profile, reference, kind) ||
        !set_profile_input(profile, reference, masks[1]) ||
        ik_machine_state_save(reference, saved, sizeof(saved)) != IK_STATUS_OK) {
        (void)fail(label);
        goto done;
    }
    if (ik_machine_state_load(fresh, saved, sizeof(saved)) != IK_STATUS_OK ||
        ik_machine_state_save(fresh, resaved, sizeof(resaved)) != IK_STATUS_OK ||
        memcmp(saved, resaved, sizeof(saved)) != 0) {
        (void)fail(label);
        goto done;
    }
    for (frame = 0u; frame < 2u; ++frame) {
        if (frame > 0u &&
            (!set_profile_input(profile, reference, masks[frame + 1u]) ||
             !set_profile_input(profile, fresh, masks[frame + 1u]))) {
            (void)fail(label);
            goto done;
        }
        if (!run_frame(reference, &reference_result, reference_video,
                       &reference_video_info, reference_audio,
                       &reference_audio_info) ||
            !run_frame(fresh, &fresh_result, fresh_video, &fresh_video_info,
                       fresh_audio, &fresh_audio_info) ||
            !frames_match(&fresh_result, &reference_result, fresh_video,
                          reference_video, &fresh_video_info,
                          &reference_video_info, fresh_audio, reference_audio,
                          &fresh_audio_info, &reference_audio_info)) {
            (void)fail(label);
            goto done;
        }
    }
    if (ik_machine_state_save(reference, final_reference,
                              sizeof(final_reference)) != IK_STATUS_OK ||
        ik_machine_state_save(fresh, final_fresh, sizeof(final_fresh)) !=
            IK_STATUS_OK ||
        memcmp(final_reference, final_fresh, sizeof(final_reference)) != 0) {
        (void)fail(label);
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(reference);
    ik_machine_destroy(fresh);
    return ok;
}

static int test_save_points(int profile, save_point_kind kind,
                            const char *label)
{
    return check_save_point(profile, kind, label);
}

static int test_double_save(int profile)
{
    guest_program program;
    ik_machine *machine = NULL;
    ik_run_result result;
    uint8_t first[IK_MACHINE_STATE_SIZE];
    uint8_t second[IK_MACHINE_STATE_SIZE];
    int ok = 0;

    if (!build_state_program(&program) ||
        !create_profile_machine(profile, program.bytes, program.size,
                                &machine) ||
        !set_profile_input(profile, machine, 0x08u) ||
        ik_machine_run(machine, 1500u, &result) != IK_STATUS_OK ||
        ik_machine_state_save(machine, first, sizeof(first)) != IK_STATUS_OK ||
        ik_machine_state_save(machine, second, sizeof(second)) != IK_STATUS_OK) {
        (void)fail("could not save the same machine twice");
        goto done;
    }
    if (memcmp(first, second, sizeof(first)) != 0) {
        (void)fail("two saves of the same machine differed");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

static int test_save_capacity_and_tail(void)
{
    guest_program program;
    ik_machine *machine = NULL;
    ik_run_result result;
    uint8_t reference[IK_MACHINE_STATE_SIZE];
    uint8_t buffer[IK_MACHINE_STATE_SIZE + 64u];
    size_t index;
    int ok = 0;

    if (!build_state_program(&program) ||
        !create_profile_machine(IK_TEST_PROFILE_ORIGINAL, program.bytes,
                                program.size, &machine)) {
        return 0;
    }
    if (ik_machine_run(machine, 1500u, &result) != IK_STATUS_OK ||
        ik_machine_state_save(machine, reference, sizeof(reference)) !=
            IK_STATUS_OK) {
        (void)fail("could not build the capacity reference state");
        goto done;
    }

    memset(buffer, 0xa5, sizeof(buffer));
    if (ik_machine_state_save(machine, buffer, sizeof(buffer)) != IK_STATUS_OK ||
        memcmp(buffer, reference, sizeof(reference)) != 0) {
        (void)fail("save into a larger buffer differed from the exact-size save");
        goto done;
    }
    for (index = IK_MACHINE_STATE_SIZE; index < sizeof(buffer); ++index) {
        if (buffer[index] != 0xa5u) {
            (void)fail("save wrote past IK_MACHINE_STATE_SIZE bytes");
            goto done;
        }
    }

    memset(buffer, 0x5a, sizeof(buffer));
    if (ik_machine_state_save(machine, buffer, IK_MACHINE_STATE_SIZE - 1u) !=
        IK_STATUS_INVALID_ARGUMENT) {
        (void)fail("a one-byte-short capacity was accepted");
        goto done;
    }
    for (index = 0u; index < sizeof(buffer); ++index) {
        if (buffer[index] != 0x5au) {
            (void)fail("a refused save modified the caller buffer");
            goto done;
        }
    }
    if (ik_machine_state_save(machine, NULL, IK_MACHINE_STATE_SIZE) !=
        IK_STATUS_INVALID_ARGUMENT) {
        (void)fail("a null save target was accepted");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

static int test_api_lifecycle(void)
{
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    ik_channel_f_media media;
    ik_machine *machine = NULL;
    uint8_t buffer[IK_MACHINE_STATE_SIZE];
    int ok = 0;

    if (ik_machine_state_size(NULL) != 0u) {
        return fail("state size of a null machine was not 0");
    }
    memset(psu1, 0, sizeof(psu1));
    memset(psu2, 0, sizeof(psu2));
    media.psu1.data = psu1;
    media.psu1.size = sizeof(psu1);
    media.psu2.data = psu2;
    media.psu2.size = sizeof(psu2);
    media.cart.data = NULL;
    media.cart.size = 0u;

    if (ik_machine_create(&machine, (ik_allocator){0}) != IK_STATUS_OK) {
        return fail("machine creation failed");
    }
    if (ik_machine_state_size(machine) != 0u) {
        (void)fail("state size before media load was not 0");
        goto done;
    }
    if (ik_machine_load_channel_f(machine, &media) != IK_STATUS_OK ||
        ik_machine_state_size(machine) != IK_MACHINE_STATE_SIZE) {
        (void)fail("state size after media load did not match the format");
        goto done;
    }

    memset(buffer, 0, sizeof(buffer));
    if (ik_machine_state_save(machine, buffer, sizeof(buffer)) !=
        IK_STATUS_INVALID_STATE) {
        (void)fail("save before a cold reset was accepted");
        goto done;
    }
    if (ik_machine_state_load(machine, buffer, sizeof(buffer)) !=
        IK_STATUS_INVALID_STATE) {
        (void)fail("load before a cold reset was accepted");
        goto done;
    }

    if (ik_machine_cold_reset(machine) != IK_STATUS_OK ||
        ik_machine_state_save(machine, buffer, sizeof(buffer)) != IK_STATUS_OK ||
        ik_machine_state_load(machine, buffer, sizeof(buffer)) != IK_STATUS_OK) {
        (void)fail("save and load after a cold reset did not succeed");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

/* ---- refusal matrix, independent oracle and latch round trips -------- */

/* Wire offsets from the format contract. These are the test's independent
 * oracle: they are literals here and are never read from production code. */
#define STATE_OFF_VERSION 8u
#define STATE_OFF_HEADER_SIZE 10u
#define STATE_OFF_TOTAL_SIZE 12u
#define STATE_OFF_BEHAVIOUR 16u
#define STATE_OFF_PROFILE 20u
#define STATE_OFF_CART_SIZE 24u
#define STATE_OFF_MEDIA_CRC 28u
#define STATE_OFF_STATE_CRC 40u
#define STATE_OFF_RESERVED_FIRST 21u
#define STATE_OFF_RESERVED_SECOND 44u
#define STATE_PAYLOAD_OFF_W 65u
#define STATE_PAYLOAD_OFF_ISAR 66u
#define STATE_PAYLOAD_OFF_INPUT 145u
#define STATE_PAYLOAD_OFF_PANEL 146u
#define STATE_PAYLOAD_OFF_VRAM 150u
#define STATE_PAYLOAD_OFF_X_LATCH 8342u
#define STATE_PAYLOAD_OFF_Y_LATCH 8343u
#define STATE_PAYLOAD_OFF_COLOR_LATCH 8344u
#define STATE_PAYLOAD_OFF_TONE_ENABLED 8345u
#define STATE_PAYLOAD_OFF_TONE_SELECTOR 8346u
#define STATE_PAYLOAD_OFF_TONE_PHASE 8347u
#define STATE_PAYLOAD_OFF_ENVELOPE 8349u
#define STATE_PAYLOAD_OFF_FRAME_PHASE 8357u
#define STATE_PAYLOAD_OFF_FRAME_CYCLES 8365u
#define STATE_PAYLOAD_OFF_CLOCK_PHASE 8373u
#define STATE_PAYLOAD_OFF_FRAME_REMAINDER 8381u
#define STATE_PAYLOAD_OFF_WAVE_PHASE 8389u
#define STATE_PAYLOAD_OFF_AUDIO_COUNT 32966u
#define STATE_PAYLOAD_OFF_PENDING_COUNT 34570u
#define STATE_PAYLOAD_OFF_HAS_FRAME 36174u
#define STATE_PAYLOAD_OFF_FAULT 36175u
#define STATE_ORIGINAL_CLOCK_DENOMINATOR 3579545u
#define STATE_DIAGNOSTIC_CLOCK_DENOMINATOR 2000000u
#define STATE_DIAGNOSTIC_REMAINDER_BOUND 60000u
#define STATE_RANGE_CORRUPT_ROWS 27u

static const uint8_t test_cart_program[] = {0x20u, 0x7fu, 0x90u, 0xffu};

static int fail_label(const char *message, const char *label)
{
    fprintf(stderr, "ASSERT_FAIL: %s (%s)\n", message, label);
    return 0;
}

static void put_le(uint8_t *out, uint64_t value, size_t bytes)
{
    size_t index;

    for (index = 0u; index < bytes; ++index) {
        out[index] = (uint8_t)(value >> (8u * index));
    }
}

static uint64_t get_le(const uint8_t *in, size_t bytes)
{
    uint64_t value = 0u;
    size_t index;

    for (index = 0u; index < bytes; ++index) {
        value |= (uint64_t)in[index] << (8u * index);
    }
    return value;
}

static uint32_t test_crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = UINT32_C(0xffffffff);
    size_t index;
    unsigned bit;

    for (index = 0u; index < size; ++index) {
        crc ^= data[index];
        for (bit = 0u; bit < 8u; ++bit) {
            crc = (crc >> 1u) ^
                  (UINT32_C(0xedb88320) & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

static void rewrite_state_crc(uint8_t state[IK_MACHINE_STATE_SIZE])
{
    memset(state + STATE_OFF_STATE_CRC, 0, 4u);
    put_le(state + STATE_OFF_STATE_CRC,
           (uint64_t)test_crc32(state, IK_MACHINE_STATE_SIZE), 4u);
}

static int create_fixture_machine(int profile, int with_cart,
                                  ik_machine **out_machine)
{
    guest_program program;

    if (!build_state_program(&program)) {
        return fail("state fixture program could not be assembled");
    }
    if (profile == IK_TEST_PROFILE_DIAGNOSTIC) {
        return create_diagnostic_machine(program.bytes, program.size,
                                         out_machine);
    }
    return create_original_machine_spans(
        program.bytes, program.size, with_cart ? test_cart_program : NULL,
        with_cart ? sizeof(test_cart_program) : 0u, out_machine);
}

static int make_running_fixture(int profile, int with_cart,
                                uint8_t state[IK_MACHINE_STATE_SIZE],
                                ik_machine **out_machine)
{
    ik_machine *machine = NULL;
    ik_run_result result;

    if (!create_fixture_machine(profile, with_cart, &machine)) {
        return 0;
    }
    if (!set_profile_input(profile, machine, 0x08u) ||
        ik_machine_run(machine, 1500u, &result) != IK_STATUS_OK ||
        ik_machine_state_save(machine, state, IK_MACHINE_STATE_SIZE) !=
            IK_STATUS_OK) {
        ik_machine_destroy(machine);
        return fail("could not build a running state fixture");
    }
    *out_machine = machine;
    return 1;
}

/* Every refusal case proves the whole serialized machine is unchanged: a save
 * taken before the refused load must equal a save taken after it. */
static int expect_refused(ik_machine *machine, const void *buffer, size_t size,
                          ik_status expected, const char *label)
{
    uint8_t before[IK_MACHINE_STATE_SIZE];
    uint8_t after[IK_MACHINE_STATE_SIZE];
    ik_status status;

    if (ik_machine_state_save(machine, before, sizeof(before)) != IK_STATUS_OK) {
        return fail_label("could not save before a refusal", label);
    }
    status = ik_machine_state_load(machine, buffer, size);
    if (status != expected) {
        fprintf(stderr,
                "ASSERT_FAIL: refusal status %s, expected %s (%s)\n",
                ik_status_name(status), ik_status_name(expected), label);
        return 0;
    }
    if (ik_machine_state_save(machine, after, sizeof(after)) != IK_STATUS_OK ||
        memcmp(before, after, sizeof(before)) != 0) {
        return fail_label("a refused load changed the machine", label);
    }
    return 1;
}

static int test_refusal_size_and_arguments(void)
{
    static const size_t sizes[] = {0u, 1u, 63u, 64u, 65u, 36175u, 36177u};
    uint8_t state[IK_MACHINE_STATE_SIZE];
    ik_machine *machine = NULL;
    size_t index;
    int ok = 0;

    if (!make_running_fixture(IK_TEST_PROFILE_ORIGINAL, 1, state, &machine)) {
        (void)fail("could not build the size-refusal fixture");
        goto done;
    }
    for (index = 0u; index < sizeof(sizes) / sizeof(sizes[0]); ++index) {
        char label[32];
        (void)snprintf(label, sizeof(label), "size %u", (unsigned)sizes[index]);
        if (!expect_refused(machine, state, sizes[index],
                            IK_STATUS_INVALID_ARGUMENT, label)) {
            goto done;
        }
    }
    if (!expect_refused(machine, NULL, IK_MACHINE_STATE_SIZE,
                        IK_STATUS_INVALID_ARGUMENT, "null data")) {
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

static int test_refusal_format(void)
{
    static const struct {
        size_t offset;
        uint64_t value;
        size_t bytes;
        const char *label;
    } cases[] = {
        {0u, 0u, 1u, "wrong magic"},
        {STATE_OFF_HEADER_SIZE, 63u, 2u, "header size 63"},
        {STATE_OFF_VERSION, 0u, 2u, "older format version"},
        {STATE_OFF_VERSION, 2u, 2u, "newer format version"},
        {STATE_OFF_TOTAL_SIZE, 36175u, 4u, "total size one short"},
        {STATE_OFF_TOTAL_SIZE, 36177u, 4u, "total size one long"},
        {STATE_OFF_RESERVED_FIRST, 1u, 1u, "first reserved range"},
        {STATE_OFF_RESERVED_SECOND, 1u, 1u, "second reserved range"}
    };
    uint8_t valid[IK_MACHINE_STATE_SIZE];
    uint8_t state[IK_MACHINE_STATE_SIZE];
    ik_machine *machine = NULL;
    size_t index;
    int ok = 0;

    if (!make_running_fixture(IK_TEST_PROFILE_ORIGINAL, 1, valid, &machine)) {
        (void)fail("could not build the format-refusal fixture");
        goto done;
    }
    for (index = 0u; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        memcpy(state, valid, sizeof(state));
        if (cases[index].offset == 0u) {
            state[0] ^= 0x01u;
        } else {
            put_le(state + cases[index].offset, cases[index].value,
                   cases[index].bytes);
        }
        if (!expect_refused(machine, state, sizeof(state),
                            IK_STATUS_STATE_FORMAT, cases[index].label)) {
            goto done;
        }
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

static int test_refusal_media(void)
{
    uint8_t valid[IK_MACHINE_STATE_SIZE];
    uint8_t diagnostic_state[IK_MACHINE_STATE_SIZE];
    uint8_t state[IK_MACHINE_STATE_SIZE];
    ik_machine *machine = NULL;
    ik_machine *diagnostic_machine = NULL;
    ik_machine *diagnostic_fixture = NULL;
    size_t index;
    int ok = 0;

    if (!make_running_fixture(IK_TEST_PROFILE_ORIGINAL, 1, valid, &machine) ||
        !make_running_fixture(IK_TEST_PROFILE_DIAGNOSTIC, 0, diagnostic_state,
                              &diagnostic_fixture)) {
        (void)fail("could not build the media-refusal fixtures");
        goto done;
    }
    if (!create_fixture_machine(IK_TEST_PROFILE_DIAGNOSTIC, 0,
                                &diagnostic_machine)) {
        goto done;
    }

    memcpy(state, valid, sizeof(state));
    state[STATE_OFF_PROFILE] = 0u;
    if (!expect_refused(machine, state, sizeof(state), IK_STATUS_STATE_MEDIA,
                        "profile byte flipped")) {
        goto done;
    }
    memcpy(state, valid, sizeof(state));
    put_le(state + STATE_OFF_CART_SIZE,
           (uint64_t)(sizeof(test_cart_program) + 1u), 4u);
    if (!expect_refused(machine, state, sizeof(state), IK_STATUS_STATE_MEDIA,
                        "cart size incremented")) {
        goto done;
    }
    for (index = 0u; index < 3u; ++index) {
        memcpy(state, valid, sizeof(state));
        state[STATE_OFF_MEDIA_CRC + index * 4u] ^= 0x01u;
        if (!expect_refused(machine, state, sizeof(state),
                            IK_STATUS_STATE_MEDIA, "media CRC word flipped")) {
            goto done;
        }
    }
    if (!expect_refused(diagnostic_machine, valid, sizeof(valid),
                        IK_STATUS_STATE_MEDIA,
                        "original state into a diagnostic machine")) {
        goto done;
    }
    if (!expect_refused(machine, diagnostic_state, sizeof(diagnostic_state),
                        IK_STATUS_STATE_MEDIA,
                        "diagnostic state into an original machine")) {
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    ik_machine_destroy(diagnostic_machine);
    ik_machine_destroy(diagnostic_fixture);
    return ok;
}

static int test_refusal_corruption(void)
{
    uint8_t valid[IK_MACHINE_STATE_SIZE];
    uint8_t state[IK_MACHINE_STATE_SIZE];
    ik_machine *machine = NULL;
    int ok = 0;

    if (!make_running_fixture(IK_TEST_PROFILE_ORIGINAL, 1, valid, &machine)) {
        (void)fail("could not build the corruption-refusal fixture");
        goto done;
    }
    memcpy(state, valid, sizeof(state));
    state[100] ^= 0x01u;
    if (!expect_refused(machine, state, sizeof(state),
                        IK_STATUS_STATE_CORRUPT, "payload flip without a CRC update")) {
        goto done;
    }
    memcpy(state, valid, sizeof(state));
    state[STATE_OFF_STATE_CRC] ^= 0x01u;
    if (!expect_refused(machine, state, sizeof(state),
                        IK_STATUS_STATE_CORRUPT, "state CRC field flipped")) {
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

static int test_refusal_truncation(void)
{
    static const size_t sizes[] = {
        0u, 1u, 63u, 64u, 65u, 66u, 67u, 131u, 139u, 145u, 150u, 8342u,
        8390u, 32966u, 34570u, 36174u, 36175u
    };
    uint8_t state[IK_MACHINE_STATE_SIZE];
    ik_machine *machine = NULL;
    size_t index;
    int ok = 0;

    if (!make_running_fixture(IK_TEST_PROFILE_ORIGINAL, 1, state, &machine)) {
        (void)fail("could not build the truncation-refusal fixture");
        goto done;
    }
    for (index = 0u; index < sizeof(sizes) / sizeof(sizes[0]); ++index) {
        char label[32];
        (void)snprintf(label, sizeof(label), "truncated at %u",
                       (unsigned)sizes[index]);
        if (!expect_refused(machine, state, sizes[index],
                            IK_STATUS_INVALID_ARGUMENT, label)) {
            goto done;
        }
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

typedef struct range_row {
    size_t offset;
    uint64_t value;
    size_t bytes;
    const char *label;
} range_row;

static int apply_range_rows(ik_machine *machine,
                            const uint8_t valid[IK_MACHINE_STATE_SIZE],
                            const range_row *rows, size_t count,
                            size_t *exercised)
{
    uint8_t state[IK_MACHINE_STATE_SIZE];
    size_t index;

    for (index = 0u; index < count; ++index) {
        memcpy(state, valid, sizeof(state));
        put_le(state + rows[index].offset, rows[index].value,
               rows[index].bytes);
        rewrite_state_crc(state);
        if (!expect_refused(machine, state, sizeof(state),
                            IK_STATUS_STATE_CORRUPT, rows[index].label)) {
            return 0;
        }
        ++*exercised;
    }
    return 1;
}

static void build_diagnostic_image(const uint8_t *program, size_t size,
                                   uint8_t image[IK_IMAGE_SIZE])
{
    memset(image, 0, IK_IMAGE_SIZE);
    image[0] = (uint8_t)'I';
    image[1] = (uint8_t)'K';
    image[2] = (uint8_t)'D';
    image[3] = (uint8_t)'1';
    if (size <= IK_FIRMWARE_WINDOW_SIZE) {
        memcpy(image + IK_IMAGE_HEADER_SIZE, program, size);
    }
}

static int test_range_matrix(void)
{
    static const range_row original_rows[] = {
        {STATE_PAYLOAD_OFF_W, 0x20u, 1u, "w above 0x1f"},
        {STATE_PAYLOAD_OFF_ISAR, 0x40u, 1u, "isar above 0x3f"},
        {STATE_PAYLOAD_OFF_INPUT, 0x40u, 1u, "input above 0x3f"},
        {STATE_PAYLOAD_OFF_PANEL, 0x10u, 1u, "panel above 0x0f"},
        {STATE_PAYLOAD_OFF_VRAM, 0x04u, 1u, "vram above 3"},
        {STATE_PAYLOAD_OFF_X_LATCH, 0x80u, 1u, "x_latch above 0x7f"},
        {STATE_PAYLOAD_OFF_Y_LATCH, 0x40u, 1u, "y_latch above 0x3f"},
        {STATE_PAYLOAD_OFF_COLOR_LATCH, 0x04u, 1u, "color_latch above 3"},
        {STATE_PAYLOAD_OFF_TONE_ENABLED, 0x02u, 1u, "tone_enabled above 1"},
        {STATE_PAYLOAD_OFF_TONE_SELECTOR, 0x04u, 1u, "tone_selector above 3"},
        {STATE_PAYLOAD_OFF_TONE_PHASE, 14560u, 2u, "tone phase at the period"},
        {STATE_PAYLOAD_OFF_ENVELOPE, 89490u, 8u, "envelope above its bound"},
        {STATE_PAYLOAD_OFF_FRAME_PHASE, 100100u, 8u, "frame phase at its bound"},
        {STATE_PAYLOAD_OFF_FRAME_CYCLES, 29568u, 8u, "frame cycles at its bound"},
        {STATE_PAYLOAD_OFF_CLOCK_PHASE, STATE_ORIGINAL_CLOCK_DENOMINATOR, 8u,
         "clock phase at the original denominator"},
        {STATE_PAYLOAD_OFF_FRAME_REMAINDER, STATE_ORIGINAL_CLOCK_DENOMINATOR,
         8u, "frame remainder at the original denominator"},
        {STATE_PAYLOAD_OFF_WAVE_PHASE, 0x80u, 1u, "wave phase above 0x7f"},
        {STATE_PAYLOAD_OFF_AUDIO_COUNT, 802u, 2u, "audio count above capacity"},
        {STATE_PAYLOAD_OFF_PENDING_COUNT, 802u, 2u,
         "pending audio count above capacity"},
        {STATE_PAYLOAD_OFF_HAS_FRAME, 2u, 1u, "has_completed_frame above 1"},
        {STATE_PAYLOAD_OFF_FAULT, (uint64_t)IK_STOP_BUDGET, 1u,
         "budget is not a latching stop"},
        {STATE_PAYLOAD_OFF_FAULT, (uint64_t)IK_STOP_FRAME, 1u,
         "frame is not a latching stop"}
    };
    static const range_row diagnostic_rows[] = {
        {STATE_PAYLOAD_OFF_CLOCK_PHASE, STATE_DIAGNOSTIC_CLOCK_DENOMINATOR, 8u,
         "clock phase at the diagnostic denominator"},
        {STATE_PAYLOAD_OFF_FRAME_REMAINDER, STATE_DIAGNOSTIC_REMAINDER_BOUND, 8u,
         "frame remainder at the diagnostic bound"},
        {STATE_PAYLOAD_OFF_FRAME_REMAINDER, 100000u, 8u,
         "frame remainder above pending capacity"},
        {STATE_PAYLOAD_OFF_FRAME_REMAINDER, STATE_DIAGNOSTIC_CLOCK_DENOMINATOR,
         8u, "frame remainder at the diagnostic denominator"}
    };
    uint8_t valid[IK_MACHINE_STATE_SIZE];
    uint8_t diagnostic_valid[IK_MACHINE_STATE_SIZE];
    uint8_t state[IK_MACHINE_STATE_SIZE];
    ik_machine *machine = NULL;
    ik_machine *diagnostic_machine = NULL;
    size_t exercised = 0u;
    int ok = 0;

    if (test_crc32((const uint8_t *)"123456789", 9u) !=
        UINT32_C(0xcbf43926)) {
        (void)fail("the independent CRC-32 self-check failed");
        return 0;
    }
    if (!make_running_fixture(IK_TEST_PROFILE_ORIGINAL, 0, valid, &machine) ||
        !make_running_fixture(IK_TEST_PROFILE_DIAGNOSTIC, 0,
                              diagnostic_valid, &diagnostic_machine)) {
        (void)fail("could not build the range-matrix fixtures");
        goto done;
    }
    if (!apply_range_rows(machine, valid, original_rows,
                          sizeof(original_rows) / sizeof(original_rows[0]),
                          &exercised) ||
        !apply_range_rows(diagnostic_machine, diagnostic_valid,
                          diagnostic_rows,
                          sizeof(diagnostic_rows) / sizeof(diagnostic_rows[0]),
                          &exercised)) {
        goto done;
    }

    /* tone_enabled 0 with tone_selector 1 is inconsistent on the original
     * profile even though each byte is individually in range. */
    memcpy(state, valid, sizeof(state));
    put_le(state + STATE_PAYLOAD_OFF_TONE_ENABLED, 0u, 1u);
    put_le(state + STATE_PAYLOAD_OFF_TONE_SELECTOR, 1u, 1u);
    rewrite_state_crc(state);
    if (!expect_refused(machine, state, sizeof(state),
                        IK_STATUS_STATE_CORRUPT,
                        "tone enabled without a selector")) {
        goto done;
    }
    ++exercised;
    if (exercised != STATE_RANGE_CORRUPT_ROWS) {
        fprintf(stderr, "ASSERT_FAIL: exercised %u range rows, expected %u\n",
                (unsigned)exercised, (unsigned)STATE_RANGE_CORRUPT_ROWS);
        goto done;
    }

    /* Control: an in-range value with a freshly computed CRC still loads. */
    memcpy(state, diagnostic_valid, sizeof(state));
    put_le(state + STATE_PAYLOAD_OFF_FRAME_REMAINDER,
           (uint64_t)(STATE_DIAGNOSTIC_REMAINDER_BOUND - 1u), 8u);
    rewrite_state_crc(state);
    if (ik_machine_state_load(diagnostic_machine, state, sizeof(state)) !=
            IK_STATUS_OK ||
        ik_machine_state_save(diagnostic_machine, state, sizeof(state)) !=
            IK_STATUS_OK) {
        (void)fail("a valid diagnostic state with a fresh CRC did not load");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    ik_machine_destroy(diagnostic_machine);
    return ok;
}

static int bytes_contains(const uint8_t *haystack, size_t haystack_size,
                          const uint8_t *needle, size_t needle_size)
{
    size_t index;

    if (needle_size == 0u || haystack_size < needle_size) return 0;
    for (index = 0u; index + needle_size <= haystack_size; ++index) {
        if (memcmp(haystack + index, needle, needle_size) == 0) return 1;
    }
    return 0;
}

static int test_no_media_bytes(void)
{
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t cart[32];
    uint8_t marker_one[32];
    uint8_t marker_two[32];
    uint8_t state[IK_MACHINE_STATE_SIZE];
    guest_program program;
    ik_machine *machine = NULL;
    ik_run_result result;
    size_t index;
    int ok = 0;

    if (!build_state_program(&program) || program.size > 0x100u) {
        (void)fail("media-leak fixture program does not fit before the marker");
        return 0;
    }
    memset(psu1, 0, sizeof(psu1));
    memset(cart, 0, sizeof(cart));
    memcpy(psu1, program.bytes, program.size);
    for (index = 0u; index < sizeof(marker_one); ++index) {
        marker_one[index] = (uint8_t)(0xe0u + (uint8_t)(index % 31u));
        marker_two[index] = (uint8_t)(0xa0u + (uint8_t)(index % 31u));
    }
    memcpy(psu1 + 0x100u, marker_one, sizeof(marker_one));
    memcpy(cart, marker_two, sizeof(marker_two));

    if (!create_original_machine_spans(psu1, sizeof(psu1), cart, sizeof(cart),
                                       &machine) ||
        !set_original_input(machine, 0x08u) ||
        ik_machine_run(machine, 1500u, &result) != IK_STATUS_OK ||
        ik_machine_state_save(machine, state, sizeof(state)) != IK_STATUS_OK) {
        (void)fail("could not build the media-leak fixture");
        goto done;
    }
    if (IK_MACHINE_STATE_SIZE != 36176u) {
        (void)fail("the state size is not the pinned 36176 bytes");
        goto done;
    }
    if (bytes_contains(state, sizeof(state), marker_one, sizeof(marker_one))) {
        (void)fail("firmware marker bytes appeared in the state");
        goto done;
    }
    if (bytes_contains(state, sizeof(state), marker_two, sizeof(marker_two))) {
        (void)fail("cartridge marker bytes appeared in the state");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

static int test_header_identity(void)
{
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t image[IK_IMAGE_SIZE];
    uint8_t state[IK_MACHINE_STATE_SIZE];
    uint8_t resaved[IK_MACHINE_STATE_SIZE];
    guest_program program;
    ik_machine *machine = NULL;
    ik_run_result result;
    int ok = 0;

    if (!build_state_program(&program)) {
        return fail("header fixture program could not be assembled");
    }
    memset(psu1, 0, sizeof(psu1));
    memset(psu2, 0, sizeof(psu2));
    memcpy(psu1, program.bytes, program.size);

    /* Original profile with a cart: all three CRC words are populated. */
    if (!create_original_machine_spans(psu1, sizeof(psu1),
                                       test_cart_program,
                                       sizeof(test_cart_program), &machine) ||
        !set_original_input(machine, 0x08u) ||
        ik_machine_run(machine, 1500u, &result) != IK_STATUS_OK ||
        ik_machine_state_save(machine, state, sizeof(state)) != IK_STATUS_OK) {
        (void)fail("could not build the original header fixture");
        goto done;
    }
    if (get_le(state + STATE_OFF_VERSION, 2u) != 1u ||
        get_le(state + STATE_OFF_HEADER_SIZE, 2u) != 64u ||
        get_le(state + STATE_OFF_TOTAL_SIZE, 4u) != 36176u ||
        get_le(state + STATE_OFF_BEHAVIOUR, 4u) !=
            (uint64_t)IK_BEHAVIOUR_REVISION ||
        get_le(state + STATE_OFF_PROFILE, 1u) != 1u ||
        get_le(state + STATE_OFF_CART_SIZE, 4u) !=
            (uint64_t)sizeof(test_cart_program) ||
        get_le(state + STATE_OFF_MEDIA_CRC, 4u) !=
            (uint64_t)test_crc32(psu1, sizeof(psu1)) ||
        get_le(state + STATE_OFF_MEDIA_CRC + 4u, 4u) !=
            (uint64_t)test_crc32(psu2, sizeof(psu2)) ||
        get_le(state + STATE_OFF_MEDIA_CRC + 8u, 4u) !=
            (uint64_t)test_crc32(test_cart_program,
                                 sizeof(test_cart_program))) {
        (void)fail("the original profile header identity is wrong");
        goto done;
    }
    ik_machine_destroy(machine);
    machine = NULL;

    /* Diagnostic profile: the whole image CRC occupies slot 0 only. */
    build_diagnostic_image(program.bytes, program.size, image);
    if (ik_machine_create(&machine, (ik_allocator){0}) != IK_STATUS_OK ||
        ik_machine_load(machine, image, sizeof(image)) != IK_STATUS_OK ||
        ik_machine_cold_reset(machine) != IK_STATUS_OK ||
        ik_machine_set_input(machine, 0x08u) != IK_STATUS_OK ||
        ik_machine_run(machine, 1500u, &result) != IK_STATUS_OK ||
        ik_machine_state_save(machine, state, sizeof(state)) != IK_STATUS_OK) {
        (void)fail("could not build the diagnostic header fixture");
        goto done;
    }
    if (get_le(state + STATE_OFF_PROFILE, 1u) != 0u ||
        get_le(state + STATE_OFF_CART_SIZE, 4u) != 0u ||
        get_le(state + STATE_OFF_MEDIA_CRC, 4u) !=
            (uint64_t)test_crc32(image, sizeof(image)) ||
        get_le(state + STATE_OFF_MEDIA_CRC + 4u, 4u) != 0u ||
        get_le(state + STATE_OFF_MEDIA_CRC + 8u, 4u) != 0u) {
        (void)fail("the diagnostic profile header identity is wrong");
        goto done;
    }
    ik_machine_destroy(machine);
    machine = NULL;

    /* Empty socket: valid media with cart size 0 and a zero third word. */
    if (!create_original_machine_spans(psu1, sizeof(psu1), NULL, 0u,
                                       &machine) ||
        !set_original_input(machine, 0x08u) ||
        ik_machine_run(machine, 1500u, &result) != IK_STATUS_OK ||
        ik_machine_state_save(machine, state, sizeof(state)) != IK_STATUS_OK) {
        (void)fail("could not build the empty-socket header fixture");
        goto done;
    }
    if (get_le(state + STATE_OFF_CART_SIZE, 4u) != 0u ||
        get_le(state + STATE_OFF_MEDIA_CRC + 8u, 4u) != 0u ||
        ik_machine_state_load(machine, state, sizeof(state)) != IK_STATUS_OK ||
        ik_machine_state_save(machine, resaved, sizeof(resaved)) !=
            IK_STATUS_OK ||
        memcmp(state, resaved, sizeof(state)) != 0) {
        (void)fail("the empty-socket header or round trip is wrong");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

static int test_revision_tolerance(void)
{
    uint8_t valid[IK_MACHINE_STATE_SIZE];
    uint8_t state[IK_MACHINE_STATE_SIZE];
    uint8_t video[IK_VIDEO_BUFFER_SIZE];
    int16_t audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info video_info;
    ik_audio_info audio_info;
    ik_run_result result;
    ik_machine *machine = NULL;
    int ok = 0;

    if (!make_running_fixture(IK_TEST_PROFILE_ORIGINAL, 0, valid, &machine)) {
        (void)fail("could not build the revision-tolerance fixture");
        goto done;
    }
    memcpy(state, valid, sizeof(state));
    put_le(state + STATE_OFF_BEHAVIOUR, 99u, 4u);
    rewrite_state_crc(state);
    if (ik_machine_state_load(machine, state, sizeof(state)) != IK_STATUS_OK ||
        !run_frame(machine, &result, video, &video_info, audio, &audio_info)) {
        (void)fail("a different behaviour revision was refused or did not run");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

static int check_latch_round_trip(int profile, const uint8_t *program,
                                  size_t size, ik_stop_reason expected,
                                  const char *label)
{
    ik_machine *stopped = NULL;
    ik_machine *fresh = NULL;
    ik_run_result fault;
    ik_run_result again;
    uint8_t state[IK_MACHINE_STATE_SIZE];
    int ok = 0;

    if (!create_profile_machine(profile, program, size, &stopped) ||
        !create_profile_machine(profile, program, size, &fresh)) {
        return fail_label("could not build the latch fixtures", label);
    }
    if (ik_machine_run(stopped, 100000u, &fault) != IK_STATUS_OK ||
        fault.stop_reason != expected ||
        ik_machine_state_save(stopped, state, sizeof(state)) != IK_STATUS_OK) {
        (void)fail_label("a stopped machine did not save its latch", label);
        goto done;
    }
    if (ik_machine_state_load(fresh, state, sizeof(state)) != IK_STATUS_OK ||
        ik_machine_run(fresh, 100000u, &again) != IK_STATUS_OK ||
        again.stop_reason != expected || again.guest_cycles != 0u ||
        again.pc0 != fault.pc0) {
        (void)fail_label("a loaded latch did not reproduce its stop", label);
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(stopped);
    ik_machine_destroy(fresh);
    return ok;
}

static int test_latch_round_trip(void)
{
    /* LI, then a reserved encoding that must latch the stop. */
    static const uint8_t illegal_opcode[] = {0x20u, 0x11u, 0x2du, 0x20u, 0x22u};
    /* DCI 0x1000 then LM reads an unmapped data address. */
    static const uint8_t unmapped_data[] = {0x2au, 0x10u, 0x00u, 0x16u, 0x2bu};
    /* JMP 0x1000 fetches outside the mapped windows. */
    static const uint8_t unmapped_fetch[] = {0x29u, 0x10u, 0x00u, 0x2bu, 0x2bu};

    return check_latch_round_trip(IK_TEST_PROFILE_ORIGINAL, illegal_opcode,
                                  sizeof(illegal_opcode),
                                  IK_STOP_ILLEGAL_OPCODE, "illegal opcode") &&
           check_latch_round_trip(IK_TEST_PROFILE_DIAGNOSTIC, unmapped_data,
                                  sizeof(unmapped_data),
                                  IK_STOP_UNMAPPED_DATA, "unmapped data") &&
           check_latch_round_trip(IK_TEST_PROFILE_DIAGNOSTIC, unmapped_fetch,
                                  sizeof(unmapped_fetch),
                                  IK_STOP_UNMAPPED_FETCH, "unmapped fetch");
}

static int test_running_state_clears_latch(void)
{
    static const uint8_t program[] = {0x20u, 0x11u, 0x2du, 0x20u, 0x22u};
    ik_machine *stopped = NULL;
    ik_machine *running = NULL;
    ik_run_result result;
    uint8_t running_state[IK_MACHINE_STATE_SIZE];
    int ok = 0;

    if (!create_original_machine(program, sizeof(program), &stopped) ||
        !create_original_machine(program, sizeof(program), &running)) {
        return fail("could not build the latch-clearing fixtures");
    }
    if (ik_machine_run(stopped, 100000u, &result) != IK_STATUS_OK ||
        result.stop_reason != IK_STOP_ILLEGAL_OPCODE ||
        ik_machine_state_save(running, running_state, sizeof(running_state)) !=
            IK_STATUS_OK ||
        ik_machine_state_load(stopped, running_state, sizeof(running_state)) !=
            IK_STATUS_OK) {
        (void)fail("could not load a running state over the stopped machine");
        goto done;
    }
    if (ik_machine_run(stopped, 2u, &result) != IK_STATUS_OK ||
        result.stop_reason != IK_STOP_BUDGET) {
        (void)fail("a running state did not clear the latched stop");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(stopped);
    ik_machine_destroy(running);
    return ok;
}

/* ---- golden digest --------------------------------------------------- */

/* Pinned from `machine_state --print-golden`; update only with a
 * format-version bump, never to make a layout change pass. */
#define STATE_GOLDEN_FNV1A UINT64_C(0x283cad88e05059c1)

static uint64_t fnv1a64(const uint8_t *data, size_t size)
{
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    size_t index;

    for (index = 0u; index < size; ++index) {
        hash ^= data[index];
        hash *= UINT64_C(0x100000001b3);
    }
    return hash;
}

/* The fixed golden fixture: the generated original-profile guest after one
 * full frame under a fixed input plus 1500 cycles into the next frame. */
static int build_golden_state(uint8_t state[IK_MACHINE_STATE_SIZE])
{
    guest_program program;
    ik_machine *machine = NULL;
    ik_run_result result;
    uint8_t video[IK_VIDEO_BUFFER_SIZE];
    ik_video_info video_info;
    int16_t audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_audio_info audio_info;
    int ok = 0;

    if (!build_state_program(&program) ||
        !create_original_machine(program.bytes, program.size, &machine)) {
        goto done;
    }
    if (!set_profile_input(IK_TEST_PROFILE_ORIGINAL, machine, 0x08u) ||
        !run_frame(machine, &result, video, &video_info, audio, &audio_info) ||
        ik_machine_run(machine, 1500u, &result) != IK_STATUS_OK ||
        result.frame_completed ||
        ik_machine_state_save(machine, state, IK_MACHINE_STATE_SIZE) !=
            IK_STATUS_OK) {
        (void)fail("could not build the golden state fixture");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

static int test_golden_digest(void)
{
    uint8_t state[IK_MACHINE_STATE_SIZE];
    uint8_t flipped[IK_MACHINE_STATE_SIZE];

    if (!build_golden_state(state)) return 0;
    if (fnv1a64(state, sizeof(state)) != STATE_GOLDEN_FNV1A) {
        (void)fail("golden state digest changed without a format-version bump");
        return 0;
    }
    memcpy(flipped, state, sizeof(flipped));
    flipped[IK_MACHINE_STATE_HEADER_SIZE] ^= 0x01u;
    if (fnv1a64(flipped, sizeof(flipped)) == STATE_GOLDEN_FNV1A) {
        (void)fail("a one-byte payload flip did not change the golden digest");
        return 0;
    }
    return 1;
}

/* ---- deterministic fuzz harness -------------------------------------- */

#define STATE_FUZZ_ITERATIONS 10000u

typedef struct fuzz_range {
    size_t offset;
    size_t length;
} fuzz_range;

static uint32_t xorshift32(uint32_t *state)
{
    uint32_t value = *state;

    value ^= value << 13u;
    value ^= value >> 17u;
    value ^= value << 5u;
    *state = value;
    return value;
}

static void mutate_bytes(uint8_t *state, uint32_t *rng,
                         const fuzz_range *ranges, size_t range_count)
{
    const fuzz_range *range = &ranges[xorshift32(rng) % (uint32_t)range_count];
    unsigned count = 1u + (xorshift32(rng) % 8u);
    size_t start;
    unsigned index;

    /* Distinct offsets within the range, so the mutation always changes at
     * least one byte instead of cancelling itself out. */
    if ((size_t)count > range->length) count = (unsigned)range->length;
    start = (size_t)(xorshift32(rng) % (uint32_t)range->length);
    for (index = 0u; index < count; ++index) {
        size_t at = range->offset + (start + (size_t)index) % range->length;
        state[at] ^= (uint8_t)((xorshift32(rng) >> 8u) | 1u);
    }
}

static int run_fuzz(void)
{
    static const fuzz_range format_ranges[] = {
        {0u, 8u}, {8u, 2u}, {10u, 2u}, {12u, 4u}, {21u, 3u}, {44u, 20u}
    };
    static const fuzz_range media_ranges[] = {
        {20u, 1u}, {24u, 4u}, {28u, 12u}
    };
    static const fuzz_range payload_ranges[] = {
        {IK_MACHINE_STATE_HEADER_SIZE,
         IK_MACHINE_STATE_SIZE - IK_MACHINE_STATE_HEADER_SIZE}
    };
    uint8_t valid[IK_MACHINE_STATE_SIZE];
    uint8_t candidate[IK_MACHINE_STATE_SIZE];
    guest_program program;
    ik_machine *machine = NULL;
    ik_run_result result;
    uint32_t rng = UINT32_C(0x9e3779b9);
    unsigned counts[4] = {0u, 0u, 0u, 0u}; /* ok, format, media, corrupt */
    unsigned iteration;
    int ok = 0;

    if (!build_golden_state(valid) || !build_state_program(&program) ||
        !create_original_machine(program.bytes, program.size, &machine)) {
        return 0;
    }

    /* The clean load before the loop is the accepted outcome; iteration 0 is
     * the first mutated state and is never a clean load. */
    if (ik_machine_state_load(machine, valid, sizeof(valid)) != IK_STATUS_OK) {
        (void)fail("the valid fuzz seed state did not load");
        goto done;
    }
    ++counts[0];

    for (iteration = 0u; iteration < STATE_FUZZ_ITERATIONS; ++iteration) {
        ik_status expected = IK_STATUS_OK;
        ik_status status;
        int payload_crc_rewrite = 0;

        memcpy(candidate, valid, sizeof(candidate));
        if (iteration < 2500u) {
            mutate_bytes(candidate, &rng, format_ranges,
                         sizeof(format_ranges) / sizeof(format_ranges[0]));
            expected = IK_STATUS_STATE_FORMAT;
        } else if (iteration < 5000u) {
            mutate_bytes(candidate, &rng, media_ranges,
                         sizeof(media_ranges) / sizeof(media_ranges[0]));
            rewrite_state_crc(candidate);
            expected = IK_STATUS_STATE_MEDIA;
        } else if (iteration < 7500u) {
            mutate_bytes(candidate, &rng, payload_ranges,
                         sizeof(payload_ranges) / sizeof(payload_ranges[0]));
            expected = IK_STATUS_STATE_CORRUPT;
        } else {
            mutate_bytes(candidate, &rng, payload_ranges,
                         sizeof(payload_ranges) / sizeof(payload_ranges[0]));
            rewrite_state_crc(candidate);
            payload_crc_rewrite = 1;
        }

        if (ik_machine_cold_reset(machine) != IK_STATUS_OK) {
            (void)fail("could not reset the fuzz destination machine");
            goto done;
        }
        status = ik_machine_state_load(machine, candidate, sizeof(candidate));
        switch (status) {
        case IK_STATUS_OK: ++counts[0]; break;
        case IK_STATUS_STATE_FORMAT: ++counts[1]; break;
        case IK_STATUS_STATE_MEDIA: ++counts[2]; break;
        case IK_STATUS_STATE_CORRUPT: ++counts[3]; break;
        default:
            (void)fail_label("fuzz load returned an undocumented status",
                             ik_status_name(status));
            goto done;
        }
        if (payload_crc_rewrite) {
            if (status != IK_STATUS_OK &&
                status != IK_STATUS_STATE_CORRUPT) {
                (void)fail_label("fuzz bucket produced an unexpected status",
                                 ik_status_name(status));
                goto done;
            }
        } else if (status != expected) {
            fprintf(stderr,
                    "ASSERT_FAIL: fuzz bucket produced status %s at iteration %u\n",
                    ik_status_name(status), iteration);
            goto done;
        }
        if (status == IK_STATUS_OK &&
            ik_machine_run(machine, 1000u, &result) != IK_STATUS_OK) {
            (void)fail("an accepted fuzz state could not run");
            goto done;
        }
    }

    printf("state fuzz: %u iterations, ok=%u format=%u media=%u corrupt=%u\n",
           STATE_FUZZ_ITERATIONS, counts[0], counts[1], counts[2], counts[3]);
    if (counts[0] < 1u || counts[1] < 1u || counts[2] < 1u || counts[3] < 1u) {
        (void)fail("fuzz did not observe every outcome class");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

/* Negative-control scenario: an original-profile guest that latches a tone once
 * and then loops without touching port 5, so tone_envelope_remaining stays
 * live across the save point. A codec that omits that field restores silence
 * and the continuation audio diverges. */
static int test_negative_control_scenario(void)
{
    guest_program program;
    ik_machine *reference = NULL;
    ik_machine *fresh = NULL;
    uint8_t saved[IK_MACHINE_STATE_SIZE];
    uint8_t reference_video[IK_VIDEO_BUFFER_SIZE];
    uint8_t side_video[IK_VIDEO_BUFFER_SIZE];
    int16_t reference_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    int16_t side_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info reference_video_info;
    ik_video_info side_video_info;
    ik_audio_info reference_audio_info;
    ik_audio_info side_audio_info;
    ik_run_result reference_result;
    ik_run_result side_result;
    ik_run_result scratch_result;
    uint8_t scratch_video[IK_VIDEO_BUFFER_SIZE];
    ik_video_info scratch_video_info;
    int16_t scratch_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_audio_info scratch_audio_info;
    int ok = 0;

    memset(&program, 0, sizeof(program));
    if (!emit_li(&program, 0x00u) ||        /* row 0x3f */
        !emit_outs(&program, 5u) ||
        !emit_li(&program, 0x40u) ||        /* tone selector 1, latched on */
        !emit_outs(&program, 5u)) {
        return fail("could not assemble the negative-control program");
    }
    /* Loop: read the controller and restart; never rewrite port 5. */
    if (!emit(&program, 0xa1u) ||
        !emit(&program, 0x29u) || !emit(&program, 0x00u) ||
        !emit(&program, 0x00u)) {
        return fail("could not assemble the negative-control program");
    }
    if (!create_original_machine(program.bytes, program.size, &reference) ||
        !create_original_machine(program.bytes, program.size, &fresh)) {
        goto done;
    }
    if (!set_profile_input(IK_TEST_PROFILE_ORIGINAL, reference, 0x08u) ||
        !run_frame(reference, &scratch_result, scratch_video,
                   &scratch_video_info, scratch_audio, &scratch_audio_info) ||
        ik_machine_run(reference, 1500u, &scratch_result) != IK_STATUS_OK ||
        scratch_result.frame_completed ||
        ik_machine_state_save(reference, saved, sizeof(saved)) != IK_STATUS_OK) {
        (void)fail("could not reach the negative-control save point");
        goto done;
    }
    if (!run_frame(reference, &reference_result, reference_video,
                   &reference_video_info, reference_audio,
                   &reference_audio_info)) {
        (void)fail("negative-control reference continuation did not complete");
        goto done;
    }
    if (ik_machine_state_load(fresh, saved, sizeof(saved)) != IK_STATUS_OK) {
        (void)fail("negative-control state did not load");
        goto done;
    }
    if (!run_frame(fresh, &side_result, side_video, &side_video_info,
                   side_audio, &side_audio_info) ||
        !frames_match(&side_result, &reference_result, side_video,
                      reference_video, &side_video_info, &reference_video_info,
                      side_audio, reference_audio, &side_audio_info,
                      &reference_audio_info)) {
        (void)fail("a restored state did not continue like the reference run");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(reference);
    ik_machine_destroy(fresh);
    return ok;
}

static int both_profiles(int (*test_fn)(int))
{    return test_fn(IK_TEST_PROFILE_DIAGNOSTIC) &&
           test_fn(IK_TEST_PROFILE_ORIGINAL);
}

static int test_save_points_both(save_point_kind kind, const char *label)
{
    return test_save_points(IK_TEST_PROFILE_DIAGNOSTIC, kind, label) &&
           test_save_points(IK_TEST_PROFILE_ORIGINAL, kind, label);
}

int main(int argc, char **argv)
{
    int failed = 0;

    if (argc == 2 && strcmp(argv[1], "--print-golden") == 0) {
        uint8_t state[IK_MACHINE_STATE_SIZE];

        if (!build_golden_state(state)) return EXIT_FAILURE;
        printf("%016" PRIx64 "\n", fnv1a64(state, sizeof(state)));
        return EXIT_SUCCESS;
    }

    if (argc == 2 && strcmp(argv[1], "--fuzz") == 0) {
        return run_fuzz() ? EXIT_SUCCESS : EXIT_FAILURE;
    }

    if (argc == 2 && strcmp(argv[1], "--negative-control") == 0) {
        if (test_negative_control_scenario()) {
            puts("ok 1 - state mid-run equality survives save and load");
            return EXIT_SUCCESS;
        }
        puts("not ok 1 - state mid-run equality survives save and load");
        fprintf(stderr,
                "ASSERT_FAIL: state mid-run equality did not survive save and load\n");
        return TAP_FAILURE_STATE_FIELD;
    }

    puts("TAP version 13");
    puts("1..20");
    if (both_profiles(test_mid_run_equality)) {
        puts("ok 1 - a mid-run state continues byte for byte on both profiles, fresh and used");
    } else {
        puts("not ok 1 - a mid-run state continues byte for byte on both profiles, fresh and used");
        failed = 1;
    }
    if (test_save_points_both(SAVE_POINT_PRE_FRAME,
                              "pre-frame save point diverged")) {
        puts("ok 2 - a state saved before the first frame completes continues identically");
    } else {
        puts("not ok 2 - a state saved before the first frame completes continues identically");
        failed = 1;
    }
    if (test_save_points_both(SAVE_POINT_FRAME_BOUNDARY,
                              "frame-boundary save point diverged")) {
        puts("ok 3 - a state saved at a frame boundary continues identically");
    } else {
        puts("not ok 3 - a state saved at a frame boundary continues identically");
        failed = 1;
    }
    if (test_save_points(IK_TEST_PROFILE_ORIGINAL, SAVE_POINT_ACTIVE_STROBE,
                         "active-strobe save point diverged")) {
        puts("ok 4 - a state saved with an active write strobe continues identically");
    } else {
        puts("not ok 4 - a state saved with an active write strobe continues identically");
        failed = 1;
    }
    if (both_profiles(test_double_save)) {
        puts("ok 5 - saving the same machine twice produces identical bytes on both profiles");
    } else {
        puts("not ok 5 - saving the same machine twice produces identical bytes on both profiles");
        failed = 1;
    }
    if (test_save_capacity_and_tail()) {
        puts("ok 6 - save writes exactly the state size and leaves a larger buffer's tail untouched");
    } else {
        puts("not ok 6 - save writes exactly the state size and leaves a larger buffer's tail untouched");
        failed = 1;
    }
    if (test_api_lifecycle()) {
        puts("ok 7 - state size is 0 before media and save and load require a cold reset");
    } else {
        puts("not ok 7 - state size is 0 before media and save and load require a cold reset");
        failed = 1;
    }
    if (strcmp(ik_status_name(IK_STATUS_STATE_FORMAT), "state_format") == 0 &&
        strcmp(ik_status_name(IK_STATUS_STATE_MEDIA), "state_media") == 0 &&
        strcmp(ik_status_name(IK_STATUS_STATE_CORRUPT), "state_corrupt") == 0) {
        puts("ok 8 - the append-only state statuses have distinct names");
    } else {
        puts("not ok 8 - the append-only state statuses have distinct names");
        failed = 1;
    }
    if (test_refusal_size_and_arguments()) {
        puts("ok 9 - empty, short and long states and a null buffer are refused as invalid arguments");
    } else {
        puts("not ok 9 - empty, short and long states and a null buffer are refused as invalid arguments");
        failed = 1;
    }
    if (test_refusal_format()) {
        puts("ok 10 - wrong magic, versions, sizes and reserved bytes are refused as state format");
    } else {
        puts("not ok 10 - wrong magic, versions, sizes and reserved bytes are refused as state format");
        failed = 1;
    }
    if (test_refusal_media()) {
        puts("ok 11 - a wrong profile, cart size, media CRC or crossing profile is refused as state media");
    } else {
        puts("not ok 11 - a wrong profile, cart size, media CRC or crossing profile is refused as state media");
        failed = 1;
    }
    if (test_refusal_corruption()) {
        puts("ok 12 - a flipped payload or CRC field is refused as state corrupt");
    } else {
        puts("not ok 12 - a flipped payload or CRC field is refused as state corrupt");
        failed = 1;
    }
    if (test_refusal_truncation()) {
        puts("ok 13 - a state truncated at any section boundary is refused as an invalid argument");
    } else {
        puts("not ok 13 - a state truncated at any section boundary is refused as an invalid argument");
        failed = 1;
    }
    if (test_range_matrix()) {
        puts("ok 14 - 27 re-checksummed out-of-range rows are refused as state corrupt");
    } else {
        puts("not ok 14 - 27 re-checksummed out-of-range rows are refused as state corrupt");
        failed = 1;
    }
    if (test_no_media_bytes()) {
        puts("ok 15 - generated firmware and cartridge markers never appear in the saved state");
    } else {
        puts("not ok 15 - generated firmware and cartridge markers never appear in the saved state");
        failed = 1;
    }
    if (test_header_identity()) {
        puts("ok 16 - the header carries profile, cart size, media CRCs and behaviour revision");
    } else {
        puts("not ok 16 - the header carries profile, cart size, media CRCs and behaviour revision");
        failed = 1;
    }
    if (test_revision_tolerance()) {
        puts("ok 17 - a state with a different behaviour revision and a correct CRC still loads and runs");
    } else {
        puts("not ok 17 - a state with a different behaviour revision and a correct CRC still loads and runs");
        failed = 1;
    }
    if (test_latch_round_trip()) {
        puts("ok 18 - every latching stop round trips through save and load");
    } else {
        puts("not ok 18 - every latching stop round trips through save and load");
        failed = 1;
    }
    if (test_running_state_clears_latch()) {
        puts("ok 19 - a running state loaded over a stopped machine clears the latch");
    } else {
        puts("not ok 19 - a running state loaded over a stopped machine clears the latch");
        failed = 1;
    }
    if (test_golden_digest()) {
        puts("ok 20 - the golden state digest is pinned and a one-byte flip changes it");
    } else {
        puts("not ok 20 - the golden state digest is pinned and a one-byte flip changes it");
        failed = 1;
    }
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
