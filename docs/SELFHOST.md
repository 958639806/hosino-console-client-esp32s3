# 用自己的服务器连接哔哩哔哩和网易云

下面以一台自己管理的 Linux 主机和域名 `media.example.com` 为例。请用自己的域名替换它。两个程序可以单独运行，也可以共用一个 HTTPS 入口：

| 设备访问的地址 | 转发到 | 主要用途 |
| --- | --- | --- |
| `https://media.example.com/bili` | `127.0.0.1:18791` | 视频目录、扫码、实时转码、离线任务 |
| `https://media.example.com/ncm` | `127.0.0.1:18794` | 网易官方账号、曲库、封面、歌词、音源和中转 |

v0.25.0 的板端会从配对的 `/bili` 地址推导**同一 HTTPS 域名**的 `/ncm`。两服务共用一份设备令牌。即便只部署网易云，也将同域的 `/bili` 地址写入板子。令牌只用于自己的设备和后端，每个信任域应独立部署；请勿把单账号服务共享给不受信任的设备。

## 1. 准备目录和令牌

以专用普通用户运行。将仓库检出到一个持久位置；以下示例假设仓库在 `$HOME/hosino-console-client-esp32s3`。域名的 A/AAAA 记录需指向 HTTPS 入口；只向公网开放反向代理的端口，不开放两个回环端口。

```sh
umask 077
export REPO="$HOME/hosino-console-client-esp32s3"
export STATE="$HOME/.local/share/hosino-media"
mkdir -p "$STATE"
# 只在首次安装时创建；重装保留原文件。不要打印或提交它。
python3 -c 'import sys,secrets; open(sys.argv[1],"x").write(secrets.token_urlsafe(32))' "$STATE/device-token"
```

## 2. 哔哩：构建转码器，启动 Python 服务

下面以 Debian/Ubuntu 为例。安装 `python3-venv build-essential pkg-config libssl-dev gnupg xz-utils ca-certificates`。**普通系统 FFmpeg 不能直接替换这里的版本**：设备使用的 MJPEG-in-FLV 需要项目补丁。也可以在同架构、同系统的构建机完成这一步，将安装产物交给服务用户。

```sh
cd "$REPO/server/bilibili-bridge"
python3 -m venv "$STATE/bili-venv"
"$STATE/bili-venv/bin/pip" install -r backend/requirements.txt
# root 必须是 ~/.cache 下一个尚不存在的新目录；构建成功后无需每次重做。
python3 tools/prepare_ffmpeg.py --root "$HOME/.cache/hosino-ffmpeg-024" --jobs 2
FFBIN="$HOME/.cache/hosino-ffmpeg-024/installed/bin"
"$STATE/bili-venv/bin/python" backend/bridge.py \
  --token-file "$STATE/device-token" --state-dir "$STATE/bili" \
  --ffmpeg "$FFBIN/ffmpeg" --ffprobe "$FFBIN/ffprobe" \
  --host 127.0.0.1 --port 18791 --trusted-tls-proxy
```

另开终端 `curl -fsS http://127.0.0.1:18791/v1/health`。应返回 JSON，并能看到 `capabilities`、`offline_download`。这一步不代表上游视频已成功转码。代理配好后，在板上先试一个公开视频，再在「我的」扫码。需长期保存 `$STATE/bili`；重启服务不应丢登录。状态目录可能包含 Cookie 和离线视频，勿对外提供静态下载。

## 3. 网易云：使用自己的开发者应用

准备 Node.js 22 或以上、npm、Python 3 和 Pillow（Debian/Ubuntu 可安装 `python3-pil`）。工程配套的官方 CLI 版本是 `@music163/ncm-cli@0.1.7`。先按[网易官方说明](https://developer.music.163.com/st/developer/apply/account?type=INDIVIDUAL)到开放平台申请自己的 `appId` 和签名私钥，然后在**运行服务的同一 Unix 用户**下操作：

```sh
cd "$STATE"
npm install --prefix "$STATE/ncm-cli" @music163/ncm-cli@0.1.7
export NCM_CLI_ENTRY="$STATE/ncm-cli/node_modules/@music163/ncm-cli/dist/index.js"
node "$NCM_CLI_ENTRY" configure     # 在交互提示中输入，勿把私钥写到命令行
export NCM_DEVICE_TOKEN_FILE="$STATE/device-token"
export NCM_PUBLIC_BASE="https://media.example.com/ncm"
cd "$REPO/server/cloud-music"
node device.cjs
```

在另一个终端执行 `curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:18794/v1/account`。**未带令牌时预期是 `401`**，说明服务在线且拒绝匿名设备。配好板子后在「网易云音乐 → 我的账号」扫码，或在服务用户的终端使用官方 CLI 的 `login` 完成账号授权。服务用户的 `HOME` 必须固定；官方 CLI 使用 `~/.config/ncm-cli` 保存配置和授权，附加网页授权使用 `~/.config/hosino-ncm/web`。只给该用户读写权限。

在线播放和离线下载分别检查权限。账号能播放，不代表某个音质可用或允许离线下载。没有网页授权时先验证官方扫码、账号和曲库；手机若收到平台安全验证，请按官方提示完成。不要以他人的 Cookie、缓存或私钥替代本人的授权。

## 4. 在同一域名提供 HTTPS

[Caddy 示例](../server/selfhost/Caddyfile.example)使用 `handle_path` 去掉 `/bili`、`/ncm` 前缀，后端实际收到 `/v1/...`。哔哩的账户路由还要求代理覆盖写入 `X-Forwarded-Proto: https`。将示例内容与已有配置合并，把域名改成自己的。先 `caddy validate --config /etc/caddy/Caddyfile`，再按自己的部署方式加载。**不要用示例覆盖已有网站配置**。两服务可交给 systemd 管理；[两个用户服务模板](../server/selfhost/)与以上目录约定一致。

```sh
curl -fsS https://media.example.com/bili/v1/health
curl -s -o /dev/null -w '%{http_code}\n' https://media.example.com/ncm/v1/account
```

第一条应返回 JSON，第二条应返回 `401`。不启用对完整请求路径或请求头的访问日志：播放路径可能含有短期票据。

## 5. 在自己的电脑上通过 USB 配对

在服务用户的私有目录生成配对文件（以下命令接续步骤 1 的环境）。将它通过自己信任的文件传输通道复制到电脑上的**仓库外**目录。它是一份凭据，不是分享给其他使用者的示例文件。

```sh
python3 - "$STATE" 'https://media.example.com/bili' <<'PY'
import json, pathlib, sys
d = pathlib.Path(sys.argv[1])
with (d/'device-client.json').open('x', encoding='utf-8') as f:
    json.dump({'base_url':sys.argv[2], 'device_token':(d/'device-token').read_text().strip()}, f)
PY
```

在电脑端装好 `pyserial`，让板子正常开机，关闭占用串口的监视器。以 Windows 为例：

```powershell
python -m pip install pyserial
python .\scripts\Provision-Bili.py --port COM9 --config-file "$env:USERPROFILE\private\device-client.json"
```

替换端口和文件路径，看到设备确认后重新开机。在板子上分别试首页、实际点播、网易账号和一首你有权播放的歌曲。更换配对域名后务必重启，重新向新服务授权；不会自动把旧实例的网页登录交给新实例。

| 现象 | 先检查 |
| --- | --- |
| 两个公网测试都失败 | DNS、证书链、反向代理路径及后端是否监听回环端口。 |
| 加载首页但视频起播失败 | 定制 FFmpeg/ffprobe 是否来自同一构建、是否可执行；再看上游可用性、带宽、CPU 和转码空间。 |
| 网易账号请求始终 `401` | 设备令牌和两个服务读入的令牌是否一致，代理是否保留 Authorization。 |
| 网易资料正常、封面或中转失败 | Python 是否能导入 `PIL`，`NCM_PUBLIC_BASE` 是否与配对域名和 `/ncm` 路径一致。 |
| 重启后又要扫码 | systemd 的用户、HOME、令牌文件和状态目录是否保持不变；同时区分平台授权是否已过期。 |

## 6. 选装抖音和红果

在同一个 HTTPS 站点下，手表会从 `/bili` 配对地址推导 `/douyin` 和 `/hongguo`。每个启用的服务都要使用该设备的配对令牌。只为已部署的服务启用代理路由，不要把浏览器调试端口暴露到公网。

| 站点前缀 | 回环地址 | 配套说明 |
| --- | --- | --- |
| `/douyin` | `127.0.0.1:18796` | [抖音服务](../server/douyin_bridge/README.md)，需要专用浏览器与 Playwright。评论读取还依赖外部模块 |
| `/hongguo` | `127.0.0.1:18797` | [红果网关](../server/hongguo_bridge/README.md)，保留同级 `douyin_bridge` 目录以复用转码代码 |

将需要的 `handle_path` 放入示例站点的兜底 `handle` 之前。代理会去掉路径前缀并保留认证头。

```caddy
handle_path /douyin/* {
    reverse_proxy 127.0.0.1:18796 {
        flush_interval -1
    }
}
handle_path /hongguo/* {
    reverse_proxy 127.0.0.1:18797 {
        flush_interval -1
    }
}
```

这两个服务使用独立的状态目录。不要公开浏览器用户目录、账号文件、配对文件、个人片库或缓存。仅使用有权访问和播放的内容。
