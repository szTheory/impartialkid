/* SPDX-License-Identifier: Apache-2.0 */
#include "impartialkid/machine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IK_TEST_FRAME_BUDGET UINT64_C(100000)
#define IK_TEST_PROFILE_DIAGNOSTIC 0
#define IK_TEST_PROFILE_ORIGINAL 1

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

static int create_original_machine(const uint8_t *program, size_t size,
                                   ik_machine **out_machine)
{
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    ik_channel_f_media media;
    ik_status status;

    if (out_machine == NULL || program == NULL || size > sizeof(psu1)) {
        return fail("invalid generated program extent");
    }
    memset(psu1, 0, sizeof(psu1));
    memcpy(psu1, program, size);
    memset(psu2, 0, sizeof(psu2));
    media.psu1.data = psu1;
    media.psu1.size = sizeof(psu1);
    media.psu2.data = psu2;
    media.psu2.size = sizeof(psu2);
    media.cart.data = NULL;
    media.cart.size = 0u;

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

static int both_profiles(int (*test_fn)(int))
{
    return test_fn(IK_TEST_PROFILE_DIAGNOSTIC) &&
           test_fn(IK_TEST_PROFILE_ORIGINAL);
}

static int test_save_points_both(save_point_kind kind, const char *label)
{
    return test_save_points(IK_TEST_PROFILE_DIAGNOSTIC, kind, label) &&
           test_save_points(IK_TEST_PROFILE_ORIGINAL, kind, label);
}

int main(void)
{
    int failed = 0;

    puts("TAP version 13");
    puts("1..8");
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
    if (ik_status_name(IK_STATUS_STATE_FORMAT)[0] == (char)'s' &&
        ik_status_name(IK_STATUS_STATE_MEDIA)[0] == (char)'s' &&
        ik_status_name(IK_STATUS_STATE_CORRUPT)[0] == (char)'s') {
        puts("ok 8 - the append-only state statuses have distinct names");
    } else {
        puts("not ok 8 - the append-only state statuses have distinct names");
        failed = 1;
    }
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
