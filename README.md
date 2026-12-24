# GBR3 Link Mini

Trade Pokémon locally between a **DS Lite running GBARunner3** and a **Nintendo Switch** using one ESP32-S3. After setup, USB power is enough. A power bank works. No computer, phone, router or cloud relay is needed during play.

一块 ESP32-S3 就能让运行 GBARunner3 的 NDSL 和 Switch 在本地交换宝可梦。配置好后用充电宝供电即可，游玩时无需电脑、手机、路由器或公网中继。

**[v0.6.0 下载 / Release](https://github.com/chr5122/GBR3-Link-Mini/releases/tag/v0.6.0)** · [新板首次安装 / First install](INSTALL.md) · [升级与回滚 / Upgrade and rollback](UPGRADE.md) · [Build and credits / 构建与致谢](BUILD.md)

## v0.6.0 · 选谁当组长？

**先开房的一方当组长。** 使用本地模式，附近只开一个双人交换房。Mini 自动识别模式，日常联机无需按 BOOT。Switch 端使用《火红》或《叶绿》。

| 掌机游戏 | 先开房 | 掌机操作 | 接下来 |
|---|---|---|---|
| 火红／叶绿 | NDSL | L + R + X 绿框，二楼无线俱乐部选双人交换并当组长 | Switch 加入 |
| 火红／叶绿 | Switch | L + R + X 绿框，进无线俱乐部选加入 | 找到 Switch 组长后确认 |
| 红宝石／蓝宝石 | Switch | L + R + Y 青框，去二楼连接线交换柜台 | 双方进房，到桌前坐下交换 |

**实机范围**　维护者使用 Mini v0.6.0 和 **GBARunner3 v1.5.7 测试版** 完成了表中的三种交换流程。绿宝石仅有模拟测试，对战尚未实机验证。游戏进度仍可能限制部分交换。先备份存档，核对双方训练家和队伍，等双方保存结束并正常退房后再断电。

**掌机版本**　[GBARunner3 另行发布](https://github.com/chr5122/GBARunner3-Slot2-Online/releases)，两个固件包均不含 .nds。发布时公开的 v1.5.5 固定使用信道 11，建议先用第一行的玩法。Switch 当组长时可能使用信道 1 或 6，需要支持相应模式自动扫频的掌机版本。只升级 Mini 无法让 v1.5.5 自动扫频。

## v0.6.0 · Who hosts?

Choose **local mode** and open just one two-player trade room nearby. The board detects the mode automatically. Leave BOOT released during normal pairing. Use FireRed or LeafGreen on Switch.

| DS game | Open the room first on | DS controls | Next step |
|---|---|---|---|
| FireRed / LeafGreen | DS Lite | L + R + X (green), lead a two-player Wireless Club trade upstairs | Join on Switch |
| FireRed / LeafGreen | Switch | L + R + X (green), join in the Wireless Club | Select the Switch host |
| Ruby / Sapphire | Switch | L + R + Y (cyan), use the upstairs link cable trade counter | Enter and sit at the trade table |

The maintainer completed all three workflows on hardware with **Mini v0.6.0 + GBARunner3 v1.5.7 test build**. Emerald has simulation coverage only. Battles have not been verified on hardware. Game progress can still limit trades. Back up saves, confirm both trainers and parties, and keep power connected until both games finish saving and exit normally.

[GBARunner3 is distributed separately](https://github.com/chr5122/GBARunner3-Slot2-Online/releases). At release, the public v1.5.5 handheld build uses channel 11 only. Start with DS Lite hosting on that build. Switch-hosted rooms can use channels 1 or 6 and require a handheld build that scans those channels in the selected mode. Updating Mini alone cannot add scanning to v1.5.5.

## 安装与排查 / Setup and diagnostics

- **新板 / New board** · [FULL ZIP](https://github.com/chr5122/GBR3-Link-Mini/releases/download/v0.6.0/GBR3-Link-Mini-v0.6.0-ESP32-S3-FULL.zip) · [安装教程 / Installation](INSTALL.md). 先完成 GB-Link 设备配置，再刷入三段固件。Complete GB-Link board setup first. Leave **Erase all** off.
- **已装 Mini / Existing Mini** · [App ZIP](https://github.com/chr5122/GBR3-Link-Mini/releases/download/v0.6.0/GBR3-Link-Mini-v0.6.0-ESP32-S3.zip) · [升级教程 / Upgrade](UPGRADE.md). 核对分区后只升级应用。Verify the layout before updating the app.
- **串口 / Serial, 115200** · `NATIVE_AUTO idle` 等待开房 / searching · `auto->fwd` 掌机组长 / DS host · `auto->rev` Switch 组长 / Switch host · `rev->cable` 虚拟有线 / virtual cable.
- [反馈 / Report a problem](https://github.com/chr5122/GBR3-Link-Mini/issues/new) · 请附板型、游戏及掌机版本、组长、交换轮次和卡住时双方画面。Include the board, games, DS build, host, trade number and both screens. Redact personal details. Never post keys, saves or flash dumps.

Maintained by [chr5122](https://github.com/chr5122). Built on [GB-Link Switch LDN](https://github.com/GB-Link/GB-Link-Switch-LDN). Independent community project, unaffiliated with Nintendo or The Pokémon Company.
