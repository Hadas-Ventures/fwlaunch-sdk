# Licenses

The SDK itself is under the Apache License 2.0, in [LICENSE](LICENSE). Include it with your product.

Your firmware contains these parts. Pigweed comes from your project, as does nanopb on Zephyr. CMake downloads the others at the versions in `cmake/third_party.cmake`, and each download includes the full license text.

| Part | Version | License | What you must do |
|---|---|---|---|
| [Pigweed](https://pigweed.dev) | yours. Tested with commit `0930c2ec` | Apache 2.0 | Include the license with your product |
| [nanopb](https://github.com/nanopb/nanopb) | 0.4.9.1 | zlib | Nothing |
| [coreMQTT](https://github.com/FreeRTOS/coreMQTT) | 2.3.1 | MIT | Include the license with your product |

`sbom.json`, which goes into your releases, names the Pigweed that the SDK is tested with. If yours is another version, give `fwlaunch pack` your own list with `--sbom`.

Your chip's own software, such as ESP-IDF, Zephyr, MCUboot and Mbed TLS, has its own licenses. It is not part of this SDK, so add it to your bill of materials.

Only used while building: grpcio-tools (Apache 2.0), protobuf (BSD 3-Clause) and setuptools (MIT).
