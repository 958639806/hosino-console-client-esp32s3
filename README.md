# 星野 · ESP32 多应用桌面

把 480 × 480 的手表屏幕变成随身播放器和电脑遥控器。上下滑动刷视频，下拉调亮度，抬腕就能看电脑负载。**v0.25.0** 为微雪 **ESP32-S3-Touch-AMOLED-2.16** 提供 26 个应用，含 4 个界面与性能测试入口。

**[下载固件](https://github.com/958639806/hosino-console-client-esp32s3/releases/download/v0.25.0/hosino-esp32s3-v0.25.0-firmware.zip)** · [版本说明与校验文件](https://github.com/958639806/hosino-console-client-esp32s3/releases/tag/v0.25.0) · [安装与升级](docs/FLASHING.md) · [源码构建](docs/BUILD.md) · [自建媒体服务](docs/SELFHOST.md) · [验证记录](docs/VALIDATION.md)

> **从 v0.24.0 升级前请先备份。** 应用分区从 8 MiB 扩至 14 MiB，NVS 设置区移到了 Flash 尾部。旧布局不能只写 `app.bin`，原来的 Wi-Fi 和配对也不会自动迁移。请先看[分区说明](docs/FLASHING.md)。

## 软件动图演示

这 9 段演示由电脑上的 LVGL 测试程序重新录制，每 20 毫秒采集一次画面。GIF 合并连续相同的画面，保留原本的停顿。没有补帧或加速。演示使用模拟数据，实际画面更新频率随操作变化，不能用它衡量手表帧率或联网速度。

[下载 9 段 GIF 和同内容 MP4](https://github.com/958639806/hosino-console-client-esp32s3/releases/download/v0.25.0/hosino-esp32s3-v0.25.0-demos-smooth.zip) · 点击动图可单独查看。浏览器同时播放多张动图较慢时，可以用包内的 MP4。

| 哔哩哔哩 · 简介与评论 | 抖音 · 半屏评论 | 红果短剧 · 选集 |
| :--: | :--: | :--: |
| [![从推荐进入详情，切换简介与评论，打开播放器](docs/demos/bilibili-motion.gif)](docs/demos/bilibili-motion.gif) | [![上下换片，展开半屏评论，再浏览个人页](docs/demos/douyin-motion.gif)](docs/demos/douyin-motion.gif) | [![在播放页追剧，上拉展开选集面板，切到第 4 集](docs/demos/hongguo-motion.gif)](docs/demos/hongguo-motion.gif) |

| 系统 · 控制中心 | 设置 · 亮度与音量 | 星野语音 · 录音到回复 |
| :--: | :--: | :--: |
| [![从桌面下拉控制中心，切换通知页并返回](docs/demos/system-motion.gif)](docs/demos/system-motion.gif) | [![滚动设置列表，调节亮度和媒体音量](docs/demos/settings-motion.gif)](docs/demos/settings-motion.gif) | [![录音后预览草稿，确认发送，查看回复并选择朗读](docs/demos/voice-motion.gif)](docs/demos/voice-motion.gif) |

| 星野投屏 · 放大与控制 | 电脑监控 · 曲线回看 | 快捷面板 · 常用操作 |
| :--: | :--: | :--: |
| [![连接模拟电脑桌面，放大查看并切换控制模式](docs/demos/casting-motion.gif)](docs/demos/casting-motion.gif) | [![从资源总览进入曲线，回看采样并切换硬件页](docs/demos/monitor-motion.gif)](docs/demos/monitor-motion.gif) | [![预览快捷键，切换页面并加入常用](docs/demos/deck-motion.gif)](docs/demos/deck-motion.gif) |

## 先选想用的功能

| 使用场景 | 手表上能做什么 | 准备工作 |
| --- | --- | --- |
| 离线影音 | 用音乐、视频播放和相册打开 TF 卡上的媒体。视频横滑调进度，左侧调亮度，右侧调音量 | MP3、WAV、FLAC、JPEG 或 MJPEG AVI。普通 H.264 视频需先转码 |
| 电脑遥控 | 蓝牙飞鼠控制指针。星野投屏可缩放桌面，电脑监控能回看曲线，快捷面板可收藏常用键 | 飞鼠直接蓝牙配对。其余三项使用[局域网电脑端源码](server/desk_watch/README.md) |
| 哔哩哔哩与网易云音乐 | 看封面、评论和视频统计，选择播放参数，跟着原文、译文和罗马音看歌词 | [用自己的域名、设备令牌和账号搭建服务](docs/SELFHOST.md)。离线下载另受内容授权限制 |
| 抖音与红果短剧 | 上下切换短视频，展开半屏评论。选剧、追剧、续播，失败时按原集号重试 | [抖音服务与外部依赖](server/douyin_bridge/README.md) · [红果网关及自有片库](server/hongguo_bridge/README.md)。剧集目录不保证每集可播 |
| 星野控制台与星野语音 | 搜索历史、引用消息、查看任务，录音后核对草稿再发送 | 自备兼容控制台与语音服务。电脑朗读需另行授权 |
| Codex | 浏览会话、阅读历史、跟进当前任务 | [与本机 Codex 配对](server/codex_watch/README.md) |
| 系统与工具 | 设置、录音、声音频谱、画板、计算器、时钟、2048、重力小球 | 另有渲染测试、滚动测试、界面示例和性能测试 |

用手指左右滑动桌面切换整页图标，从底边上滑返回桌面，上滑稍停打开最近任务。系统保留状态栏和全面屏手势。

## 真机截图 · 哔哩哔哩

刷推荐时，封面角落就能看到视频时长。轻点封面或标题进入详情，播放键放在最显眼的位置，评论、相关视频、收藏和分享就在下面。想换种方式找视频，可以从底栏切到「发现」看排行榜，也可以从历史或收藏夹接着看。

| 推荐 · 看封面选片 | 详情 · 播放与互动 | 发现 · 找下一部 |
| :--: | :--: | :--: |
| [![推荐页：左侧是视频封面和时长，右侧是标题和 UP 主](docs/screenshots/bili-feed.png)](docs/screenshots/bili-feed.png) | [![详情页：粉色播放键下方是评论、相关视频、收藏和分享](docs/screenshots/bili-detail.png)](docs/screenshots/bili-detail.png) | [![发现页：全站热门、排行榜、直播、历史和收藏夹](docs/screenshots/bilibili.png)](docs/screenshots/bilibili.png) |

## 真机截图 · 网易云音乐

回到首页，底部的迷你播放器仍显示当前歌曲，点一下就能回到播放页。从首页点开花泽香菜的《恋爱循环》，再切到歌词页。曲目提供三种歌词时，日文原句、罗马音和中文翻译按句排在一起，唱到哪一句就高亮哪一句。

| 首页 · 迷你播放器 | 播放 · 封面与进度 | 歌词 · 跟唱 |
| :--: | :--: | :--: |
| [![每日推荐与最近播放，底部显示正在播放的歌曲](docs/screenshots/music-home.png)](docs/screenshots/music-home.png) | [![恋爱循环播放器：封面、歌手、音质和播放进度](docs/screenshots/music-playing.png)](docs/screenshots/music-playing.png) | [![同步歌词把原文、罗马音、中文翻译排在一起，当前句高亮](docs/screenshots/music-lyrics.png)](docs/screenshots/music-lyrics.png) |

想提前看下一段词，可以上下滑动。点「回到当前」就能接着唱。音质页把所选档位和当前实际音频分开显示。想带出门听，可以在下载管理里把有下载权限的歌曲存进 TF 卡。

| 翻词 · 回到当前 | 音质 · 四档选择 | 下载 · 存到 TF 卡 |
| :--: | :--: | :--: |
| [![手动浏览打上花火的歌词，右上角可以回到当前句](docs/screenshots/music-browse.png)](docs/screenshots/music-browse.png) | [![标准、较高、极高和无损四个音质选项](docs/screenshots/music-quality.png)](docs/screenshots/music-quality.png) | [![下载管理：歌曲下载按钮和 TF 卡离线音乐入口](docs/screenshots/music-download.png)](docs/screenshots/music-download.png) |

以上截图来自较早的同板型开发版本，保留原比例。点图可看原尺寸，也可以看[当时的桌面和蓝牙飞鼠入口](docs/screenshots/desktop.png)。

## 硬件与发布范围

- 本版适用 16 MiB Flash、8 MiB 八线 PSRAM 的目标板。CO5300 屏幕走 QSPI，TF 卡走单线 SDMMC。应用镜像占 9.51 MiB，14 MiB 分区还剩 4.49 MiB。具体地址和 SHA-256 见[固件清单](firmware/release-manifest.json)。
- 公开构建使用生成的静态壁纸、120 MHz PSRAM 与 GPIO44 TE 同步。基准板接有 TE 跳线，未接线的设备没有该同步信号。不同板子的内存稳定性和显示效果可能不同。
- 发布包提供手表固件、源码和自建示例。电脑端以源码提供。平台账号、登录凭证、浏览器资料、私人壁纸、用户媒体和 NVS 备份均不随包分发。本次公开构建已在电脑上校验，未拿此镜像重刷手表。

基于 Waveshare 的 `03_esp-brookesia`、ESP-IDF 5.5.5、ESP-Brookesia 与 LVGL。项目集成代码见 [LICENSE](LICENSE)，字体、媒体库和板级组件等遵循[各自的许可](THIRD_PARTY_NOTICES.md)。这是独立社区项目。
