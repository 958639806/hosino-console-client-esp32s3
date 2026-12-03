# Linux 用户服务与 HTTPS 示例

先完成[自建教程](../../docs/SELFHOST.md)的前台启动验证。把模板复制到 `~/.config/systemd/user/`，修改两个模板中的工作目录以及网易模板中的域名，确认 systemd 用户会话能找到 Node.js。运行 `systemctl --user daemon-reload` 和 `systemctl --user enable --now hosino-bili.service hosino-ncm.service`。如需无人登录仍开机启动，管理员应为该服务用户配置 linger。
