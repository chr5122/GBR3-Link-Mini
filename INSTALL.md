# GBR3 Link Mini v0.4.0 · 首次完整安装 / First installation

[完整包 FULL ZIP](https://github.com/chr5122/GBR3-Link-Mini/releases/download/v0.4.0/GBR3-Link-Mini-v0.4.0-ESP32-S3-FULL.zip) · [English instructions](#english) · [已装 Mini 的板子只升级应用](https://github.com/chr5122/GBR3-Link-Mini/blob/main/UPGRADE.md)

**从新板到联机分两步。** 先完成 GB-Link 的设备初始化，再一次写入 Mini 的引导程序、分区表和应用。Mini v0.4.0 的 USB 输入不接收配置命令，不能跳过第一步。交换测试使用的是已配置的开发板。完整包做过离线镜像、分区和模拟写入检查，尚未在全新板上跑完本指南。

### 1. 准备开发板

- 使用带 BOOT 和复位键、支持原生 USB 的 **ESP32-S3**，闪存至少 **8 MB**，支持 DIO 80 MHz。核对的是 Flash 容量，与 PSRAM 容量无关。不要使用 C3、C6、普通 ESP32、启用安全启动或闪存加密的板子。
- 用电脑 Chrome 或 Edge 和 USB 数据线。双口板使用原生 USB 口。一次只连一块板。已有其他程序请先备份并确认可恢复，配置不明先停下。
- 新板先打开 [GB-Link 的设备设置页](https://switch.gblink.io/)，只完成第 1 项 **ESP32 board**。按页面指引连接开发板、安装上游固件并完成自己的设备配置。确认页面识别为 ESP32-S3，且设置成功，再断开网页连接、关闭标签页。无需进行第 2 项实体适配器设置。不要公开私人配置、密钥或整板备份。
- 已完成此设置的 GB-Link 板可跳过上游安装。核对过的上游版本为 **2.2.4**。其他版本请用下方脚本核对分区。已安装 Mini 的用户直接走升级指南。
- 下载并解压 **FULL.zip**。以下方式二选一。同一块板只需刷一次。

### 2A. 电脑网页刷入，无需 Python

1. 关闭占用串口的软件。打开[乐鑫 ESP Tool](https://espressif.github.io/esptool-js/)，在 **Program** 区点 **Connect**，选择该板的 USB 串口。确认识别到 ESP32-S3。若连接失败，按住 BOOT，短按一次 RST，再松开 BOOT 并重新连接。Safari 不支持此网页工具。
2. 点 **Add HEX File**，一次选中 `GBR3-Link-Mini-v0.4.0-FULL.hex`。网页应自动出现下表三个地址。忽略最初的空白行，无需手填地址，也不要再添加 BIN 文件。若没有这个按钮，可刷新页面后用 **Add File** 手动选择下表三个 BIN 文件，填入对应地址。两种方式不要混用。
3. **Erase all 必须不勾选**，不要点 **Erase Flash**。Flash Mode、Frequency、Size 都选择 **keep** 保持镜像设置。

| Flash Address | FULL ZIP 中的文件 / File | 长度 / Bytes |
|---|---|---|
| `0x0000` | `0x0000-bootloader.bin` | 21,120 |
| `0x8000` | `0x8000-partition-table.bin` | 3,072 |
| `0x10000` | `0x10000-mini-v0.4.0.bin` | 1,053,968 |

4. 再核对三个地址和长度，点击 **Program**。等待三段写入和校验完成。不要拔线。断开网页连接，松开 BOOT，短按 RST 或重新上电。

### 2B. 自动核对分区后刷入，适合命令行用户

在解压目录中打开终端。用已安装 Python 3.10+ 的环境执行下方命令。macOS 和 Linux 可将 `python` 换为 `python3`，Windows 可用 `py`。

```sh
python -m pip install "esptool>=5,<6"
python install_full.py
python -m serial.tools.list_ports
python install_full.py --port COM5
```

最后一行把 `COM5` 换为实际端口，例如 macOS 的 `/dev/cu.usbmodem1101`。无端口参数时只检查压缩包中的固件。输入 `CHECK` 会重启并校验板上分区表，确认设置完成且设备未变后输入 `INSTALL` 才写入三段。表不匹配、校验失败或串口改变时停止。不要通过全擦绕过错误。

### 3. 开始交换

1. 正常启动后可用 115200 波特率查看 `NATIVE idle`。这只表示 Mini 已启动。若只有启动日志却无法建房，先确认第一步已完成。
2. 另行下载[掌机正式版 GBARunner3 v1.5.4](https://github.com/chr5122/GBARunner3-Slot2-Online/releases/download/v1.5.4/GBARunner3_v1.5.4.nds)。NDSL 选本地模式，按 **L + R + X** 开启绿框无线，在无线俱乐部当双人交换组长。
3. 附近只保留自己的交换房间。按住板上 BOOT 约一秒后松开。看到 `NATIVE host ready ch=11` 后由 Switch 从本地无线加入。`NATIVE joined rel=1` 表示掌机侧可靠传输已启用。
4. 核对训练家和队伍，先用已备份的测试存档尝试。双方完成保存前不要断电。正常退出后可改用充电宝供电。

### English

This full kit contains all three Mini firmware segments. The maintainer tested trades on a configured board. The new-board procedure has had offline checks only.

1. Use an ESP32-S3 with native USB, BOOT and reset buttons, at least 8 MB of flash and DIO 80 MHz support. Use a USB data cable and a desktop browser. Back up any existing board first. Stop for unknown layouts, secure boot or encrypted flash.
2. **New boards** need one-time setup through [GB-Link](https://switch.gblink.io/). Complete **ESP32 board** only, including the upstream firmware and your own device configuration. Confirm success and disconnect the page. Mini v0.4.0 only accepts telemetry output over USB. A successful Mini boot alone does not confirm personal setup. The verified upstream layout is v2.2.4 for S3. For other versions use the guarded script below. Never share private setup data.
3. Extract the **FULL** ZIP. Choose one method.
   - **Browser** — In desktop Chrome or Edge, close other serial tools and open [Espressif ESP Tool](https://espressif.github.io/esptool-js/). Select **Program → Connect**, confirm ESP32-S3 and click **Add HEX File** once. Choose `GBR3-Link-Mini-v0.4.0-FULL.hex`. Check the three addresses and lengths against the table above. The initial empty row can stay. If HEX import is unavailable, start over and use **Add File** with the three BIN files and addresses instead. Never mix methods. Leave **Erase all unchecked**, never click **Erase Flash** and set all three flash options to **keep**. Select **Program** and wait for all writes and checks to finish. Disconnect and reset with BOOT released. If connection fails, hold BOOT, tap RST, release BOOT and reconnect.
   - **Terminal** — In the extracted folder use Python 3.10+ and the commands under 2B. Replace COM5 with your port. Without a port the script checks the files offline. Type CHECK to reset and compare the partition table, then INSTALL to write all three parts on the same board. Stop on any error. The script does not check personal settings.
4. Look for `NATIVE idle` at 115200 baud. Lead a local Wireless Club trade on DS Lite using L + R + X and [GBARunner3 v1.5.4 for DS Lite](https://github.com/chr5122/GBARunner3-Slot2-Online/releases/download/v1.5.4/GBARunner3_v1.5.4.nds) (separate download). Hold BOOT for one second, release and join on Switch. Check for `NATIVE joined rel=1`. Use backed-up test saves and wait until both sides finish saving before disconnecting.

### Layout · 分区

The Intel HEX file encodes three separate address ranges. The three writes skip `0x9000–0xFFFF` (NVS and PHY). Do not combine them into a zero-padded or FF-padded raw binary. 三段分开写入以避开配置区。不要自行合为从零开始的填充镜像。 [Espressif esptool](https://docs.espressif.com/projects/esptool/en/latest/esp32s3/esptool/basic-commands.html) · [GB-Link upstream](https://github.com/GB-Link/GB-Link-Switch-LDN)
