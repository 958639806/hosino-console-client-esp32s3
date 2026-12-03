# 刷入 v0.24.0

仅适用 **Waveshare ESP32-S3-Touch-AMOLED-2.16（16 MiB Flash、8 MiB PSRAM）**。下载 [Release](https://github.com/958639806/hosino-console-client-esp32s3/releases/tag/v0.24.0) 里的 `hosino-esp32s3-v0.24.0-firmware.zip` 和 `SHA256SUMS.txt`。先用 `Get-FileHash -Algorithm SHA256` 对照压缩包摘要，再解压。下列命令在解压目录运行，替换自己的端口。

建议使用 ESP-IDF 5.5.5 配套的 esptool 4.x。USB 如不识别，按住 BOOT 插入，再松开 BOOT；刷完若停在下载模式，松开 BOOT 后复位。

**升级已有星野固件：** 只有在确认当前分区表与包内 `partition-table.bin` 一致、`factory` 起始 `0x10000`、长度 `0x800000` 时才用此方式。先核对分区表，再单独写应用，不会覆盖 NVS 中的 Wi-Fi、配对等设置：

```powershell
python -m esptool --chip esp32s3 --port COM9 verify_flash 0x8000 partition-table.bin
# 仅在上一条校验成功后执行
python -m esptool --chip esp32s3 --port COM9 write_flash 0x10000 app.bin
```

**首次安装／分区表不同：** 需要保留旧固件或设置时先备份（备份内可能有私人数据，请留在本机）。再按包内三段地址刷入：

```powershell
python -m esptool --chip esp32s3 --port COM9 read_flash 0 0x1000000 private-backup.bin
python -m esptool --chip esp32s3 --port COM9 write_flash 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 app.bin
```

包内没有 NVS 镜像。三段写入保留本布局的 `0x9000–0xFFFF`（NVS 与 PHY），但不同布局的数据**不能据此保证兼容**。不需要整片擦除，`app.bin` **不能写在 `0x0`**。板子设有安全启动或 Flash 加密时，不适用这套普通明文刷写步骤。
