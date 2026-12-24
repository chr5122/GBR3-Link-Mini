"""Install the v0.6.0 first-use kit after upstream board setup. Checks only by default."""
import argparse
import hashlib
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
PARTS = [
    ("0x0000", "0x0000-bootloader.bin", "45a1bb606dd2431195f544bf6688d34adb2be38100428ce4c2f1f9cca0299c83"),
    ("0x8000", "0x8000-partition-table.bin", "5295e8c42d6fb5f95e4e8a185932c6191d27cfc5078322475347e40e71af815a"),
    ("0x10000", "0x10000-mini-v0.6.0.bin", "99ef1f8611c0598ff58502078700c96cd8b95c6d4dab668e0af917d935ec5691"),
]


def check_files():
    for _, name, digest in PARTS:
        if hashlib.sha256((ROOT / name).read_bytes()).hexdigest() != digest:
            raise ValueError("Checksum mismatch / 文件校验失败 " + name)
        print("OK", name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="COM port or /dev/... (omit to check files only)")
    args = parser.parse_args()
    check_files()
    if not args.port:
        print("Files checked. No device accessed. / 文件通过，未访问设备。")
        return
    from importlib.metadata import version
    if version("esptool").split(".")[0] != "5":
        raise ValueError("Use esptool 5.x / 请使用 esptool 5.x")
    cmd = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", args.port]

    def run(*options):
        subprocess.run(cmd + list(options), cwd=ROOT, check=True)

    print("Checking the partition table will reset the board. Close games and serial monitors.")
    print("校验分区将重启板子。请先退出游戏并关闭串口工具。", args.port)
    if input("Type CHECK / 输入 CHECK 校验 > ").strip() != "CHECK":
        return
    run("verify-flash", *PARTS[1][:2])
    print("Table matches. This does not check personal configuration. Keep the same board connected.")
    print("分区匹配。工具不会读取个人配置。请保持同一块板连接。")
    print("Only for a backed-up, configured ESP32-S3 with >=8 MB flash. No secure boot or flash encryption.")
    print("仅用于已备份、已完成初始化、闪存至少 8 MB、未启用安全启动及闪存加密的 ESP32-S3。")
    if input("Type INSTALL to write all three parts / 输入 INSTALL 写入三段 > ").strip() != "INSTALL":
        return
    check_files()
    parts = [value for part in PARTS for value in part[:2]]
    run("write-flash", "--flash-mode", "keep", "--flash-freq", "keep", "--flash-size", "keep", *parts)
    print("Write complete. Watch for NATIVE_AUTO idle after reset. / 写入完成，重启后查看 NATIVE_AUTO idle。")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, ImportError, subprocess.CalledProcessError, EOFError, KeyboardInterrupt) as exc:
        print("Stopped / 已停止", exc, file=sys.stderr)
        sys.exit(1)
