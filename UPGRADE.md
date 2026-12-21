# ESP32-S3 v0.4.0 · App update / 应用升级

[App-only ZIP / 仅升级应用](https://github.com/chr5122/GBR3-Link-Mini/releases/download/v0.4.0/GBR3-Link-Mini-v0.4.0-ESP32-S3.zip) · [New board / 新板首次安装](INSTALL.md) · [Source / 对应源码](https://github.com/chr5122/GBR3-Link-Mini/tree/v0.4.0)

**Existing installations only.** This update targets an already configured ESP32-S3 with the compatible single-app layout, such as the Mini v0.3.6 / v0.3.7 test setup. The app was built for 8 MB flash, DIO, 80 MHz. Larger boards must have the same layout. Do not use on a blank board, on a different chip, or with an unknown, encrypted or secure-boot setup. Keep a verified recovery backup and the previous working app. End all game sessions and close serial monitors before connecting one board.

**仅供已配置的 ESP32-S3 升级。** 适用于使用相同单应用分区的测试板，例如 Mini v0.3.6 / v0.3.7。构建配置为 8 MB、DIO、80 MHz，更大容量也须核对分区。空白板、其他芯片、启用加密或安全启动的设备以及配置不明的板子请勿刷入。保留可恢复的备份和原应用。退出游戏，关闭串口监测，只连接一块板。

| File / 文件 | Purpose / 用途 |
|---|---|
| `gbr3-mini-v0.4.0-esp32s3-app.bin` | Only writable image. Factory app at `0x10000` · 唯一要写入的应用 |
| `partition-table.ref` | For comparison at `0x8000` only. Never write this file · 仅用于核对，禁止写入 |
| `SHA256SUMS.txt` | File integrity · 文件校验 |

## Verify first · 先检查

Use esptool v5. Extract the release ZIP, open a terminal in the extracted directory and replace the sample port with the actual serial port. The examples use macOS. Verification may reset the board. **Stop if any command fails.**

使用 esptool v5。解压固件包后在解压目录打开终端。以下示例适用于 macOS，请将串口改为实际设备。校验可能使板子重启。**任何一步失败都请停止。**

```sh
shasum -a 256 -c SHA256SUMS.txt
python3 -m esptool --chip esp32s3 image-info gbr3-mini-v0.4.0-esp32s3-app.bin
PORT=/dev/cu.usbmodemXXXX
python3 -m esptool --chip esp32s3 --port "$PORT" verify-flash 0x8000 partition-table.ref
```

## Update · 写入应用

Only proceed after verifying the table, the version `native-rfu-0.4.0` and the same port after reset. Never erase the chip or write the app at address zero. Keep power connected until verification completes.

确认表匹配、固件版本为 `native-rfu-0.4.0`，且重启后仍是同一个串口，再执行下方命令。不要整片擦除，不要从地址零写入。保持供电直到校验完成。

```sh
python3 -m esptool --chip esp32s3 --port "$PORT" --baud 460800 write-flash --flash-mode keep --flash-freq keep --flash-size keep 0x10000 gbr3-mini-v0.4.0-esp32s3-app.bin
```

After the automatic reset, check for `NATIVE idle` on the serial monitor at 115200 baud. If needed, roll back by repeating the layout check and using your verified previous **app-only** image at the same app offset. Never place a full backup at the app offset.

完成后用 115200 波特率查看串口，确认出现 `NATIVE idle`。回滚时重新核对分区，再使用自己已验证的旧版**单独应用镜像**写回同一应用地址。禁止将整片备份写入应用分区。
