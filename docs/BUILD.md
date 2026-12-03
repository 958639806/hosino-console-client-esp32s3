# 构建 v0.24.0

使用 ESP-IDF **v5.5.5**（[固定提交与板型](../source-lock.json)）、ESP32-S3 工具链、Python 3 和 Git。碰到 Windows 路径长度限制时，请把暂存和构建路径放在无空格的短 ASCII 路径下。以下命令在已激活相应版本的 **ESP-IDF PowerShell** 中运行。

```powershell
git clone --branch v0.24.0 https://github.com/958639806/hosino-console-client-esp32s3.git
cd hosino-console-client-esp32s3
.\scripts\Setup-Upstream.ps1
python .\scripts\stage-release.py --project C:\esp\hosino024\p
cd C:\esp\hosino024\p
idf.py -B C:\esp\hosino024\b -DIDF_TARGET=esp32s3 -DPROJECT_VER=v0.24.0 -DSDKCONFIG_DEFAULTS=sdkconfig.80.defaults -DHOSINO_TE_SYNC=ON -DHOSINO_TE_ASYNC=ON -DHOSINO_CODEX_WATCH=ON build
```

暂存脚本从锁定的微雪 Git 提交取出原示例，用 `config/release-inputs.json` 里逐项校验的 `overlay-apps/` 文件覆盖它，展开本地依赖路径，并安装 `config/release.sdkconfig`。`--project` 必须指向新目录；已有目录不会被覆盖。构建首次运行时需要访问乐鑫组件注册表。仓库保留旧预览版的比较脚本和示例，仅以上命令对应 v0.24.0。

构建目录中的 `flasher_args.json` 列出本次构建的镜像与参数；刷机见 [FLASHING.md](FLASHING.md)。发布包使用独立目录与本机的锁定依赖缓存构建，不保证不同机器的构建输出逐字节相同。
