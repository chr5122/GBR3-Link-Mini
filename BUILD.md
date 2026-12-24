# Building GBR3 Link Mini v0.6.0

The scripts target Apple Silicon macOS with Xcode Command Line Tools, Git, Bash, Python 3.12 and Node.js 24. From the root of a fresh checkout, run

```sh
bash tools/setup.sh
bash tools/test.sh
bash tools/build.sh
```

Setup downloads the pinned source trees and ESP-IDF toolchain into `.local/`. Tests and builds do not flash hardware. To reuse a prepared dependency directory, set `NATIVE_DEPS` to its absolute path containing `src/` and `idf-tools/`. Run tests and builds sequentially. Both regenerate the integration sources in `.local/generated/`.

The app is `build/ldn_bridge.bin`. The version string is `native-rfu-0.6.0`. Build timestamps and ELF digests can change the image checksum. The release checksum applies to the distributed binary. See [the upgrade guide](UPGRADE.md) for the supported layout.

在 Apple 芯片 Mac 安装命令行开发工具、Git、Python 3.12 和 Node.js 24 后按上方顺序执行。首次运行需要联网。测试及构建不写开发板。构建目录中的时间戳和 ELF 摘要可能导致本地文件校验值不同。发布校验值只对应发布附件。

## Source and attribution

- **chr5122 / GBR3 Link Mini** adds the DS-side local RFU transport, REL1 negotiation and recovery, idle replies, session and trade handling, tests and ESP32-S3 integration. The release includes the native sources under `firmware/`, both trade patches under `patches/` and integration changes in `tools/prepare.py`. See [AGPL-3.0](LICENSE).
- [GB-Link / GB-Link-Switch-LDN](https://github.com/GB-Link/GB-Link-Switch-LDN/tree/03a54d191e9a3f390ba65ebc83d2d833fd661608) provides the base firmware and Switch side. The exact upstream tree is fetched by `tools/setup.sh`. Its LDN protocol components retain [GPL-3.0](licenses/LDN-GPL-3.0.txt). Upstream credits [easyworld](https://github.com/easyworld/frlg-ldn-trade-esp32) and [tornadus](https://github.com/tornadus/frlg-ldn-trade).
- The C translator in `firmware/cable_translator.c` is a port of [GB-Link’s CableTranslator](https://github.com/GB-Link/GB-Link-Switch-LDN/blob/03a54d191e9a3f390ba65ebc83d2d833fd661608/web/js/cable/translator.js). The test harness compares its output against that pinned JavaScript implementation. Mini adds native DS cable transport, automatic mode selection and Switch-hosted RFU sessions.
- [Espressif ESP-IDF v6.1](https://github.com/espressif/esp-idf/tree/fff9895c82d744c7237be8847347bdd1b07c6643) provides the SDK and drivers. See [Apache-2.0](licenses/ESP-IDF.txt) and the individual component notices in the pinned SDK.
- The upstream firmware includes the [Zstandard 1.5.6](https://github.com/facebook/zstd/tree/v1.5.6) decoder. See [BSD license](licenses/Zstandard.txt).

The host tests cover discovery, malformed frames, reconnects, idle replies, handshake fallback, 14 simulated delivery scenarios, trade recovery, Switch-hosted sessions, virtual cable loss recovery and three translator comparisons. The simulation uses the C transport on both ends. It cannot measure radio conditions or replace hardware testing.
