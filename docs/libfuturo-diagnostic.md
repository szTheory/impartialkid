# Channel F libfuturo Diagnostic

Impartialkid registers the generated `channel-f.ikd` diagnostic as
`channelf-ntsc-diagnostic`, using the default configuration
`channelf-ntsc-diagnostic-default`. The adapter translates the pinned public
libfuturo C API into the same portable native machine used by the command-line
runner. The SDK public header is consumed unchanged.

## Qualified profile

The only qualified load is the project-generated, 4,100-byte `IKD1` image:

| Offset | Extent | Diagnostic content |
|---:|---:|---|
| 0 | 4 bytes | `IKD1` image marker |
| 4 | 2,048 bytes | F8 firmware window |
| 2,052 | 2,048 bytes | Channel F cartridge window |

The API request carries one `content_data` pointer and one
`content_size_bytes` value. The profile accepts the combined diagnostic image
and reports typed refusals for the tested independent firmware-slot and
cartridge-role spans. The API itself does not name or expose those content
roles; the profile refusals establish only this diagnostic's qualified input
shape.

One advance requests exactly one completed frame. The adapter samples the
six-bit active-high input mask at `LF_INPUT_AT_ADVANCE_START` and gives the
native machine a fixed ceiling of 100,000 F8 Phi cycles. The generated guest
reaches the frame boundary before that ceiling. A completed frame reports one
unit, no overshoot, `LF_STOP_BUDGET_REACHED`, and `LF_TIME_FRAME`. This pin has
no applicable Channel F core-tick unit, so `core_ticks_valid` remains false.

The declared output is 128×64 RGB24, minimum stride 384 bytes, and signed
16-bit native-endian interleaved mono at 48,000 samples/s. The first frame
produces 800 scalar samples; later frames follow the native machine's rational
60,000/1,001 cadence and maximum 801-sample bound. Literal checks cover the
blue cell at (2,3), the untouched black neighbor, the white edge cell, the
red-to-white input pixel at (10,10), and signed PCM samples from the generated
375 Hz diagnostic tone.

Logical input, bounded execution, software video, and audio are supported.
Media copy, snapshots, hardware video, and concurrent use return
`LF_UNSUPPORTED`. Invalid sizes, configuration IDs, image marker, input masks,
work requests, stride, and destination capacities are rejected before guest
work or output writes.

## Pinned inputs and licenses

| Input | Immutable source revision | License |
|---|---|---|
| libfuturo | `ee59aae281ff2d21a157c5aa2377197994fec559` | Apache-2.0 |
| Nesturbator | `2338608ab184f040620a30d17756f5e06a42d4e3` | MIT |
| Impartialkid native machine | Shared `src/machine.c` source | Apache-2.0 |

The build verifies the public Git origins, exact revisions, clean source bases,
and clean application of the owned profile patch before configuring SDK build
files. The machine is compiled as a strict C11 object from the same source
used by the native runner. SDK and Nesturbator license and third-party notices
remain in their separate installed package locations.

## Build and source consumer

```sh
cmake -S . -B build -DBUILD_TESTING=ON \
  -DIMPARTIALKID_ENABLE_LIBFUTURO=ON
cmake --build build
ctest --test-dir build --output-on-failure --no-tests=error \
  -R '^libfuturo_source$'
```

The source consumer reads the generated fixture, calls only the public
libfuturo API, checks independent RGB and PCM literals, exercises valid and
invalid operations, and writes a path-free byte transcript for the meaningful
video and audio output.

## Installed and relocated consumer

The public relocation test installs the actual nested SDK build, moves the
complete prefix, and copies only `tests/libfuturo_consumer/CMakeLists.txt`,
`main.c`, and the generated fixture into a separate consumer project. Its
`find_package(libfuturo CONFIG REQUIRED)` call is constrained to that prefix;
it checks real paths for both archives, package configs, public include
directories, and headers. The test first proves configuration fails while the
moved prefix is absent, then restores the prefix and compares the installed
consumer's complete result transcript to the source consumer.

The same flow can be reproduced with a built tree and temporary paths:

```sh
scratch_root=${TMPDIR:-/tmp}
task_dir=$(mktemp -d "${scratch_root%/}/libfuturo.XXXXXX")
trap 'rm -rf "$task_dir"' EXIT
cmake --install build/libfuturo-build --prefix "$task_dir/sdk-stage"
mv "$task_dir/sdk-stage" "$task_dir/sdk-moved"
mkdir -p "$task_dir/consumer"
cp tests/libfuturo_consumer/CMakeLists.txt \
  tests/libfuturo_consumer/main.c "$task_dir/consumer/"
cp build/channel-f.ikd "$task_dir/consumer/"
cmake -S "$task_dir/consumer" -B "$task_dir/consumer-build" \
  -DEXPECTED_INSTALL_PREFIX="$task_dir/sdk-moved" \
  -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF \
  -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF
cmake --build "$task_dir/consumer-build"
"$task_dir/consumer-build/libfuturo_consumer" \
  "$task_dir/consumer/channel-f.ikd" "$task_dir/result.txt"
```

`ctest -R '^libfuturo_relocated$'` runs the isolated negative lookup,
positive installed consumer, transcript comparison, and path-resolution
checks together. `ctest -R '^libfuturo_content_contract$'` runs the original
synthetic single-span witness. `./tools/check.sh` enables the pinned SDK path
and requires these tests alongside the native-machine checks.
