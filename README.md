# GBR3 Link Mini

**One ESP32-S3 connects a DS Lite running GBARunner3 to a Nintendo Switch for local two-player Pokémon trades.** Once set up, the board needs only USB power. No PC, phone, router, Celio room or internet connection is needed during play.

**一块 ESP32-S3，让运行 GBARunner3 的 NDSL 与 Switch 在本地交换宝可梦。** 配置完成后，给板子接上 USB 电源即可联机，游玩时无需电脑、手机、路由器或公网中继。

**[新板首次安装 · Start here](INSTALL.md)** · [FULL ZIP](https://github.com/chr5122/GBR3-Link-Mini/releases/download/v0.4.0/GBR3-Link-Mini-v0.4.0-ESP32-S3-FULL.zip) · [已有 Mini · Upgrade](UPGRADE.md) · [Release](https://github.com/chr5122/GBR3-Link-Mini/releases/tag/v0.4.0) · [Build and credits · 构建和致谢](BUILD.md)

```text
DS Lite (host)  ←→  ESP32-S3  ←→  Switch (guest)
                RFU           LDN
```

**首次刷入**　先完成 GB-Link 设备设置，再用乐鑫网页的 **Add HEX File** 打开 FULL 包中的一个 HEX 文件。请勿整片擦除。详见[分步教程](INSTALL.md)。

**First install**　Complete GB-Link board setup, then use **Add HEX File** in Espressif ESP Tool to load the single HEX in the FULL kit. Leave full erase off. [Step-by-step guide](INSTALL.md#english)

## What has been tested

In hardware tests with **GBARunner3 v1.5.4 clean + Mini v0.4.0**, the connection stayed stable across **multiple consecutive trades**. This is an early public test for the FireRed / LeafGreen two-player trade flow. Battles, Union Room, virtual cable, online play and Switch hosting are outside this release. Older builds may fall back to legacy transport. They have not passed the same test.

**[Download GBARunner3 v1.5.4 for DS Lite](https://github.com/chr5122/GBARunner3-Slot2-Online/releases/download/v1.5.4/GBARunner3_v1.5.4.nds)** · [Release notes](https://github.com/chr5122/GBARunner3-Slot2-Online/releases/tag/v1.5.4). The public build includes local REL1 plus online idle replies. New board owners should start with the [first installation guide](INSTALL.md#english) and the FULL ZIP. Complete the upstream board setup before flashing Mini. Neither ZIP includes the DS build, games, saves, keys or personal device configuration.

## Quick start

1. Use backed-up test saves. Follow [first installation](INSTALL.md#english) for a new board or [app upgrade](UPGRADE.md) for an existing Mini.
2. Power the board normally. On DS Lite, select **local** mode, press **L + R + X** for the green wireless mode, and lead a two-player trade at the Wireless Club.
3. With only your own trade room nearby, hold **BOOT for about one second**, then release. The board searches for up to 90 seconds. It selects the first eligible trade beacon.
4. Join on Switch through local wireless. Check the trainer names and both parties before trading. If using a serial monitor, look for `NATIVE joined rel=1`.
5. Wait for **both** games to finish saving. Check the teams again before repeating. Leave via the in-game menus. Stop testing if either party looks wrong. Never disconnect power during a save.

## 中文上手

实机测试中，使用 **GBARunner3 v1.5.4 clean + Mini v0.4.0** 的 NDSL 与 Switch **连续多次交换宝可梦，连接稳定**。本次公开测试面向火红／叶绿双人交换。对战、联盟房间、虚拟有线、公网模式和 Switch 当组长不在本版验证范围内。旧掌机版本可能回退到旧协议，尚未完成同等验证。

**[下载配套掌机程序 GBARunner3 v1.5.4](https://github.com/chr5122/GBARunner3-Slot2-Online/releases/download/v1.5.4/GBARunner3_v1.5.4.nds)** · [正式版说明](https://github.com/chr5122/GBARunner3-Slot2-Online/releases/tag/v1.5.4)。正式版包含本地 REL1 和公网空回包优化。新板请先完成设备初始化，再用 FULL 包刷入三段固件。两个版本包均不含掌机程序、游戏、存档、密钥或个人配置。

1. 先备份存档，用测试队伍验证。新板看[首次安装](INSTALL.md)，已刷 Mini 的板子看[应用升级](UPGRADE.md)。
2. ESP32-S3 正常上电。NDSL 选择本地模式，按 **L + R + X** 开启绿框无线，在无线俱乐部选择双人交换并当组长。
3. 确保附近只有自己的测试房。长按板上 **BOOT 约 1 秒**后松开，板子会在 90 秒内选择第一个符合条件的交换房间。
4. Switch 通过本地无线加入。核对双方训练家和队伍。如有串口监测，查看是否出现 `NATIVE joined rel=1`。
5. 等双方都保存结束，再核对队伍并继续交换。完成后从游戏菜单正常退出。队伍显示异常时请停止交换，保存中切勿断电。

## Diagnostics · 诊断

| Serial output | Meaning · 含义 |
|---|---|
| `NATIVE idle` | Ready for BOOT · 等待按键 |
| `NATIVE host ready ch=11` | Ready for Switch to join · 等待 Switch 加入 |
| `NATIVE joined rel=1` | REL1 active on the DS link · 掌机侧已协商可靠传输 |
| `NATIVE joined rel=0` | Legacy transport · 回退旧协议 |
| `rtx` / `qdrop` / `overflow` | Retries / queued frames dropped / receive overflow · 重传／发送排队丢弃／接收溢出 |

[Report a test · 反馈测试](https://github.com/chr5122/GBR3-Link-Mini/issues/new) with board model, both game versions, DS build, trade number, screen on each side and redacted `NATIVE` lines. 请附板型、两端游戏版本、掌机版本、交换轮次、两端画面和脱敏后的 `NATIVE` 日志。请勿上传密钥、存档或整片备份。

Maintained by [chr5122](https://github.com/chr5122). Built on [GB-Link Switch LDN](https://github.com/GB-Link/GB-Link-Switch-LDN). Independent community project, unaffiliated with Nintendo or The Pokémon Company.
