# fwlaunch SDK

Connects a device to [fwlaunch.com](https://fwlaunch.com): signed firmware updates in stages, flags, experiments, events, logs, crash reports and commands. It is portable C++20 built on [Pigweed](https://pigweed.dev), and does not depend on any chip.

| Folder | What it is |
|---|---|
| `fwlaunch/` | The portable core. Your code includes `fwlaunch/client.h`, `events.h` and `flags.h` |
| `ports/zephyr/` | Zephyr 4.5 with MCUboot. It has run staged rollouts on real ESP32-C3 boards. Over Thread it compiles for ESP32-C6, and has not run on a board yet |
| `ports/esp_idf/` | Espressif chips, with ESP-IDF 5.5. It has run a staged rollout on real ESP32-C3 boards, and compiles for ESP32-C6 and ESP32-S3 |
| `ports/host/` | Runs on a Linux computer, with real TLS. Files stand in for flash |
| `ports/template/` | A starting point for your own chip |
| `zephyr/` | Lets a Zephyr project use this repository as a module |
| `test/` | The SDK's tests, and the pretend blind they run on |

## Start

1. Sign up at [app.fwlaunch.com](https://app.fwlaunch.com), make a product, and describe its commands, flags and events.
2. Your product's code is made for it: `generated/`, the C++ for your commands, flags and events. The product's SDK page gives it as a private git repository, which brings this SDK at the version the code was made for, or as a download with both in it.
3. Add it to your firmware, as below.

The [test board](https://github.com/Hadas-Ventures/fwlaunch-test-board) is a complete Zephyr app that uses all of it, with a console you can type in. Start from it.

## Build and test

You need CMake 3.25, Ninja, a C++20 compiler, Python 3.10 with `venv`, and OpenSSL 3. CMake downloads everything else for these tests, Pigweed too, at fixed versions and checks each download's hash.

```sh
./test.sh   # The core with a pretend device, then a pretend blind over real TLS
```

## Add it to your firmware

### Pigweed

The SDK is built on Pigweed and does not bring it: your project does. So a project that already
uses Pigweed keeps one copy, at its own version. The SDK is tested with commit
`0930c2ecbfafb83cd678f449d78f27f4438336ea`.

- **On Zephyr**, Pigweed and nanopb are modules in your `west.yml`, as below. Without them, Zephyr
  stops and names the one that is missing.
- **In other builds**, set `FWLAUNCH_PIGWEED_DIR`, or `PW_ROOT` in the environment, to Pigweed's
  folder. If your build adds Pigweed itself, do that before you add the SDK.

If you have Pigweed only because of this SDK, its settings come from
[`cmake/pigweed_defaults.cmake`](cmake/pigweed_defaults.cmake): `PW_LOG` lines go to the platform,
and a failed `PW_CHECK` becomes a crash report. A Zephyr app includes that file before
`find_package(Zephyr)`. Other builds do it for you.

If you have settings of your own, they stay. Then:

- **Logs** reach the platform if `pw_log_tokenized` is your log backend. Choose
  `fwlaunch.log_handler` as its handler, or call `fwlaunch::RecordLog()` from your own. Keep
  Zephyr's own logs out of Pigweed: Zephyr's network code does not compile with them in it.
- **Calls** need what `pw_rpc` needs, such as a mutex, unless you choose `fwlaunch.pigweed_config`.
- **Code generation** uses the `python3` and `protoc` that Pigweed's setup put on your `PATH`. The
  defaults file instead makes the SDK a private set of these in the build folder.

### Zephyr

List your product's repository in your `west.yml`, with the address and version from its SDK page, then run `west update`. Importing it brings this SDK too. Add Pigweed, and `nanopb` to the modules you import from Zephyr:

```yaml
manifest:
  projects:
    - name: my_product-fwlaunch
      url: https://api.fwlaunch.com/git/<product ID>.git
      revision: v1
      path: modules/lib/my_product-fwlaunch
      import: true
    - name: pigweed
      url: https://github.com/google/pigweed
      revision: 0930c2ecbfafb83cd678f449d78f27f4438336ea
      path: modules/lib/pigweed
```

Git signs in with an API key of the product that may read the SDK. In your app's `CMakeLists.txt`, link the library, which is named after your product:

```cmake
# Only if you have no Pigweed settings of your own:
include(<workspace>/modules/lib/fwlaunch/cmake/pigweed_defaults.cmake)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(my_firmware)
target_link_libraries(app PRIVATE my_product_sdk pw_assert.check pw_log)
```

Turn it on with `CONFIG_FWLAUNCH=y`, and copy the rest of the settings from the test board's [`prj.conf`](https://github.com/Hadas-Ventures/fwlaunch-test-board/blob/main/app/prj.conf): MCUboot, the network, TLS and storage. Put a `VERSION` file next to your `CMakeLists.txt`.

The platform tells kinds of boards apart by a name, which is the chip's, such as `esp32c3`. If you sell two kinds on the same chip, give each its own with `CONFIG_FWLAUNCH_HARDWARE="lamp_pro"`. The bundle and the device both use it.

#### Over Thread

With `CONFIG_NET_L2_OPENTHREAD=y`, every connection goes over the Thread network. Joining it is your app's part, as joining Wi-Fi is. The SDK finds servers with OpenThread's DNS client, waits longer for a slow network, and notices when a download's connection dies. Start from the test board's [settings for the ESP32-C6](https://github.com/Hadas-Ventures/fwlaunch-test-board/blob/main/app/boards/esp32c6_devkitc_esp32c6_hpcore.conf), and add `openthread` to the Zephyr modules in your `west.yml`.

- **NAT64:** Thread has only IPv6, and fwlaunch.com has only an IPv4 address. So the home's border router must offer NAT64. Thread 1.4 requires it of border routers, but older ones may not have it. `GetThreadReach()` in [`fwlaunch_zephyr/thread.h`](ports/zephyr/public/fwlaunch_zephyr/thread.h) says what the network offers, so your app can tell its owner.
- **DNS:** the SDK asks the border router first, then Google's public DNS.
- **The time:** `getaddrinfo()` does not know the border router's DNS server. Find your time server with `ResolveOverThread()`.

Without the product's repository, list this one at a version tag, path `modules/lib/fwlaunch`, and add your downloaded `generated/` folder with `fwlaunch_generated(generated)`.

### Other builds

```cmake
set(FWLAUNCH_PORT esp_idf)   # Or host, or the full path of your own port.
set(FWLAUNCH_PIGWEED_DIR "${CMAKE_SOURCE_DIR}/third_party/pigweed")
add_subdirectory(fwlaunch-sdk)
fwlaunch_generated(generated)
target_link_libraries(firmware PRIVATE my_product_sdk)

fwlaunch_firmware(firmware
  VERSION 2.1.0 HARDWARE esp32c6 REVISIONS B C
  SLOT_BYTES 1966080 IMAGE "${CMAKE_BINARY_DIR}/firmware.bin")
```

In an ESP-IDF project, do this in a component's `CMakeLists.txt`, after `idf_component_register()`. Link the libraries as `"$<1:my_product_sdk>"`, and `PUBLIC`, because ESP-IDF's linker script tool cannot read Pigweed's libraries and drops the linker options of private ones.

`fwlaunch_firmware()` writes `firmware.tokens.csv`, the text behind the log tokens, `firmware.symbols.txt`, the function names for crash reports, and `firmware.fwlaunch.json`, which `fwlaunch pack` reads. Paths in it are relative, so another computer can pack the build. The build fails if the firmware has no log tokens.

`fwlaunch_firmware()` is called for you in a Zephyr app.

Commands need one C++ file, because pw_rpc services are C++ classes. The rest of a C firmware can use `fwlaunch/fwlaunch.h`.

## The fwlaunch command

`scripts/fwlaunch.py` packs and signs releases, uploads them, and sets devices up. It needs
Python 3.10 and the `cryptography` package, which Zephyr's and ESP-IDF's environments already
have, and esptool to flash Espressif chips. In a west workspace that gets this SDK through its
product's repository, it is `west fwlaunch`, which also reads the workspace's `.env`, the
product's ID, and the build in `build/` (or `-d`). Elsewhere, run `python3 scripts/fwlaunch.py`.
`west fwlaunch help` lists the commands.

| Command | Does |
|---|---|
| `keygen --out release.pem` | Makes a release signing key. Add the `.pub.pem` file in the portal |
| `pack --sign-with release.pem` | Makes a signed release bundle from a build. The key never leaves your computer. For several kinds of hardware, name each build, as in `-d build/c3 -d build/c6`: one bundle holds them all |
| `upload <bundle> [--notes "..."]` | Uploads it. Someone then starts it on test devices, unless the key or repository may do that too. In GitHub Actions no key is needed |
| `factory <port>...` | Sets devices up, as below |

Keys come from `FWLAUNCH_DEVELOPER_UPLOAD_KEY` and `FWLAUNCH_DEVICE_CERTIFICATE_KEY`.

## Set up devices

Each device needs its own identity: a private key that only it has, a certificate for that key
from the platform, and whom to trust. A factory writes these once, to a partition the firmware
never writes, so every device runs the same image. The layout is in
[`ports/zephyr/public/fwlaunch_zephyr/factory.h`](ports/zephyr/public/fwlaunch_zephyr/factory.h),
and the firmware reads it with `fwlaunch::zephyr::ReadFactory()`:

```cpp
const fwlaunch::zephyr::Factory* factory = fwlaunch::zephyr::ReadFactory();
fwlaunch::zephyr::Init(fwlaunch::zephyr::ConfigFrom(*factory, platform_roots, download_roots));
```

The roots are the certificate authorities of the platform and of the server firmware is
downloaded from, used when the factory data names none. Give each connection only its own,
because it keeps a copy of its roots in mbedTLS's heap while it is open.

`west fwlaunch factory` does what a factory station does, one device after another. It makes the device's key, gets its certificate with a
factory API key, writes the factory data, and flashes the device with your firmware. Each
device uses one certificate from the key's limit, so a leaked key cannot make endless devices.

```sh
west fwlaunch factory /dev/ttyACM0 /dev/ttyACM1 \
  --revision B --brand-key release.pub.pem --batch 2027-01-line-1
```

It reads the factory key from `FWLAUNCH_DEVICE_CERTIFICATE_KEY` in the workspace's `.env`, the
product from its repository, and the firmware from `build/`, flashes Espressif chips with
esptool, and for other chips writes the factory data to a file with `--out` for your own tool.
Wi-Fi is not part of it: the device's owner chooses that, after the factory.

## Write a port

Copy `ports/template/` and fill in each function. `fwlaunch/port.h` says what each one must do. The parts that matter most:

- **Save** must survive a power cut: afterwards, Load returns the old or the new value.
- **The boot loader** must go back by itself if new firmware restarts before it confirms.
- **Retained memory** must keep its content through a crash, so the next start can report it.
- **TLS** must check the server's certificate and name.

## Memory

On an ESP32-C3 with Zephyr, the SDK itself takes 33 KB of RAM: 15 KB of state and messages, 6 KB
for its thread, 5 KB for the connection, 4 KB for logs that survive a crash, and 2 KB for the
factory data. TLS needs a heap of its own, `CONFIG_MBEDTLS_HEAP_SIZE`, of at least 52000 bytes for
its one connection. Logs are [tokenized](https://pigweed.dev/pw_tokenizer/), so their text takes no
memory in the device at all.

To save more in Zephyr:

- **Asserts** put their text in the firmware, and the kernel's code is often in RAM. Crash reports
  have the address anyway, so set `CONFIG_ASSERT_NO_COND_INFO`, `CONFIG_ASSERT_NO_FILE_INFO` and
  `CONFIG_ASSERT_NO_MSG_INFO`. In one product that freed 3 KB of RAM and 86 KB of flash.
- **The console:** leave `CONFIG_SHELL` and `CONFIG_LOG` out of what you sell. `PW_LOG` lines and
  commands work through the platform without them.
- **Buffers:** Zephyr sizes its network for more connections than the SDK's one.

## Devices on a battery

A device that stays connected keeps its radio on, which empties a small battery in days. Tell the
SDK to check in instead: it connects, sends the events that waited, gets new flags, updates and
settings, and disconnects.

```cpp
fwlaunch::CheckInEvery(24 * 3'600'000);  // On battery: once a day.
fwlaunch::Start({
    .ready_for_update = [] { return battery_percent > 30; },
    .network = [](bool on) { on ? WifiConnect() : WifiOff(); },
});
// Later:
fwlaunch::CheckInEvery(0);  // Plugged in: stay connected.
fwlaunch::CheckInNow();     // Someone pressed a button.
```

- **The radio is yours to turn off**, in `network`. The SDK calls it before and after each check-in,
  and does not know about Wi-Fi. Without it, only the connection ends.
- **With no network** it gives up after a minute, and tries again after a quarter of the time, then
  half of it. No check-in takes longer than 30 minutes: an update continues in the next one.
- **The platform knows.** The device says how often it checks in, and a rollout calls it silent only
  after it missed two check-ins.
- **Commands** expire after seconds, so they only reach it during a check-in.
- **Events** still wait in 4 KB of memory. Choose an interval in which yours fit.
- **Between check-ins** the SDK's thread wakes every 5 seconds for a moment.

## How updates work

```mermaid
stateDiagram-v2
  [*] --> Downloading: Signed offer passes every check
  Downloading --> Downloading: Connection or power lost, continues
  Downloading --> Checking: Hash matches
  Checking --> Restarting: Platform still wants it
  Checking --> [*]: Cancelled
  Restarting --> Trial
  Trial --> Confirmed: Self-test passes
  Trial --> RolledBack: Self-test fails or it restarts
```

- **One connection at a time:** the device hangs up to download, and connects again to ask whether to install. Until then it is offline: no logs, commands or new flags reach it, and events wait.
- **Checks before downloading:** platform signature, expiry, product, hardware, revision, version, your signature, size.
- **Checks before installing:** the hash, a fresh offer from the platform, and both signatures again.
- **Asking again:** the device sends `UpdateCheck` after connecting, before installing (every 60 seconds until answered), and when a download link is refused.
- **Failures:** after eight tries without progress it reports a failed download. Firmware that failed is not tried again under the same release.
- **Switching back** works only while the spare slot still holds the older version. Starting another download erases it.
- **No clock, no updates:** until the time is set, offers wait and commands count as expired.
- **Downloads** use HTTPS. Plain HTTP works only if the port allows it, which only the host port does. The server must support range requests. Redirects are not followed.

## Other behaviour

- **Flags:** each message holds the full set. A flag left out returns to the firmware's own value. An out-of-range value is refused and reported, and the last good one stays. A choice from a list is a C++ `enum class`. In C, decimals use `fwlaunch_flag_get_float()` and `fwlaunch_flag_use_float()`.
- **Experiments:** a device counts only once it calls `flags::Use()`. `Get()` does not count.
- **Events** wait in 4 KB of memory while offline. When it is full, the oldest are dropped and counted. They do not survive a restart.
- **Logs** stay in 3.8 KB of memory. They leave the device only on request or with a crash.
- **Crashes:** `PW_CHECK` and `PW_CRASH` are reported after the next start, with the last logs. Logs written before `fwlaunch::Start()` are not kept. A fault before the SDK is first used restarts the device without a report. On Espressif's RISC-V chips, set `CONFIG_ESP_SYSTEM_USE_FRAME_POINTER=y` to get the functions that led to a crash; it added 6% to a sample firmware.
- **Commands** run one at a time on the SDK's thread and must answer before returning. A repeated command runs once.

| Limit | Value |
|---|---|
| Message | 4096 bytes |
| Update offer | 2048 bytes |
| Flags | 64 |
| One event | 128 bytes |
| One log | 256 bytes |
| Command answer | 320 bytes |

## The pretend blind

`./test.sh` builds a blind that runs on your computer, for trying the SDK without a board:

```sh
build/test/dusk/dusk_device \
  --host 127.0.0.1 --port 8883 --ca ca.pem --cert device.pem --key device.key \
  --device-id ID --product-id ID \
  --platform-key platform.pub.pem --brand-key brand.pub.pem \
  --state DIR --firmware-version 2.1.0 --hardware esp32c6 --revision B
```

`DIR` holds its flash and settings. `--firmware-version` counts only the first time. After that, the version comes from the installed image. Killing the program is like cutting the power.

| Option | Effect |
|---|---|
| `--crash-after MS` | Crashes once, that long after power on |
| `--fail-self-test` | Every new version fails its self-test |
| `--move-every MS` | Moves to a random position again and again |
| `--trial-ms MS` | How long new firmware runs before its self-test. 2000 if not set |
| `--health-every MS` | Time between health reports. 300000 if not set |
| `--retry-max MS` | Longest wait before connecting again. 5000 if not set |
| `--check-in MS` | Time between check-ins. Stays connected if not set |

Type `move 40`, `light 50000`, `block 1`, `block 0`, `check-in`, `stay` (connected) or `crash` while it runs. It prints lines such as `[dusk] started 2.1.0`, `[dusk] connected` and `[dusk] position 40 speed 100`.

### Firmware images for it

An image is a text header, an empty line, then any bytes:

```
FWLAUNCH-IMAGE 1
version=2.2.0
self_test=fail

```

`version` is required. `self_test=fail` and `crash_after_ms=500` are optional, and make that version misbehave. The program itself does not change: the header decides how it acts. A file without this header is treated as firmware that cannot start, so the device returns to the old version.

## License

[Apache 2.0](LICENSE). The parts it downloads have their own licenses: see [LICENSES.md](LICENSES.md).
