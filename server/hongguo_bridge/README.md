# 星野 · 红果短剧

面向 Waveshare ESP32-S3-Touch-AMOLED-2.16 的非官方 LVGL 客户端。手表负责界面、手势和播放，配对的媒体服务负责读取剧目、检查分集、生成封面和转码。每个服务实例只面向一个使用者。

**想看官网观看记录？** 部署时启用 `--web-account` 并安装 Pillow。手表打开「红果短剧 → 我的 → 官网」，点「登录红果」或左上角账号区域，再点「扫码登录红果」。用手机红果短剧扫描手表上的二维码并确认，等待账号页显示「红果官网已登录」。返回「我的」即可切换历史、收藏和喜欢。

## 官网与手表分开保存

| 入口 | 内容 | 数据保存在何处 |
| --- | --- | --- |
| 我的 → 官网 | 历史、收藏、喜欢。左右滑动切换，点记录后重新检查选集 | 从当前登录账号的官网列表只读获取，按账号在内存中短时缓存 |
| 我的 → 手表 | 历史、追剧、喜欢、片库。可按本页有无手表进度筛选 | 观看历史和追剧各最多 120 部，保存在配对服务的独立数据库。喜欢最多 6 部，保存在手表。片库读取服务器上的自有视频 |
| 追更 | 查看手表收藏追剧的作品 | 与「我的 → 手表 → 追剧」共用服务端列表 |
| 播放页 → 随手记 | 记下当时的集号、时间和文字，点击可回看，删除需确认 | 手表本机最多 12 条，不会发表为公开评论 |

官网分区和手表分区各自记住本次打开的栏目。手表上的「喜欢」「收藏追剧」「随手记」只操作上表列出的本地记录，不会向红果账号提交点赞、收藏或评论。官网列表按每页 6 条显示，每类最多返回 120 条可用记录。官网和手机 App 返回的范围可能不同。

官网历史优先显示官网实际提供的集号和进度。如果官网只给出集号、调整了可见集数或记录无法和分集对应，手表不会借用本机时间补齐。官网列表里的作品或视频编号只用于定位，点开后仍需重新查询详情和可播范围。账户未登录时，可以点「查看手表记录」继续使用手表分区。

## 在手表上操作

| 页面 | 操作 |
| --- | --- |
| 首页 | 上下滑动换剧，轻点画面暂停或继续。顶部切换新剧、漫剧、真人剧、推荐和 AI 剧。点「进入剧集」切换为单剧播放 |
| 剧场 | 双列海报，右上角续播卡可返回上次观看的剧集。没有可用进度时显示历史入口。点筛选、排行榜、新剧或口碑，向上滚动查看更多和翻页按钮 |
| 搜索 | 输入剧名、题材或 19 位剧号。官网搜索页不可用时会尝试本地片库、已浏览的条目和榜单首屏，结果可能不完整 |
| 单剧播放 | 画面中央上下滑换集，左右滑拖进度，左侧上下滑调亮度，右侧上下滑调音量。点「更多」图标切换画质、自动连播和清屏。轻点画面退出清屏 |
| 详情与选集 | 点播放页右侧「选集」打开半屏面板，上拉展开，下拉收起。左右滑动切换简介、选集和系列剧。每行 6 集，每组最多 30 条。点右上角「核对本集」可按原进度重新准备这一集 |
| 实体键 | 播放时短按中键暂停或继续，左右键在首页切换剧目、在单剧中切换集数。弹出面板时短按左键返回 |
| 续看与返回 | 正片每约 30 秒及暂停、切集、离开时记录进度，手表保留最近 16 部。试看不覆盖正片进度。屏幕底边留给系统手势 |

## 什么内容能在手表播放

首页、剧场和账号记录继续使用官网服务。选集可以合并网页、移动端、自有片库及授权交付的目录。以网关逐集核对后的 `playable=true` 为准。移动目录能列出集号，仍需确认它是否有手表可用的视频。官网账号和移动端匿名目录各自独立。

| 选集标识 | 含义 |
| --- | --- |
| 正片 | 当前可尝试完整播放的分集。优先保留本地、官网和已验证授权的正片。移动来源支持兼容 MP4，也可启用下文的免费分集播放器 |
| 待查 | 目录有这一集。点击、续播或顺序连播到这一集时才核对它，不会批量请求全剧的视频 |
| 受限 | 点集号查看播放条件。点「重试本集」重新核对同一集。没有可用正片时停在选集，不跳集、不改播短片 |
| 试看 | 官网提供的独立短片。有其他可查来源时可选「核对正片」或「播放试看」。试看不覆盖正片进度 |
| 网页、暂无 | 当前只有条目信息或暂未返回可播内容。点灰色集号会留在当前页面 |
| 重试、待定 | 点底部「重试第 N 集」或右上角「核对本集」重新请求原来的集号和进度。只有目录不完整时，可点「刷新选集」重新获取列表 |

「全 N 集」是作品总集数。「红果目录」是移动端实际列出的集数。「本组正片」只计算本组选集里已确认可播的完整分集。若作品共 106 集，但服务仅列出了前 5 集，手表会显示「当前仅列出前5集」。不会凭空补齐其余集号，也不会把第 5 集当成大结局。点「刷新选集」可重新读取目录。

14 版手表移除了观看二维码和打开服务器浏览器的操作。扫码只用于账号登录。点播、续看、自动连播和手动重试都留在红果应用内，使用手表原有的配对接口。正片校验失败时保留目标集号、进度和已有的视频标识。只有明确匹配的下一集正片才能自动播放。点击「播放试看」不会覆盖正片的观看进度。

08 版在每组 30 集的边界保留下一集的集号。切组时断网，点「重试」继续核对原来的目标集。遇到有可查正片的试看条目，只核对一次，仍未拿到正片就停下。旧进度超出新视频时长时从头播放。上述过程由手表和配对服务完成，不需要手机投屏。红果 App 内的离线缓存不能直接作为服务器片库。

**官网临时超时怎么办？** 服务会核对公开目录能否独立确认同一部剧、同一集号和同一视频。仅在公开播放器也明确允许播放时使用公开正片。两边都没有确认时保留「重试」，即使手机来源之前报告受保护。明确要求登录、验证或拒绝播放时，不能用这条超时恢复路径。官网播放凭证失效可点「检查登录」或「重新核对」，重新确认后按原集进度恢复。

`--public-episodes` 单独启用官网逐集检查。服务核对剧号、集号、视频编号、可见范围及播放条件。已登录时还可用账号页面核对对应条目。如果官网只开放前几集，后面的集号仍可从独立目录查询。只有确认有可播放的正片后，网关才会给手表签发播放编号。需要购买、额外认证或专用播放环境的内容仍可能无法播放。

## 部署

需要 Python 3.10 或更高版本、sqlite3、FFmpeg 和 ffprobe。使用标准版 FFmpeg 时添加 `--stock`，需支持 MJPEG、AVI 和 RGB565。以下命令在仓库的 `server/` 或服务端包的解压目录执行。保留 `hongguo_bridge/` 和 `douyin_bridge/` 两个并列目录。红果导入后者的 `bridge.py`、`catalog.py`、`social.py` 和 `transcode.py`，无需启动抖音服务。

### 可选的免费分集播放器

当官网仅列出前几集、移动目录却有后续分集时，可在自己的配对服务启用此组件。先安装下文的 Go 移动目录助手。播放器使用 [hongguo-web v1.4.1 固定版本](https://github.com/sunnysky123/hongguo-web/tree/0a6f58d7169a66f4381145c3ee27bcb2b944dc68) 的单集准备流程，在服务器本地工作。手表仍然使用原有的选集、准备和播放接口，无需启动额外网站、扫码跳转或手机投屏。

在构建机准备该提交的原始源码和 Node.js 18 或更新版本，从仓库的 `server/` 目录执行以下命令。安装器核对 [30 项文件摘要](watch_player.lock.json)，同时保留上游 MIT 许可证。

```sh
python3 -B hongguo_bridge/install_hg_web.py --player --source /path/to/hongguo-web-source
python3 -B hongguo_bridge/install_hg_web.py --player --check
node --no-addons --no-global-search-paths hongguo_bridge/watch_player.cjs "$PWD/hongguo_bridge/watch-player" --self-test
HG_PLAYER_TEST_ROOT="$PWD/hongguo_bridge/watch-player" node --test hongguo_bridge/test_watch_player.cjs
```

把校验通过的 `watch-player/` 和 `watch_player.py`、`watch_player.cjs`、`watch_player.lock.json` 放在网关同一目录，或用 `--watch-player-root /绝对路径` 指定组件。缺少默认目录时沿用旧的移动来源。显式指定且校验失败时停止启动。`--no-watch-player` 关闭这个播放器，`--no-mobile` 则停用移动来源。单独安装下文的搜索组件只会增加目录能力。

**播放条件**。每次仅处理手表点选、续看或顺序切到的那一集。先核对剧号、集号和分集编号，再检查该剧明确免费、该集允许播放，且没有年龄、付费、登录或其他限制。播放器独立维护匿名目录状态，不接收网页登录资料、手表配对令牌或用户传入的媒体地址。HTTP 401、403 或 429 会停止当次请求。只有同一资源的可信 HTTPS 分发节点可以接手一次请求，不能更改原来的媒体参数。

**编解码器**。部分集使用 HEVC/H.265 或 VVC/H.266，原先只有 H.264 解码器的精简包无法处理。可使用兼容的系统版 FFmpeg 与 `--stock`，也可在独立的 Linux x86-64 构建机上生成红果专用的 MJPEG/PCM FLV 工具。构建需要支持 tar 解包过滤的 Python、GCC、Make、NASM、GnuPG 和 `nice`。脚本核对 FFmpeg 9.0.2 源码包摘要、官方签名和补丁上下文，只开启本地文件与管道输入。构建目录必须是 `~/.cache` 下的新目录。

```sh
build="$HOME/.cache/hg-watch-ffmpeg-9.0.2"
python3 -B hongguo_bridge/tools/build_player_ffmpeg.py --root "$build" --jobs 1
install -d -m 0750 hongguo_bridge/player-codecs
install -m 0750 "$build/installed/bin/ffmpeg" "$build/installed/bin/ffprobe" hongguo_bridge/player-codecs/
```

启用播放器并且同目录存在 `player-codecs/` 时，网关使用这一对工具直接输出手表格式，保留原来的封面编码器。请确保服务账号有读取和执行权限。播放优先请求 360p 输入，VVC 使用单线程低延迟解码。手表仍可选流畅、均衡和清晰三个输出档。

**存储与隐私**。单集输入限制 24 MiB，时长不超过 10 分钟，同时受已部署网关本身的时长和输出大小限制。服务验证 MP4 容器、视频编码、音轨、分辨率和时长。准备目录用完即清理，最多保留 3 份匿名临时输入，至少 5 分钟后过期，换号或关闭服务会撤销当前播放编号。已转码的缓存另由网关管理。`--state` 下的 `player-work/guest/` 仅供服务复用匿名目录身份。不要发布状态目录、媒体缓存、账号或配对文件。

### 09 版可选的 hongguo-web 搜索与选集

09 版服务可直接对接 06 版手表。它使用 [hongguo-web v1.4.1 的目录和搜索方法](https://github.com/sunnysky123/hongguo-web/blob/0a6f58d7169a66f4381145c3ee27bcb2b944dc68/server/src/service/client.js#L644-L702)，保留原有的配对、扫码登录、官网记录和 FLV 播放接口。无需新增端口、常驻浏览器或安装 npm 包。

在构建机上解压[指定提交的源码](https://github.com/sunnysky123/hongguo-web/tree/0a6f58d7169a66f4381145c3ee27bcb2b944dc68)。使用 Node.js 18 或更新版本，在本项目的 `server/` 目录执行下面的命令。用实际解压路径替换第一行的示例路径，保留原始换行和文件字节。

```sh
python3 -B hongguo_bridge/install_hg_web.py --source /path/to/hongguo-web-source
python3 -B hongguo_bridge/install_hg_web.py --check
node --no-addons --no-global-search-paths hongguo_bridge/hg_web.cjs "$PWD/hongguo_bridge/hongguo-web" --self-test
HG_WEB_TEST_ROOT="$PWD/hongguo_bridge/hongguo-web" node --test hongguo_bridge/test_hg_web.cjs
```

安装器只复制 [16 个锁定文件](hg_web.lock.json)，包含原始 MIT 许可证。目标目录已有额外文件、链接或不同版本时会停止。部署时把生成的 `hongguo_bridge/hongguo-web/` 和网关一同放入只读代码目录。也可传入 `--hongguo-web-root /绝对路径`。自检只核对代码和依赖。实际搜索时，配对的列表回复中出现 `directory_source=hongguo-web` 才说明本次查询采用了新来源。

Node 按需启动，每次只接收一个搜索词或剧号，使用 `--state` 下单独的 `hg-web/` 私有目录。请勿打包这个目录、二维码、账号或配对文件。分集目录缓存 4 分钟，搜索缓存 90 秒。缺少依赖、来源无效或 Linux 服务内存余量不足时，网关回到原来的目录和搜索流程。可用 `--no-hongguo-web` 单独关闭新来源，或用 `--no-mobile` 同时关闭两种可选移动来源。

**能搜到整部剧不代表每集都能播放。** [上游的 playable 字段](https://github.com/sunnysky123/hongguo-web/blob/0a6f58d7169a66f4381145c3ee27bcb2b944dc68/server/src/server.js#L839-L855)只判断编码。点选分集时，官网、片库和授权文件各自验证。没有安装免费分集播放器时，Go 助手仅接受来源明确提供的未加密兼容 MP4。安装播放器后仍需逐集通过检查。

### 可选的移动端目录

独立的 [Go 助手](mobile_helper/main.go)使用固定版本的 [openhongguo SDK](https://github.com/beilunyang/openhongguo/tree/cac5dbc0e1150c0f93e309d8de68bb483f50f499)，每次只接收指定的剧号及可选的目标集号、分集编号。网关不把用户的网页登录或手表配对资料传给助手。移动媒体检查不处理内容密钥，受保护的播放结果直接返回限制状态。没有助手时保留官网、片库和授权交付。

在有 Go 1.22 或更新版本的构建机上，从 `server/` 目录执行以下命令。Linux 服务端请按实际 CPU 架构构建。示例在当前主机直接编译并验证。

```sh
cd hongguo_bridge/mobile_helper
go mod download
go mod verify
go test -mod=readonly ./...
CGO_ENABLED=0 go build -mod=readonly -trimpath -buildvcs=false -ldflags="-s -w" -o ../hongguo-mobile .
../hongguo-mobile --self-test
../hongguo-mobile --licenses
cd ../..
```

网关默认使用同目录的 `hongguo-mobile`（Windows 为 `hongguo-mobile.exe`）。也可用 `--mobile-helper /绝对路径/hongguo-mobile` 指定文件，或用 `--no-mobile` 关闭。可执行文件应由管理员维护，不要让服务用户随意替换。每个服务实例在自己的 `--state` 下维护 `mobile/profile.json`，勿复制、打包或公开。助手首次查询目录需要访问网络，`--self-test` 仅验证本地程序。

移动端采用单进程串行调用，目录在内存中保留 3 分钟。播放校验仅针对所选集，同一集的受保护结果在 10 分钟内复用。手表收到的是临时的 19 位播放编号。服务端保存的媒体地址不会出现在列表、日志或账号记录中。播放编号过期时点「重新核对」，会再次核对原集和播放位置。

### 扫码登录与只读官网列表

准备现有设备配对文件。示例用 `/etc/hosino/media-token`，按实际路径修改。服务用户应能读取配对文件、片库和可执行程序，只有服务用户需要读写账号目录和状态目录。账号、状态、片库和可选授权交付目录各自独立，不能嵌套或重复。

```sh
python3 -m venv .venv
.venv/bin/python -m pip install Pillow
.venv/bin/python -B -m unittest discover -s hongguo_bridge -q

umask 077
base="$HOME/.local/share/hosino-hongguo"
mkdir -p "$base/state" "$base/account" "$base/library"
.venv/bin/python -B hongguo_bridge/gateway.py --stock --port 18797 \
  --token-file /etc/hosino/media-token \
  --state "$base/state" --library "$base/library" \
  --web-account "$base/account" --public-episodes
```

此模式无需图形桌面。Pillow 将官网提供的登录二维码转换为手表使用的 208 × 208 单色图。确认登录后，服务器将会话保存到专用目录，重启后重新向官网验证。登录目录权限为 `0700`，会话文件为 `0600`。文件含登录凭据，勿公开、提交到版本库或随固件打包。手表只接收登录状态、待确认期间的二维码图像和所请求的业务数据。登录二维码同样属于临时敏感信息。

二维码等待最长约 140 秒，官网可提前使其失效。出现验证提示时请在官方应用完成验证。点「取消等待」只取消当前登录流程。会话过期后重新扫码。若登录成功却看不到列表，先确认使用的是 `--web-account` 模式，再检查官网是否支持读取该列表。

### 游客模式和桌面浏览器模式

- **游客模式** 沿用上方命令，去掉 `--web-account` 及其参数即可，不需要 Pillow 或 Playwright。保留 `--public-episodes` 可检查公开分集。去掉该开关后保留独立试看和自有片库。
- **桌面浏览器模式** 适用于已有专用图形桌面的服务器。使用下面的可选安装命令后，以 `--browser-profile "$base/browser"` 替换 `--web-account "$base/account"`。在服务器专用浏览器窗口完成登录，登录资料由该浏览器管理。该模式可在官方窗口打开已知作品，不提供扫码模式专用的三类官网列表。
- **编码器** 若使用项目定制的原生 FLV 编码器，去掉 `--stock` 并显式传入 `--ffmpeg`、`--ffprobe`。如该版本不支持图片处理，可用 `--poster-ffmpeg` 另行指定支持图片缩放的标准版 FFmpeg。

```sh
.venv/bin/python -m pip install -r hongguo_bridge/requirements-browser.txt
.venv/bin/python -m playwright install chromium
```

`--browser-profile` 和 `--web-account` 只能选择一个。同一端口只运行一个网关。桌面模式也可用环境变量 `HOSINO_HG_CHROMIUM` 指定已有的兼容浏览器。

### systemd 和 HTTPS

[系统服务模板](hosino-hongguo.service)默认使用游客模式。[桌面服务模板](hosino-hongguo-desktop.service)适用于用户图形会话。采用系统服务运行扫码模式时，应把程序和虚拟环境放在服务可读的路径，例如 `/opt/hosino-drama`，使用装有 Pillow 的 Python，并为登录目录单独授予写权限。以下为系统服务的示例覆盖配置，路径与上面的手动启动示例可以不同。

```ini
[Service]
StateDirectory=hosino-hongguo hosino-hongguo-account
StateDirectoryMode=0700
ExecStart=
ExecStart=/opt/hosino-drama/.venv/bin/python -B /opt/hosino-drama/hongguo_bridge/gateway.py --stock --port 18797 --token-file /etc/hosino/media-token --state /var/lib/hosino-hongguo --library /srv/hosino-drama --web-account /var/lib/hosino-hongguo-account --public-episodes
```

服务监听 `127.0.0.1:18797`。在手表已配对的 HTTPS 站点内，增加下列独立路由并保留现有站点配置。无需对公网开放 18797。启用前先校验完整配置。

```caddy
handle_path /hongguo/* {
    reverse_proxy 127.0.0.1:18797 {
        flush_interval -1
    }
}
```

## 接口与验收

下表均为代理去掉 `/hongguo` 前缀后的内部路径。除健康检查以外均需设备配对，凭据在请求头内传输，勿放入 URL、日志或截图。

| 请求 | 行为 |
| --- | --- |
| `GET /v1/health` | 检查应用标识和就绪状态 |
| `GET /v1/account/status` | 查询登录状态。附加 `?refresh=1` 重新核对。返回 `checking` 时继续查询 |
| `POST /v1/account/begin`、`POST /v1/account/cancel` | 发起扫码或取消本次等待。扫码模式在等待确认时可返回 `qr_bits` |
| `GET /v1/feed?tab=cloud_history&offset=0` | 只读官网历史。收藏、喜欢分别使用 `cloud_favorites`、`cloud_likes`。偏移量取 0、6、12，依此至 114 |
| `GET /v1/feed?tab=history`、`GET /v1/feed?tab=saved` | 查询当前配对服务的手表历史、追剧 |
| `POST /v1/saved/{剧号}/add`、`POST /v1/saved/{剧号}/remove` | 仅增删手表追剧记录 |
| `GET /v1/feed?tab=episodes&q={剧号}` | 服务每次返回最多 15 条，手表最多合并两页为一组。可用 `episode` 定位实际集号，缺集时列表下标不等于集号 |

分集响应中的 `web_count` 和 `mobile_count` 分别代表两份来源目录，未知时为 -1。每行的 `origin` 标识来源，`availability` 分开表示正片、试看、待查、可重试、受限或暂无。只有 `full` 能自动连播。接收到 `listed` 行时，在原请求增加 `episode=集号&fresh=1` 进行核对，后续轮询使用 `fresh=0`。核对成功时行编号可能变化，客户端仍需比对剧号、集号和已知的视频标识。07 版可对有其他候选的 `preview` 行返回 `can_check_full: true`。用户选择核对正片时使用同一请求，返回的内容依然是试看时不得自动播放。老服务不提供这个可选字段，手表保留手动试看入口。

用实际域名替换下面的示例。匿名检查不需要设备令牌。

```sh
site=https://example.org/hongguo
curl -fsS "$site/v1/health"
curl -sS -o /dev/null -w '%{http_code}\n' "$site/v1/account/status"
curl -sS -o /dev/null -w '%{http_code}\n' "$site/v1/feed?tab=cloud_history&offset=0"
```

第一条应返回含 `"ok":true` 和 `"app":"hongguo"` 的 JSON，后两条应为 401。站点可能对不存在的路由也返回 HTTP 200，需同时检查应用标识。

单元测试使用合成数据和模拟响应，覆盖会话保存与恢复、过期、分页、账户切换时丢弃旧结果、权限检查等。匿名检查只能确认 HTTPS 路由与配对限制。真实账号能否读取某份列表、某一集能否完整播放，以及真机上的音画同步、手势和帧率，都需要另行验证。验收时只记录状态、条数和结果，不输出账号标识、观看记录或登录图像。

## 播放规格

支持断点续播和自动连播。对于连续且可播放的非试看分集，服务可提前准备下一集。红果单集源文件上限 128 MiB，时长上限 10 分钟，像素数上限 420 万，单集转码输出上限 192 MiB。转码缓存按 576 MiB 预算管理，最多保留 12 个任务或结果。音频为 22050 Hz 单声道 PCM16。

手机来源的可播地址如果包含截止时间，服务会提前 10 秒停止使用该地址，单次票据最长为 12 分钟。缺少明确截止时间时沿用 5 分钟。上游地址过期后可能需要重新核对本集。自有片库不依赖手机来源票据。抖音客户端保留原来 181 秒和 48 MiB 的上限。

| 画质 | 目标帧率 | 目标视频码率 |
| --- | ---: | ---: |
| 流畅 | 15 FPS | 550 kbps |
| 均衡（默认） | 20 FPS | 800 kbps |
| 清晰 | 24 FPS | 1100 kbps |

## 可选的授权内容交付

仅供已获权的内容提供方接入。通过 `--authorized-directory /srv/hosino-licensed` 指定单独的只读交付目录。目录下每个 19 位剧号对应一个文件夹，包含内容提供方交付的 `license.json` 与按集号命名的明文 MP4。清单字段为字符串剧号 `series_id`、允许设备串流的布尔值 `device_stream`、布尔撤销状态 `revoked`、Unix 秒形式的截止时间 `expires_at`，以及 `episodes` 数组。每个元素包含整数集号 `number` 和媒体的 `sha256`。

这是一种自定义的交付约定，红果个人账号登录不会自动创建这些文件。清单用于执行已经获得的授权，不签发授权，也不验证内容提供方身份。只有可信的内容提供者可以写该目录。本服务只适合一个配对用户，不能用作多人账号授权系统。已登录、明确允许设备串流、文件校验通过且授权有效时，才会出现对应正片。手表获取的缓存和跳转请求同样检查授权，传输期间也会定期复查。状态、个人片库、浏览器资料和授权目录必须互不包含。

## 自有片库示例

```text
/srv/hosino-drama/
  1000010000123456789/
    series.json
    cover.jpg
    1.mp4
    2.mp4
```

目录名用 19 位数字，首位非零。要为已有剧集补充自己持有的可播放文件，把 MP4 放到对应剧号目录下，**不放** `series.json`。例如 `<片库>/<剧号>/006.mp4` 会合入该剧第 6 集。下列 `series.json` 仅用于完全独立的自有剧目，采用 UTF-8 编码。

```json
{"title":"我的短剧","author":"自有片库","intro":"第一季","total":2}
```

封面也支持 cover.png 或 cover.webp。文件名采用一至四位数字，集号范围为 1 到 4096。比如 `6.mp4`、`06.mp4` 和 `006.mp4` 都代表第 6 集，同一集只保留一个文件。同号冲突、符号链接或硬链接会被跳过。独立片库只显示实际文件。更新后重新进入详情刷新分集，替换文件会生成新的转码缓存编号。

## 实现参考

扫码流程和分集校验参考 [hongguo-android 的网页登录流程](https://github.com/OOIUa/hongguo-android/blob/7b2d4547a788e5f9a9481da38fbdc5f0adbfd075/app/src/main/java/com/hongguo/account/protocol/WebLogin.kt)与[公开分集来源](https://github.com/OOIUa/hongguo-android/blob/7b2d4547a788e5f9a9481da38fbdc5f0adbfd075/app/src/main/java/com/hongguo/api/service/PublicEpisodeSource.java)。服务使用 Python 独立实现，通过官网同源接口获取账号记录。临时缺失分集数据时最多再请求一次，遇到登录过期、访问受限或安全验证就停止。

交互参考[红果短剧官方介绍](https://apps.apple.com/cn/app/id6451407032)中的剧场找剧、选集和一键追剧。剧目来自[红果公开榜单](https://hongguoduanju.com/rank/hot-drama)。参考 [ShortDrama Player 的公开内容与官方入口处理](https://github.com/zuomeizuoyang/shortdrama-player/blob/081e7ee796372f9029724352f769c286052b9007/hongguo_backend.py#L393-L422)，本项目独立读取剧目页明确公布的试看资源。没有复制第三方客户端的程序、账号数据或安装包。
