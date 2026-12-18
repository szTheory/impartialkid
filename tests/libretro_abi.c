/* SPDX-License-Identifier: Apache-2.0 */
#if !defined(_WIN32)
/* POSIX 2001: exposes both clock_gettime (>= 199309L) and snprintf. */
#define _POSIX_C_SOURCE 200112L
#endif
#include "libretro.h"
#include "impartialkid/machine.h"
#include "channel_f_media.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef HMODULE module_handle;
static module_handle open_module(const char *path) { return LoadLibraryA(path); }
static void close_module(module_handle module) { (void)FreeLibrary(module); }
static FARPROC find_symbol(module_handle module, const char *name)
{
    return GetProcAddress(module, name);
}
#define LOAD_SYMBOL(module, symbol_name, destination) do { \
    FARPROC raw_symbol = find_symbol((module), (symbol_name)); \
    if (raw_symbol == NULL || sizeof(raw_symbol) != sizeof(destination)) { \
        (void)fail("required public ABI symbol is missing"); goto cleanup; \
    } \
    memcpy(&(destination), &raw_symbol, sizeof(destination)); \
} while (0)
#else
#include <dlfcn.h>
typedef void *module_handle;
static module_handle open_module(const char *path) { return dlopen(path, RTLD_NOW | RTLD_LOCAL); }
static void close_module(module_handle module) { (void)dlclose(module); }
static void *find_symbol(module_handle module, const char *name) { return dlsym(module, name); }
#define LOAD_SYMBOL(module, symbol_name, destination) do { \
    void *raw_symbol = find_symbol((module), (symbol_name)); \
    if (raw_symbol == NULL || sizeof(raw_symbol) != sizeof(destination)) { \
        (void)fail("required public ABI symbol is missing"); goto cleanup; \
    } \
    memcpy(&(destination), &raw_symbol, sizeof(destination)); \
} while (0)
#endif

#define FIXTURE_SIZE 4100u
#define FRAME_WIDTH 128u
#define FRAME_HEIGHT 64u
#define FRAME_PIXELS ((size_t)FRAME_WIDTH * FRAME_HEIGHT)
#define MAX_AUDIO_FRAMES 801u
#define STEREO_SAMPLES (2u * MAX_AUDIO_FRAMES)
#define NO_CONTENT_WIDTH 102u
#define NO_CONTENT_HEIGHT 58u
#define RUN_AHEAD_FRAMES 8
#define RUN_AHEAD_CAPTURES (RUN_AHEAD_FRAMES + 1)

typedef unsigned (RETRO_CALLCONV *api_version_fn)(void);
typedef void (RETRO_CALLCONV *set_environment_fn)(retro_environment_t);
typedef void (RETRO_CALLCONV *set_video_fn)(retro_video_refresh_t);
typedef void (RETRO_CALLCONV *set_audio_fn)(retro_audio_sample_t);
typedef void (RETRO_CALLCONV *set_audio_batch_fn)(retro_audio_sample_batch_t);
typedef void (RETRO_CALLCONV *set_input_poll_fn)(retro_input_poll_t);
typedef void (RETRO_CALLCONV *set_input_state_fn)(retro_input_state_t);
typedef void (RETRO_CALLCONV *void_fn)(void);
typedef void (RETRO_CALLCONV *system_info_fn)(struct retro_system_info *);
typedef void (RETRO_CALLCONV *av_info_fn)(struct retro_system_av_info *);
typedef void (RETRO_CALLCONV *controller_fn)(unsigned, unsigned);
typedef bool (RETRO_CALLCONV *load_fn)(const struct retro_game_info *);
typedef bool (RETRO_CALLCONV *load_special_fn)(unsigned, const struct retro_game_info *, size_t);
typedef unsigned (RETRO_CALLCONV *region_fn)(void);
typedef size_t (RETRO_CALLCONV *serialize_size_fn)(void);
typedef bool (RETRO_CALLCONV *serialize_fn)(void *, size_t);
typedef bool (RETRO_CALLCONV *unserialize_fn)(const void *, size_t);
typedef void (RETRO_CALLCONV *cheat_fn)(unsigned, bool, const char *);
typedef void * (RETRO_CALLCONV *memory_data_fn)(unsigned);
typedef size_t (RETRO_CALLCONV *memory_size_fn)(unsigned);
typedef bool (RETRO_CALLCONV *test_snapshot_fn)(ik_snapshot *);

typedef struct core_api {
    api_version_fn api_version;
    set_environment_fn set_environment;
    set_video_fn set_video;
    set_audio_fn set_audio;
    set_audio_batch_fn set_audio_batch;
    set_input_poll_fn set_input_poll;
    set_input_state_fn set_input_state;
    void_fn init, deinit, reset, run, unload, cheat_reset;
    system_info_fn system_info;
    av_info_fn av_info;
    controller_fn controller;
    load_fn load;
    load_special_fn load_special;
    region_fn region;
    serialize_size_fn serialize_size;
    serialize_fn serialize;
    unserialize_fn unserialize;
    cheat_fn cheat_set;
    memory_data_fn memory_data;
    memory_size_fn memory_size;
    test_snapshot_fn test_snapshot;
} core_api;

typedef struct frontend_state {
    unsigned sequence, polls, inputs, videos, batches, scalars;
    unsigned poll_order, input_order, video_order, audio_order;
    unsigned latency_events[8];
    unsigned latency_event_count;
    bool accept_format, pressed, saw_xrgb8888;
    int callback_error;
    int descriptor_error;
    unsigned descriptor_count;
    uint32_t joypad_pressed[2];
    size_t audio_frames;
    unsigned expected_width, expected_height;
    int no_game_supported;
    int log_available;
    int system_directory_available;
    char system_directory[1024];
    char last_log[256];
    unsigned log_count;
    uint32_t pixels[FRAME_PIXELS];
    int16_t stereo[STEREO_SAMPLES];
    int16_t scalar[STEREO_SAMPLES];
} frontend_state;

static frontend_state frontend;

static void RETRO_CALLCONV host_log(enum retro_log_level level,
                                    const char *format, ...);
static void clear_capture(bool pressed);

static int fail(const char *message)
{
    fprintf(stderr, "ASSERT_FAIL: %s\n", message);
    return 0;
}

/* Per-run callback stage log for the deterministic latency contract. A stage is
 * appended only when it differs from the previous entry, so the original
 * profile's twenty input_state calls collapse to one INPUT stage. */
enum latency_stage {
    LATENCY_STAGE_POLL = 1,
    LATENCY_STAGE_INPUT,
    LATENCY_STAGE_VIDEO,
    LATENCY_STAGE_AUDIO_BATCH
};

static void record_latency_stage(unsigned stage)
{
    const unsigned capacity = (unsigned)(sizeof(frontend.latency_events) /
                                         sizeof(frontend.latency_events[0]));
    if (frontend.latency_event_count < capacity &&
        (frontend.latency_event_count == 0u ||
         frontend.latency_events[frontend.latency_event_count - 1u] != stage)) {
        frontend.latency_events[frontend.latency_event_count++] = stage;
    }
}

static bool RETRO_CALLCONV host_environment(unsigned command, void *data)
{
    if (data == NULL) return false;
    if (command == RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME) {
        frontend.no_game_supported = *(const bool *)data;
        return true;
    }
    if (command == RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY) {
        *(const char **)data = frontend.system_directory_available ?
            frontend.system_directory : NULL;
        return true;
    }
    if (command == RETRO_ENVIRONMENT_GET_LOG_INTERFACE) {
        struct retro_log_callback *callback = (struct retro_log_callback *)data;
        if (!frontend.log_available) return false;
        callback->log = host_log;
        return true;
    }
    if (command == RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS) {
        const struct retro_input_descriptor *descriptor =
            (const struct retro_input_descriptor *)data;
        unsigned seen[2] = {0u, 0u};
        unsigned count = 0u;
        while (count < 32u && descriptor[count].description != NULL) {
            const struct retro_input_descriptor *item = &descriptor[count];
            const char *expected_description = NULL;
            if (item->port > 1u || item->device != RETRO_DEVICE_JOYPAD ||
                item->index != 0u || item->id >= 32u ||
                item->description[0] == '\0') {
                frontend.descriptor_error = 1;
            } else {
                seen[item->port] |= 1u << item->id;
                if (item->port == 0u && item->id == RETRO_DEVICE_ID_JOYPAD_L2)
                    expected_description = "Panel: TIME";
                else if (item->port == 0u && item->id == RETRO_DEVICE_ID_JOYPAD_SELECT)
                    expected_description = "Panel: MODE";
                else if (item->port == 0u && item->id == RETRO_DEVICE_ID_JOYPAD_R2)
                    expected_description = "Panel: HOLD";
                else if (item->port == 0u && item->id == RETRO_DEVICE_ID_JOYPAD_START)
                    expected_description = "Panel: START";
                else if (item->id == RETRO_DEVICE_ID_JOYPAD_UP)
                    expected_description = item->port == 0u ? "Right hand: Forward" :
                                                               "Left hand: Forward";
                else if (item->id == RETRO_DEVICE_ID_JOYPAD_DOWN)
                    expected_description = item->port == 0u ? "Right hand: Back" :
                                                               "Left hand: Back";
                else if (item->id == RETRO_DEVICE_ID_JOYPAD_LEFT)
                    expected_description = item->port == 0u ? "Right hand: Left" :
                                                               "Left hand: Left";
                else if (item->id == RETRO_DEVICE_ID_JOYPAD_RIGHT)
                    expected_description = item->port == 0u ? "Right hand: Right" :
                                                               "Left hand: Right";
                else if (item->id == RETRO_DEVICE_ID_JOYPAD_L)
                    expected_description = item->port == 0u ? "Right hand: Counter-clockwise" :
                                                               "Left hand: Counter-clockwise";
                else if (item->id == RETRO_DEVICE_ID_JOYPAD_R)
                    expected_description = item->port == 0u ? "Right hand: Clockwise" :
                                                               "Left hand: Clockwise";
                else if (item->id == RETRO_DEVICE_ID_JOYPAD_A)
                    expected_description = item->port == 0u ? "Right hand: Pull" :
                                                               "Left hand: Pull";
                else if (item->id == RETRO_DEVICE_ID_JOYPAD_B)
                    expected_description = item->port == 0u ? "Right hand: Push" :
                                                               "Left hand: Push";
                if (expected_description == NULL ||
                    strcmp(item->description, expected_description) != 0) {
                    frontend.descriptor_error = 1;
                }
                if ((item->port == 0u &&
                     (strncmp(item->description, "Right hand:", 11u) != 0 &&
                      strncmp(item->description, "Panel:", 6u) != 0)) ||
                    (item->port == 1u &&
                     strncmp(item->description, "Left hand:", 10u) != 0)) {
                    frontend.descriptor_error = 1;
                }
            }
            ++count;
        }
        if (count != 20u || seen[0] != ((1u << RETRO_DEVICE_ID_JOYPAD_UP) |
            (1u << RETRO_DEVICE_ID_JOYPAD_DOWN) |
            (1u << RETRO_DEVICE_ID_JOYPAD_LEFT) |
            (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT) |
            (1u << RETRO_DEVICE_ID_JOYPAD_A) |
            (1u << RETRO_DEVICE_ID_JOYPAD_B) |
            (1u << RETRO_DEVICE_ID_JOYPAD_L) |
            (1u << RETRO_DEVICE_ID_JOYPAD_R) |
            (1u << RETRO_DEVICE_ID_JOYPAD_L2) |
            (1u << RETRO_DEVICE_ID_JOYPAD_R2) |
            (1u << RETRO_DEVICE_ID_JOYPAD_SELECT) |
            (1u << RETRO_DEVICE_ID_JOYPAD_START)) ||
            seen[1] != ((1u << RETRO_DEVICE_ID_JOYPAD_UP) |
            (1u << RETRO_DEVICE_ID_JOYPAD_DOWN) |
            (1u << RETRO_DEVICE_ID_JOYPAD_LEFT) |
            (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT) |
            (1u << RETRO_DEVICE_ID_JOYPAD_A) |
            (1u << RETRO_DEVICE_ID_JOYPAD_B) |
            (1u << RETRO_DEVICE_ID_JOYPAD_L) |
            (1u << RETRO_DEVICE_ID_JOYPAD_R))) {
            frontend.descriptor_error = 1;
        }
        frontend.descriptor_count = count;
        return true;
    }
    if (command != RETRO_ENVIRONMENT_SET_PIXEL_FORMAT) {
        return false;
    }
    frontend.saw_xrgb8888 =
        *(const enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_XRGB8888;
    return frontend.accept_format && frontend.saw_xrgb8888;
}

static void RETRO_CALLCONV host_log(enum retro_log_level level,
                                    const char *format, ...)
{
    va_list args;
    (void)level;
    va_start(args, format);
    (void)vsnprintf(frontend.last_log, sizeof(frontend.last_log), format, args);
    va_end(args);
    ++frontend.log_count;
}

static void RETRO_CALLCONV host_input_poll(void)
{
    record_latency_stage(LATENCY_STAGE_POLL);
    ++frontend.polls;
    frontend.poll_order = ++frontend.sequence;
}

static int16_t RETRO_CALLCONV host_input_state(unsigned port, unsigned device,
                                                unsigned index, unsigned id)
{
    record_latency_stage(LATENCY_STAGE_INPUT);
    ++frontend.inputs;
    frontend.input_order = ++frontend.sequence;
    if (port > 1u || device != RETRO_DEVICE_JOYPAD || index != 0u || id >= 32u) {
        frontend.callback_error = 1;
        return 0;
    }
    return (frontend.pressed && port == 0u && id == RETRO_DEVICE_ID_JOYPAD_A) ||
           (frontend.joypad_pressed[port] & (1u << id)) != 0u ? 1 : 0;
}

static void RETRO_CALLCONV host_video(const void *data, unsigned width,
                                      unsigned height, size_t pitch)
{
    unsigned row;
    unsigned expected_width = frontend.expected_width != 0u ?
        frontend.expected_width : FRAME_WIDTH;
    unsigned expected_height = frontend.expected_height != 0u ?
        frontend.expected_height : FRAME_HEIGHT;
    record_latency_stage(LATENCY_STAGE_VIDEO);
    ++frontend.videos;
    frontend.video_order = ++frontend.sequence;
    if (data == NULL || width != expected_width || height != expected_height ||
        pitch != width * sizeof(uint32_t)) {
        frontend.callback_error = 1;
        return;
    }
    for (row = 0u; row < height; ++row) {
        const unsigned char *source = (const unsigned char *)data + (size_t)row * pitch;
        memcpy(frontend.pixels + (size_t)row * width, source, width * sizeof(uint32_t));
    }
}

static void record_sample(size_t index, int16_t left, int16_t right)
{
    if (index >= MAX_AUDIO_FRAMES) {
        frontend.callback_error = 1;
        return;
    }
    frontend.stereo[index * 2u] = left;
    frontend.stereo[index * 2u + 1u] = right;
}

static void RETRO_CALLCONV host_audio(int16_t left, int16_t right)
{
    if (frontend.scalars < MAX_AUDIO_FRAMES) {
        frontend.scalar[frontend.scalars * 2u] = left;
        frontend.scalar[frontend.scalars * 2u + 1u] = right;
    } else {
        frontend.callback_error = 1;
    }
    record_sample(frontend.scalars, left, right);
    ++frontend.scalars;
    frontend.audio_order = ++frontend.sequence;
}

static size_t RETRO_CALLCONV host_audio_batch(const int16_t *samples, size_t frames)
{
    size_t index;
    record_latency_stage(LATENCY_STAGE_AUDIO_BATCH);
    ++frontend.batches;
    frontend.audio_order = ++frontend.sequence;
    frontend.audio_frames = frames;
    if (samples == NULL || frames > MAX_AUDIO_FRAMES) {
        frontend.callback_error = 1;
        return 0u;
    }
    for (index = 0u; index < frames; ++index) {
        record_sample(index, samples[index * 2u], samples[index * 2u + 1u]);
    }
    return frames;
}

static int read_fixture(const char *path, uint8_t image[FIXTURE_SIZE])
{
    FILE *file = fopen(path, "rb");
    long extent;
    size_t count;
    int close_status;
    if (file == NULL || fseek(file, 0L, SEEK_END) != 0 ||
        (extent = ftell(file)) < 0 || fseek(file, 0L, SEEK_SET) != 0) {
        if (file != NULL) {
            (void)fclose(file);
        }
        return fail("fixture could not be read");
    }
    if ((size_t)extent != FIXTURE_SIZE) {
        (void)fclose(file);
        return fail("fixture extent was not 4100 bytes");
    }
    count = fread(image, 1u, FIXTURE_SIZE, file);
    close_status = fclose(file);
    if (count != FIXTURE_SIZE || close_status != 0 || memcmp(image, "IKD1", 4u) != 0) {
        return fail("fixture is incomplete or has the wrong marker");
    }
    return 1;
}

static int write_file(const char *directory, const char *name,
                      const uint8_t *bytes, size_t size)
{
    char path[1200];
    FILE *file;
    int path_size;
    int ok;
    path_size = snprintf(path, sizeof(path), "%s/%s", directory, name);
    if (path_size < 0 || (size_t)path_size >= sizeof(path)) return 0;
    file = fopen(path, "wb");
    if (file == NULL) return 0;
    ok = fwrite(bytes, 1u, size, file) == size;
    if (fclose(file) != 0) ok = 0;
    return ok;
}

static int remove_file(const char *directory, const char *name)
{
    char path[1200];
    int path_size = snprintf(path, sizeof(path), "%s/%s", directory, name);
    return path_size >= 0 && (size_t)path_size < sizeof(path) && remove(path) == 0;
}

/* Copy the module image to a second path so a second load yields an independent
 * static core. ".copy" is inserted before the final extension (or appended when
 * there is none) to keep the loader's extension handling unchanged. */
static int copy_module(const char *source, char *destination, size_t capacity)
{
    const char *separator = strrchr(source, '/');
    const char *backslash = strrchr(source, '\\');
    const char *dot = strrchr(source, '.');
    size_t base_offset = 0u;
    FILE *input;
    FILE *output;
    uint8_t chunk[4096];
    size_t count;
    int path_size;
    int ok = 1;

    if (backslash != NULL && (separator == NULL || backslash > separator)) {
        separator = backslash;
    }
    if (separator != NULL) {
        base_offset = (size_t)(separator - source) + 1u;
    }
    if (dot != NULL && (size_t)(dot - source) > base_offset) {
        path_size = snprintf(destination, capacity, "%.*s.copy%s",
                             (int)(dot - source), source, dot);
    } else {
        path_size = snprintf(destination, capacity, "%s.copy", source);
    }
    if (path_size < 0 || (size_t)path_size >= capacity) return 0;
    input = fopen(source, "rb");
    if (input == NULL) return 0;
    output = fopen(destination, "wb");
    if (output == NULL) {
        (void)fclose(input);
        return 0;
    }
    while ((count = fread(chunk, 1u, sizeof(chunk), input)) > 0u) {
        if (fwrite(chunk, 1u, count, output) != count) {
            ok = 0;
            break;
        }
    }
    if (ferror(input)) ok = 0;
    if (fclose(output) != 0) ok = 0;
    if (fclose(input) != 0) ok = 0;
    if (!ok) (void)remove(destination);
    return ok;
}

static void make_no_content_pair(uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE],
                                 uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE])
{
    memset(psu1, 0x2b, IK_CHANNEL_F_FIRMWARE_SIZE);
    memset(psu2, 0x2b, IK_CHANNEL_F_FIRMWARE_SIZE);
    psu1[0] = 0x28u; psu1[1] = 0x04u; psu1[2] = 0x00u;
    psu2[0] = 0x20u; psu2[1] = 0x7bu; psu2[2] = 0xb4u;
    psu2[3] = 0x20u; psu2[4] = 0x3bu; psu2[5] = 0xb5u;
    psu2[6] = 0x20u; psu2[7] = 0x3fu; psu2[8] = 0xb1u;
    psu2[9] = 0x20u; psu2[10] = 0x20u; psu2[11] = 0xb0u;
    psu2[12] = 0x29u; psu2[13] = 0x04u; psu2[14] = 0x0cu;
}

static void make_cart_pair(uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE],
                           uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE])
{
    memset(psu1, 0x2b, IK_CHANNEL_F_FIRMWARE_SIZE);
    memset(psu2, 0x2b, IK_CHANNEL_F_FIRMWARE_SIZE);
    psu1[0] = 0x28u; psu1[1] = 0x08u; psu1[2] = 0x00u;
}

static void make_cart_image(uint8_t cart[64])
{
    memset(cart, 0x2b, 64u);
    cart[0] = 0x20u; cart[1] = 0x7au; cart[2] = 0xb4u;
    cart[3] = 0x20u; cart[4] = 0x3bu; cart[5] = 0xb5u;
    cart[6] = 0x20u; cart[7] = 0x3fu; cart[8] = 0xb1u;
    cart[9] = 0x20u; cart[10] = 0x20u; cart[11] = 0xb0u;
    cart[12] = 0x29u; cart[13] = 0x08u; cart[14] = 0x0cu;
}

static int load_channel_api(module_handle module, core_api *api)
{
    memset(api, 0, sizeof(*api));
    LOAD_SYMBOL(module, "retro_set_environment", api->set_environment);
    LOAD_SYMBOL(module, "retro_set_video_refresh", api->set_video);
    LOAD_SYMBOL(module, "retro_set_audio_sample", api->set_audio);
    LOAD_SYMBOL(module, "retro_set_audio_sample_batch", api->set_audio_batch);
    LOAD_SYMBOL(module, "retro_set_input_poll", api->set_input_poll);
    LOAD_SYMBOL(module, "retro_set_input_state", api->set_input_state);
    LOAD_SYMBOL(module, "retro_set_controller_port_device", api->controller);
    LOAD_SYMBOL(module, "retro_init", api->init);
    LOAD_SYMBOL(module, "retro_deinit", api->deinit);
    LOAD_SYMBOL(module, "retro_get_system_av_info", api->av_info);
    LOAD_SYMBOL(module, "retro_run", api->run);
    LOAD_SYMBOL(module, "retro_reset", api->reset);
    LOAD_SYMBOL(module, "retro_load_game", api->load);
    return 1;
cleanup:
    return 0;
}

static int prepare_channel_frontend(const char *directory, core_api *api)
{
    frontend.accept_format = true;
    frontend.log_available = 1;
    frontend.system_directory_available = 1;
    frontend.expected_width = NO_CONTENT_WIDTH;
    frontend.expected_height = NO_CONTENT_HEIGHT;
    (void)snprintf(frontend.system_directory, sizeof(frontend.system_directory),
                   "%s", directory);
    api->set_environment(host_environment);
    api->set_video(host_video);
    api->set_audio(host_audio);
    api->set_audio_batch(host_audio_batch);
    api->set_input_poll(host_input_poll);
    api->set_input_state(host_input_state);
    api->init();
    return frontend.no_game_supported && frontend.descriptor_count == 20u &&
           !frontend.descriptor_error;
}

static int check_channel_av(core_api *api)
{
    struct retro_system_av_info info;
    memset(&info, 0, sizeof(info));
    api->av_info(&info);
    return info.geometry.base_width == NO_CONTENT_WIDTH &&
        info.geometry.base_height == NO_CONTENT_HEIGHT &&
        info.geometry.max_width == NO_CONTENT_WIDTH &&
        info.geometry.max_height == NO_CONTENT_HEIGHT &&
        fabs((double)info.geometry.aspect_ratio - (16.0 / 9.0)) < 0.0001 &&
        fabs(info.timing.fps - (3579545.0 * 8.0 / (7.0 * 256.0 * 264.0))) < 0.0001 &&
        fabs(info.timing.sample_rate - 48000.0) < 0.001;
}

static int assert_held_frame(core_api *api, const uint32_t *held, size_t pixels);

/* Original profile: draw with the tone on, then stop on a reserved encoding
 * once START is pressed. */
static int check_original_guest_stop(core_api *api, const char *directory)
{
    static const uint8_t program[] = {
        0x20u, 0x3fu, 0xb1u, 0x20u, 0xf5u, 0xb4u, 0x20u, 0xf5u, 0xb5u,
        0x20u, 0x20u, 0xb0u, 0x20u, 0x00u, 0xb0u,
        0xa0u, 0x23u, 0xffu, 0x84u, 0xfcu, 0x2du};
    static uint32_t held[NO_CONTENT_WIDTH * NO_CONTENT_HEIGHT];
    const size_t pixels = (size_t)NO_CONTENT_WIDTH * NO_CONTENT_HEIGHT;
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    unsigned logs;

    make_no_content_pair(psu1, psu2);
    memset(psu1, 0x2b, sizeof(psu1));
    memcpy(psu1, program, sizeof(program));
    if (!write_file(directory, "sl31253.rom", psu1, sizeof(psu1)) ||
        !write_file(directory, "sl31254.rom", psu2, sizeof(psu2)) ||
        !api->load(NULL)) {
        return fail("original-profile stopping firmware was not loaded");
    }
    logs = frontend.log_count;
    clear_capture(false);
    api->run();
    if (frontend.videos != 1u || frontend.log_count != logs ||
        frontend.pixels[6u * NO_CONTENT_WIDTH + 6u] != UINT32_C(0x00ffffff) ||
        frontend.stereo[200u] == 0) {
        return fail("original-profile stopping firmware did not present a frame");
    }
    memcpy(held, frontend.pixels, pixels * sizeof(*held));
    frontend.joypad_pressed[0] = 1u << RETRO_DEVICE_ID_JOYPAD_START;
    api->run();
    if (!assert_held_frame(api, held, pixels) || !assert_held_frame(api, held, pixels) ||
        frontend.log_count != logs + 1u ||
        strstr(frontend.last_log, "guest stopped: illegal_opcode") == NULL) {
        return fail("original-profile guest stop was not held and logged once");
    }
    api->reset();
    clear_capture(false);
    api->run();
    if (frontend.videos != 1u || frontend.stereo[200u] == 0 ||
        frontend.log_count != logs + 1u) {
        return fail("reset did not clear the original-profile guest stop");
    }
    return 1;
}

static int run_channel_f_no_content(const char *production_path,
                                    const char *test_path, const char *directory)
{
    static const ik_cf_identity overlap_a[] = {
        {2048u, UINT32_C(0x12345678), "overlap-a", IK_CF_BOARD_ROM_ONLY}
    };
    static const ik_cf_identity overlap_b[] = {
        {2048u, UINT32_C(0x12345678), "overlap-b", IK_CF_BOARD_ROM_ONLY}
    };
    static const ik_cf_identity distinct[] = {
        {2048u, UINT32_C(0x9abcdef0), "distinct", IK_CF_BOARD_ROM_ONLY}
    };
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t saved_psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t saved_psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t oversized_psu[IK_CHANNEL_F_FIRMWARE_SIZE + 1u];
    uint8_t cart[64];
    uint8_t unknown[64];
    uint8_t *oversized = NULL;
    module_handle module = NULL;
    core_api api;
    struct retro_system_av_info av;
    size_t i;
    int initialized = 0;
    int ok = 0;

    make_no_content_pair(psu1, psu2);
    if (!ik_cf_crc32_self_check() ||
        ik_cf_crc32(psu1, sizeof(psu1)) != UINT32_C(0x45d25c4c) ||
        ik_cf_crc32(psu2, sizeof(psu2)) != UINT32_C(0xea366a6b) ||
        !ik_cf_firmware_crc_allowed(0u, ik_cf_crc32(psu1, sizeof(psu1))) ||
        !ik_cf_firmware_crc_allowed(1u, ik_cf_crc32(psu2, sizeof(psu2))) ||
        !ik_cf_tables_are_disjoint() ||
        !ik_cf_identity_matches(ik_cf_standard_carts, IK_CF_STANDARD_CART_COUNT,
                                2048u, UINT32_C(0xff4768b0)) ||
        !ik_cf_identity_matches(ik_cf_standard_carts, IK_CF_STANDARD_CART_COUNT,
                                2048u, UINT32_C(0x1570934b)) ||
        !ik_cf_identity_matches(ik_cf_standard_carts, IK_CF_STANDARD_CART_COUNT,
                                3072u, UINT32_C(0x65fdfe49)) ||
        !ik_cf_identity_matches(ik_cf_standard_carts, IK_CF_STANDARD_CART_COUNT,
                                4096u, UINT32_C(0xa1ae99be)) ||
        !ik_cf_identity_matches(ik_cf_nonstandard_carts, IK_CF_NONSTANDARD_CART_COUNT,
                                2048u, UINT32_C(0x4d42b296)) ||
        ik_cf_identity_board_reason(2048u, UINT32_C(0xff4768b0)) != NULL ||
        ik_cf_identity_board_reason(3072u, UINT32_C(0x87752425)) == NULL ||
        strcmp(ik_cf_identity_board_reason(3072u, UINT32_C(0x87752425)), "RAM board") != 0 ||
        strcmp(ik_cf_identity_board_reason(262144u, UINT32_C(0xa1ecbd58)), "banked board") != 0 ||
        ik_cf_identity_sets_overlap(overlap_a, 1u, overlap_b, 1u) != 1 ||
        ik_cf_identity_sets_overlap(overlap_a, 1u, distinct, 1u) != 0 ||
        ik_cf_identity_decision(0, 2048u, UINT32_C(0xff4768b0)) != IK_CF_CART_INTERNAL_FAULT ||
        ik_cf_identity_decision(1, 2048u, UINT32_C(0xff4768b0)) != IK_CF_CART_SUPPORTED ||
        ik_cf_classify_cart(NULL, 0u) != IK_CF_CART_MALFORMED ||
        !write_file(directory, "sl31253.rom", psu1, sizeof(psu1)) ||
        !write_file(directory, "sl31254.rom", psu2, sizeof(psu2))) {
        return fail("generated firmware fixture or CRC witnesses failed");
    }
    module = open_module(test_path);
    if (module == NULL || !load_channel_api(module, &api)) {
        (void)fail("generated original-profile module could not be loaded");
        goto cleanup;
    }
    LOAD_SYMBOL(module, "ik_libretro_test_snapshot", api.test_snapshot);
    memset(&frontend, 0, sizeof(frontend));
    if (!prepare_channel_frontend(directory, &api)) {
        (void)fail("frontend did not accept Start Core support");
        goto cleanup;
    }
    initialized = 1;
    memcpy(saved_psu1, psu1, sizeof(psu1));
    memcpy(saved_psu2, psu2, sizeof(psu2));
    if (!remove_file(directory, "sl31253.rom") || api.load(NULL) ||
        strstr(frontend.last_log, "PSU 1 sl31253.rom is missing") == NULL ||
        !write_file(directory, "sl31253.rom", saved_psu1, sizeof(saved_psu1))) {
        (void)fail("missing PSU 1 did not produce its slot-specific result");
        goto cleanup;
    }
    memcpy(oversized_psu, saved_psu1, sizeof(saved_psu1));
    oversized_psu[IK_CHANNEL_F_FIRMWARE_SIZE] = 0x2bu;
    if (!write_file(directory, "sl31253.rom", oversized_psu, sizeof(oversized_psu)) ||
        api.load(NULL) || strstr(frontend.last_log, "PSU 1 sl31253.rom has extra bytes") == NULL ||
        !write_file(directory, "sl31253.rom", saved_psu1, sizeof(saved_psu1))) {
        (void)fail("extra PSU 1 bytes did not produce the bounded-read result");
        goto cleanup;
    }
    memcpy(oversized_psu, saved_psu1, sizeof(saved_psu1));
    oversized_psu[0] ^= 0x01u;
    if (!write_file(directory, "sl31253.rom", oversized_psu, IK_CHANNEL_F_FIRMWARE_SIZE) ||
        api.load(NULL) || strstr(frontend.last_log, "PSU 1 sl31253.rom identity mismatch") == NULL ||
        !write_file(directory, "sl31253.rom", saved_psu1, sizeof(saved_psu1))) {
        (void)fail("mismatched PSU 1 identity was not rejected by role");
        goto cleanup;
    }
    if (!write_file(directory, "sl31254.rom", saved_psu2, 8u) || api.load(NULL) ||
        strstr(frontend.last_log, "PSU 2 sl31254.rom is shorter") == NULL ||
        !write_file(directory, "sl31254.rom", saved_psu2, sizeof(saved_psu2))) {
        (void)fail("short PSU 2 did not produce the bounded-read result");
        goto cleanup;
    }
    memcpy(oversized_psu, saved_psu2, sizeof(saved_psu2));
    oversized_psu[0] ^= 0x01u;
    if (!write_file(directory, "sl31254.rom", oversized_psu, IK_CHANNEL_F_FIRMWARE_SIZE) ||
        api.load(NULL) || strstr(frontend.last_log, "PSU 2 sl31254.rom identity mismatch") == NULL ||
        !write_file(directory, "sl31254.rom", saved_psu2, sizeof(saved_psu2))) {
        (void)fail("mismatched PSU 2 identity was not rejected by role");
        goto cleanup;
    }
    memset(&av, 0, sizeof(av));
    api.av_info(&av);
    if (av.geometry.base_width != FRAME_WIDTH || frontend.videos != 0u ||
        frontend.batches != 0u) {
        (void)fail("bad firmware candidates changed default A/V or emitted callbacks");
        goto cleanup;
    }
    if (!api.load(NULL) || !check_channel_av(&api)) {
        (void)fail("generated PSU pair did not load with original-profile A/V");
        goto cleanup;
    }
    clear_capture(false);
    frontend.expected_width = NO_CONTENT_WIDTH;
    frontend.expected_height = NO_CONTENT_HEIGHT;
    api.run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u ||
        frontend.audio_frames != 792u || frontend.pixels[0] != UINT32_C(0x00ffffff) ||
        frontend.pixels[1] != 0u) {
        (void)fail("generated PSU 1 to PSU 2 guest did not emit the literal first frame");
        goto cleanup;
    }
    for (i = 0u; i < frontend.audio_frames; ++i) {
        if (frontend.stereo[i * 2u] != 0 || frontend.stereo[i * 2u + 1u] != 0) {
            (void)fail("silent PSU output produced a nonzero PCM sample");
            goto cleanup;
        }
    }
    {
        struct input_case {
            unsigned port;
            unsigned id;
            unsigned target;
            uint8_t expected;
        };
        static const struct input_case input_cases[] = {
            {0u, RETRO_DEVICE_ID_JOYPAD_RIGHT, 0u, 0x01u},
            {0u, RETRO_DEVICE_ID_JOYPAD_LEFT, 0u, 0x02u},
            {0u, RETRO_DEVICE_ID_JOYPAD_DOWN, 0u, 0x04u},
            {0u, RETRO_DEVICE_ID_JOYPAD_UP, 0u, 0x08u},
            {0u, RETRO_DEVICE_ID_JOYPAD_L, 0u, 0x10u},
            {0u, RETRO_DEVICE_ID_JOYPAD_R, 0u, 0x20u},
            {0u, RETRO_DEVICE_ID_JOYPAD_A, 0u, 0x40u},
            {0u, RETRO_DEVICE_ID_JOYPAD_B, 0u, 0x80u},
            {1u, RETRO_DEVICE_ID_JOYPAD_RIGHT, 1u, 0x01u},
            {1u, RETRO_DEVICE_ID_JOYPAD_LEFT, 1u, 0x02u},
            {1u, RETRO_DEVICE_ID_JOYPAD_DOWN, 1u, 0x04u},
            {1u, RETRO_DEVICE_ID_JOYPAD_UP, 1u, 0x08u},
            {1u, RETRO_DEVICE_ID_JOYPAD_L, 1u, 0x10u},
            {1u, RETRO_DEVICE_ID_JOYPAD_R, 1u, 0x20u},
            {1u, RETRO_DEVICE_ID_JOYPAD_A, 1u, 0x40u},
            {1u, RETRO_DEVICE_ID_JOYPAD_B, 1u, 0x80u},
            {0u, RETRO_DEVICE_ID_JOYPAD_L2, 2u, 0x01u},
            {0u, RETRO_DEVICE_ID_JOYPAD_R2, 2u, 0x02u},
            {0u, RETRO_DEVICE_ID_JOYPAD_SELECT, 2u, 0x04u},
            {0u, RETRO_DEVICE_ID_JOYPAD_START, 2u, 0x08u}
        };
        size_t input_index;
        ik_snapshot snapshot;

        for (input_index = 0u;
             input_index < sizeof(input_cases) / sizeof(input_cases[0]); ++input_index) {
            const struct input_case *input_case = &input_cases[input_index];
            uint8_t right = 0u, left = 0u, panel = 0u;
            clear_capture(false);
            frontend.joypad_pressed[input_case->port] = 1u << input_case->id;
            api.run();
            if (input_case->target == 0u) right = input_case->expected;
            else if (input_case->target == 1u) left = input_case->expected;
            else panel = input_case->expected;
            if (frontend.callback_error || frontend.videos != 1u ||
                frontend.batches != 1u || !api.test_snapshot(&snapshot) ||
                snapshot.right_hand_pressed != right ||
                snapshot.left_hand_pressed != left || snapshot.panel_pressed != panel) {
                (void)fail("libretro single-button mapping did not reach its typed native input field");
                goto cleanup;
            }
        }

        api.controller(0u, RETRO_DEVICE_NONE);
        clear_capture(false);
        frontend.joypad_pressed[0] = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
        frontend.joypad_pressed[1] = 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
        api.run();
        if (!api.test_snapshot(&snapshot) || frontend.callback_error ||
            snapshot.right_hand_pressed != 0u || snapshot.panel_pressed != 0u ||
            snapshot.left_hand_pressed != 0x02u) {
            (void)fail("port 0 disconnect disabled the still-connected left hand");
            goto cleanup;
        }
        api.controller(0u, RETRO_DEVICE_JOYPAD);
        api.controller(1u, RETRO_DEVICE_NONE);
        api.controller(2u, RETRO_DEVICE_NONE);
        clear_capture(false);
        frontend.joypad_pressed[0] = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
        frontend.joypad_pressed[1] = 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
        api.run();
        if (!api.test_snapshot(&snapshot) || frontend.callback_error ||
            snapshot.right_hand_pressed != 0x01u ||
            snapshot.left_hand_pressed != 0u || snapshot.panel_pressed != 0u) {
            (void)fail("port 1 disconnect disabled the still-connected right hand");
            goto cleanup;
        }
        api.controller(1u, RETRO_DEVICE_JOYPAD);
    }
    make_cart_pair(psu1, psu2);
    make_cart_image(cart);
    if (ik_cf_crc32(psu1, sizeof(psu1)) != UINT32_C(0xc9706456) ||
        ik_cf_crc32(psu2, sizeof(psu2)) != UINT32_C(0xb2330740) ||
        ik_cf_crc32(cart, sizeof(cart)) != UINT32_C(0xd710605a) ||
        !ik_cf_firmware_crc_allowed(0u, ik_cf_crc32(psu1, sizeof(psu1))) ||
        !ik_cf_firmware_crc_allowed(1u, ik_cf_crc32(psu2, sizeof(psu2))) ||
        ik_cf_classify_cart(cart, sizeof(cart)) != IK_CF_CART_SUPPORTED ||
        !write_file(directory, "sl31253.rom", psu1, sizeof(psu1)) ||
        !write_file(directory, "sl31254.rom", psu2, sizeof(psu2))) {
        (void)fail("generated cart tuple or firmware identity witnesses failed");
        goto cleanup;
    }
    memset(&av, 0, sizeof(av));
    api.av_info(&av);
    {
        struct retro_game_info game;
        uint32_t before_pixels[FRAME_PIXELS];
        int16_t before_audio[STEREO_SAMPLES];
        size_t before_audio_frames;
        unsigned before_videos;
        unsigned before_batches;
        memset(&game, 0, sizeof(game));
        game.path = "generated-test-cart.bin";
        game.data = cart;
        game.size = sizeof(cart);
        if (!api.load(&game)) {
            (void)fail("test-only ROM-only cart identity did not load");
            goto cleanup;
        }
        clear_capture(false);
        api.run();
        if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u ||
            frontend.audio_frames != 792u || frontend.pixels[0] != 0u ||
            frontend.pixels[1] != UINT32_C(0x00ffffff)) {
            (void)fail("generated cart was not fetched at 0x0800 for its distinct first frame");
            goto cleanup;
        }
        memcpy(before_pixels, frontend.pixels, sizeof(before_pixels));
        memcpy(before_audio, frontend.stereo, sizeof(before_audio));
        before_audio_frames = frontend.audio_frames;
        before_videos = frontend.videos;
        before_batches = frontend.batches;

        memset(unknown, 0x7e, sizeof(unknown));
        game.path = "unknown.bin";
        game.data = unknown;
        if (api.load(&game) || frontend.videos != before_videos ||
            frontend.batches != before_batches ||
            strstr(frontend.last_log, "cart board is unknown") == NULL) {
            (void)fail("unknown raw cart did not fail distinctly without A/V callbacks");
            goto cleanup;
        }
        clear_capture(false);
        api.run();
        if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u ||
            frontend.audio_frames != 793u || before_audio_frames != 792u ||
            memcmp(frontend.pixels, before_pixels, sizeof(before_pixels)) != 0 ||
            memcmp(frontend.stereo, before_audio, sizeof(before_audio)) != 0) {
            (void)fail("rejected cart replacement changed the active machine's next frame");
            goto cleanup;
        }
        memset(&game, 0, sizeof(game));
        game.data = NULL;
        if (api.load(&game)) {
            (void)fail("empty cart content was accepted");
            goto cleanup;
        }
        {
            static const uint8_t zip[] = {'P','K',3,4};
            game.data = zip;
            game.size = sizeof(zip);
            if (api.load(&game) ||
                strstr(frontend.last_log, "recognized container") == NULL) {
                (void)fail("recognized container did not produce the malformed-media result");
                goto cleanup;
            }
        }
        oversized = (uint8_t *)malloc((size_t)IK_CF_SCAN_LIMIT + 1u);
        if (oversized == NULL) {
            (void)fail("oversize cart policy fixture allocation failed");
            goto cleanup;
        }
        memset(oversized, 0x7e, (size_t)IK_CF_SCAN_LIMIT + 1u);
        if (ik_cf_classify_cart(oversized, (size_t)IK_CF_SCAN_LIMIT + 1u) !=
            IK_CF_CART_TOO_LARGE) {
            (void)fail("cart metadata scan limit was not enforced");
            goto cleanup;
        }
        memset(&av, 0, sizeof(av));
        api.av_info(&av);
        if (av.geometry.base_width != NO_CONTENT_WIDTH ||
            av.geometry.base_height != NO_CONTENT_HEIGHT) {
            (void)fail("rejected cart replacement changed original-profile A/V");
            goto cleanup;
        }
    }
    free(oversized);
    oversized = NULL;
    if (!check_original_guest_stop(&api, directory)) goto cleanup;
    api.deinit();
    initialized = 0;
    close_module(module);
    module = NULL;

    module = open_module(production_path);
    if (module == NULL || !load_channel_api(module, &api)) {
        (void)fail("production module could not be loaded for test-identity refusal");
        goto cleanup;
    }
    memset(&frontend, 0, sizeof(frontend));
    if (!prepare_channel_frontend(directory, &api)) {
        (void)fail("frontend did not accept production Start Core support");
        goto cleanup;
    }
    initialized = 1;
    {
        struct retro_game_info generated_cart;
        memset(&generated_cart, 0, sizeof(generated_cart));
        make_cart_image(cart);
        generated_cart.path = "generated-test-cart.bin";
        generated_cart.data = cart;
        generated_cart.size = sizeof(cart);
        if (api.load(&generated_cart) ||
            strstr(frontend.last_log, "cart board is unknown") == NULL) {
            (void)fail("production module accepted the generated test cart identity");
            goto cleanup;
        }
    }
    if (api.load(NULL) || frontend.video_order != 0u || frontend.audio_order != 0u ||
        strstr(frontend.last_log, "PSU 1 sl31253.rom identity mismatch") == NULL) {
        (void)fail("production module accepted generated test firmware identities");
        goto cleanup;
    }
    api.deinit();
    initialized = 0;
    close_module(module);
    module = NULL;

    module = open_module(production_path);
    if (module == NULL || !load_channel_api(module, &api)) {
        (void)fail("production module could not be reopened for missing-directory check");
        goto cleanup;
    }
    memset(&frontend, 0, sizeof(frontend));
    if (!prepare_channel_frontend(directory, &api)) {
        (void)fail("frontend did not accept missing-directory test setup");
        goto cleanup;
    }
    initialized = 1;
    frontend.system_directory_available = 0;
    if (api.load(NULL) || strstr(frontend.last_log, "system directory is unavailable") == NULL) {
        (void)fail("missing system directory did not produce its fixed diagnostic");
        goto cleanup;
    }
    memset(&av, 0, sizeof(av));
    api.av_info(&av);
    if (av.geometry.base_width != FRAME_WIDTH || frontend.videos != 0u ||
        frontend.batches != 0u) {
        (void)fail("refused Start Core altered default A/V or emitted callbacks");
        goto cleanup;
    }
    ok = 1;
cleanup:
    free(oversized);
    if (initialized) api.deinit();
    if (module != NULL) close_module(module);
    return ok;
}

static int check_production_cart_policy(const core_api *api)
{
    static const char firmware_refusal[] = "PSU 1 sl31253.rom identity mismatch";
    static const char board_refusal[] = "cart uses a RAM or banked board";
    static const struct {
        const char *name;
        size_t size;
        uint32_t crc32;
        uint8_t suffix[4];
        const char *diagnostic;
    } cases[] = {
        /* Synthetic zero-filled data with a four-byte CRC witness. */
        {"Videocart 1", 2048u, UINT32_C(0xff4768b0),
         {0x7fu, 0x68u, 0xd0u, 0x1eu}, firmware_refusal},
        {"Video Whizball", 3072u, UINT32_C(0x65fdfe49),
         {0xd4u, 0x85u, 0xf4u, 0x24u}, firmware_refusal},
        {"Pro Football", 4096u, UINT32_C(0xa1ae99be),
         {0x9bu, 0x20u, 0xe5u, 0x9eu}, firmware_refusal},
        {"unknown 2 KiB cart", 2048u, UINT32_C(0xf1e8ba9e),
         {0u, 0u, 0u, 0u}, "cart board is unknown"},
        {"Maze RAM board", 2048u, UINT32_C(0x4d42b296),
         {0x15u, 0x7au, 0x82u, 0x5au}, board_refusal},
        {"banked multicart", 262144u, UINT32_C(0xa1ecbd58),
         {0xadu, 0x55u, 0x85u, 0xe5u}, board_refusal},
        {"Videocart 2", 2048u, UINT32_C(0x1570934b),
         {0x62u, 0x37u, 0x60u, 0xaeu}, firmware_refusal}
    };
    struct retro_game_info game = {0};
    size_t i;

    game.path = "generated-policy-witness.bin";
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint8_t *data = (uint8_t *)calloc(cases[i].size, sizeof(*data));
        if (data == NULL) return fail("could not allocate production cart policy witness");

        game.data = data;
        game.size = cases[i].size;
        memcpy(data + game.size - sizeof(cases[i].suffix),
               cases[i].suffix, sizeof(cases[i].suffix));
        frontend.last_log[0] = '\0';
        if (ik_cf_crc32(data, game.size) != cases[i].crc32 ||
            api->load(&game) ||
            strstr(frontend.last_log, cases[i].diagnostic) == NULL) {
            fprintf(stderr, "%s: expected %s, observed %s\n",
                    cases[i].name, cases[i].diagnostic, frontend.last_log);
            free(data);
            return fail("production cart policy witness failed");
        }
        free(data);
    }
    return 1;
}

static int run_production_media_refusal(const char *production_path,
                                        const char *directory)
{
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t cart[64];
    module_handle module = NULL;
    core_api api;
    struct retro_game_info game;
    struct retro_system_av_info av;
    int initialized = 0;
    int ok = 0;

    make_no_content_pair(psu1, psu2);
    make_cart_image(cart);
    if (!write_file(directory, "sl31253.rom", psu1, sizeof(psu1)) ||
        !write_file(directory, "sl31254.rom", psu2, sizeof(psu2))) {
        return fail("could not prepare generated production-refusal media");
    }
    module = open_module(production_path);
    if (module == NULL || !load_channel_api(module, &api)) {
        (void)fail("production module could not be opened for the refusal mode");
        goto cleanup;
    }
    memset(&frontend, 0, sizeof(frontend));
    if (!prepare_channel_frontend(directory, &api)) {
        (void)fail("frontend did not accept Start Core support in refusal mode");
        goto cleanup;
    }
    initialized = 1;
    if (api.load(NULL) ||
        strstr(frontend.last_log, "PSU 1 sl31253.rom identity mismatch") == NULL) {
        (void)fail("production module accepted generated firmware identities");
        goto cleanup;
    }
    memset(&game, 0, sizeof(game));
    game.path = "generated-test-cart.bin";
    game.data = cart;
    game.size = sizeof(cart);
    if (api.load(&game) || strstr(frontend.last_log, "cart board is unknown") == NULL) {
        (void)fail("production module accepted a generated cart identity");
        goto cleanup;
    }
    if (!check_production_cart_policy(&api)) goto cleanup;
    if (!remove_file(directory, "sl31253.rom") || api.load(NULL) ||
        strstr(frontend.last_log, "PSU 1 sl31253.rom is missing") == NULL) {
        (void)fail("absent firmware did not produce the slot-specific refusal");
        goto cleanup;
    }
    frontend.system_directory_available = 0;
    if (api.load(NULL) || strstr(frontend.last_log, "system directory is unavailable") == NULL) {
        (void)fail("missing system directory did not produce its fixed refusal");
        goto cleanup;
    }
    memset(&av, 0, sizeof(av));
    api.av_info(&av);
    if (av.geometry.base_width != FRAME_WIDTH || frontend.videos != 0u ||
        frontend.batches != 0u) {
        (void)fail("production media refusals changed default A/V or emitted callbacks");
        goto cleanup;
    }
    ok = 1;
cleanup:
    if (initialized) api.deinit();
    if (module != NULL) close_module(module);
    return ok;
}

static void clear_capture(bool pressed)
{
    frontend.sequence = frontend.polls = frontend.inputs = frontend.videos = 0u;
    frontend.batches = frontend.scalars = 0u;
    frontend.poll_order = frontend.input_order = frontend.video_order = frontend.audio_order = 0u;
    frontend.latency_event_count = 0u;
    frontend.audio_frames = 0u;
    frontend.callback_error = 0;
    frontend.pressed = pressed;
    frontend.joypad_pressed[0] = pressed ?
        (1u << RETRO_DEVICE_ID_JOYPAD_A) : 0u;
    frontend.joypad_pressed[1] = 0u;
    memset(frontend.pixels, 0, sizeof(frontend.pixels));
    memset(frontend.stereo, 0, sizeof(frontend.stereo));
    memset(frontend.scalar, 0, sizeof(frontend.scalar));
}

static int assert_frame(uint32_t dynamic_pixel, bool scalar_audio)
{
    static const size_t samples[] = {0u, 9u, 10u, 11u, 63u, 64u, 139u};
    static const int16_t expected[] = {0, 0, 0, 8192, 8192, -8192, 8192};
    size_t frames;
    size_t index;
    if (frontend.callback_error || frontend.polls != 1u || frontend.inputs != 1u ||
        frontend.videos != 1u || frontend.poll_order == 0u ||
        frontend.poll_order >= frontend.input_order ||
        frontend.input_order >= frontend.video_order ||
        frontend.input_order >= frontend.audio_order) {
        return fail("input polling/state read did not precede exactly one A/V callback");
    }
    if (frontend.pixels[3u * FRAME_WIDTH + 2u] != UINT32_C(0x000000ff) ||
        frontend.pixels[3u * FRAME_WIDTH + 3u] != UINT32_C(0) ||
        frontend.pixels[63u * FRAME_WIDTH + 127u] != UINT32_C(0x00ffffff) ||
        frontend.pixels[10u * FRAME_WIDTH + 10u] != dynamic_pixel) {
        fprintf(stderr, "observed pixels: blue=%08x black=%08x edge=%08x input=%08x expected-input=%08x\n",
                (unsigned)frontend.pixels[3u * FRAME_WIDTH + 2u],
                (unsigned)frontend.pixels[3u * FRAME_WIDTH + 3u],
                (unsigned)frontend.pixels[63u * FRAME_WIDTH + 127u],
                (unsigned)frontend.pixels[10u * FRAME_WIDTH + 10u],
                (unsigned)dynamic_pixel);
        return fail("literal XRGB8888 palette or input-dependent pixel mismatch");
    }
    if (scalar_audio) {
        if (frontend.scalars != 800u || frontend.batches != 0u) {
            return fail("scalar audio fallback did not deliver exactly 800 frames");
        }
        frames = frontend.scalars;
    } else {
        if (frontend.batches != 1u || frontend.scalars != 0u ||
            frontend.audio_frames < 800u || frontend.audio_frames > MAX_AUDIO_FRAMES) {
            return fail("bounded batch audio callback delivery was invalid");
        }
        frames = frontend.audio_frames;
    }
    for (index = 0u; index < sizeof(samples) / sizeof(samples[0]); ++index) {
        size_t sample = samples[index];
        if (sample >= frames || frontend.stereo[sample * 2u] != expected[index] ||
            frontend.stereo[sample * 2u + 1u] != expected[index]) {
            return fail("literal stereo signed-PCM witness mismatch");
        }
    }
    return 1;
}

/* One retro_run of a stopped guest: the picture is held and audio is silent. */
static int assert_held_frame(core_api *api, const uint32_t *held, size_t pixels)
{
    size_t i;
    clear_capture(false);
    api->run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u ||
        frontend.audio_frames < 700u ||
        memcmp(frontend.pixels, held, pixels * sizeof(*held)) != 0) {
        return fail("stopped guest did not present the held picture and audio");
    }
    for (i = 0u; i < frontend.audio_frames * 2u; ++i) {
        if (frontend.stereo[i] != 0) return fail("stopped guest audio was not silent");
    }
    return 1;
}

static int check_diagnostic_guest_stop(core_api *api, const uint8_t *image)
{
    /* White pixel at (0,63) with the tone on, then 16-Phi port reads to the
     * end of the image: one complete frame, then an unmapped fetch. */
    static const uint8_t setup[] = {0x20u, 0x00u, 0xb1u, 0x20u, 0xc0u, 0xb5u,
                                    0x20u, 0x20u, 0xb0u};
    static uint8_t stopping[FIXTURE_SIZE];
    static uint32_t held[FRAME_PIXELS];
    static const uint32_t black[FRAME_PIXELS] = {0u};
    struct retro_game_info game = {NULL, stopping, sizeof(stopping), NULL};
    unsigned logs;
    unsigned run;

    memcpy(stopping, image, sizeof(stopping));
    memset(stopping + 4u, 0xa4, sizeof(stopping) - 4u);
    memcpy(stopping + 4u, setup, sizeof(setup));
    if (!api->load(&game)) return fail("stopping image was not loaded");
    logs = frontend.log_count;
    clear_capture(false);
    api->run();
    if (frontend.videos != 1u || frontend.log_count != logs ||
        frontend.pixels[63u * FRAME_WIDTH] != UINT32_C(0x00ffffff) ||
        frontend.stereo[200u] == 0) {
        return fail("stopping image did not present its first frame");
    }
    memcpy(held, frontend.pixels, sizeof(held));
    for (run = 0u; run < 3u; ++run) {
        if (!assert_held_frame(api, held, FRAME_PIXELS)) return 0;
    }
    if (frontend.log_count != logs + 1u ||
        strstr(frontend.last_log, "guest stopped: unmapped_fetch") == NULL) {
        return fail("guest stop was not logged exactly once");
    }
    api->reset();
    clear_capture(false);
    api->run();
    if (frontend.videos != 1u || frontend.stereo[200u] == 0 ||
        frontend.log_count != logs + 1u ||
        !assert_held_frame(api, held, FRAME_PIXELS) ||
        frontend.log_count != logs + 2u) {
        return fail("reset did not clear the guest stop");
    }
    /* A stop before the first frame must not show the previous picture. */
    stopping[4] = 0x2du;
    if (!api->load(&game) || !assert_held_frame(api, black, FRAME_PIXELS) ||
        !assert_held_frame(api, black, FRAME_PIXELS) ||
        frontend.log_count != logs + 3u ||
        strstr(frontend.last_log, "guest stopped: illegal_opcode") == NULL) {
        return fail("stop before the first frame was not presented as black");
    }
    return 1;
}

/* Independent 64-bit audio oracles: literal constants from the timing model,
 * never machine internals. Original profile uses 96000 * 29568 / 3579545;
 * the IKD1 diagnostic profile uses 48000 * 1001 / 60000. */
static uint64_t original_expected_samples(uint64_t frames)
{
    return frames * UINT64_C(96000) * UINT64_C(29568) / UINT64_C(3579545);
}

static uint64_t diagnostic_expected_samples(uint64_t frames)
{
    return frames * UINT64_C(48000) * UINT64_C(1001) / UINT64_C(60000);
}

static int assert_latency_run(void)
{
    if (frontend.callback_error != 0) {
        return fail("latency contract run recorded a callback error");
    }
    if (frontend.polls != 1u) {
        return fail("latency contract run did not poll input exactly once");
    }
    if (frontend.videos != 1u) {
        return fail("latency contract run did not present exactly one video frame");
    }
    if (frontend.batches != 1u) {
        return fail("latency contract run did not present exactly one audio batch");
    }
    if (frontend.scalars != 0u) {
        return fail("latency contract run used scalar audio instead of a batch");
    }
    if (frontend.latency_event_count != 4u ||
        frontend.latency_events[0] != LATENCY_STAGE_POLL ||
        frontend.latency_events[1] != LATENCY_STAGE_INPUT ||
        frontend.latency_events[2] != LATENCY_STAGE_VIDEO ||
        frontend.latency_events[3] != LATENCY_STAGE_AUDIO_BATCH) {
        return fail("latency contract callback order was not POLL, INPUT, VIDEO, AUDIO_BATCH");
    }
    if (!(frontend.poll_order < frontend.input_order &&
          frontend.input_order < frontend.video_order &&
          frontend.input_order < frontend.audio_order)) {
        return fail("latency contract callback order stamps were not poll, input, video, batch");
    }
    return 1;
}

static uint64_t frame_hash(const void *bytes, size_t size)
{
    const uint8_t *data = (const uint8_t *)bytes;
    uint64_t hash = UINT64_C(14695981039346656037);
    size_t index;

    for (index = 0u; index < size; ++index) {
        hash ^= (uint64_t)data[index];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

/* 1-based index of the first unequal pair, or 0 when every pair matches. */
static size_t first_differing_frame(const uint64_t *candidate,
                                    const uint64_t *baseline, size_t frames)
{
    size_t index;

    for (index = 0u; index < frames; ++index) {
        if (candidate[index] != baseline[index]) {
            return index + 1u;
        }
    }
    return 0u;
}

static int capture_native_frames(const uint8_t *image, bool apply_input,
                                 uint64_t *hashes)
{
    enum { FRAMES = 600, INPUT_FRAME_INDEX = 1 };
    static uint8_t rgb[IK_VIDEO_BUFFER_SIZE];
    ik_machine *machine = NULL;
    ik_allocator allocator = {0};
    ik_run_result run;
    ik_video_info info;
    size_t frame;
    int ok = 0;

    if (ik_machine_create(&machine, allocator) != IK_STATUS_OK) {
        return fail("latency contract native machine creation failed");
    }
    if (ik_machine_load(machine, image, FIXTURE_SIZE) != IK_STATUS_OK ||
        ik_machine_cold_reset(machine) != IK_STATUS_OK) {
        (void)fail("latency contract native machine load or reset failed");
        goto cleanup;
    }
    for (frame = 1u; frame <= (size_t)FRAMES; ++frame) {
        uint8_t pressed = apply_input && frame >= (size_t)INPUT_FRAME_INDEX ? 1u : 0u;
        if (ik_machine_set_input(machine, pressed) != IK_STATUS_OK ||
            ik_machine_run(machine, UINT64_C(100000), &run) != IK_STATUS_OK ||
            run.stop_reason != IK_STOP_FRAME || !run.frame_completed) {
            (void)fail("latency contract native frame did not complete");
            goto cleanup;
        }
        if (ik_machine_video(machine, rgb, sizeof(rgb), &info) != IK_STATUS_OK) {
            (void)fail("latency contract native video copy failed");
            goto cleanup;
        }
        hashes[frame - 1u] = frame_hash(rgb, (size_t)info.width * info.height *
                                             (size_t)IK_VIDEO_BYTES_PER_PIXEL);
    }
    ok = 1;
cleanup:
    ik_machine_destroy(machine);
    return ok;
}

static int capture_libretro_frames(core_api *api, const uint8_t *image,
                                   bool apply_input, uint64_t *hashes)
{
    enum { FRAMES = 600, INPUT_FRAME_INDEX = 1 };
    struct retro_game_info game;
    size_t frame;

    memset(&game, 0, sizeof(game));
    game.data = image;
    game.size = FIXTURE_SIZE;
    if (!api->load(&game)) {
        return fail("latency contract libretro fixture reload failed");
    }
    api->reset();
    for (frame = 1u; frame <= (size_t)FRAMES; ++frame) {
        clear_capture((bool)(apply_input && frame >= (size_t)INPUT_FRAME_INDEX));
        api->run();
        if (frontend.callback_error != 0 || frontend.videos != 1u) {
            return fail("latency contract libretro run did not present one video frame");
        }
        hashes[frame - 1u] = frame_hash(frontend.pixels,
                                        FRAME_PIXELS * sizeof(frontend.pixels[0]));
    }
    return 1;
}

/* The IKD1 guest executes INS 1 once at cartridge offset 0x03a and then
 * self-loops, so only frame 1 observes input. Both implementations apply the
 * scripted input before run 1 and must first diverge at index 1. Only the
 * first differing index is compared: native is RGB24, libretro XRGB8888. */
static int check_input_response(core_api *api, const uint8_t *image)
{
    enum { FRAMES = 600, INPUT_FRAME_INDEX = 1 };
    static uint64_t native_input[FRAMES];
    static uint64_t native_baseline[FRAMES];
    static uint64_t libretro_input[FRAMES];
    static uint64_t libretro_baseline[FRAMES];
    size_t native_index;
    size_t libretro_index;

    if (!capture_native_frames(image, true, native_input) ||
        !capture_native_frames(image, false, native_baseline) ||
        !capture_libretro_frames(api, image, true, libretro_input) ||
        !capture_libretro_frames(api, image, false, libretro_baseline)) {
        return 0;
    }
    native_index = first_differing_frame(native_input, native_baseline, (size_t)FRAMES);
    libretro_index = first_differing_frame(libretro_input, libretro_baseline,
                                           (size_t)FRAMES);
    if (native_index == 0u || libretro_index == 0u ||
        native_index != (size_t)INPUT_FRAME_INDEX ||
        libretro_index != (size_t)INPUT_FRAME_INDEX) {
        return fail("libretro input response frame index did not match the native trace");
    }
    return 1;
}

/* Deterministic, host-free latency contract: one video callback and one exact
 * audio batch per run, pinned callback order, cumulative rational accounting,
 * the stopped-guest path, and frame-index-equal input response. No clock,
 * sleep or host-FPS value is read. */static int run_latency_contract(const char *module_path, const char *fixture_path,
                                const char *directory)
{
    enum { CONTRACT_RUNS = 600 };
    static const uint8_t setup[] = {0x20u, 0x00u, 0xb1u, 0x20u, 0xc0u, 0xb5u,
                                    0x20u, 0x20u, 0xb0u};
    uint8_t image[FIXTURE_SIZE];
    static uint8_t stopping[FIXTURE_SIZE];
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    module_handle module = NULL;
    core_api api;
    struct retro_game_info game;
    struct retro_game_info stopped_game;
    uint64_t original_sum = 0u;
    uint64_t diagnostic_sum = 0u;
    unsigned logs;
    unsigned run;
    size_t sample;
    int initialized = 0;
    int ok = 0;

    if (!read_fixture(fixture_path, image)) {
        return 0;
    }
    make_no_content_pair(psu1, psu2);
    if (!write_file(directory, "sl31253.rom", psu1, sizeof(psu1)) ||
        !write_file(directory, "sl31254.rom", psu2, sizeof(psu2))) {
        return fail("latency contract could not write the generated firmware pair");
    }
    module = open_module(module_path);
    if (module == NULL || !load_channel_api(module, &api)) {
        (void)fail("latency contract module could not be loaded");
        goto cleanup;
    }
    memset(&frontend, 0, sizeof(frontend));
    if (!prepare_channel_frontend(directory, &api)) {
        (void)fail("latency contract frontend did not accept Start Core support");
        goto cleanup;
    }
    initialized = 1;

    /* Original profile: 600 no-content frames, 792/793 samples each. */
    if (!api.load(NULL)) {
        (void)fail("latency contract original-profile firmware did not load");
        goto cleanup;
    }
    logs = frontend.log_count;
    for (run = 0u; run < (unsigned)CONTRACT_RUNS; ++run) {
        clear_capture(false);
        api.run();
        if (!assert_latency_run()) goto cleanup;
        if (frontend.audio_frames != 792u && frontend.audio_frames != 793u) {
            (void)fail("latency contract original-profile batch was not 792 or 793 samples");
            goto cleanup;
        }
        original_sum += (uint64_t)frontend.audio_frames;
    }
    if (original_sum != original_expected_samples(CONTRACT_RUNS)) {
        (void)fail("latency contract original-profile cumulative samples missed the rational oracle");
        goto cleanup;
    }
    if (frontend.log_count != logs) {
        (void)fail("latency contract original-profile run logged a guest stop");
        goto cleanup;
    }

    /* IKD1 diagnostic profile: 600 frames, 800/801 samples each. */
    memset(&game, 0, sizeof(game));
    game.data = image;
    game.size = FIXTURE_SIZE;
    frontend.expected_width = FRAME_WIDTH;
    frontend.expected_height = FRAME_HEIGHT;
    if (!api.load(&game)) {
        (void)fail("latency contract diagnostic fixture did not load");
        goto cleanup;
    }
    api.reset();
    logs = frontend.log_count;
    for (run = 0u; run < (unsigned)CONTRACT_RUNS; ++run) {
        clear_capture(false);
        api.run();
        if (!assert_latency_run()) goto cleanup;
        if (frontend.audio_frames != 800u && frontend.audio_frames != 801u) {
            (void)fail("latency contract diagnostic batch was not 800 or 801 samples");
            goto cleanup;
        }
        diagnostic_sum += (uint64_t)frontend.audio_frames;
    }
    if (diagnostic_sum != diagnostic_expected_samples(CONTRACT_RUNS)) {
        (void)fail("latency contract diagnostic cumulative samples missed the rational oracle");
        goto cleanup;
    }
    if (frontend.log_count != logs) {
        (void)fail("latency contract diagnostic run logged a guest stop");
        goto cleanup;
    }

    if (!check_input_response(&api, image)) goto cleanup;

    /* Stopped guest: one video and one silent 801-sample batch per run, the
     * stop logged once, and no per-frame batch rule applied. */
    memcpy(stopping, image, sizeof(stopping));
    memset(stopping + 4u, 0xa4, sizeof(stopping) - 4u);
    memcpy(stopping + 4u, setup, sizeof(setup));
    memset(&stopped_game, 0, sizeof(stopped_game));
    stopped_game.data = stopping;
    stopped_game.size = sizeof(stopping);
    if (!api.load(&stopped_game)) {
        (void)fail("latency contract stopping image did not load");
        goto cleanup;
    }
    logs = frontend.log_count;
    clear_capture(false);
    api.run();
    if (!assert_latency_run()) goto cleanup;
    clear_capture(false);
    api.run();
    if (!assert_latency_run() || frontend.audio_frames != 801u ||
        frontend.log_count != logs + 1u ||
        strstr(frontend.last_log, "guest stopped") == NULL) {
        (void)fail("latency contract stopped guest did not present one video and one 801-sample batch");
        goto cleanup;
    }
    /* The stopped batch must be silence, not merely the right length. */
    for (sample = 0u; sample < frontend.audio_frames * 2u; ++sample) {
        if (frontend.stereo[sample] != 0) {
            (void)fail("latency contract stopped guest audio was not silent");
            goto cleanup;
        }
    }
    ok = 1;
cleanup:
    if (initialized) api.deinit();
    if (module != NULL) close_module(module);
    return ok;
}

/* The four identities the hand table carried before the catalog. They stay as
 * explicit exclusions so the load-path witnesses are never one of them. */
static int is_legacy_identity(size_t size, uint32_t crc32)
{
    return (size == 2048u && (crc32 == UINT32_C(0xff4768b0) ||
                              crc32 == UINT32_C(0x1570934b))) ||
           (size == 3072u && crc32 == UINT32_C(0x65fdfe49)) ||
           (size == 4096u && crc32 == UINT32_C(0xa1ae99be));
}

static uint32_t crc_update(uint32_t crc, const uint8_t *data, size_t size)
{
    size_t i;
    unsigned bit;
    for (i = 0u; i < size; ++i) {
        crc ^= data[i];
        for (bit = 0u; bit < 8u; ++bit) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1u) ^ (UINT32_C(0xedb88320) & mask);
        }
    }
    return crc;
}

static uint32_t crc_with_tail(const uint8_t *prefix, size_t prefix_size, uint32_t word)
{
    uint8_t tail[4];
    uint32_t crc = UINT32_C(0xffffffff);
    tail[0] = (uint8_t)(word & 0xffu);
    tail[1] = (uint8_t)((word >> 8u) & 0xffu);
    tail[2] = (uint8_t)((word >> 16u) & 0xffu);
    tail[3] = (uint8_t)((word >> 24u) & 0xffu);
    crc = crc_update(crc, prefix, prefix_size);
    crc = crc_update(crc, tail, sizeof(tail));
    return ~crc;
}

/* GF(2) solve for the final four bytes so the image hashes to the catalog
 * tuple. The filler is 0x2b, which is not a recognized container magic. */
static int solve_crc_tail(uint8_t *image, size_t size, uint32_t target)
{
    uint32_t base;
    uint32_t columns[32];
    uint32_t basis_value[32] = {0u};
    uint32_t basis_mask[32] = {0u};
    int basis_set[32] = {0};
    uint32_t want;
    uint32_t word = 0u;
    unsigned bit;

    if (size < 4u) return 0;
    base = crc_with_tail(image, size - 4u, 0u);
    for (bit = 0u; bit < 32u; ++bit) {
        columns[bit] = crc_with_tail(image, size - 4u, (uint32_t)1u << bit) ^ base;
    }
    for (bit = 0u; bit < 32u; ++bit) {
        uint32_t column = columns[bit];
        uint32_t mask = (uint32_t)1u << bit;
        while (column != 0u) {
            unsigned top = 31u;
            while ((column & ((uint32_t)1u << top)) == 0u) --top;
            if (!basis_set[top]) {
                basis_value[top] = column;
                basis_mask[top] = mask;
                basis_set[top] = 1;
                break;
            }
            column ^= basis_value[top];
            mask ^= basis_mask[top];
        }
    }
    want = target ^ base;
    while (want != 0u) {
        unsigned top = 31u;
        while ((want & ((uint32_t)1u << top)) == 0u) --top;
        if (!basis_set[top]) return 0;
        want ^= basis_value[top];
        word ^= basis_mask[top];
    }
    image[size - 4u] = (uint8_t)(word & 0xffu);
    image[size - 3u] = (uint8_t)((word >> 8u) & 0xffu);
    image[size - 2u] = (uint8_t)((word >> 16u) & 0xffu);
    image[size - 1u] = (uint8_t)((word >> 24u) & 0xffu);
    return ik_cf_crc32(image, size) == target;
}

static int forge_crc(uint8_t *image, size_t size, uint32_t target)
{
    if (size < 4u) return 0;
    memset(image, 0x2b, size);
    return solve_crc_tail(image, size, target);
}

/* A tiny original-profile program the forged admitted cart runs. It selects a
 * visible cell (x=10, y=10) and a non-zero line palette via the two control
 * cells, then cycles that cell's colour with a scratchpad counter. One loop
 * iteration retires 94 Phi; a 29568-Phi frame advances the counter by 314 or
 * 315, so the low two colour bits change every frame and a no-op state restore
 * cannot pass the replay comparison. The tail solver rewrites the final four
 * bytes, which stay outside the program. */
static const uint8_t admitted_cart_program[] = {
    /* y = 10 (tone off) */
    0x20u, 0x35u, 0xb5u,
    /* x = 125, colour 2: control cell selects line palette 1 */
    0x20u, 0x02u, 0xb4u, 0x20u, 0x7fu, 0xb1u,
    0x20u, 0x00u, 0xb0u, 0x20u, 0x20u, 0xb0u,
    /* x = 126, colour 0 */
    0x20u, 0x01u, 0xb4u, 0x20u, 0xffu, 0xb1u,
    0x20u, 0x00u, 0xb0u, 0x20u, 0x20u, 0xb0u,
    /* x = 10: the cycling data cell */
    0x20u, 0x75u, 0xb4u,
    /* loop: increment r0, colour = counter & 3, write the data cell */
    0x40u, 0x1fu, 0x50u, 0x15u, 0x13u, 0x13u, 0x18u, 0xb1u,
    0x20u, 0x00u, 0xb0u, 0x20u, 0x20u, 0xb0u,
    0x29u, 0x08u, 0x1eu
};

/* Fill the image with NOPs, copy the program at the cart base, then solve the
 * CRC in the unused tail. */
static int forge_program_crc(uint8_t *image, size_t size, uint32_t target,
                             const uint8_t *program, size_t program_size)
{
    if (program_size + 4u > size) return 0;
    memset(image, 0x2b, size);
    memcpy(image, program, program_size);
    return solve_crc_tail(image, size, target);
}

/* Two non-legacy standard identities, distinct in size where the catalog
 * allows it, selected by tuple rather than by row index. */
static int select_admitted_pair(const ik_cf_identity **first,
                                const ik_cf_identity **second)
{
    size_t i;
    *first = NULL;
    *second = NULL;
    for (i = 0u; i < IK_CF_STANDARD_CART_COUNT; ++i) {
        const ik_cf_identity *entry = &ik_cf_standard_carts[i];
        if (is_legacy_identity(entry->size, entry->crc32)) continue;
        if (*first == NULL) {
            *first = entry;
        } else if (entry->size != (*first)->size) {
            *second = entry;
            break;
        }
    }
    return *first != NULL && *second != NULL;
}

static void synthetic_name(char *name, size_t capacity, size_t size, uint32_t crc32)
{
    (void)snprintf(name, capacity, "synthetic-%u-%08x.bin",
                   (unsigned)size, (unsigned)crc32);
}

static int run_catalog_load_path(const char *module_path, const char *directory)
{
    const ik_cf_identity *first = NULL;
    const ik_cf_identity *second = NULL;
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    static uint8_t first_state[IK_MACHINE_STATE_SIZE];
    static uint8_t before_state[IK_MACHINE_STATE_SIZE];
    static uint8_t after_state[IK_MACHINE_STATE_SIZE];
    static uint32_t pre_save_pixels[NO_CONTENT_WIDTH * NO_CONTENT_HEIGHT];
    static uint32_t replay_pixels[NO_CONTENT_WIDTH * NO_CONTENT_HEIGHT];
    static int16_t replay_audio[STEREO_SAMPLES];
    static size_t replay_frames;
    uint8_t *first_image = NULL;
    uint8_t *second_image = NULL;
    char first_name[64];
    char second_name[64];
    module_handle module = NULL;
    core_api api;
    struct retro_game_info first_game;
    struct retro_game_info second_game;
    unsigned logs;
    size_t i;
    int initialized = 0;
    int ok = 0;

    if (!select_admitted_pair(&first, &second)) {
        return fail("catalog load path could not select two non-legacy admitted identities");
    }
    /* The cart pair jumps straight to the cartridge, so the forged admitted
     * image actually executes. A no-content pair would park in firmware and
     * leave the cart unread. */
    make_cart_pair(psu1, psu2);
    if (!write_file(directory, "sl31253.rom", psu1, sizeof(psu1)) ||
        !write_file(directory, "sl31254.rom", psu2, sizeof(psu2))) {
        return fail("catalog load path could not write the generated firmware pair");
    }
    first_image = (uint8_t *)malloc(first->size);
    second_image = (uint8_t *)malloc(second->size);
    if (first_image == NULL || second_image == NULL) {
        (void)fail("catalog load path could not allocate forged images");
        goto cleanup;
    }
    if (!forge_program_crc(first_image, first->size, first->crc32,
                           admitted_cart_program, sizeof(admitted_cart_program)) ||
        !forge_crc(second_image, second->size, second->crc32)) {
        (void)fail("catalog load path could not forge a catalog CRC");
        goto cleanup;
    }
    synthetic_name(first_name, sizeof(first_name), first->size, first->crc32);
    synthetic_name(second_name, sizeof(second_name), second->size, second->crc32);
    if (!write_file(directory, first_name, first_image, first->size) ||
        !write_file(directory, second_name, second_image, second->size)) {
        (void)fail("catalog load path could not write the forged images");
        goto cleanup;
    }

    module = open_module(module_path);
    if (module == NULL || !load_channel_api(module, &api)) {
        (void)fail("catalog load path module could not be loaded");
        goto cleanup;
    }
    LOAD_SYMBOL(module, "retro_serialize_size", api.serialize_size);
    LOAD_SYMBOL(module, "retro_serialize", api.serialize);
    LOAD_SYMBOL(module, "retro_unserialize", api.unserialize);
    memset(&frontend, 0, sizeof(frontend));
    if (!prepare_channel_frontend(directory, &api)) {
        (void)fail("catalog load path frontend did not accept Start Core support");
        goto cleanup;
    }
    initialized = 1;

    memset(&first_game, 0, sizeof(first_game));
    first_game.path = first_name;
    first_game.data = first_image;
    first_game.size = first->size;
    if (!api.load(&first_game)) {
        (void)fail("newly admitted identity did not load through retro_load_game");
        goto cleanup;
    }
    clear_capture(false);
    api.run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u) {
        (void)fail("newly admitted identity did not present one picture and one audio batch");
        goto cleanup;
    }
    /* The cart program changes a visible cell every frame. Capture the frame
     * this state belongs to so the replay comparison below cannot pass when a
     * restore is a no-op on a constant picture. */
    memcpy(pre_save_pixels, frontend.pixels, sizeof(pre_save_pixels));

    /* Save at frame N, run to N+1, then restore and replay that next frame
     * byte for byte. This is the deterministic save/replay pair EVID-05 needs
     * at the ABI boundary. */
    if (api.serialize_size() != IK_MACHINE_STATE_SIZE ||
        !api.serialize(first_state, sizeof(first_state))) {
        (void)fail("newly admitted identity state save was refused");
        goto cleanup;
    }
    clear_capture(false);
    api.run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u) {
        (void)fail("newly admitted identity replay reference frame was incomplete");
        goto cleanup;
    }
    memcpy(replay_pixels, frontend.pixels, sizeof(replay_pixels));
    memcpy(replay_audio, frontend.stereo, sizeof(replay_audio));
    replay_frames = frontend.audio_frames;
    /* A no-op restore would continue from frame N+1 and present frame N+2.
     * Require the reference frame to differ from the saved frame so the
     * equality check below proves the restore, not a constant picture. */
    if (memcmp(pre_save_pixels, replay_pixels, sizeof(pre_save_pixels)) == 0) {
        (void)fail("forged admitted cart did not change its picture between frames");
        goto cleanup;
    }
    if (!api.unserialize(first_state, sizeof(first_state))) {
        (void)fail("newly admitted identity state load was refused");
        goto cleanup;
    }
    clear_capture(false);
    api.run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u ||
        frontend.audio_frames != replay_frames ||
        memcmp(frontend.pixels, replay_pixels, sizeof(replay_pixels)) != 0 ||
        memcmp(frontend.stereo, replay_audio, sizeof(replay_audio)) != 0) {
        (void)fail("state load did not reproduce the admitted identity's next frame");
        goto cleanup;
    }
    /* The restored machine must also keep evolving: the next frame differs
     * from the replayed one, so the equality above is not a held picture. */
    clear_capture(false);
    api.run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u ||
        memcmp(frontend.pixels, replay_pixels, sizeof(replay_pixels)) == 0) {
        (void)fail("restored admitted identity held the replayed frame instead of evolving");
        goto cleanup;
    }

    memset(&second_game, 0, sizeof(second_game));
    second_game.path = second_name;
    second_game.data = second_image;
    second_game.size = second->size;
    if (!api.load(&second_game)) {
        (void)fail("second newly admitted identity did not load through retro_load_game");
        goto cleanup;
    }
    clear_capture(false);
    api.run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u) {
        (void)fail("second newly admitted identity did not present one picture and one audio batch");
        goto cleanup;
    }

    /* A state saved under the first admitted cartridge must be refused under
     * the second, logged once, and leave the running machine unchanged. */
    if (!api.serialize(before_state, sizeof(before_state))) {
        (void)fail("cross-cart before-state save was refused");
        goto cleanup;
    }
    logs = frontend.log_count;
    if (api.unserialize(first_state, sizeof(first_state)) ||
        frontend.log_count != logs + 1u ||
        strstr(frontend.last_log, "state_media") == NULL) {
        (void)fail("cross-cart state was not refused with exactly one state-media diagnostic");
        goto cleanup;
    }
    if (!api.serialize(after_state, sizeof(after_state)) ||
        memcmp(before_state, after_state, sizeof(before_state)) != 0) {
        (void)fail("cross-cart state refusal changed the running machine");
        goto cleanup;
    }
    clear_capture(false);
    api.run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u) {
        (void)fail("machine did not keep running after a cross-cart state refusal");
        goto cleanup;
    }

    for (i = 0u; i < IK_CF_NONSTANDARD_CART_COUNT; ++i) {
        const ik_cf_identity *entry = &ik_cf_nonstandard_carts[i];
        const char *reason = ik_cf_identity_board_reason(entry->size, entry->crc32);
        uint8_t *image = (uint8_t *)malloc(entry->size);
        char name[64];
        struct retro_game_info game;
        if (image == NULL) {
            (void)fail("catalog load path could not allocate a non-standard witness");
            goto cleanup;
        }
        if (!forge_crc(image, entry->size, entry->crc32)) {
            free(image);
            (void)fail("catalog load path could not forge a non-standard CRC");
            goto cleanup;
        }
        synthetic_name(name, sizeof(name), entry->size, entry->crc32);
        if (!write_file(directory, name, image, entry->size)) {
            free(image);
            (void)fail("catalog load path could not write a non-standard witness");
            goto cleanup;
        }
        memset(&game, 0, sizeof(game));
        game.path = name;
        game.data = image;
        game.size = entry->size;
        frontend.last_log[0] = '\0';
        if (api.load(&game) ||
            strstr(frontend.last_log, "cart uses a RAM or banked board") == NULL ||
            reason == NULL || strstr(frontend.last_log, reason) == NULL) {
            fprintf(stderr, "%s: expected a board refusal, observed %s\n",
                    entry->name, frontend.last_log);
            free(image);
            (void)fail("non-standard identity was not refused with its board reason");
            goto cleanup;
        }
        free(image);
    }
    ok = 1;
cleanup:
    free(first_image);
    free(second_image);
    if (initialized) api.deinit();
    if (module != NULL) close_module(module);
    return ok;
}

static int check_state_contract(core_api *api, const uint8_t *image)
{
    static uint8_t state[IK_MACHINE_STATE_SIZE];
    static uint8_t padded[IK_MACHINE_STATE_SIZE + 64u];
    static uint8_t snapshot[IK_MACHINE_STATE_SIZE + 64u];
    static uint8_t before[IK_MACHINE_STATE_SIZE];
    static uint8_t after[IK_MACHINE_STATE_SIZE];
    static uint8_t corrupt[IK_MACHINE_STATE_SIZE];
    static uint8_t saved_first[IK_MACHINE_STATE_SIZE];
    static uint8_t other_image[FIXTURE_SIZE];
    static uint32_t expected_pixels[FRAME_PIXELS];
    static int16_t expected_audio[STEREO_SAMPLES];
    static size_t expected_frames;
    static uint32_t padded_pixels[FRAME_PIXELS];
    static int16_t padded_audio[STEREO_SAMPLES];
    static size_t padded_frames;
    struct retro_game_info other_game;
    unsigned logs;
    size_t index;

    if (api->serialize_size() != IK_MACHINE_STATE_SIZE) {
        return fail("serialize size was not the native state size while content was loaded");
    }
    clear_capture(false);
    api->run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u) {
        return fail("state contract save frame did not present one picture and one audio batch");
    }
    if (!api->serialize(state, sizeof(state))) {
        return fail("exact-size state save was refused");
    }
    clear_capture(false);
    api->run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u) {
        return fail("uninterrupted reference frame did not present one picture and one audio batch");
    }
    memcpy(expected_pixels, frontend.pixels, sizeof(expected_pixels));
    memcpy(expected_audio, frontend.stereo, sizeof(expected_audio));
    expected_frames = frontend.audio_frames;
    if (!api->unserialize(state, sizeof(state))) {
        return fail("exact-size state load was refused");
    }
    clear_capture(false);
    api->run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u ||
        frontend.audio_frames != expected_frames ||
        memcmp(frontend.pixels, expected_pixels, sizeof(expected_pixels)) != 0 ||
        memcmp(frontend.stereo, expected_audio, sizeof(expected_audio)) != 0) {
        return fail("state load did not reproduce the uninterrupted next frame");
    }
    if (api->serialize_size() != IK_MACHINE_STATE_SIZE) {
        return fail("serialize size changed across a load");
    }
    api->reset();
    if (api->serialize_size() != IK_MACHINE_STATE_SIZE) {
        return fail("serialize size changed across a reset");
    }

    /* Padded save: the adapter owns the tail beyond the native state. Save a
     * fresh state first, because the Task 1 state predates the reset and its
     * reference frame. */
    if (!api->serialize(state, sizeof(state))) {
        return fail("padded-save reference state save was refused");
    }
    memset(padded, 0xa5, sizeof(padded));
    if (!api->serialize(padded, sizeof(padded))) {
        return fail("save into a larger caller buffer was refused");
    }
    if (memcmp(padded, state, IK_MACHINE_STATE_SIZE) != 0) {
        return fail("padded save did not write the exact state bytes");
    }
    for (index = IK_MACHINE_STATE_SIZE; index < sizeof(padded); ++index) {
        if (padded[index] != 0u) {
            return fail("padded save did not zero the tail beyond the state size");
        }
    }
    clear_capture(false);
    api->run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u) {
        return fail("padded-save next frame did not present one picture and one audio batch");
    }
    memcpy(padded_pixels, frontend.pixels, sizeof(padded_pixels));
    memcpy(padded_audio, frontend.stereo, sizeof(padded_audio));
    padded_frames = frontend.audio_frames;

    /* Short and NULL saves are refused before the native call and must not
     * touch the caller buffer. */
    memcpy(snapshot, padded, sizeof(snapshot));
    logs = frontend.log_count;
    if (api->serialize(padded, IK_MACHINE_STATE_SIZE - 1u) ||
        frontend.log_count != logs + 1u ||
        strstr(frontend.last_log, "invalid_argument") == NULL ||
        memcmp(padded, snapshot, sizeof(snapshot)) != 0) {
        return fail("short state save was not refused without touching the caller buffer");
    }
    logs = frontend.log_count;
    if (api->serialize(NULL, 0u) ||
        frontend.log_count != logs + 1u ||
        strstr(frontend.last_log, "invalid_argument") == NULL) {
        return fail("NULL state save was not refused with exactly one diagnostic");
    }

    /* A padded tail is accepted on load and ignored. */
    memcpy(padded, state, IK_MACHINE_STATE_SIZE);
    memset(padded + IK_MACHINE_STATE_SIZE, 0x5a,
           sizeof(padded) - IK_MACHINE_STATE_SIZE);
    if (!api->unserialize(padded, sizeof(padded))) {
        return fail("padded state load was refused");
    }
    clear_capture(false);
    api->run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u ||
        frontend.audio_frames != padded_frames ||
        memcmp(frontend.pixels, padded_pixels, sizeof(padded_pixels)) != 0 ||
        memcmp(frontend.stereo, padded_audio, sizeof(padded_audio)) != 0) {
        return fail("padded state load did not reproduce the saved moment's next frame");
    }

    /* A damaged state is refused, logged once, and leaves the machine
     * byte-identical and running. */
    memcpy(corrupt, state, sizeof(corrupt));
    corrupt[IK_MACHINE_STATE_SIZE - 1u] ^= 0x01u;
    if (!api->serialize(before, sizeof(before))) {
        return fail("corrupt-refusal before-state save was refused");
    }
    logs = frontend.log_count;
    if (api->unserialize(corrupt, IK_MACHINE_STATE_SIZE) ||
        frontend.log_count != logs + 1u ||
        strstr(frontend.last_log, "state_corrupt") == NULL) {
        return fail("corrupt state was not refused with exactly one named diagnostic");
    }
    if (!api->serialize(after, sizeof(after)) ||
        memcmp(before, after, sizeof(before)) != 0) {
        return fail("corrupt state refusal changed the running machine");
    }
    clear_capture(false);
    api->run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u) {
        return fail("machine did not keep running after a corrupt state refusal");
    }

    /* A state from different media is refused the same way. */
    if (!api->serialize(saved_first, sizeof(saved_first))) {
        return fail("wrong-media reference state save was refused");
    }
    memcpy(other_image, image, sizeof(other_image));
    other_image[FIXTURE_SIZE - 1u] ^= 0x01u;
    memset(&other_game, 0, sizeof(other_game));
    other_game.path = "wrong-media.ikd";
    other_game.data = other_image;
    other_game.size = sizeof(other_image);
    if (!api->load(&other_game)) {
        return fail("second IKD1 image for the wrong-media case did not load");
    }
    if (!api->serialize(before, sizeof(before))) {
        return fail("wrong-media before-state save was refused");
    }
    logs = frontend.log_count;
    if (api->unserialize(saved_first, IK_MACHINE_STATE_SIZE) ||
        frontend.log_count != logs + 1u ||
        strstr(frontend.last_log, "state_media") == NULL) {
        return fail("wrong-media state was not refused with exactly one named diagnostic");
    }
    if (!api->serialize(after, sizeof(after)) ||
        memcmp(before, after, sizeof(before)) != 0) {
        return fail("wrong-media state refusal changed the running machine");
    }
    clear_capture(false);
    api->run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u) {
        return fail("machine did not keep running after a wrong-media state refusal");
    }
    return 1;
}

static double monotonic_seconds(void)
{
#if defined(_WIN32)
    static LARGE_INTEGER frequency;
    LARGE_INTEGER counter;
    if (frequency.QuadPart == 0) {
        (void)QueryPerformanceFrequency(&frequency);
    }
    (void)QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart / (double)frequency.QuadPart;
#else
    struct timespec now;
    (void)clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec / 1000000000.0;
#endif
}

/* Report the save/load cost as a TAP comment. No wall-clock threshold is
 * asserted: CI hosts and build types vary. */
static int measure_state_cost(core_api *api, const uint8_t *state)
{
    static uint8_t buffer[IK_MACHINE_STATE_SIZE];
    enum { COST_ITERATIONS = 1000 };
    double save_total = 0.0, save_min = 0.0, save_max = 0.0;
    double load_total = 0.0, load_min = 0.0, load_max = 0.0;
    double start;
    double elapsed;
    int iteration;

    if (!api->serialize(buffer, sizeof(buffer)) ||
        !api->unserialize(state, IK_MACHINE_STATE_SIZE)) {
        return fail("state cost warm-up call failed");
    }
    for (iteration = 0; iteration < COST_ITERATIONS; ++iteration) {
        start = monotonic_seconds();
        if (!api->serialize(buffer, sizeof(buffer))) {
            return fail("state cost save failed");
        }
        elapsed = monotonic_seconds() - start;
        save_total += elapsed;
        if (iteration == 0 || elapsed < save_min) save_min = elapsed;
        if (iteration == 0 || elapsed > save_max) save_max = elapsed;
    }
    for (iteration = 0; iteration < COST_ITERATIONS; ++iteration) {
        start = monotonic_seconds();
        if (!api->unserialize(state, IK_MACHINE_STATE_SIZE)) {
            return fail("state cost load failed");
        }
        elapsed = monotonic_seconds() - start;
        load_total += elapsed;
        if (iteration == 0 || elapsed < load_min) load_min = elapsed;
        if (iteration == 0 || elapsed > load_max) load_max = elapsed;
    }
    printf("# state-size %u save-mean %.3f us save-min %.3f us save-max %.3f us "
           "load-mean %.3f us load-min %.3f us load-max %.3f us iterations %d\n",
           (unsigned)IK_MACHINE_STATE_SIZE,
           save_total * 1e6 / COST_ITERATIONS, save_min * 1e6, save_max * 1e6,
           load_total * 1e6 / COST_ITERATIONS, load_min * 1e6, load_max * 1e6,
           COST_ITERATIONS);
    return 1;
}

static int check_run_ahead_equality(core_api *api, const char *module_path,
                                    const uint8_t *image)
{
    static uint8_t state[IK_MACHINE_STATE_SIZE];
    static uint8_t corrupt[IK_MACHINE_STATE_SIZE];
    static uint32_t ref_pixels[RUN_AHEAD_CAPTURES][FRAME_PIXELS];
    static int16_t ref_audio[RUN_AHEAD_CAPTURES][STEREO_SAMPLES];
    static size_t ref_frames[RUN_AHEAD_CAPTURES];
    core_api api2;
    module_handle module2 = NULL;
    struct retro_game_info game;
    char copy_path[1200];
    unsigned logs;
    int api2_initialized = 0;
    int differs = 0;
    int ok = 0;
    int k;

    memset(&game, 0, sizeof(game));
    game.data = image;
    game.size = FIXTURE_SIZE;
    if (!api->load(&game)) {
        return fail("run-ahead fixture reload failed");
    }
    api->reset();
    clear_capture(false);
    api->run();
    if (!api->serialize(state, sizeof(state))) {
        return fail("run-ahead reference state save failed");
    }
    for (k = 0; k < RUN_AHEAD_CAPTURES; ++k) {
        clear_capture((bool)(k & 1));
        api->run();
        if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u) {
            return fail("run-ahead reference frame did not present one picture and one audio batch");
        }
        memcpy(ref_pixels[k], frontend.pixels, sizeof(ref_pixels[k]));
        memcpy(ref_audio[k], frontend.stereo, sizeof(ref_audio[k]));
        ref_frames[k] = frontend.audio_frames;
    }
    for (k = 0; k < RUN_AHEAD_FRAMES; ++k) {
        if (ref_frames[k] != ref_frames[k + 1] ||
            memcmp(ref_pixels[k], ref_pixels[k + 1], sizeof(ref_pixels[k])) != 0 ||
            memcmp(ref_audio[k], ref_audio[k + 1], sizeof(ref_audio[k])) != 0) {
            differs = 1;
        }
    }
    if (!differs) {
        return fail("run-ahead reference frames never change; equality is not meaningful");
    }

    if (!api->unserialize(state, sizeof(state))) {
        return fail("run-ahead reference state load failed");
    }
    for (k = 0; k < RUN_AHEAD_FRAMES; ++k) {
        clear_capture((bool)(k & 1));
        api->run();
        if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u ||
            frontend.audio_frames != ref_frames[k] ||
            memcmp(frontend.pixels, ref_pixels[k], sizeof(ref_pixels[k])) != 0 ||
            memcmp(frontend.stereo, ref_audio[k], sizeof(ref_audio[k])) != 0) {
            return fail("single-instance run-ahead replay did not reproduce a reference frame");
        }
    }

    if (!copy_module(module_path, copy_path, sizeof(copy_path))) {
        return fail("second core module copy could not be created");
    }
    module2 = open_module(copy_path);
    if (module2 == NULL || !load_channel_api(module2, &api2)) {
        (void)fail("second core module copy could not be opened");
        goto cleanup;
    }
    LOAD_SYMBOL(module2, "retro_serialize_size", api2.serialize_size);
    LOAD_SYMBOL(module2, "retro_serialize", api2.serialize);
    LOAD_SYMBOL(module2, "retro_unserialize", api2.unserialize);
    memset(&frontend, 0, sizeof(frontend));
    frontend.accept_format = true;
    frontend.log_available = 0;
    api2.set_environment(host_environment);
    api2.set_video(host_video);
    api2.set_audio(host_audio);
    api2.set_audio_batch(host_audio_batch);
    api2.set_input_poll(host_input_poll);
    api2.set_input_state(host_input_state);
    api2.init();
    api2_initialized = 1;
    if (!api2.load(&game) || !api2.unserialize(state, sizeof(state)) ||
        api2.serialize_size() != IK_MACHINE_STATE_SIZE) {
        (void)fail("second instance did not load the shared state at the native size");
        goto cleanup;
    }
    if (api->run == api2.run) {
#if defined(_WIN32)
        static const char platform[] = "windows";
#else
        static const char platform[] = "posix";
#endif
        unsigned char bytes[sizeof(api->run)];
        char address[2u * sizeof(api->run) + 1u];
        char message[192];
        size_t i;
        memcpy(bytes, &api->run, sizeof(bytes));
        for (i = 0u; i < sizeof(bytes); ++i) {
            (void)snprintf(address + i * 2u, 3u, "%02x", bytes[i]);
        }
        (void)snprintf(message, sizeof(message),
                       "two module copies shared retro_run address 0x%s on %s; "
                       "two-instance equality is unproven",
                       address, platform);
        api2.deinit();
        api2_initialized = 0;
        close_module(module2);
        module2 = NULL;
        (void)remove(copy_path);
        return fail(message);
    }
    for (k = 0; k < RUN_AHEAD_FRAMES; ++k) {
        clear_capture((bool)(k & 1));
        api2.run();
        if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u ||
            frontend.audio_frames != ref_frames[k] ||
            memcmp(frontend.pixels, ref_pixels[k], sizeof(ref_pixels[k])) != 0 ||
            memcmp(frontend.stereo, ref_audio[k], sizeof(ref_audio[k])) != 0) {
            (void)fail("second instance run-ahead replay did not reproduce a reference frame");
            goto cleanup;
        }
    }
    clear_capture((bool)(RUN_AHEAD_FRAMES & 1));
    api->run();
    if (frontend.callback_error || frontend.videos != 1u || frontend.batches != 1u ||
        frontend.audio_frames != ref_frames[RUN_AHEAD_FRAMES] ||
        memcmp(frontend.pixels, ref_pixels[RUN_AHEAD_FRAMES],
               sizeof(ref_pixels[RUN_AHEAD_FRAMES])) != 0 ||
        memcmp(frontend.stereo, ref_audio[RUN_AHEAD_FRAMES],
               sizeof(ref_audio[RUN_AHEAD_FRAMES])) != 0) {
        (void)fail("instance 1 frame crossed talk from the second instance");
        goto cleanup;
    }

    /* The second frontend refused the log interface, so the refusal must take
     * the stderr path and never reach the host log callback. */
    memcpy(corrupt, state, sizeof(corrupt));
    corrupt[IK_MACHINE_STATE_SIZE - 1u] ^= 0x01u;
    logs = frontend.log_count;
    if (logs != 0u || api2.unserialize(corrupt, IK_MACHINE_STATE_SIZE) ||
        frontend.log_count != 0u) {
        (void)fail("stderr-fallback refusal did not stay off the frontend log callback");
        goto cleanup;
    }

    if (!measure_state_cost(api, state)) goto cleanup;
    ok = 1;

cleanup:
    if (api2_initialized) api2.deinit();
    if (module2 != NULL) close_module(module2);
    (void)remove(copy_path);
    return ok;
}

int main(int argc, char **argv)
{
    uint8_t image[FIXTURE_SIZE], malformed[FIXTURE_SIZE];
    struct retro_game_info game;
    struct retro_system_info system_info;
    struct retro_system_av_info av_info;
    core_api api;
    module_handle module = NULL;
    bool initialized = false;
    int success = 0;
    uint32_t first_pixels[FRAME_PIXELS];
    int16_t first_audio[STEREO_SAMPLES];
    size_t first_frames;

    puts("TAP version 13");
    puts("1..1");
    memset(&frontend, 0, sizeof(frontend));
    frontend.accept_format = true;
    memset(&api, 0, sizeof(api));
    if (argc == 5 && strcmp(argv[1], "--channel-f-no-content") == 0) {
        int passed = run_channel_f_no_content(argv[2], argv[3], argv[4]);
        if (passed) {
            puts("ok 1 - Start Core PSU boot, original A/V, silent PCM, and production identity refusal");
            return 0;
        }
        puts("not ok 1 - Start Core PSU boot, original A/V, silent PCM, and production identity refusal");
        return 1;
    }
    if (argc == 4 && strcmp(argv[1], "--production-media-refusal") == 0) {
        int passed = run_production_media_refusal(argv[2], argv[3]);
        if (passed) {
            puts("ok 1 - production firmware/cart identity and missing-media refusals");
            return 0;
        }
        puts("not ok 1 - production firmware/cart identity and missing-media refusals");
        return 1;
    }
    if (argc == 5 && strcmp(argv[1], "--latency-contract") == 0) {
        int passed = run_latency_contract(argv[2], argv[3], argv[4]);
        if (passed) {
            puts("ok 1 - deterministic latency contract: one video and one exact audio batch per run, pinned callback order, and frame-index input response");
            return 0;
        }
        puts("not ok 1 - deterministic latency contract: one video and one exact audio batch per run, pinned callback order, and frame-index input response");
        return 1;
    }
    if (argc == 4 && strcmp(argv[1], "--catalog-load-path") == 0) {
        int passed = run_catalog_load_path(argv[2], argv[3]);
        if (passed) {
            puts("ok 1 - catalog admission, forged-image refusals and state behavior");
            return 0;
        }
        puts("not ok 1 - catalog admission, forged-image refusals and state behavior");
        return 1;
    }
    if (argc != 3 || !read_fixture(argv[2], image)) {
        (void)fail("usage: libretro_abi MODULE FIXTURE");
        goto cleanup;
    }
    module = open_module(argv[1]);
    if (module == NULL) {
        (void)fail("shared libretro module could not be loaded");
        goto cleanup;
    }
    LOAD_SYMBOL(module, "retro_api_version", api.api_version);
    LOAD_SYMBOL(module, "retro_set_environment", api.set_environment);
    LOAD_SYMBOL(module, "retro_set_video_refresh", api.set_video);
    LOAD_SYMBOL(module, "retro_set_audio_sample", api.set_audio);
    LOAD_SYMBOL(module, "retro_set_audio_sample_batch", api.set_audio_batch);
    LOAD_SYMBOL(module, "retro_set_input_poll", api.set_input_poll);
    LOAD_SYMBOL(module, "retro_set_input_state", api.set_input_state);
    LOAD_SYMBOL(module, "retro_init", api.init);
    LOAD_SYMBOL(module, "retro_deinit", api.deinit);
    LOAD_SYMBOL(module, "retro_get_system_info", api.system_info);
    LOAD_SYMBOL(module, "retro_get_system_av_info", api.av_info);
    LOAD_SYMBOL(module, "retro_set_controller_port_device", api.controller);
    LOAD_SYMBOL(module, "retro_reset", api.reset);
    LOAD_SYMBOL(module, "retro_run", api.run);
    LOAD_SYMBOL(module, "retro_load_game", api.load);
    LOAD_SYMBOL(module, "retro_load_game_special", api.load_special);
    LOAD_SYMBOL(module, "retro_unload_game", api.unload);
    LOAD_SYMBOL(module, "retro_get_region", api.region);
    LOAD_SYMBOL(module, "retro_serialize_size", api.serialize_size);
    LOAD_SYMBOL(module, "retro_serialize", api.serialize);
    LOAD_SYMBOL(module, "retro_unserialize", api.unserialize);
    LOAD_SYMBOL(module, "retro_cheat_reset", api.cheat_reset);
    LOAD_SYMBOL(module, "retro_cheat_set", api.cheat_set);
    LOAD_SYMBOL(module, "retro_get_memory_data", api.memory_data);
    LOAD_SYMBOL(module, "retro_get_memory_size", api.memory_size);

    if (api.api_version() != RETRO_API_VERSION) {
        (void)fail("retro_api_version did not match the public ABI");
        goto cleanup;
    }
    api.set_environment(host_environment);
    api.set_video(host_video);
    api.set_audio(host_audio);
    api.set_audio_batch(host_audio_batch);
    api.set_input_poll(host_input_poll);
    api.set_input_state(host_input_state);
    frontend.log_available = 1;
    api.init();
    initialized = true;
    if (api.serialize_size() != 0u) {
        (void)fail("serialize size was reported before content was loaded");
        goto cleanup;
    }
    memset(&system_info, 0, sizeof(system_info));
    api.system_info(&system_info);
    if (system_info.library_name == NULL || system_info.library_version == NULL ||
        system_info.valid_extensions == NULL ||
        strcmp(system_info.valid_extensions, "ikd|bin|rom|chf") != 0 ||
        system_info.need_fullpath || system_info.block_extract) {
        (void)fail("system info did not describe in-memory IKD content");
        goto cleanup;
    }
    game.path = NULL;
    game.data = image;
    game.size = sizeof(image);
    game.meta = NULL;
    if (!api.load(&game) || !frontend.saw_xrgb8888) {
        (void)fail("valid fixture load or XRGB8888 negotiation failed");
        goto cleanup;
    }
    memset(&av_info, 0, sizeof(av_info));
    api.av_info(&av_info);
    if (av_info.geometry.base_width != FRAME_WIDTH ||
        av_info.geometry.base_height != FRAME_HEIGHT ||
        av_info.geometry.max_width != FRAME_WIDTH || av_info.geometry.max_height != FRAME_HEIGHT ||
        fabs((double)av_info.geometry.aspect_ratio - 2.0) > 0.0001 ||
        fabs(av_info.timing.fps - (60000.0 / 1001.0)) > 0.0001 ||
        fabs(av_info.timing.sample_rate - 48000.0) > 0.001 ||
        api.region() != RETRO_REGION_NTSC) {
        (void)fail("A/V geometry, NTSC frame cadence, or sample rate mismatch");
        goto cleanup;
    }

    clear_capture(false);
    api.run();
    if (!assert_frame(UINT32_C(0x00ff0000), false)) goto cleanup;
    memcpy(first_pixels, frontend.pixels, sizeof(first_pixels));
    memcpy(first_audio, frontend.stereo, sizeof(first_audio));
    first_frames = frontend.audio_frames;

    api.reset();
    clear_capture(false);
    api.run();
    if (!assert_frame(UINT32_C(0x00ff0000), false) ||
        first_frames != frontend.audio_frames ||
        memcmp(first_pixels, frontend.pixels, sizeof(first_pixels)) != 0 ||
        memcmp(first_audio, frontend.stereo, sizeof(first_audio)) != 0) {
        (void)fail("cold reset did not reproduce output for the same input");
        goto cleanup;
    }

    api.reset();
    clear_capture(true);
    api.run();
    if (!assert_frame(UINT32_C(0x00ffffff), false)) goto cleanup;

    game.size = 3u;
    if (api.load(&game)) {
        (void)fail("short content was accepted");
        goto cleanup;
    }
    game.size = sizeof(image);
    memcpy(malformed, image, sizeof(malformed));
    malformed[0] = (uint8_t)'X';
    game.data = malformed;
    if (api.load(&game)) {
        (void)fail("malformed content was accepted");
        goto cleanup;
    }
    game.data = image;
    api.reset();
    clear_capture(false);
    api.run();
    if (!assert_frame(UINT32_C(0x00ff0000), false)) {
        (void)fail("refused content load did not preserve the active session");
        goto cleanup;
    }

    frontend.accept_format = false;
    if (api.load(&game) || !frontend.saw_xrgb8888) {
        (void)fail("frontend refusal of XRGB8888 was not handled");
        goto cleanup;
    }
    frontend.accept_format = true;
    api.reset();
    clear_capture(true);
    api.run();
    if (!assert_frame(UINT32_C(0x00ffffff), false)) {
        (void)fail("format refusal damaged the active session");
        goto cleanup;
    }

    if (!check_state_contract(&api, image)) goto cleanup;
    if (!check_run_ahead_equality(&api, argv[1], image)) goto cleanup;
    if (!check_diagnostic_guest_stop(&api, image)) goto cleanup;
    game.data = image;
    if (!api.load(&game)) {
        (void)fail("content load after a guest stop failed");
        goto cleanup;
    }

    api.set_audio_batch(NULL);
    api.reset();
    clear_capture(false);
    api.run();
    if (!assert_frame(UINT32_C(0x00ff0000), true)) goto cleanup;

    api.set_video(NULL);
    api.set_audio(NULL);
    api.set_audio_batch(NULL);
    api.set_input_poll(NULL);
    api.set_input_state(NULL);
    api.reset();
    api.run();
    api.unload();
    api.run();
    api.controller(0u, RETRO_DEVICE_NONE);
    api.cheat_reset();
    api.cheat_set(0u, false, NULL);
    if (api.load_special(0u, &game, 1u) || api.serialize_size() != 0u ||
        api.serialize(NULL, 0u) || api.unserialize(NULL, 0u) ||
        api.memory_data(RETRO_MEMORY_SAVE_RAM) != NULL ||
        api.memory_size(RETRO_MEMORY_SAVE_RAM) != 0u) {
        (void)fail("unsupported optional ABI functions did not report unavailable");
        goto cleanup;
    }
    success = 1;

cleanup:
    if (initialized) api.deinit();
    if (module != NULL) close_module(module);
    if (success) {
        puts("ok 1 - dynamic frontend lifecycle, refusals, input order, A/V, and reset replay");
        return 0;
    }
    puts("not ok 1 - dynamic frontend lifecycle, refusals, input order, A/V, and reset replay");
    return 1;
}
