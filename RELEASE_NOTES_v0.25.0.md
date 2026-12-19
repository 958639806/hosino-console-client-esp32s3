# 星野 ESP32 多应用桌面 v0.25.0

适用 **Waveshare ESP32-S3-Touch-AMOLED-2.16**，16 MiB Flash、8 MiB 八线 PSRAM、480 × 480 屏幕。

**[固件包](https://github.com/958639806/hosino-console-client-esp32s3/releases/download/v0.25.0/hosino-esp32s3-v0.25.0-firmware.zip)** · [源码包](https://github.com/958639806/hosino-console-client-esp32s3/releases/download/v0.25.0/hosino-esp32s3-v0.25.0-source.zip) · [新版 GIF 与 MP4](https://github.com/958639806/hosino-console-client-esp32s3/releases/download/v0.25.0/hosino-esp32s3-v0.25.0-demos-smooth.zip) · [原版校验清单](https://github.com/958639806/hosino-console-client-esp32s3/releases/download/v0.25.0/SHA256SUMS.txt)

> **升级提醒**　v0.24.0 的应用分区只有 8 MiB。新版使用 14 MiB，设置区也已移位。旧布局不能直接写入新版应用，请备份后按[安装与升级说明](docs/FLASHING.md)操作。

## 六个新应用，桌面共 26 个入口

- **抖音、红果短剧**。上下换片、半屏评论、选集和追剧。红果重试会保留原集号和进度，在应用内完成核对。上游只提供部分集数时会明确提示，登录不保证全集可播。
- **星野投屏、电脑监控、快捷面板**。通过局域网查看电脑画面、回看性能曲线和使用常用快捷键。[电脑端源码与配对](server/desk_watch/README.md)
- **星野语音**。录音、识别、检查草稿，再确认发送。需要兼容的星野控制台与语音服务。
- **系统和哔哩哔哩**。新增控制中心和通知页，调整桌面、设置与最近任务动画。哔哩补充头像、统计、简介与评论切换、私信接口和播放重试。[媒体服务自建说明](docs/SELFHOST.md)

## 软件动图演示

这 9 段演示由电脑上的 LVGL 测试程序重新录制，每 20 毫秒采集一次画面。GIF 合并连续相同的画面，保留原本的停顿。没有补帧或加速。演示使用模拟数据，实际画面更新频率随操作变化，不能用它衡量手表帧率或联网速度。

新版演示包 `hosino-esp32s3-v0.25.0-demos-smooth.zip` 的 SHA-256 为 `84fcf8c7dc3362f5a0508936b7b4931da1b380569d4f91d86ec67b690e264528`。原始版本的固件、源码、动图包和校验清单均保留。

| 哔哩哔哩 · 简介与评论 | 抖音 · 半屏评论 | 红果短剧 · 选集 |
| :--: | :--: | :--: |
| [![从推荐进入详情，切换简介与评论，打开播放器](docs/demos/bilibili-motion.gif)](docs/demos/bilibili-motion.gif) | [![上下换片，展开半屏评论，再浏览个人页](docs/demos/douyin-motion.gif)](docs/demos/douyin-motion.gif) | [![在播放页追剧，上拉展开选集面板，切到第 4 集](docs/demos/hongguo-motion.gif)](docs/demos/hongguo-motion.gif) |

| 系统 · 控制中心 | 设置 · 亮度与音量 | 星野语音 · 录音到回复 |
| :--: | :--: | :--: |
| [![从桌面下拉控制中心，切换通知页并返回](docs/demos/system-motion.gif)](docs/demos/system-motion.gif) | [![滚动设置列表，调节亮度和媒体音量](docs/demos/settings-motion.gif)](docs/demos/settings-motion.gif) | [![录音后预览草稿，确认发送，查看回复并选择朗读](docs/demos/voice-motion.gif)](docs/demos/voice-motion.gif) |

| 星野投屏 · 放大与控制 | 电脑监控 · 曲线回看 | 快捷面板 · 常用操作 |
| :--: | :--: | :--: |
| [![连接模拟电脑桌面，放大查看并切换控制模式](docs/demos/casting-motion.gif)](docs/demos/casting-motion.gif) | [![从资源总览进入曲线，回看采样并切换硬件页](docs/demos/monitor-motion.gif)](docs/demos/monitor-motion.gif) | [![预览快捷键，切换页面并加入常用](docs/demos/deck-motion.gif)](docs/demos/deck-motion.gif) |

## 下载前须知

公开镜像在独立目录编译，通过分区、镜像摘要和源码输入校验，本次没有刷写实机。配置为 120 MHz PSRAM、GPIO44 TE 同步。联网应用使用自建服务，账号、配对资料与用户数据需自行配置。详见[验证范围](docs/VALIDATION.md)、[红果网关](server/hongguo_bridge/README.md)和[抖音依赖](server/douyin_bridge/README.md)。
