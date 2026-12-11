/* SPDX-License-Identifier: Apache-2.0 */
#include "libretro.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
} core_api;

typedef struct frontend_state {
    unsigned sequence, polls, inputs, videos, batches, scalars;
    unsigned poll_order, input_order, video_order, audio_order;
    bool accept_format, pressed, saw_xrgb8888;
    int callback_error;
    size_t audio_frames;
    uint32_t pixels[FRAME_PIXELS];
    int16_t stereo[STEREO_SAMPLES];
    int16_t scalar[STEREO_SAMPLES];
} frontend_state;

static frontend_state frontend;

static int fail(const char *message)
{
    fprintf(stderr, "ASSERT_FAIL: %s\n", message);
    return 0;
}

static bool RETRO_CALLCONV host_environment(unsigned command, void *data)
{
    if (command != RETRO_ENVIRONMENT_SET_PIXEL_FORMAT || data == NULL) {
        return false;
    }
    frontend.saw_xrgb8888 =
        *(const enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_XRGB8888;
    return frontend.accept_format && frontend.saw_xrgb8888;
}

static void RETRO_CALLCONV host_input_poll(void)
{
    ++frontend.polls;
    frontend.poll_order = ++frontend.sequence;
}

static int16_t RETRO_CALLCONV host_input_state(unsigned port, unsigned device,
                                                unsigned index, unsigned id)
{
    ++frontend.inputs;
    frontend.input_order = ++frontend.sequence;
    if (port != 0u || device != RETRO_DEVICE_JOYPAD || index != 0u ||
        id != RETRO_DEVICE_ID_JOYPAD_A) {
        frontend.callback_error = 1;
        return 0;
    }
    return frontend.pressed ? 1 : 0;
}

static void RETRO_CALLCONV host_video(const void *data, unsigned width,
                                      unsigned height, size_t pitch)
{
    unsigned row;
    ++frontend.videos;
    frontend.video_order = ++frontend.sequence;
    if (data == NULL || width != FRAME_WIDTH || height != FRAME_HEIGHT ||
        pitch != FRAME_WIDTH * sizeof(uint32_t)) {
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

static void clear_capture(bool pressed)
{
    frontend.sequence = frontend.polls = frontend.inputs = frontend.videos = 0u;
    frontend.batches = frontend.scalars = 0u;
    frontend.poll_order = frontend.input_order = frontend.video_order = frontend.audio_order = 0u;
    frontend.audio_frames = 0u;
    frontend.callback_error = 0;
    frontend.pressed = pressed;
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
    api.init();
    initialized = true;
    memset(&system_info, 0, sizeof(system_info));
    api.system_info(&system_info);
    if (system_info.library_name == NULL || system_info.library_version == NULL ||
        system_info.valid_extensions == NULL || strcmp(system_info.valid_extensions, "ikd") != 0 ||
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
