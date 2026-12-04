# 星野 · ESP32 多应用桌面

在微雪 **ESP32-S3-Touch-AMOLED-2.16** 的 480 × 480 屏幕上，用手势切换 20 个应用：从 TF 卡播放音乐和视频，用腕上的蓝牙飞鼠控制电脑，或配对服务端后进入哔哩哔哩、网易云音乐、星野控制台和 Codex。

**[下载 v0.24.0 固件](https://github.com/958639806/hosino-console-client-esp32s3/releases/tag/v0.24.0)** · [首次刷机与保留设置升级](docs/FLASHING.md) · [从源码构建](docs/BUILD.md) · **[哔哩和网易云自建教程](docs/SELFHOST.md)** · [验证记录](docs/VALIDATION.md)

## 哔哩哔哩

刷推荐时，封面角落就能看到视频时长。轻点封面或标题进入详情，播放键放在最显眼的位置，评论、相关视频、收藏和分享就在下面。想换种方式找视频，可以从底栏切到「发现」看排行榜，也可以从历史或收藏夹接着看。

| 推荐 · 看封面选片 | 详情 · 播放与互动 | 发现 · 找下一部 |
| :--: | :--: | :--: |
| [![推荐页：左侧是视频封面和时长，右侧是标题和 UP 主](docs/screenshots/bili-feed.png)](docs/screenshots/bili-feed.png) | [![详情页：粉色播放键下方是评论、相关视频、收藏和分享](docs/screenshots/bili-detail.png)](docs/screenshots/bili-detail.png) | [![发现页：全站热门、排行榜、直播、历史和收藏夹](docs/screenshots/bilibili.png)](docs/screenshots/bilibili.png) |

## 网易云音乐

回到首页，底部的迷你播放器仍显示当前歌曲，点一下就能回到播放页。下面三张连起来，是从首页点开花泽香菜的《恋爱循环》，再切到歌词的样子：有对应歌词时，日文原句、罗马音和中文翻译按句排在一起，唱到哪一句就高亮哪一句。

| 首页 · 迷你播放器 | 播放 · 封面与进度 | 歌词 · 跟唱 |
| :--: | :--: | :--: |
| [![每日推荐与最近播放，底部显示正在播放的歌曲](docs/screenshots/music-home.png)](docs/screenshots/music-home.png) | [![恋爱循环播放器：封面、歌手、音质和播放进度](docs/screenshots/music-playing.png)](docs/screenshots/music-playing.png) | [![同步歌词把原文、罗马音、中文翻译排在一起，当前句高亮](docs/screenshots/music-lyrics.png)](docs/screenshots/music-lyrics.png) |

想提前看下一段词，可以上下滑动；点「回到当前」就能接着唱。音质页把所选档位和当前实际音频分开显示。想带出门听，可以在下载管理里把有下载权限的歌曲存进 TF 卡。

| 翻词 · 回到当前 | 音质 · 四档选择 | 下载 · 存到 TF 卡 |
| :--: | :--: | :--: |
| [![手动浏览打上花火的歌词，右上角可以回到当前句](docs/screenshots/music-browse.png)](docs/screenshots/music-browse.png) | [![标准、较高、极高和无损四个音质选项](docs/screenshots/music-quality.png)](docs/screenshots/music-quality.png) | [![下载管理：歌曲下载按钮和 TF 卡离线音乐入口](docs/screenshots/music-download.png)](docs/screenshots/music-download.png) |

以上为开发期间在同一板型上抓取的应用画面，保留原比例，点图可看原尺寸。也可以看[完整桌面和蓝牙飞鼠入口](docs/screenshots/desktop.png)。

## 可以怎么玩

| 应用 | 操作与用途 |
| --- | --- |
| 蓝牙飞鼠 | 用腕部动作移动指针，应用内调灵敏度、滚动和切换已配对主机；已有两台设备切换及切回的真机记录。 |
| 哔哩哔哩 | 从封面卡片进入详情、在线播放，或缓存到 TF 卡。可调清晰度、帧率和码率；发现页可进入排行、历史和收藏等入口。联网功能需要兼容桥接服务。 |
| 网易云音乐 | 播放页显示封面和进度，可选择音质、浏览歌词和队列；账号、音源与离线下载取决于服务及歌曲授权。 |
| 星野控制台 | 在对话与管理间切换，查找消息、加载历史、引用到草稿，也能查看定时任务和服务状态。需配对兼容控制台。 |
| Codex | 与自己的电脑配对后浏览会话、读取历史、发送跟进。见[电脑端配对说明](server/codex_watch/README.md)。 |
| 本地音乐、视频和相册 | 播放 MP3、WAV、FLAC、MJPEG AVI 和浏览 JPEG；视频可拖动进度，左右半屏分别调亮度、音量。AVI 只是容器，H.264/Xvid 视频需先转为 MJPEG。 |

另外 12 个入口是：设置、录音、声音频谱、画板、计算器、时钟、2048、重力小球、渲染测试、滚动测试、界面示例和性能测试。保留系统状态栏、桌面整页滑动、底部上滑返回和最近任务。测试工具也计入 20 个应用。

## 板型和服务

这份镜像针对 **ESP32-S3-Touch-AMOLED-2.16，16 MiB Flash、8 MiB 八线 PSRAM**。屏幕为 CO5300，显示走 QSPI；TF 卡使用单线 SDMMC。发布配置启用了 120 MHz PSRAM 和 GPIO44 的 TE 显示同步。基准板接有 TE 跳线；未改线设备收不到这个同步脉冲，不能据此保证防撕裂或相同帧率。

离线媒体、画板和飞鼠等功能不依赖项目的云服务。在线应用不随固件附送账号、设备令牌或私人服务访问权。配套的两个桥接服务、HTTPS 配置、USB 配对和常见错误见 **[自建哔哩和网易云服务](docs/SELFHOST.md)**。星野控制台须配置自己的兼容服务（源码里的回退域名是示例）；Codex 通过电脑端独立配对。

## 来源

基于 Waveshare 的 `03_esp-brookesia`、ESP-IDF 5.5.5、ESP-Brookesia 和 LVGL。项目集成代码见 [LICENSE](LICENSE)，字体、媒体库及板级组件等遵循[各自的许可](THIRD_PARTY_NOTICES.md)。本项目为独立社区项目。
