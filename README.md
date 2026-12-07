# SteamVR Desktop Enhance

原 **SteamVR Desktop HDR Fix**。除了修复 HDR 下的桌面视图色彩，本版把整个项目做成了**标准的
Windows 安装程序**，并新增两个可选能力：

- **桌面视图可操作管理员窗口** —— 解决 Windows UIPI 导致桌面视图点不动「以管理员身份运行」窗口的问题；
- **SteamVR 运行期间临时抑制 UAC 提权提示** —— 只在 SteamVR 运行期间生效，退出后**精确还原**到进入前的设置。

兼容任意品牌 VR 头显与 NVIDIA / AMD / Intel 显卡。

- **不修改 SteamVR 任何原版文件**：仅在 `SteamVR\bin\win64\` 下放置轻量级 x64 透明代理 `dxgi.dll`。
- **零游戏干扰 / 不碰反作弊**：仅对 **`vrdashboard.exe`**（SteamVR 桌面视图，及可选的 `DesktopPlus.exe`）激活；同目录下的 `vrcompositor.exe`、`vrserver.exe`、`vrmonitor.exe` 与所有 VR 游戏 100% 透传系统原版 `C:\Windows\System32\dxgi.dll`。
- **专业画质管线**：亮度保持型广色域平滑压缩（Rec.2020/P3 → sRGB）+ **ITU-R BT.2390 EETF** 色调映射 + 8-bit 静态三角抖动，同时支持可选加载 Windows HDR Calibration（`.icc` / `MHC2`）校色文件。
- **2 秒实时热重载**：修改 `steamvr_desktop_enhance.ini` 保存后约 2 秒内实时刷新画面，无需重启 SteamVR。
- **完全开源**：附带完整未混淆 C++/ASM 源码与一键编译脚本。

---

## 安装 / 卸载

**安装**：运行 `SteamVR-Desktop-Enhance-Setup-<版本>.exe`，在功能选择页勾选需要的组件：

| 功能 | 默认 | 说明 |
|---|---|---|
| HDR 色彩修复 | 必装 | 代理 `dxgi.dll` + 配置文件 |
| 桌面视图操作管理员窗口 | 勾选 | 安装高完整性输入辅助进程与登录自启任务 |
| SteamVR 运行期间抑制 UAC 提示 | 不勾选 | 安装后台服务 `SteamVRDesktopEnhance` |

安装程序会自动定位 SteamVR（支持任意 Steam 库盘符），并把安装信息写入「应用和功能」。

**卸载**：在「应用和功能」里卸载，或运行安装目录下的 `unins000.exe`。卸载会依次注销服务、
计划任务，结束相关进程，然后删除 `dxgi.dll`（若安装前存在第三方 `dxgi.dll`，会从
`.orig.bak` 还原）与配置文件。

> 升级/卸载时若 SteamVR 正在运行，安装程序会提示是否自动关闭 SteamVR（静默安装则直接关闭），
> 因为 `dxgi.dll` 被 `vrserver.exe` 等进程映射时无法替换。

---

## 目录结构

```text
SteamVR-Desktop-Enhance/
├── README.md                             # 本说明文档
├── CHANGELOG.md                          # 版本更新日志
├── LICENSE                               # MIT 开源许可证
├── files/
│   ├── dxgi.dll                          # x64 透明代理（HDR 修复 + 输入转发客户端）
│   ├── sde_input_helper.exe              # 高完整性输入辅助进程
│   ├── sde_service.exe                   # 后台服务（UAC 抑制守护）
│   ├── sde_diag.exe                      # 只读诊断工具
│   └── steamvr_desktop_enhance.ini       # 配置文件模板
├── installer/
│   ├── sde.iss                           # Inno Setup 安装脚本
│   ├── register_task.ps1                 # 注册输入辅助计划任务
│   └── unregister_task.ps1               # 注销输入辅助计划任务
├── scripts/
│   └── build_release.ps1                 # 一键构建 + 打包安装程序
├── src/                                  # 完整 C++/ASM 源码与编译脚本
│   ├── version.h                         # 版本常量与启动横幅
│   ├── dxgi_proxy.cpp                    # 代理主体（HDR 色调映射 + DuplicateOutput 钩子）
│   ├── input_forward.cpp                 # 输入转发客户端（dxgi.dll 内）
│   ├── input_forward.h
│   ├── input_helper.cpp                  # 高完整性输入辅助进程（服务端）
│   ├── input_helper.manifest
│   ├── input_helper.rc
│   ├── sde_service.cpp                   # 后台服务（UAC 抑制 + 计划任务注册）
│   ├── input_diag.cpp                    # 只读诊断工具源码
│   ├── input_ipc.h                       # 两侧共用的管道协议
│   ├── proxy_log.h
│   ├── proxy_asm.asm
│   ├── dxgi_proxy.def
│   └── build.cmd
└── legacy/                               # 1.x 的 PowerShell 安装脚本（已废弃，仅存档）
```

---

## 修复原理

SteamVR 原生桌面视图（`vrdashboard.exe` → `vrdesktop_graphics_capture.dll`）默认调用旧版 8-bit
`IDXGIOutput1::DuplicateOutput` 抓取 Windows 桌面，当显示器开启 Windows HDR 时，DWM 输出的 HDR
画面未经正确色调映射就被截取显示，导致头显内桌面过曝发白。

本补丁通过透明代理 `dxgi.dll` 拦截 `IDXGIOutput1::DuplicateOutput`：

1. 检测到当前显示器处于 Windows HDR 模式时，临时将线程切换为 `Per-Monitor DPI Aware V2`，透明升级为 `IDXGIOutput5::DuplicateOutput1` 采集 `FP16 (scRGB)` 高动态范围桌面；
2. 实时读取 Windows 设置中的 **「SDR 内容亮度」**（`DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL`）；
3. 通过内置 D3D11 全屏像素着色器完成**亮度保持型广色域压缩** → 可选 `MHC2` ICC 色彩校准 → **ITU-R BT.2390 EETF 电影级高光滚降** + 高光自然去饱和 → **8-bit 编码友好型三角抖动**，输出标准 `BGRA8_UNORM` 画面交回 SteamVR；
4. 当显示器处于普通 SDR 模式时自动直通，零额外开销。

### 验证是否生效

打开 SteamVR 桌面视图后，查看日志 `%TEMP%\steamvr_desktop_enhance.log`：

```text
SteamVR Desktop Enhance 2.0.0 (component=dxgi)
DuplicateOutput1(FP16/10bit) succeeded on \\.\DISPLAY1!
Tone-mapping HDR frame format=10 (3840x2160) -> BGRA8_UNORM (mode=0, ICC=0)
```

---

## 参数微调与自定义 ICC 校色（2 秒实时热重载）

用记事本打开 `SteamVR\bin\win64\steamvr_desktop_enhance.ini`，修改保存后 **约 2 秒自动生效**：

```ini
[HDR]
tone_map_mode=0
contrast=1.0
saturation=1.0
highlight_desat=0.35
enable_icc=0
icc_strength=0.6
icc_path=

[Input]
enable_admin_input=1
```

- `tone_map_mode`：
  - `0`：**BT.2390 平衡模式（默认）**，兼顾网页白底明亮干净与 HDR 视频高光层次；
  - `1`：**BT.2390 电影/视频模式**，高光动态范围更宽，适合在 SteamVR 桌面观看 HDR 视频；
  - `2`：经典桌面模式（纯保护 SDR 白底）。
- `contrast` / `saturation` / `highlight_desat`：对比度（`0.8~1.3`）、饱和度（`0.5~1.5`）、极高光自然去饱和强度（`0.0~1.0`）。
- `enable_icc` / `icc_strength` / `icc_path`（可选）：如果你使用微软商店的 **Windows HDR Calibration** 校准并生成了 `.icc` 文件（通常位于 `C:\Windows\System32\spool\drivers\color\`），可将 `enable_icc=1` 并填入 `.icc` 路径（本文件为 **UTF-16 LE** 编码，直接支持中文路径）。
- `enable_admin_input`：`0` / `1` 开关「桌面视图操作管理员窗口」，同样 2 秒生效，无需重启 SteamVR。

---

## 功能一：桌面视图操作管理员窗口

### 问题

Windows 的 **UIPI（用户界面特权隔离）** 规定：中完整性（普通权限）进程不能向高完整性（管理员）
窗口注入输入。SteamVR 桌面视图的输入由桌面视图模块通过 `USER32!SendInput` 发出，而
`vrdashboard.exe` 是普通权限进程，因此任务管理器、管理员 cmd、regedit、设备管理器等窗口
**看得见、点不动、打不了字**，而 `SendInput` 被静默丢弃，既不报错也不返回失败。

### 方案

安装一个**高完整性常驻辅助进程** `sde_input_helper.exe`（计划任务，当前用户，`RunLevel=Highest`，
登录自启，**不弹 UAC**）。代理 `dxgi.dll` 在 `vrdashboard.exe` 内枚举所有导入
`USER32!SendInput` 的模块（`vrdesktop.dll` 与 `vrdesktop_graphics_capture.dll` 都会命中），
改写其导入表项：

- 目标是**普通窗口** → 原样调用系统 `SendInput`，行为与延迟和改造前完全一致；
- 目标是**管理员窗口** → 通过命名管道把这一批 `INPUT` 交给辅助进程，由它以高完整性注入。

判定依据是「前台窗口」与「光标下的窗口」的令牌完整性级别（≥ High 才转发）。一次按压开始后
整条链路都会黏在高完整性通道上，避免拖拽跨窗口时 UP 事件被 UIPI 吞掉导致按键卡死；辅助进程
也会在客户端断开时自动补发所有未释放的 UP 事件。

### 安全设计

这条通道本质上是「普通权限 → 管理员权限」的输入桥，因此辅助进程做了严格限制：

- 只接受**同一用户 SID、同一会话**的连接；
- 客户端镜像路径必须与 `HKLM\SOFTWARE\SteamVRDesktopEnhance\AllowedClientPath` 完全一致，且该文件必须通过 **Valve 的 Authenticode 签名校验**（防止用户可写的 Steam 库目录被替换成恶意程序后借刀提权）；
- 管道 ACL 只授予当前用户，`PIPE_REJECT_REMOTE_CLIENTS`，单实例；
- 当活动桌面不是 `Default`（锁屏 / UAC 同意界面）时**拒绝注入**；
- 客户端也会反向校验管道服务端确实是 `%ProgramFiles%` 下那个辅助进程，避免被同用户的伪造管道服务端截获键盘输入。

---

## 功能二：SteamVR 运行期间临时抑制 UAC 提示

### 行为

后台服务 `SteamVRDesktopEnhance`（LocalSystem，延迟自动启动）持续检测 SteamVR 是否在运行：

| 状态 | 动作 |
|---|---|
| 检测到 `vrserver.exe` 启动 | 把 `HKLM\...\Policies\System\ConsentPromptBehaviorAdmin` 置为 `0`（提权不再弹窗） |
| SteamVR 退出 | 还原为**进入前的原值**，包括「该值原本不存在」这种情况 |
| 服务重启/崩溃恢复 | 读取持久化的原值并补还原，不会把系统永久留在抑制状态 |

只改这一项，**绝不触碰 `EnableLUA`**：不需要重启，也没有关闭 UAC 本身（凭证提示、安全桌面
仍然存在）。原值保存在 `HKLM\SOFTWARE\SteamVRDesktopEnhance`（`UacGuardPrevValue` /
`UacGuardPrevExisted` / `UacGuardActive`），只能由管理员修改。

### 说明

- 该功能默认**不勾选**，因为它降低了本机的提权提示强度；需要时在安装时勾选，或重新运行安装程序；
- 如果你机器上本来就是「从不通知」（`ConsentPromptBehaviorAdmin=0`），开启它等于无操作，
  退出时也仍然写回 `0`——符合「之前是什么就还原成什么」；
- 想临时停用：重新运行安装程序取消勾选，或 `sc stop SteamVRDesktopEnhance` + 把
  `UacGuardMode` 改为 `0`（服务在运行时会即时生效）。

---

## 已知限制

- **UAC 同意界面（安全桌面）无法用鼠标操作**——这是 Windows 的设计，任何用户态程序都做不到。
  开了「抑制 UAC 提示」后大多数提权不再弹这个界面，但凭证提示（输入密码）仍会出现，此时请用物理键盘；
- 「以其他用户身份运行」的窗口若属于另一个用户，能否操作取决于两个账户的完整性级别；
- 计划任务由管理员创建，**标准用户无法手动启动它**：如果强杀了 `sde_input_helper.exe`，
  需要重新登录（或重新运行安装程序）才会恢复；
- SteamVR 更新若覆盖/清空了 `bin\win64\dxgi.dll`，重跑一次安装程序即可。

### 用户侧验收清单（真机）

自动化测试只能覆盖「钩子 / 协议 / 注入 / 卡键兜底」这些纯代码路径，以下 4 项需要在真实
SteamVR + 头显 + 显示器缩放 ≥150% 的环境下自查：

1. **高 DPI 命中**：桌面视图里把光标移到后台的「任务管理器」「管理员 cmd」上，左键、双击、拖选、右键菜单、滚轮、键盘输入都应一次命中。
2. **连发不粘滞**：在管理员窗口长按某字母键 2 秒（触发系统连发）再松开，随后点回普通记事本，输入应正常。
3. **跨窗口拖拽**：在管理员窗口标题栏按住左键拖到普通窗口区域再松手，左键应正常弹起；拖拽途中关闭桌面视图也不应卡住按键。
4. **开关与卸载**：把 `enable_admin_input` 改成 0，2 秒内管理员窗口恢复「点不动」；卸载后计划任务、服务、`%ProgramFiles%\SteamVR Desktop Enhance` 与 `HKLM\SOFTWARE\SteamVRDesktopEnhance` 应全部消失。

---

## 版本

当前版本：**v2.0.0**（完整变更记录见 [CHANGELOG.md](CHANGELOG.md)）。三个常驻二进制启动时都会在
日志首部打出 `SteamVR Desktop Enhance 2.0.0 (component=...)` 横幅。

---

## 诊断与排错

安装目录下提供只读诊断工具 `sde_diag.exe`。遇到「点不动管理员窗口」或怀疑补丁没生效时，
**不用戴头显**，直接在终端执行：

```powershell
& "$env:ProgramFiles\SteamVR Desktop Enhance\sde_diag.exe" --verbose
```

它会逐项检查 SteamVR 路径、代理 DLL 特征、ini 开关、HKLM 白名单、辅助进程、计划任务 XML 与日志
关键事件，最后给出一行结论：

| VERDICT | 含义 | 建议操作 |
|---|---|---|
| `READY` | 全部检查通过，且日志证明已经真实注入过高完整性窗口 | 无需处理 |
| `NOT_INSTALLED` | 找不到 SteamVR，或 `bin\win64\dxgi.dll` 缺失/是第三方 DLL | 重新运行安装程序 |
| `DISABLED_BY_CONFIG` | HDR 代理正常，但 `[Input] enable_admin_input=0` | 改成 1，或重装时勾选 |
| `TASK_MISSING_OR_DISABLED` | 计划任务不存在或被禁用 | 重装时勾选「桌面视图操作管理员窗口」 |
| `TASK_NOT_HIGHEST` | 计划任务不是 `HighestAvailable` | 重装修复任务 |
| `HELPER_MISCONFIGURED` | 辅助进程 exe 缺失，或 HKLM 白名单与当前 SteamVR 路径不一致 | 重新运行安装程序 |
| `HELPER_NOT_RUNNING` | 配置已启用但当前会话没有辅助进程 | 重新登录，或重装 |
| `CLIENT_REJECTED` | 辅助进程拒绝了 `vrdashboard.exe`（路径不匹配或签名校验失败） | 看 `%TEMP%\steamvr_desktop_enhance_helper.log` |
| `NEVER_INJECTED` | 部署健康，但日志里还没有真实注入记录 | 打开桌面视图点一次任务管理器再看 |

退出码：`0` = READY，`1` = 有 FAIL，`2` = 仅 WARN（未启用或尚未使用）。
`--steamvr "<路径>"` 可手动指定 SteamVR 目录（根目录或 `bin\win64` 均可）。

服务侧日志：`C:\ProgramData\SteamVR Desktop Enhance\service.log`
（可用 `sde_service.exe once` 打印一次当前判定结果）。

---

## 自行从源码编译

本机安装 Visual Studio 2022/2026（含 C++ 桌面开发组件或独立 Build Tools）与 Inno Setup 6/7 后：

```powershell
# 只编译二进制
src\build.cmd

# 编译 + 打包安装程序（输出到 dist\）
powershell -ExecutionPolicy Bypass -File scripts\build_release.ps1
```

生成四个产物：

- `files\dxgi.dll` —— 透明代理（HDR 修复 + 输入转发客户端）
- `files\sde_input_helper.exe` —— 管理员窗口输入辅助进程
- `files\sde_service.exe` —— UAC 抑制守护服务
- `files\sde_diag.exe` —— 只读诊断工具

脚本通过 `vswhere.exe` 自动定位任意版本的 MSVC 工具链，全部二进制启用 `/guard:cf`、静态链接
CRT（`/MT`），并带 `/Brepro`（同一份源码两次编译字节完全一致，发布包的 SHA256 可校验）。
