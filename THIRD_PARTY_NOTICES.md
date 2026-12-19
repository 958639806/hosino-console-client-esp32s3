# 第三方许可与来源

本仓库新增的原创集成代码采用根目录 [Apache-2.0](LICENSE)；已有文件头、组件 LICENSE、字体许可及下列第三方条款优先适用于相应内容。根许可证不替换它们，也不表示整个依赖栈具有统一许可证。

| 内容 | 来源与适用条款 |
| --- | --- |
| 目标板示例、BSP、Brookesia 与移入的应用 | Waveshare ESP32-S3-Touch-AMOLED-2.16 / 1.75 / 1.8、Espressif ESP-Brookesia；Apache-2.0，保留原文件声明及 `licenses/upstream/` |
| LVGL 与 LVGL Benchmark | LVGL；MIT，见 `overlay/components/hosino_lvgl_benchmark/LICENSE.txt`，原库由组件管理器获取 |
| JPEGDEC 与音频播放器适配 | 原始 Apache-2.0 声明及组件内来源说明；本仓库保留适配后的源码 |
| FatFs | ChaN 原许可及 ESP-IDF 文件中的 Apache-2.0 声明，见组件原文件；不要整体重标为 MIT |
| 中文、符号及 emoji 字库 | SIL Open Font License 1.1，见各字体目录的 `OFL.txt` / `licenses/` 和生成清单 |
| ESP Player、GMF 及部分媒体依赖 | **Espressif Modified MIT / `LicenseRef-Espressif-Modified-MIT`** 等各组件原条款，见组件 LICENSE 和 `licenses/apps-v6-media/`；该条款限定与乐鑫产品配合使用，不是普通 MIT |
| Helix MP3 | `chmorgan/esp-libhelix-mp3@1.0.3` 的外层封装与内部库有不同许可；内部 Helix 使用 RealNetworks RPSL / RCSL，见 `licenses/helix-mp3/`，不能仅用外层 Apache-2.0 概括 |
| FFmpeg 服务端工具 | 脚本从 FFmpeg 官方发布获取对应源码并作 MJPEG-FLV 兼容补丁；受 FFmpeg 自身许可约束，本仓库不附带 FFmpeg 二进制 |
| curl_cffi 等服务端依赖 | 按 `requirements.txt` 获取，各依赖的许可证继续适用 |

本次构建的依赖版本与哈希见 `config/release-dependencies.lock.in`、各组件 `SOURCE.md` / `PROVENANCE.json` 和 `source-lock.json`。部分乐鑫媒体实现由注册表以预编译库提供；**这里公开的是项目源码和适配代码，不宣称所有第三方编解码实现都开放源码。**


## v0.25.0 发布范围

本次提供目标乐鑫板专用的三段固件。`CONFIG_AUDIO_PLAYER_ENABLE_MP3` 已关闭，旧 BSP 播放器不再链接 Helix MP3 解码实现；依赖锁仍保留旧封装的头文件依赖。本地音乐走另一条乐鑫音频链（含 MP3、WAV、FLAC）。旧源码文件及其中的许可继续保留。

发布 ZIP 中的 `licenses/` 提供板级和媒体依赖、字体及 SDK 的许可与版权说明。只面向上述 Espressif 产品使用，不附任何平台账号、用户媒体或生产服务配置。当前 PSRAM、TE 和分区布局详见 README 及刷机说明。


## 可选配对工具与演示

- 红果网关使用的可选 Go 助手依赖见 `server/hongguo_bridge/mobile_helper/go.mod`、`go.sum` 及同目录许可。可选 hongguo-web 适配器按清单校验上游文件，安装时须保留其 MIT 许可证。源码包不含上游运行目录、编译器、外部播放器或编解码工具。
- Windows 配对工具和媒体服务的外部依赖按各自说明安装。项目没有附带用户账号、浏览器资料或服务端运行环境。
- 截图与动图展示软件界面，画面中的平台商标、封面和其他第三方内容归各自权利人所有。项目代码许可不改变这些内容的权利归属。
