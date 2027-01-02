# NX Uploader AI

基于 [samedog/NX-Uploader](https://github.com/samedog/NX-Uploader) 改造的 Nintendo Switch 自制应用（`.nro`）：在原有网页文件管理/上传基础上，增加了**按需开启服务器**、**MCP（Model Context Protocol）AI 操作端点**以及**NRO 更新部署**能力。

- 按 **A** 开启 HTTP 服务器，屏幕显示可连接的 `http://IP:8080`（网页）和 `http://IP:8080/mcp`（AI 端点）
- 按 **X** 关闭服务器（不退出应用），按 **Y** 循环切换 AI 写权限，按 **+** 退出
- 玻璃拟态图形界面（SDL2 + 雅黑字体，中文显示），默认 AI 权限为只读
- 电脑浏览器打开网页即可拖拽上传/下载/管理 SD 卡文件，网页上也能切换 AI 权限、确认 AI 写请求
- Claude Code / Cursor 等 AI 客户端通过 MCP 直接读写文件、截图、校验并部署 `.nro` 更新
- 依赖 libnx + SDL2/SDL2_ttf/SDL2_gfx/freetype/harfbuzz（devkitPro portlibs），`.nro` 约 27 MB（含中文字体）

---

A minimal HTTP file manager and uploader server for the Nintendo Switch. 
Runs in homebrew mode, serves a web page on your LAN, and lets any browser 
on the same network drop files straight onto the SD card. No client software, 
no FTP,no jank (it's VERY janky, LOL).

## Why

My Switch is docked almost all the time. I also emulate a lot on the switch, so
there's a constant trickle of ROMs, saves, texture packs, mods, and
random `.nro`s that need to end up on the SD card. The usual options all
sucked in the same way:

- **Pull the SD card**, eject, find a reader, copy, put it back, wait
  for the console to boot. Five minutes of friction for a
  five-second file transfer.
- **Plug in a USB cable**, no.
- **FTP**, the server on the Switch is slow, drops connections on
  large files, and wants a dedicated client open on the other end. I
  don't want a client, I want a browser tab.
- **Nintendo's official transfer**, LOL.

The Switch is already on my LAN. It's already running homebrew. Both of
those things are true any time I want to move a file onto it. So the
whole job should be "drag file into browser tab" and nothing else.

So I built that. NX Uploader is ~1000 lines of C and ~700 of HTML/CSS/JS,
speaks HTTP/1.1, and streams uploads straight to disk instead of
buffering in RAM, so multi-gigabyte files work fine.

Also, honestly: why not.


![NX Uploader Web UI Screenshot](images/Screenshot_20260912_174523.png)

## Features

- File manager to browse the sdcard, create folders, rename or move
  entries, and delete files or whole folders
- Drag-and-drop uploads from any modern browser
- Queued multi file uploads
- Folder upload: drop or pick a directory tree, and subfolders are created
  on the fly
- Optional "upload to sdmc:/switch instead" toggle, a one-tap shortcut for
  dropping a `.nro` where hbmenu will find it
- File downloads from switch to client.
- Streaming multipart parser, no whole-file buffering, works with files
  larger than the Switch's RAM
- Live progress bar in the browser, live bytes-received counter and
  transfer speed on the Switch screen
- Free-space readout on the Switch screen and in the browser, with an
  early refusal when an upload will not fit
- Overwrite prompt in the browser before an existing name is replaced
- Cancel button that actually stops the upload and deletes the partial file
- Optional config file for port, sandbox root, read-only mode, and
  HTTP Basic auth
- No dependencies beyond libnx
- Single `.nro`, ~300 KB
- Web UI is a single `web/index.html` embedded into the binary at build
  time — edit the HTML, run `make`, no C required

## Requirements

- A Nintendo Switch with homebrew access (Atmosphere, etc.)
- Wi-Fi or Ethernet connection on the same LAN as your browser machine

## Usage

1. Copy `NXUploaderAI.nro` to `sdmc:/switch/` on your SD card.
2. Launch it from hbmenu. The server is **off** by default, and the AI
   write permission defaults to **read-only**.
3. Press **A** to start the server. The glass UI shows:
   - `浏览器访问 http://192.168.1.10:8080`
   - `AI 操控端点 http://192.168.1.10:8080/mcp`
4. Open the Web URL in any browser on the same network and drag files onto
   the page, or `curl -T myapp.nro http://192.168.1.10:8080/`.
5. Files land in the folder the file manager is showing (the SD card root
   by default).

Press **X** to stop the server, **Y** to cycle the AI write permission
(只读 / 确认后执行 / 自由写入), **+** to exit. When an AI write is waiting
for confirmation the screen shows an amber card — **A allows, X denies**.

The upload limit is 32 GiB per file. That's arbitrary and can be raised
in `src/server.c` (`MAX_UPLOAD_BYTES`) if you have a reason to.

## Configuration

Everything works with no config file. To change the defaults, drop a file
at `sdmc:/switch/nxuploader.cfg`. Every key is optional, lines are
`key=value`, and `#` starts a comment.

```ini
port=8080                         # base port, fallbacks try 8081..8083
root=sdmc:/                       # sandbox base for browse, delete, mkdir, rename
upload_dir=sdmc:/switch/uploads   # used only when a request has no
                                  # X-Upload-Dir header (scripts, not the browser)
read_only=0                       # 1 disables uploads, delete, mkdir, and rename
allow_delete=1                    # 0 disables delete and rename
auth_user=                        # set both auth_user and auth_pass to
auth_pass=                        # require HTTP Basic auth (the browser prompts)
mcp_enable=1                      # 0 disables the AI/MCP endpoint at POST /mcp
mcp_token=                        # optional Bearer token for POST /mcp clients
log=0                             # 1 appends each request to
                                  # sdmc:/switch/nxuploader.log
```

With a narrower `root`, the file manager cannot see or touch anything
outside it.

## AI / MCP 接入

`POST /mcp` 实现 stateless Streamable HTTP（JSON-RPC 2.0，协议版本 `2025-03-26`）。
支持 `initialize`、`tools/list`、`tools/call` 与 `notifications/initialized`。

认证：设置 `auth_user` + `auth_pass` 时接受 HTTP Basic；设置 `mcp_token` 时额外接受
`Authorization: Bearer <mcp_token>`。纯 HTTP 明文，**仅限可信局域网使用**。

Claude Code 示例（在 PC 上执行）：

```sh
# 使用 Bearer token（config.ini 中设置 mcp_token=your-secret）
claude mcp add --transport http switch http://192.168.1.10:8080/mcp \
  --header "Authorization: Bearer your-secret"
```

Cursor / 其他 MCP 客户端配置：

```json
{
  "mcpServers": {
    "switch": {
      "type": "http",
      "url": "http://192.168.1.10:8080/mcp",
      "headers": { "Authorization": "Bearer your-secret" }
    }
  }
}
```

可用工具（全部受 `cfg_root` 沙箱、`read_only`、`allow_delete` 约束，且显式拒绝 `..` 路径）：

| 工具 | 作用 |
|---|---|
| `status` | 返回 IP、端口、SD 卡剩余/总空间、上传计数、认证模式 |
| `list_directory` | 列出目录（相对 `sdmc:/`，空为根） |
| `read_file` | 读取文本文件，支持 `offset` / `length` / `tail`，单次最多 24 KB |
| `write_file` | 写入 UTF-8 文本，自动创建父目录 |
| `make_directory` | 创建目录及父目录 |
| `delete_path` | 删除文件或目录树（需 `allow_delete=1`） |
| `move_file` | 重命名/移动 |
| `verify_nro` | 校验 `NRO0` 魔数与头部声明大小是否一致 |
| `download_nro` | 从 `http://` 局域网地址下载 `.nro` 并校验，失败自动删除残留文件 |
| `restart_into_nro` | 需 `confirm=true`；通过 hbmenu 的 `envSetNextLoad` 设置下次启动的 NRO 并关闭服务器 |
| `screenshot` | 通过 `caps:sc` 抓取 JPEG 屏幕画面（applet 模式可能被系统阻止） |

**典型 AI 更新流程**：AI 调用 `download_nro`（或从浏览器 `curl -T` 上传新 `.nro`）
→ `verify_nro` 校验 → `restart_into_nro(path, confirm=true)` → 应用退出后 hbmenu 自动启动新版本。

### 上传大二进制（.nro / 固件 / 图片）

`write_file` 仅适合 UTF-8 文本（上限 64 KB）。任意大小的二进制走流式 HTTP 端点：

```sh
# 上传任意大小文件（115 MB 的 .nro、png 均可，字节流直写 SD 卡不占内存）
curl -T myapp.nro "http://192.168.5.21:8080/files?path=switch/myapp.nro"
```

该端点与 MCP 工具、浏览器上传共用同一套写入门：

| AI 权限模式 | MCP 写工具 | `PUT /files` 与网页上传 | DEL/MKDIR/REN（HTTP） |
|---|---|---|---|
| 自由写入 | 直接执行 | 直接落盘 | 直接执行 |
| **确认后执行** | 排队 → 屏幕/网页确认 → 执行 | **暂存到 `switch/.nxu_pending/`，屏幕弹卡，按 A 落盘 / X 销毁（300 秒超时）** | 拒绝（提示切换模式） |
| 只读 | 拒绝 | 拒绝 | 拒绝 |

因此 AI **无法通过裸 HTTP 绕过确认**：就算它不走 MCP 工具、直接 `curl` 上传，
文件也只是停在暂存区，必须由人在 Switch 屏幕（或网页 Allow 按钮）批准才会移动到
目标位置。保护路径（`atmosphere`、`Nintendo` 存档等）与全局 `read_only` 对所有通道
一律硬拒绝。

### 防止 AI 危险操作

AI 写权限三态（**网页上有"AI write"按钮可随时切换**，Switch 屏幕也会显示当前模式）：

| 模式 | 行为 |
|---|---|
| `free` | 写操作直接执行 |
| **`ask first`（推荐）** | 写操作进入待确认队列，**Switch 屏幕显示"AI wants: …"，按 A 允许 / X 拒绝**；网页上也会弹出 Allow/Deny 按钮。AI 用 `check_write` 轮询；**按 A / Allow 后服务端立即执行并缓存结果**，`check_write`（或重试同一次调用）直接取结果；300 秒不确认自动过期。等待中重复发送同一请求会返回同一 token，不会报"队列忙" |
| `read-only` | AI 所有写操作直接拒绝 |

实现方式：AI 调用写工具时返回 `requires_confirmation` + token → 用户在 Switch 屏幕（A/X）
或网页（Allow/Deny）上决定 → AI 轮询 `check_write` 拿到结果。硬保护不受模式影响：
`cfg_protect` 保护路径与全局 `read_only` 任何时候都会直接拒绝。

其他措施：MCP 路径一律拒绝 `..` 逃逸；`download_nro` 仅接受 `http://` 局域网地址、
下载后自动校验 NRO 头、失败即删残留文件；`log=1` 时所有请求（含 MCP）写入日志文件。

限制：
- **文件名仅支持 ASCII**：Switch 官方 fs 驱动按 CP932（日文代码页）处理 FAT/exFAT 文件名，
  中文等非 ASCII 文件名无法可靠创建或枚举（表现为 `No such file or directory`，或文件写进去了
  却不出现在目录列表里）。本应用在网页上传、`PUT /files` 与 MCP 写工具里会直接拒绝非 ASCII
  文件名并提示改成英文或数字名，避免产生"看不见"的文件。确实需要原生中文文件名时只能依赖
  第三方文件系统代码页补丁（如 `fs-codepage`），风险自负。
- 本应用是前台 `.nro`：退出或按 X 停止后服务即关闭；若要开机常驻与按键注入，
  需要 Atmosphère sysmodule（推荐 [sys-autopilot](https://github.com/o0Zz/sys-autopilot)）。
- `download_nro` 仅支持明文 `http://` 局域网地址；公网/HTTPS 下载请先在 PC 上准备好
  文件，再用网页或 `curl -T` 上传。
- `screenshot` 依赖 `caps:sc`，部分固件/启动方式下会失败，失败时返回文本错误不影响其他工具。

## Building

Requires devkitPro with the `switch-dev` group installed, plus the SDL2
portlibs (`dkp-pacman -S switch-sdl2 switch-sdl2_ttf switch-sdl2_gfx`).
If you just want to run it, grab a release `.nro` and skip this section.

**Font step (required):** the UI needs a CJK font at `romfs/font/msyh.ttc`.
It is not included in this repo (Microsoft YaHei is licensed). Either copy
it from Windows (`C:/Windows/Fonts/msyh.ttc`) or download the open-source
[Noto Sans SC](https://github.com/notofonts/noto-cjk) and place it at
`romfs/font/msyh.ttc`.

```sh
export DEVKITPRO=/opt/devkitpro
make
# produces NXUploaderAI.nro
```

或使用 Docker 镜像（本机已验证）：

```sh
docker run --rm -e DEVKITPRO=/opt/devkitpro \
  -v "$PWD:/src" -w /src \
  devkitpro/devkita64:latest make
```

The host-side unit tests cover the multipart parser, the file manager, the
config parser, and the MCP protocol/tools. They build with your normal
system compiler, so no devkit setup is needed to run them:

```sh
make test
```

## How it works

- `src/main.c`: applet loop, console rendering, entry point
- `src/server.c`: socket setup, HTTP parsing, `GET` and `POST`
- `src/multipart.c`: streaming multipart parser with a 256-byte lookback
  so boundaries straddling chunk edges aren't missed
- `src/fileman.c`: sandboxed browse, list, delete, mkdir, and rename
- `src/storage.c`: SD free and total space
- `src/config.c`: optional config file loader
- `src/net_info.c`: local IP detection
- `src/mcp.c`: MCP JSON-RPC 2.0 protocol and file/update tools (host-testable)
- `src/mcp_platform.c`: libnx hooks (storage, `caps:sc` screenshot, LAN HTTP
  download, `envSetNextLoad`, shutdown)
- `web/index.html`: the browser UI, embedded at build time
- `Makefile`: generates `src/html_data.c` from `web/index.html`
- `tests/`: host-side unit tests for the parser, file manager, and config
- `.github/workflows/build.yml`: CI that builds the `.nro` and, on a tag,
  attaches it to a release

Uploads are written to disk as bytes arrive off the socket. If the
connection drops before the closing boundary, the partial file is
deleted. The whole upload is never held in RAM.

## TODO:

- HTTP keep-alive, so the file manager does not open a new TCP connection
  for every listing
- Per-file progress in the upload queue
- Sort and filter in the file manager

## License

MIT — see [LICENSE](LICENSE).