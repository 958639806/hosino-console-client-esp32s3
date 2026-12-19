# 安装或升级 v0.25.0

仅适用于 **Waveshare ESP32-S3-Touch-AMOLED-2.16（16 MiB Flash、8 MiB 八线 PSRAM）**。启用安全启动或 Flash 加密的设备不能照此写入普通明文镜像。

从 [Release](https://github.com/958639806/hosino-console-client-esp32s3/releases/tag/v0.25.0) 下载 `hosino-esp32s3-v0.25.0-firmware.zip` 和 `SHA256SUMS.txt`。先用 `Get-FileHash -Algorithm SHA256` 核对 ZIP，再解压并对照 `SHA256-FIRMWARE.txt` 检查三个镜像。下文以 ESP-IDF 5.5.5 配套的 esptool 4.x 和 PowerShell 为例。在解压目录运行，把 `$port` 改成自己的端口。

## 先确认布局

| 项目 | v0.24.0 | v0.25.0 |
| --- | --- | --- |
| 应用起点 | `0x10000` | `0x10000` |
| 应用容量 | 8 MiB | 14 MiB（`0xE00000`） |
| NVS 设置 | `0x9000`，24 KiB | `0xFC0000`，256 KiB |
| PHY | `0xF000`，4 KiB | `0xF000`，4 KiB |

**旧布局放不下 9,970,304 字节的应用。** 三段镜像均不包含 NVS，也不会把旧设置复制到新位置。升级前请保留整片备份并准备重新设置 Wi-Fi、账号与设备配对。需要保留原配对且没有迁移方案时，请先停在备份步骤。不要把个人备份上传到 GitHub。

```powershell
$port = 'COM9'  # 替换为实际端口
python -m esptool --chip esp32s3 --port $port flash_id
# 确认实际容量为 16 MiB，并为每次备份使用新文件名
$backup = "private-backup-$(Get-Date -Format yyyyMMdd-HHmmss).bin"
python -m esptool --chip esp32s3 --port $port read_flash 0 0x1000000 $backup
if ($LASTEXITCODE -ne 0 -or (Get-Item $backup).Length -ne 0x1000000) { throw '备份不完整，请停止' }
Get-FileHash -Algorithm SHA256 $backup
```

## 仅同布局设备更新应用

先比较现有分区表。只有校验通过且设备已有兼容的星野引导程序时，才单独更新应用。这一步不会写入 NVS。通信错误也会导致校验失败，请先排除连接问题。

```powershell
python -m esptool --chip esp32s3 --port $port verify_flash 0x8000 partition-table.bin
if ($LASTEXITCODE -ne 0) { throw '分区表未通过校验，禁止单独写应用' }
python -m esptool --chip esp32s3 --port $port write_flash 0x10000 app.bin
```

## 首次安装或已确认需要换布局

确认已备份，检查原设备在新应用区和新 NVS 区是否另有数据。旧分区不同可能导致原数据不可访问。准备好重新配对后写入三段镜像。

```powershell
python -m esptool --chip esp32s3 --port $port write_flash 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 app.bin
if ($LASTEXITCODE -ne 0) { throw '写入失败，请检查串口和电源' }
python -m esptool --chip esp32s3 --port $port verify_flash 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 app.bin
```

`app.bin` 不能写到 `0x0`。本包没有合并整片镜像，不要求整片擦除。若 USB 不识别，可按住 BOOT 插入后松开。写入后仍在下载模式时，松开 BOOT 后复位。首次启动后到「设置 → 存储」查看应用和 NVS 容量，再配置网络与配对。
