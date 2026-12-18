/* SPDX-License-Identifier: Apache-2.0 */
#include "libretro.h"
#include "impartialkid/machine.h"
#include "channel_f_media.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#define IK_LIBRETRO_FRAME_BUDGET UINT64_C(100000)
#define IK_LIBRETRO_STEREO_SAMPLES (2u * IK_AUDIO_MAX_SAMPLES_PER_FRAME)
#define IK_SYSTEM_PATH_CAPACITY 4096u
/* Nominal samples per video frame, used for silence while the guest is stopped. */
#define IK_DIAGNOSTIC_SILENT_SAMPLES 801u
#define IK_CHANNEL_F_SILENT_SAMPLES 793u

typedef enum firmware_read_result {
    FIRMWARE_READ_OK = 0,
    FIRMWARE_READ_MISSING,
    FIRMWARE_READ_SHORT,
    FIRMWARE_READ_EXTRA,
    FIRMWARE_READ_IO
} firmware_read_result;

typedef struct libretro_core {
    retro_environment_t environment;
    retro_video_refresh_t video_refresh;
    retro_audio_sample_t audio_sample;
    retro_audio_sample_batch_t audio_sample_batch;
    retro_input_poll_t input_poll;
    retro_input_state_t input_state;
    retro_log_printf_t log;
    ik_machine *machine;
    int initialized;
    int original_profile;
    int guest_stop_logged;
    unsigned controller_device[2];
    int controller_device_set[2];
    uint8_t rgb[IK_VIDEO_BUFFER_SIZE];
    uint32_t xrgb[IK_VIDEO_WIDTH * IK_VIDEO_HEIGHT];
    int16_t mono[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    int16_t stereo[IK_LIBRETRO_STEREO_SAMPLES];
} libretro_core;

static libretro_core core;

static const struct retro_input_descriptor input_descriptors[] = {
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_UP, "Right hand: Forward"},
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_DOWN, "Right hand: Back"},
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_LEFT, "Right hand: Left"},
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right hand: Right"},
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_L, "Right hand: Counter-clockwise"},
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_R, "Right hand: Clockwise"},
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_A, "Right hand: Pull"},
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_B, "Right hand: Push"},
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_L2, "Panel: TIME"},
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_SELECT, "Panel: MODE"},
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_R2, "Panel: HOLD"},
    {0u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_START, "Panel: START"},
    {1u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_UP, "Left hand: Forward"},
    {1u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_DOWN, "Left hand: Back"},
    {1u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left hand: Left"},
    {1u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Left hand: Right"},
    {1u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_L, "Left hand: Counter-clockwise"},
    {1u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_R, "Left hand: Clockwise"},
    {1u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_A, "Left hand: Pull"},
    {1u, RETRO_DEVICE_JOYPAD, 0u, RETRO_DEVICE_ID_JOYPAD_B, "Left hand: Push"},
    {0u, 0u, 0u, 0u, NULL}
};

static const unsigned hand_button_ids[8] = {
    RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_LEFT,
    RETRO_DEVICE_ID_JOYPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_UP,
    RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R,
    RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_B
};

static const unsigned panel_button_ids[4] = {
    RETRO_DEVICE_ID_JOYPAD_L2, RETRO_DEVICE_ID_JOYPAD_R2,
    RETRO_DEVICE_ID_JOYPAD_SELECT, RETRO_DEVICE_ID_JOYPAD_START
};

static void report_error(const char *message)
{
    if (core.log != NULL) {
        core.log(RETRO_LOG_ERROR, "Impartialkid: %s\n", message);
    } else if (core.environment != NULL) {
        struct retro_message notice;
        notice.msg = message;
        notice.frames = 180u;
        (void)core.environment(RETRO_ENVIRONMENT_SET_MESSAGE, &notice);
    }
}

static void report_guest_stop(const ik_run_result *result)
{
    if (core.log != NULL) {
        core.log(RETRO_LOG_ERROR, "Impartialkid: guest stopped: %s at PC=%04x\n",
                 ik_stop_reason_name(result->stop_reason), result->pc0);
    } else {
        report_error("guest stopped before completing a frame; inspect the native stop result");
    }
}

static firmware_read_result read_firmware_file(const char *directory,
                                               const char *filename,
                                               uint8_t output[IK_CHANNEL_F_FIRMWARE_SIZE])
{
    char path[IK_SYSTEM_PATH_CAPACITY];
    size_t directory_size = strlen(directory);
    size_t filename_size = strlen(filename);
    int needs_separator = directory_size != 0u &&
        directory[directory_size - 1u] != '/' && directory[directory_size - 1u] != '\\';
    FILE *file;
    size_t count;
    int extra;
    int close_status;

    if (directory_size >= sizeof(path) || filename_size >= sizeof(path) ||
        directory_size + (size_t)needs_separator >= sizeof(path) ||
        filename_size > sizeof(path) - directory_size - (size_t)needs_separator - 1u) {
        return FIRMWARE_READ_IO;
    }
    memcpy(path, directory, directory_size);
    if (needs_separator) path[directory_size++] = '/';
    memcpy(path + directory_size, filename, filename_size + 1u);
    errno = 0;
    file = fopen(path, "rb");
    if (file == NULL) return errno == ENOENT ? FIRMWARE_READ_MISSING : FIRMWARE_READ_IO;
    count = fread(output, 1u, IK_CHANNEL_F_FIRMWARE_SIZE, file);
    if (count != IK_CHANNEL_F_FIRMWARE_SIZE) {
        firmware_read_result result = ferror(file) ? FIRMWARE_READ_IO : FIRMWARE_READ_SHORT;
        (void)fclose(file);
        return result;
    }
    extra = fgetc(file);
    if (extra != EOF) {
        (void)fclose(file);
        return FIRMWARE_READ_EXTRA;
    }
    if (ferror(file)) {
        (void)fclose(file);
        return FIRMWARE_READ_IO;
    }
    close_status = fclose(file);
    return close_status == 0 ? FIRMWARE_READ_OK : FIRMWARE_READ_IO;
}

static const char *firmware_failure_message(firmware_read_result result, unsigned role)
{
    static const char *const slot[] = {"PSU 1 sl31253.rom", "PSU 2 sl31254.rom"};
    static const char *const kind[] = {"", " is missing from the system directory",
        " is shorter than 1024 bytes", " has extra bytes", " could not be read"};
    static char message[96];
    size_t a = strlen(slot[role]);
    size_t b = strlen(kind[result]);
    if (a + b >= sizeof(message)) return "firmware file could not be read";
    memcpy(message, slot[role], a);
    memcpy(message + a, kind[result], b + 1u);
    return message;
}

static int load_firmware_pair(ik_channel_f_media *media,
                              uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE],
                              uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE])
{
    const char *directory = NULL;
    firmware_read_result read_result;
    if (core.environment == NULL ||
        !core.environment(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &directory) ||
        directory == NULL || directory[0] == '\0') {
        report_error("system directory is unavailable; configure the frontend system directory");
        return 0;
    }
    if (!ik_cf_crc32_self_check()) {
        report_error("firmware identity check is unavailable");
        return 0;
    }
    read_result = read_firmware_file(directory, "sl31253.rom", psu1);
    if (read_result != FIRMWARE_READ_OK) {
        report_error(firmware_failure_message(read_result, 0u));
        return 0;
    }
    read_result = read_firmware_file(directory, "sl31254.rom", psu2);
    if (read_result != FIRMWARE_READ_OK) {
        report_error(firmware_failure_message(read_result, 1u));
        return 0;
    }
    if (!ik_cf_firmware_crc_allowed(0u, ik_cf_crc32(psu1, IK_CHANNEL_F_FIRMWARE_SIZE))) {
        report_error("PSU 1 sl31253.rom identity mismatch; provide the documented 1 KiB firmware");
        return 0;
    }
    if (!ik_cf_firmware_crc_allowed(1u, ik_cf_crc32(psu2, IK_CHANNEL_F_FIRMWARE_SIZE))) {
        report_error("PSU 2 sl31254.rom identity mismatch; provide the documented 1 KiB firmware");
        return 0;
    }
    media->psu1.data = psu1;
    media->psu1.size = IK_CHANNEL_F_FIRMWARE_SIZE;
    media->psu2.data = psu2;
    media->psu2.size = IK_CHANNEL_F_FIRMWARE_SIZE;
    return 1;
}

RETRO_API unsigned retro_api_version(void)
{
    return RETRO_API_VERSION;
}

RETRO_API void retro_set_environment(retro_environment_t callback)
{
    bool support_no_game = true;
    core.environment = callback;
    if (core.environment != NULL) {
        (void)core.environment(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME,
                               &support_no_game);
        (void)core.environment(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
                               (void *)input_descriptors);
    }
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
    struct retro_log_callback callback;
    unsigned port;
    core.log = NULL;
    for (port = 0u; port < 2u; ++port) {
        if (!core.controller_device_set[port]) {
            core.controller_device[port] = RETRO_DEVICE_JOYPAD;
        }
    }
    if (core.environment != NULL &&
        core.environment(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &callback)) {
        core.log = callback.log;
    }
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
    core.log = NULL;
    core.original_profile = 0;
    core.controller_device[0] = RETRO_DEVICE_NONE;
    core.controller_device[1] = RETRO_DEVICE_NONE;
    core.controller_device_set[0] = 0;
    core.controller_device_set[1] = 0;
}

RETRO_API void retro_get_system_info(struct retro_system_info *info)
{
    static const struct retro_system_info system_info = {
        "Impartialkid Channel F", "0.1.0", "ikd|bin|rom|chf", false, false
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
    info->geometry.base_width = core.original_profile ? IK_CHANNEL_F_VIDEO_WIDTH : IK_VIDEO_WIDTH;
    info->geometry.base_height = core.original_profile ? IK_CHANNEL_F_VIDEO_HEIGHT : IK_VIDEO_HEIGHT;
    info->geometry.max_width = info->geometry.base_width;
    info->geometry.max_height = info->geometry.base_height;
    info->geometry.aspect_ratio = core.original_profile ? (16.0f / 9.0f) : 2.0f;
    info->timing.fps = core.original_profile ?
        (3579545.0 * 8.0 / (7.0 * 256.0 * 264.0)) : (60000.0 / 1001.0);
    info->timing.sample_rate = (double)IK_AUDIO_SAMPLE_RATE;
}

RETRO_API void retro_set_controller_port_device(unsigned port, unsigned device)
{
    if (port < 2u) {
        core.controller_device[port] = device;
        core.controller_device_set[port] = 1;
    }
}

static int joypad_button(unsigned port, unsigned id)
{
    if (port >= 2u || core.input_state == NULL ||
        (core.controller_device[port] & RETRO_DEVICE_MASK) != RETRO_DEVICE_JOYPAD) {
        return 0;
    }
    return core.input_state(port, RETRO_DEVICE_JOYPAD, 0u, id) != 0;
}

static void poll_channel_f_input(ik_channel_f_input *input)
{
    unsigned bit;
    memset(input, 0, sizeof(*input));
    for (bit = 0u; bit < 8u; ++bit) {
        if (joypad_button(0u, hand_button_ids[bit])) {
            input->right_hand_pressed = (uint8_t)(input->right_hand_pressed | (1u << bit));
        }
        if (joypad_button(1u, hand_button_ids[bit])) {
            input->left_hand_pressed = (uint8_t)(input->left_hand_pressed | (1u << bit));
        }
    }
    for (bit = 0u; bit < 4u; ++bit) {
        if (joypad_button(0u, panel_button_ids[bit])) {
            input->panel_pressed = (uint8_t)(input->panel_pressed | (1u << bit));
        }
    }
}

static void convert_video(const ik_video_info *info)
{
    size_t sample;
    for (sample = 0u; sample < (size_t)info->width * info->height; ++sample) {
        size_t offset = (sample / info->width) * info->pitch +
                        (sample % info->width) * IK_VIDEO_BYTES_PER_PIXEL;
        core.xrgb[sample] = ((uint32_t)core.rgb[offset] << 16) |
                            ((uint32_t)core.rgb[offset + 1u] << 8) |
                            (uint32_t)core.rgb[offset + 2u];
    }
}

static void present(unsigned width, unsigned height, size_t audio_frames)
{
    size_t sample;
    if (core.video_refresh != NULL) {
        core.video_refresh(core.xrgb, width, height,
                           width * sizeof(core.xrgb[0]));
    }
    if (core.audio_sample_batch != NULL) {
        (void)core.audio_sample_batch(core.stereo, audio_frames);
    } else if (core.audio_sample != NULL) {
        for (sample = 0u; sample < audio_frames; ++sample) {
            core.audio_sample(core.stereo[sample * 2u], core.stereo[sample * 2u + 1u]);
        }
    }
}

RETRO_API void retro_reset(void)
{
    if (core.machine != NULL &&
        ik_machine_cold_reset(core.machine) == IK_STATUS_OK) {
        core.guest_stop_logged = 0;
    }
}

RETRO_API void retro_run(void)
{
    ik_run_result result;
    ik_video_info video_info;
    ik_audio_info audio_info;
    uint8_t pressed = 0u;
    ik_channel_f_input channel_f_input;
    size_t sample;

    if (!core.initialized || core.machine == NULL) {
        return;
    }
    if (core.input_poll != NULL) {
        core.input_poll();
    }
    if (core.original_profile) {
        poll_channel_f_input(&channel_f_input);
        if (ik_machine_set_channel_f_input(core.machine, &channel_f_input) != IK_STATUS_OK) {
            report_error("machine rejected original-profile input");
            return;
        }
    } else {
        if (joypad_button(0u, RETRO_DEVICE_ID_JOYPAD_A)) pressed = 1u;
        if (ik_machine_set_input(core.machine, pressed) != IK_STATUS_OK) {
            report_error("machine rejected diagnostic input");
            return;
        }
    }
    if (
        ik_machine_run(core.machine, IK_LIBRETRO_FRAME_BUDGET, &result) != IK_STATUS_OK) {
        report_error("machine rejected input or run request");
        return;
    }
    if (result.stop_reason != IK_STOP_FRAME || !result.frame_completed) {
        /* The frontend still needs a frame: the machine's last completed
         * picture, or black before the first one, with silence. */
        if (!core.guest_stop_logged) {
            report_guest_stop(&result);
            core.guest_stop_logged = 1;
        }
        memset(core.xrgb, 0, sizeof(core.xrgb));
        if (ik_machine_video(core.machine, core.rgb, sizeof(core.rgb),
                             &video_info) == IK_STATUS_OK) {
            convert_video(&video_info);
        }
        memset(core.stereo, 0, sizeof(core.stereo));
        if (core.original_profile) {
            present(IK_CHANNEL_F_VIDEO_WIDTH, IK_CHANNEL_F_VIDEO_HEIGHT,
                    IK_CHANNEL_F_SILENT_SAMPLES);
        } else {
            present(IK_VIDEO_WIDTH, IK_VIDEO_HEIGHT, IK_DIAGNOSTIC_SILENT_SAMPLES);
        }
        return;
    }
    core.guest_stop_logged = 0;
    if (ik_machine_video(core.machine, core.rgb, sizeof(core.rgb), &video_info) != IK_STATUS_OK ||
        ik_machine_audio(core.machine, core.mono, IK_AUDIO_MAX_SAMPLES_PER_FRAME,
                         &audio_info) != IK_STATUS_OK ||
        video_info.format != IK_PIXEL_FORMAT_RGB24 ||
        video_info.width == 0u || video_info.width > IK_VIDEO_WIDTH ||
        video_info.height == 0u || video_info.height > IK_VIDEO_HEIGHT ||
        video_info.pitch < (size_t)video_info.width * IK_VIDEO_BYTES_PER_PIXEL ||
        audio_info.sample_rate != IK_AUDIO_SAMPLE_RATE ||
        audio_info.channels != IK_AUDIO_CHANNELS ||
        audio_info.sample_count > IK_AUDIO_MAX_SAMPLES_PER_FRAME) {
        report_error("machine output did not match the selected A/V profile");
        return;
    }

    convert_video(&video_info);
    for (sample = 0u; sample < audio_info.sample_count; ++sample) {
        core.stereo[sample * 2u] = core.mono[sample];
        core.stereo[sample * 2u + 1u] = core.mono[sample];
    }

    present(video_info.width, video_info.height, audio_info.sample_count);
}

RETRO_API bool retro_load_game(const struct retro_game_info *info)
{
    enum retro_pixel_format pixel_format = RETRO_PIXEL_FORMAT_XRGB8888;
    ik_allocator allocator = {0};
    ik_machine *candidate = NULL;
    ik_machine *previous;
    ik_status status;
    ik_channel_f_media media;
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    int original_profile = 0;

    if (!core.initialized || core.environment == NULL) return false;
    if (info == NULL) {
        memset(&media, 0, sizeof(media));
        if (!load_firmware_pair(&media, psu1, psu2)) return false;
        original_profile = 1;
    } else if (info->data == NULL || info->size == 0u) {
        report_error("content is empty or has no readable memory span");
        return false;
    } else if (info->size >= IK_IMAGE_HEADER_SIZE &&
        memcmp(info->data, "IKD1", IK_IMAGE_HEADER_SIZE) == 0) {
        if (info->size != IK_IMAGE_SIZE) {
            report_error("IKD1 diagnostic image has an invalid length");
            return false;
        }
    } else {
        ik_cf_cart_result cart_result = ik_cf_classify_cart(
            (const uint8_t *)info->data, info->size);
        if (cart_result == IK_CF_CART_UNSUPPORTED_BOARD) {
            const char *board_reason = ik_cf_identity_board_reason(
                info->size, ik_cf_crc32((const uint8_t *)info->data, info->size));
            char message[160];
            snprintf(message, sizeof(message),
                "cart uses a RAM or banked board: %s; only listed ROM-only carts are supported",
                board_reason != NULL ? board_reason : "unsupported board");
            report_error(message);
            return false;
        }
        if (cart_result == IK_CF_CART_INTERNAL_FAULT) {
            report_error("internal fault: catalog identity tables are not disjoint; report this build");
            return false;
        }
        if (cart_result == IK_CF_CART_UNKNOWN_BOARD) {
            report_error("cart board is unknown; provide a positively identified ROM-only image");
            return false;
        }
        if (cart_result == IK_CF_CART_TOO_LARGE) {
            report_error("cart exceeds the supported mapped or metadata scan limit");
            return false;
        }
        if (cart_result == IK_CF_CART_MALFORMED) {
            report_error("cart is empty, malformed, or a recognized container; provide raw ROM data");
            return false;
        }
        memset(&media, 0, sizeof(media));
        if (!load_firmware_pair(&media, psu1, psu2)) return false;
        media.cart.data = (const uint8_t *)info->data;
        media.cart.size = info->size;
        original_profile = 1;
    }
    if (!core.environment(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &pixel_format)) {
        return false;
    }
    status = ik_machine_create(&candidate, allocator);
    if (status == IK_STATUS_OK) {
        status = original_profile ? ik_machine_load_channel_f(candidate, &media) :
            ik_machine_load(candidate, (const uint8_t *)info->data, info->size);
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
    core.original_profile = original_profile;
    ik_machine_destroy(previous);
    core.guest_stop_logged = 0;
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
    core.original_profile = 0;
}

RETRO_API unsigned retro_get_region(void)
{
    return RETRO_REGION_NTSC;
}

/* Core-info decision (Phase 19, measured): no tracked core-info metadata file
 * ships. RetroArch 1.14 treats a core with a missing `.info` as
 * savestate-disabled, so slots and rewind are refused without one. The
 * isolated session therefore stages a profile-local `.info` claiming
 * savestate_features = serialized. That claim permits rewind and slots and
 * disables run-ahead. Any future tracked file and any deterministic claim are
 * Phase 20 decisions. */
RETRO_API size_t retro_serialize_size(void)
{
    return ik_machine_state_size(core.machine);
}

/* One line per refusal: a constant format carrying only the constant operation
 * label and the native status name, through the frontend log callback when the
 * frontend provided one at retro_init, else stderr. Never a path, length or
 * state bytes. */
static void report_state_refusal(const char *operation, ik_status status)
{
    const char *name = ik_status_name(status);
    if (core.log != NULL) {
        core.log(RETRO_LOG_ERROR, "Impartialkid: %s refused: %s\n", operation, name);
    } else {
        fprintf(stderr, "Impartialkid: %s refused: %s\n", operation, name);
    }
}

RETRO_API bool retro_serialize(void *data, size_t size)
{
    ik_status status;
    if (data == NULL || size < IK_MACHINE_STATE_SIZE) {
        report_state_refusal("state save", IK_STATUS_INVALID_ARGUMENT);
        return false;
    }
    status = ik_machine_state_save(core.machine, data, size);
    if (status != IK_STATUS_OK) {
        report_state_refusal("state save", status);
        return false;
    }
    /* The native save leaves a larger caller buffer's tail untouched; the ABI
     * tail is the adapter's to zero, and only after a successful save. */
    if (size > IK_MACHINE_STATE_SIZE) {
        memset((uint8_t *)data + IK_MACHINE_STATE_SIZE, 0,
               size - IK_MACHINE_STATE_SIZE);
    }
    return true;
}

RETRO_API bool retro_unserialize(const void *data, size_t size)
{
    ik_status status;
    if (data == NULL || size < IK_MACHINE_STATE_SIZE) {
        report_state_refusal("state load", IK_STATUS_INVALID_ARGUMENT);
        return false;
    }
    /* The native loader is exact-size: pass the constant, never the host len,
     * so a padded tail is ignored rather than refused. */
    status = ik_machine_state_load(core.machine, data, IK_MACHINE_STATE_SIZE);
    if (status != IK_STATUS_OK) {
        report_state_refusal("state load", status);
        return false;
    }
    return true;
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

#ifdef IK_CHANNEL_F_TEST_IDENTITIES
RETRO_API bool ik_libretro_test_snapshot(ik_snapshot *snapshot)
{
    return core.machine != NULL &&
           ik_machine_snapshot(core.machine, snapshot) == IK_STATUS_OK;
}
#endif
