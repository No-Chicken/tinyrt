<a id="top"></a>

<p align="right"><b>中文</b> | <a href="README_EN.md">English</a></p>

<h1 align="center">TinyRT</h1>

<p align="center">给 MCU 用的 WebAssembly 应用运行时。像手机一样给小设备装应用。</p>

<p align="center">
  <img src="https://img.shields.io/badge/version-0.4.9-blue" alt="core 0.4.9">
  <img src="https://img.shields.io/badge/License-GPL3.0%20%2B%20App%20Exception-green" alt="GPL-3.0 + 应用例外">
  <img src="https://img.shields.io/badge/Wasm-WAMR%20AOT-654ff0" alt="WAMR AOT">
  <img src="https://img.shields.io/badge/API%20Level-13-purple" alt="API Level 13">
  <a href="https://github.com/No-Chicken/tinyrt/stargazers"><img src="https://img.shields.io/github/stars/No-Chicken/tinyrt.svg" alt="GitHub Stars"></a>
</p>

<p align="center">
  <a href="#why">为什么用</a> ·
  <a href="#arch">架构</a> ·
  <a href="#levels">能力演进</a> ·
  <a href="#port">移植</a> ·
  <a href="#docs">文档</a> ·
  <a href="#contributing">参与贡献</a> ·
  <a href="#license">开源协议</a>
</p>

TinyRT 让嵌入式设备在固件之外安装和运行第三方应用。应用用 C 写成，编译为 WebAssembly 和设备 AOT，打包成一个 `.trpkg`。设备收到包后校验、原子安装，在有界沙箱里运行，固件不用重新编译。

TinyRT 目前跑在 [Magie 魔法挂坠](https://github.com/No-Chicken/Magie)（ESP32-S31）上。写应用请直接看 [TinyRT SDK](https://github.com/No-Chicken/tinyrt-sdk)。

<a id="why"></a>

## 为什么用 TinyRT

- **装应用不刷固件**：应用独立于固件安装、更新和卸载，存档跟着应用走。
- **沙箱与权限**：应用只能调用清单里声明的权限，每次回调有时间和内存上限，崩了也不影响系统。
- **原子安装**：断电或传输中断不会留下半个包，损坏的包单独隔离，其他应用照常可用。
- **AOT 性能**：用固定的 WAMR 编译链生成设备原生代码，满屏 30 FPS 小游戏可以流畅运行。
- **一个包到处装**：统一的 ABI 和包格式，同一个 `.trpkg` 可以通过 USB、蓝牙或手机 APP 安装到任何兼容设备。
- **向后兼容**：能力按 API Level 递增，旧应用在新固件上继续可用。

<a id="arch"></a>

## 架构

```mermaid
flowchart TB
    A["应用 .trpkg<br/>Wasm + AOT + 资源"] -->|USB / BLE / 手机 APP| B
    subgraph B["TinyRT core（本仓库）"]
        direction LR
        P["包校验<br/>package"] --> S["应用存储<br/>store"] --> M["会话管理<br/>manager"] --> W["Wasm 运行<br/>WAMR"]
    end
    B --> C["宿主移植层<br/>显示、输入、音频、网络、存储"]
    C --> D["硬件<br/>ESP32-S31 等"]
```

本仓库只包含可移植部分：运行时、契约和核心测试。板级适配（显示、BLE、NVS）在产品仓库实现，例如 Magie 的 `esp32/components/tinyrt_port`。

<a id="levels"></a>

## 能力演进

| API Level | 新增能力 |
|---|---|
| 1–4 | 绘图、触摸、按键、时钟、存档、音频、马达、麦克风、陀螺仪、精灵与帧缓冲 |
| 5 | 多语言应用名、文本换行与测量、8 KiB 存档 |
| 6–7 | HTTPS 请求、本次运行的 Wi-Fi 凭据 |
| 8–9 | 外部文本输入、HTTP/WebSocket/TCP/UDP |
| 10 | Opus 语音编解码 |
| 11 | 应用自带字体，任意字号 |
| 12 | 接管边缘手势、应用主动退出 |
| 13 | 附近设备直连（ESP-NOW），不用路由器 |

每个 Level 对应的首个固件见 SDK 的[兼容矩阵](https://github.com/No-Chicken/tinyrt-sdk/blob/main/specs/compat-matrix.md)，变更详情见 [CHANGELOG](CHANGELOG.md)。

<a id="port"></a>

## 移植到你的设备

1. 按 [dependencies.lock.json](dependencies.lock.json) 获取固定版本的 WAMR，应用 [patches/](patches/) 中的补丁。
2. 把 `runtime/` 和 `protocol/` 的 C 源码加入固件构建。ESP-IDF 平台层见 [ports/esp-idf](ports/esp-idf/README.md)。
3. 实现宿主回调：显示、输入、时钟、事务式存储，以及你想开放的音频、网络等能力。
4. 用 SDK 打包一个示例应用，在设备上安装并运行。

宿主需要遵守的行为约定见[宿主集成](docs/host-integration.md)。

## 构建与测试

在 Windows x64 MSVC 开发终端中：

```sh
python scripts/fetch_wamr.py
cmake -S . -B build -G Ninja
cmake --build build && ctest --test-dir build --output-on-failure
```

依赖、桌面 runner 和麦克风回放工具见[构建与测试](docs/build.md)。

<a id="docs"></a>

## 文档

| 想了解什么 | 看哪里 |
|---|---|
| 构建、测试、桌面 runner | [docs/build.md](docs/build.md) |
| 宿主集成、仓库边界、保护策略 | [docs/host-integration.md](docs/host-integration.md) |
| 应用接口（权威头文件） | [contracts/guest-v1.h](contracts/guest-v1.h) · [contracts/guest-gfx-v1.h](contracts/guest-gfx-v1.h) |
| 包格式与 BLE 协商 | [specs/package.md](specs/package.md) |
| 应用存储格式 | [specs/store.md](specs/store.md) |
| 版本规则 | [specs/versioning.md](specs/versioning.md) |
| 图形与调度 | [specs/graphics-scheduling-v1.md](specs/graphics-scheduling-v1.md) · [specs/graphics-raster-v1.md](specs/graphics-raster-v1.md) |
| 手机应用管理 | [specs/mobile-management.md](specs/mobile-management.md) |
| 宿主保护语义 | [specs/host-protection.md](specs/host-protection.md) |

<a id="contributing"></a>

## 参与贡献

为了保持开源社区统一和良好的生态，请遵守开源协议。同时请尽量不要自行随意魔改 ABI、包格式和通信协议，否则别人就无法使用统一的 `.trpkg` 应用包。想移植到新硬件或需要新能力，欢迎提出来，我们一起加进正式版本。

有需求或 Bug 反馈，请写清楚详细说明（现象、复现步骤、版本、日志）再提 Issue 或 PR。

<a id="license"></a>

## 开源协议

TinyRT 以 [GPL-3.0](LICENSE) 授权，并附带[附加条款与 TinyRT 应用例外](ADDITIONAL-TERMS.md)。WAMR 单独获取，保留其上游 Apache-2.0 许可。

- **集成 TinyRT 的固件或产品，分发时必须以 GPL-3.0 公开完整源码**，保留原作者署名，并注明基于 TinyRT。
- 只通过公开接口运行的应用（`.trpkg`）不受 GPL 约束，作者可以自选许可。
- 修改版须标明改动，不得声称是官方版本或自研，不得用 TinyRT、Magie 的名称暗示官方。
- 提交 PR 即表示同意你的贡献以相同协议发布。

<p align="right"><a href="#top">回到顶部 ↑</a></p>
