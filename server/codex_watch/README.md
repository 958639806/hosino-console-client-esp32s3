# 星野 Codex 配对端

配对端通过本机 `codex app-server` 的标准输入输出连接当前登录账户，在指定 IPv4 网卡上提供手表用的 HTTPS 接口。它读取该账户的本地 Codex 会话。选择会话后可以读取文字历史、发送跟进、查看回复增量和中断手表提交的回合。[Codex App Server](https://learn.chatgpt.com/docs/app-server)

## 手表固件

本版本已包含 Codex 应用。按[刷机说明](../../docs/FLASHING.md)安装，或按[构建说明](../../docs/BUILD.md)自行构建。

## 安装与配对

需要 Python 3.10+、PowerShell 7.2+ 和可运行的本机 Codex CLI。先用 `codex login status` 确认登录。如果 `codex.exe` 未加入 PATH，可以用 `bridge.py --codex` 指定完整路径。

在工程目录执行以下命令。把示例变量设置成手表能访问的电脑 LAN IPv4 地址。

```powershell
$watchHost = '192.168.1.10'
./server/codex_watch/New-Pairing.ps1 -Address $watchHost
python -X utf8 ./server/codex_watch/bridge.py --bind $watchHost
```

脚本把证书、私钥和配对文件保存在当前 Windows 用户的 `%LOCALAPPDATA%\Hosino\CodexWatch`。把其中的 `codex-watch.json` 复制到手表 SD 卡根目录，在桌面打开 **Codex → 配对 → 导入配对**。SD 卡只需复制这一个文件。导入后凭据保存在手表本机，SD 卡上的副本可移除。

手表使用配对文件里的独立证书校验 HTTPS 服务器，配对文件里的随机凭据只用于这个桥接服务。请把含凭据的配对文件保留在私有目录。证书有效期为一年。更改地址、撤销旧凭据或更新证书时，用新的空私有目录执行 `New-Pairing.ps1 -StateDir`，为新目录启动桥接服务，再重新导入配对文件。

板端继承 Apps 的 TLS 时钟配置，校验配对证书及主机名，证书日期校验沿用固件默认关闭的设置。

默认端口为 `8745`。监听默认只绑定回环地址，手表访问时应指定该电脑的 LAN 地址。可重复提供 `--thread <会话 ID>` 将服务限制在指定本机会话。以 `Ctrl+C` 关闭配对端。

## 会话与审批

标准输入输出连接使用独立的 App Server 进程。该进程可以读共享的本地历史，并继续可恢复的本地会话。手表能跟踪本桥接进程发起的回合与对应审批。桌面和云端已在执行的工作仍由各自的进程管理。切换到手表发送跟进前，先结束电脑对同一会话的操作。App Server 可能返回占用或提供方不匹配等原生错误。

手表可以批准或拒绝由其回合收到的原生命令审批。完整命令和目录、网络目标，或完整短文件差异能显示时才提供单次允许。长文件差异、额外权限和复杂交互需要在电脑上处理。中断会发送原生 `turn/interrupt`，回合最终状态由 App Server 通知确认。

## 接口

所需请求为 `POST /v1`，带 `Content-Type: application/json` 和 `Authorization: Bearer <device token>`。HTTPS 诊断可用 `GET /health`。所有 JSON 响应都有布尔值 `ok`，失败时带 `code` 和 `error`。

| `action` | 字段 | 响应 |
| --- | --- | --- |
| `list` | 可选 `cursor` | `threads[{id,title,active}]` 和下一页 `cursor` |
| `history` | `threadId`，可选 `before` | `messages[{role,text}]` 按时间正序，附旧页 `before`、`busy`、`turnId`、`after` |
| `start` | `threadId`、`text`、`requestId` | `turnId`、回合开始前的 `after` |
| `events` | `threadId`、`after` | `events[{seq,type,turnId,...}]`、下一位置 `after`，以及 `busy`、`more`、`reset`、`turnId`、当前 `approval` |
| `interrupt` | `threadId`、`turnId` | 请求中断 |
| `approve` | `threadId`、`approvalId`、`accept` | 提交单次审批决定 |

每页历史最多五段，过长文字按 UTF-8 边界分段。事件分页保留有界的近期增量，断线恢复时按上一次的 `after` 读取。若配对端重启或位置过旧，`reset` 表示历史应重新加载。发送结果不明时使用同一 `requestId` 重查。配对端的 SQLite 日志保留请求摘要和回合编号，避免因断线或重试重复发送。

本地回归测试使用以下命令。

```powershell
python -B -m unittest discover -s server/codex_watch -p 'test_*.py' -v
```

## 参考源码

- Wear OS SmartCodex 用会话行显示活跃状态，阅读页集中展示对话和回复入口。其主机端用 App Server stdio 实现历史、恢复、提交和中断。星野版采用同样紧凑的列表到阅读路径，沿用手表现有拼音输入。[界面行](https://github.com/Qualzz/SmartCodex/blob/a12386dcc492ca95854afceb2a451258a90dff67/watch/app/src/main/java/com/smartcodex/watch/ui/Screens.kt#L64-L164) · [桥接调用](https://github.com/Qualzz/SmartCodex/blob/a12386dcc492ca95854afceb2a451258a90dff67/bridge/src/server.ts#L363-L411)
- watchOS Codex Watch Companion 将正文放在独立滚动页面。其桥接端用 `thread/resume` 恢复选定会话，按活跃状态调用 `turn/steer` 或 `turn/start`。星野版保留阅读页和跟进，在当前回合结束后发送下一条。[阅读与回复](https://github.com/b-nnett/codex-apple-watch/blob/b4a47926bececcae6e67c52e109b85c3b01c33c7/CodexWatchCompanion/CompanionRootView.swift#L810-L851) · [恢复与跟进](https://github.com/b-nnett/codex-apple-watch/blob/b4a47926bececcae6e67c52e109b85c3b01c33c7/bridge/codex-watch-bridge.mjs#L510-L549)
- Android Open Codex Mobile 的中继可连接 stdio 或已有的 App Server WebSocket，并按确认后的序号回放事件。星野版对回复增量采用 HTTPS 游标轮询。[上游传输](https://github.com/OpenCodexLabs/open-codex-mobile/blob/8f43b7e465f1b4525f0c52087e004519b8046529/android-relay/phodex-bridge/src/codex-transport.js#L14-L50) · [回放](https://github.com/OpenCodexLabs/open-codex-mobile/blob/8f43b7e465f1b4525f0c52087e004519b8046529/android-relay/phodex-bridge/src/secure-transport.js#L377-L413)
- iOS/iPadOS Mimi Remote 通过 WebSocket 网关筛选 App Server 方法，并投影原生审批。星野配对端也只开放手表界面需要的操作，审批使用原生请求标识和单次用户决定。[网关方法](https://github.com/gaixianggeng/mimi-remote/blob/44d657c328ab0b71f3126fc8f29e0afb1e15e0ce/internal/httpapi/appserver_gateway.go#L155-L201) · [审批投影](https://github.com/gaixianggeng/mimi-remote/blob/44d657c328ab0b71f3126fc8f29e0afb1e15e0ce/ios/MimiRemote/Sources/Core/API/CodexAppServerApprovalProjection.swift#L312-L356)

本机验证版本为 `codex-cli 0.171.0-alpha.13.2`。该机的桌面会话只有在 `thread/list` 明确传入 `modelProviders: []` 后才会出现在独立 App Server 的列表。登录和会话分别用 `account/read` 与原生会话 API 确认。官方 ChatGPT 客户端配对另有自己的远程连接流程。[App Server 传输](https://learn.chatgpt.com/docs/app-server#transport) · [会话列表与筛选](https://learn.chatgpt.com/docs/app-server#list-threads-with-pagination--filters) · [原生审批](https://learn.chatgpt.com/docs/app-server#approvals) · [官方远程连接](https://learn.chatgpt.com/docs/remote-connections)
