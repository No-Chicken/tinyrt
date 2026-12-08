# TinyRT core 更新记录

## 0.4.9 — API Level 13

- 新增 PEER（8192）权限和 peer_open、peer_send、peer_recv、peer_pair、peer_close：附近徽章不经路由器和中转服务器直接收发，单包 ≤ 1400 字节。宿主只把同一 app_id 的包交给应用，用会话内编号代替对端地址。
- 桌面 runner 用本机 UDP 组播模拟直连，同一台电脑上的两个 runner 可以互发包（--peer-app、--peer-port、--peer-off）。

## 0.4.8 — API Level 12

- 应用可通过输入订阅位 0x200 接管边缘触摸，在事件回调中用 app_exit 请求宿主正常退出。

## 0.4.7 — API Level 11

- 包内字库 schema 2：最多 16 个字号，字号 12–96，字体编号 0–15，每个字号只存自己用到的字。应用加字体或字号不需要改固件。
- Level 11 的 `draw_text_box`、`text_measure` 与图形 TEXT 记录接受 `TR_FONT(family, px)`；直接写 18/24/36/48 含义不变。三处字号检查统一为 `tinyrt_font_valid`。

## 0.4.6 — API Level 10

- AUDIO 或 MIC 权限可使用 Opus 16 kHz 单声道编解码。桌面预览无编解码器时返回 −2。
- Level 10 包支持 255 字节绘制文本、render 中访问音频和振动、event 中更新输入及传感器订阅。普通阶段和范围错误返回 −1，亮度钳位到 10..100%。

## 0.4.5 — 2026-12-01

- API Level 9 网络（均使用 NETWORK 权限，不新增权限位）。
  - HTTP(S)：`http_request` 返回句柄，每次运行最多 2 个请求同时进行。支持 GET/POST/PUT/DELETE/PATCH/HEAD、自定义请求头、跟随跳转、http:// 与 https://。请求体 ≤ 64 KiB，或用 `TINYRT_HTTP_STREAM_BODY` 配合 `http_write` 流式上传（定长或分块）。`http_read` 流式读取正文，总量不限，适用于 SSE 和大文件。另有 `http_status`、`http_header`、`http_close`。
  - WebSocket：`ws_open`/`ws_state`/`ws_send`/`ws_recv`/`ws_close`，支持 ws:// 与 wss://，最多 2 条连接，整条消息 ≤ 64 KiB。
  - 套接字：`sock_open`（TCP、TLS、UDP）/`sock_state`/`sock_send`/`sock_recv`/`sock_close`，最多 2 个。
  - `net_timeout` 设置之后打开的连接的总时限（0 表示不限）和空闲时限，默认分别为 120 s 和 30 s。
- Level 9 焦点式文本输入（REMOTE_INPUT）：`text_focus`/`text_blur`/`text_set`/`text_value` 与事件 `TINYRT_EV_EDIT`（16）。每个应用只有一个焦点，内容 ≤ 256 字节，宿主保留最新完整值，并与已绑定的手机或 pogo 键盘实时双向同步。Level 8 表单接口不变。
- Level 9 应用可用 76 字节 `sys_info` 记录读取 Wi-Fi STA MAC。
- 取消 NETWORK 与麦克风原始 PCM 的互斥，所有 Level 生效。`wifi_status` 可在任意阶段调用，`https_read` 可在 init/event/render 调用。Level 9 网络接口参数错误时返回 −1，不再结束应用。

## 0.4.4 — 2026-11-30

- API Level 8 增加 REMOTE_INPUT 权限与前台 BLE 输入窗口。应用可通过 pogo 或已认证的 BLE 会话提示字段并读取文本，窗口在应用结束或故障时关闭。

## 0.4.3 — 2026-11-27

- API Level 7 增加独立的 WIFI_CONFIG 权限，用于向宿主提供本次应用运行的 Wi-Fi 凭据和查询连接状态。使用 HTTPS 的应用需更新为 Level 7 并提供会话凭据。

## 0.4.2 — 2026-11-26

- 新增 ABI 1 Level 6 的 NETWORK 权限及异步 HTTPS GET、读取和取消。带网络权限的应用可读取麦克风电平和特征，原始 PCM 返回不可用。

## 0.4.1 — 2026-11-25

- API Level 5 增加包内字库和多语言应用名、系统状态字段、文本测量和换行，并把单应用二进制存档上限提高到 8 KiB。
- APP_INFO schema 2 提供新增可选区段信息，原有包继续使用 schema 1。S31 AOT 世代和 ABI 大版本保持兼容。

## 0.4.0 — 2026-11-11

- API Level 3 加入 MIC 权限、PCM 和声音特征读取、电平事件及增益控制。桌面 runner 支持从 16 kHz 单声道 WAV 回放，`tinyrt-mic-features` 可导出逐帧特征 CSV。
- API Level 4 新增流式 PCM、音调、振动节奏、外设数据和二进制存档接口。桌面 runner 增加独立构建入口。
- 最低要求 Level 4 的应用每帧可提交 144 条绘图命令、每条文本 95 字节、两张合计最多 122880 字节的 RGB565 图片。线性内存最多 20 页，解释器回调预算最多 125000 条指令，KV 槽增至 24 个。旧包沿用原有上限。

## 0.3.0 — 2026-11-10

- API Level 3 增加 IMU 采样与手势订阅、本地时间与分钟事件、电池和屏幕控制接口。增加回调异常诊断。此版本尚无麦克风导入。

## 0.2.0 — 2026-11-10

- 定义应用最低 API Level 和宿主兼容检查，旧包的零值按 Level 1 解释。S31 安装时检查 AOT 目标与兼容标识。
- API Level 2 增加 `debug_log`、`random_u32`、`sys_info`。

## 0.1.0 — 2026-10-31

- 移除包签名校验，支持替换相同 ID 的应用。加入有界振动接口、外设手柄事件，取消独立的 2 MiB 单包上限。

## 0.0.4 — 2026-10-11

- 批量处理裁剪后的精灵绘制，复用不可变帧的验证结果。

## 0.0.3 — 2026-10-05

- 限定跳过清屏的条件，只从首条不透明绘图记录判断。

## 0.0.2 — 2026-10-05

- 增加有界原生光栅批量绘制和常驻资源支持。

## 0.0.1 — 2026-10-03

- 提供运行时版本查询和设备信息合同。
