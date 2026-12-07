# SteamVR Desktop Enhance

**简体中文** · [English](README.md)

一个用于改善 SteamVR 桌面视图的 Windows 工具，包含三个相互独立的组件：

| 组件 | 作用 |
|---|---|
| **HDR 色彩修复** | 修复开启 Windows HDR 后桌面视图过曝、发白的问题 |
| **管理员窗口输入** | 让桌面视图可以点击、输入以管理员身份运行的窗口 |
| **UAC 守护** | 在 SteamVR 运行期间临时抑制提权提示，退出后精确还原原设置 |

本项目派生自 [wliked69/SteamVR-Desktop-HDR-Fix](https://github.com/wliked69/SteamVR-Desktop-HDR-Fix)，
以 MIT 许可证分发。

---

## 系统要求

- Windows 10 1809（build 17763）或更高版本，x64
- 通过 Steam 安装的 SteamVR
- HDR 组件需要支持 HDR 的显示器（另外两个组件对显示器无要求）
- 无需安装 Visual C++ 运行库：所有二进制均静态链接 CRT

---

## 安装

运行 `SteamVR-Desktop-Enhance-Setup-<版本>.exe`，按需勾选组件。安装程序会自动定位 SteamVR
（包括安装在其他磁盘的 Steam 库），并在「应用和功能」中登记。

| 组件 | 默认 | 安装内容 |
|---|---|---|
| HDR 色彩修复 | 勾选 | `SteamVR\bin\win64` 下的 `dxgi.dll` 代理与 `steamvr_desktop_enhance.ini` |
| 管理员窗口输入 | 勾选 | `sde_input_helper.exe`，以及以当前用户 `Highest` 权限运行的登录自启任务 |
| UAC 守护 | 不勾选 | `sde_service.exe` 注册为 `SteamVRDesktopEnhance` 服务 |

安装时若 SteamVR 正在运行，安装程序会询问是否将其关闭——`vrserver.exe` 等进程映射着
`dxgi.dll` 时该文件无法替换。

### 卸载

通过「应用和功能」卸载，或运行安装目录下的 `unins000.exe`。卸载程序会移除服务、计划任务与
安装的文件，并在安装前存在第三方 `dxgi.dll` 时从 `.orig.bak` 还原。

---

## 组件一：HDR 色彩修复

### 问题

开启 Windows HDR 后，SteamVR 桌面视图仍通过旧版 8-bit `IDXGIOutput1::DuplicateOutput` 抓取
桌面，把 DWM 输出的 HDR 画面当作 SDR 读取，因此画面过曝、发白、色彩变淡。

### 实现

在 SteamVR 二进制所在目录放置一个名为 `dxgi.dll` 的透明代理。Windows 解析 DLL 导入时优先
搜索应用目录，因此 `vrdashboard.exe` 加载的是代理而非系统 DXGI。代理**仅在**
`vrdashboard.exe`（以及可选的 `DesktopPlus.exe`）内激活；其余进程与全部 VR 游戏都直接转发到
`C:\Windows\System32\dxgi.dll`，不触碰任何函数指针。

对桌面视图，代理执行以下流程：

1. 检测到输出处于 HDR 模式时，将捕获升级为 `IDXGIOutput5::DuplicateOutput1`（`FP16` scRGB）；
2. 读取 Windows 当前的 SDR 内容亮度（`DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL`）；
3. 通过 D3D11 全屏 pass 依次完成亮度保持型广色域压缩（Rec.2020/P3 → sRGB）、可选的 `MHC2`
   ICC 校准、ITU-R BT.2390 EETF 色调映射与高光去饱和、8-bit 三角抖动；
4. 输出标准 `BGRA8_UNORM` 画面交回 SteamVR。

在 SDR 显示器上捕获路径原样透传。

### 配置

`SteamVR\bin\win64\steamvr_desktop_enhance.ini`（UTF-16 LE，保存后约两秒热重载）：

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

| 键 | 取值 | 说明 |
|---|---|---|
| `tone_map_mode` | `0` / `1` / `2` | `0` BT.2390 平衡（默认）、`1` BT.2390 电影/视频、`2` 经典桌面 |
| `contrast` | `0.8`–`1.3` | 对比度微调 |
| `saturation` | `0.5`–`1.5` | 饱和度微调 |
| `highlight_desat` | `0.0`–`1.0` | 极高光自然去饱和强度 |
| `enable_icc` | `0` / `1` | 是否叠加 Windows HDR Calibration `.icc` 配置 |
| `icc_strength` | `0.0`–`2.0` | ICC 色彩矩阵强度 |
| `icc_path` | 路径 | 配置文件位置，相对路径以 ini 所在目录为基准 |
| `enable_admin_input` | `0` / `1` | 启用管理员窗口输入组件 |

---

## 组件二：管理员窗口输入

### 问题

Windows 的 UIPI（用户界面特权隔离）禁止中完整性进程向高完整性窗口注入输入。
`vrdashboard.exe` 运行在中完整性，输入通过 `USER32!SendInput` 发出，因此任务管理器、管理员
命令行、注册表编辑器等窗口在桌面视图里**看得见却点不动、打不了字**。`SendInput` 失败是静默的，
所以 SteamVR 日志里只会留下一行 `SendInput failed`。

### 实现

安装程序注册一个计划任务，以当前交互用户、`Highest` 运行级别启动 `sde_input_helper.exe`。
任务由管理员创建并在登录时触发，因此启动 SteamVR 不会产生任何提权提示。

代理在 `vrdashboard.exe` 内枚举所有导入 `USER32!SendInput` 的模块（`vrdesktop.dll` 与
`vrdesktop_graphics_capture.dll` 均被覆盖），替换其导入表槽位，不修改任何指令字节：

- 目标为普通窗口 → 直接调用原版 `SendInput`，行为与延迟不变；
- 目标为管理员窗口 → 将该批输入入队，经命名管道交给辅助进程，由它以高完整性注入。

判定依据是前台窗口与光标下窗口的完整性级别。一次按压开始后，整个按下/抬起周期都留在辅助
进程侧；否则拖拽跨入普通窗口时对应的 `UP` 事件会被 UIPI 丢弃，导致按键卡死。客户端断开时，
辅助进程会补发所有已记录的按键与鼠标状态。

### 窗口切换器兜底

桌面视图会先探测前台窗口所属的进程，以此判断能否与它交互。它调用的是
`OpenProcess(PROCESS_QUERY_INFORMATION)`，而系统对高完整性目标一律返回 `ERROR_ACCESS_DENIED`，
SteamVR 随后记录

```
Will not cache name for PID: <pid>, reason: 5
Unable to interact with foreground window. Displaying window switcher.
```

并用自己的窗口列表替换桌面视图（外观接近任务视图，但它是 SteamVR 自己的界面，与 `Win+Tab`
无关）。结果是：即使输入桥已经把点击和按键送进了管理员窗口，用户仍会被弹出去。

启用本组件时，代理会同时 hook 桌面视图进程内的 `OpenProcess`：若请求被拒、且只要求查询权限，
则改用 `PROCESS_QUERY_LIMITED_INFORMATION` 重试。该权限对高完整性目标是被授予的，且足以完成
桌面视图所需的全部查询——`QueryFullProcessImageName`、`GetModuleFileNameEx`、
`OpenProcessToken` + `GetTokenInformation` 均已实测通过。带写权限的请求（`PROCESS_VM_WRITE`、
`PROCESS_DUP_HANDLE`、`PROCESS_TERMINATE` 等）永不降级，仍然失败。输入桥不可用时该钩子不做
任何事，SteamVR 原有的兜底保持有效。

### 安全模型

辅助进程是介于中完整性与高完整性之间的输入通道，因此做了严格限制：

- 只接受同一用户 SID、同一会话的连接；
- 客户端镜像路径必须与 `HKLM\SOFTWARE\SteamVRDesktopEnhance\AllowedClientPath` 一致，且必须
  具有有效的 Valve Authenticode 签名，防止用户可写的 Steam 库被替换后借刀提权；
- 管道 ACL 仅授予当前用户，拒绝远程客户端，且只允许单实例；
- 活动桌面不是 `Default` 时拒绝注入，从而排除锁屏与 UAC 同意桌面；
- 客户端会反向校验管道服务端确实是 `%ProgramFiles%` 下的辅助进程，避免伪造服务端截获键盘输入。

---

## 组件三：UAC 守护

`SteamVRDesktopEnhance` 服务（LocalSystem，延迟自动启动）持续监视 SteamVR 状态：

| 状态 | 动作 |
|---|---|
| `vrserver.exe` 启动 | 将 `ConsentPromptBehaviorAdmin` 置为 `0`，提权不再弹窗 |
| SteamVR 退出 | 还原为进入前的精确原值，包括「该值原本不存在」的情况 |
| 服务重启或崩溃 | 读取持久化的原值并先还原，再继续运行 |

只修改这一项。`EnableLUA` 不会被触碰，无需重启，凭证提示与安全桌面仍正常工作。原值保存在
`HKLM\SOFTWARE\SteamVRDesktopEnhance`，该位置只有管理员可写。

该组件默认不勾选，因为它会在 SteamVR 运行期间降低提权提示的强度。若本机原本就是
`ConsentPromptBehaviorAdmin=0`，启用后等同无操作，退出时仍写回 `0`。

如需停用，重新运行安装程序取消勾选，或停止服务并把 `UacGuardMode` 改为 `0`。

---

## 诊断

安装目录下的 `sde_diag.exe` 提供只读检查，并输出一条结论：

```powershell
& "$env:ProgramFiles\SteamVR Desktop Enhance\sde_diag.exe" --verbose
```

| 结论 | 含义 | 建议操作 |
|---|---|---|
| `READY` | 全部检查通过，且日志证明注入已到达管理员窗口 | 无需处理 |
| `NOT_INSTALLED` | 未找到 SteamVR，或 `dxgi.dll` 缺失/非本程序 | 运行安装程序 |
| `DISABLED_BY_CONFIG` | 代理正常，但 `enable_admin_input=0` | 改为 `1`，或重装时勾选该组件 |
| `TASK_MISSING_OR_DISABLED` | 计划任务不存在或被禁用 | 重装并勾选输入组件 |
| `TASK_NOT_HIGHEST` | 计划任务不是 `HighestAvailable` | 重装修复任务 |
| `HELPER_MISCONFIGURED` | 辅助进程缺失，或白名单与当前 SteamVR 路径不一致 | 运行安装程序 |
| `HELPER_NOT_RUNNING` | 已启用，但当前会话没有辅助进程 | 注销后重新登录，或重装 |
| `CLIENT_REJECTED` | 辅助进程拒绝了 `vrdashboard.exe`（路径或签名不符） | 查看辅助进程日志 |
| `NEVER_INJECTED` | 部署正常，尚无注入记录 | 打开桌面视图点击一次管理员窗口 |

退出码：`0` 就绪，`1` 存在失败项，`2` 仅警告。`--steamvr "<路径>"` 可手动指定 SteamVR 目录。

### 日志

| 文件 | 内容 |
|---|---|
| `%TEMP%\steamvr_desktop_enhance.log` | 代理：捕获格式、色调映射、模块钩子、管道状态（1 MB 轮转） |
| `%TEMP%\steamvr_desktop_enhance_helper.log` | 辅助进程：客户端校验、注入批次、释放事件 |
| `C:\ProgramData\SteamVR Desktop Enhance\service.log` | 服务：UAC 守护状态切换 |

---

## 已知限制

- UAC 同意桌面无法用鼠标操作。这是 Windows 的强制限制，任何用户态程序都无法绕过；启用 UAC
  守护可以避免大多数提权提示，但凭证提示仍需物理键盘。
- 属于其他用户账户的窗口能否操作，取决于两个账户的完整性级别。
- 计划任务由管理员创建，标准用户无法手动启动。若 `sde_input_helper.exe` 被结束，需注销后
  重新登录，或重新运行安装程序。
- SteamVR 更新若替换了 `dxgi.dll`，代理会失效，重新运行安装程序即可。

---

## 从源码构建

依赖：Visual Studio 2022 或更高版本（含 C++ 桌面开发负载，或独立 Build Tools），以及
Inno Setup 6 或 7。

```powershell
# 仅编译二进制
src\build.cmd

# 编译二进制、生成安装程序与源码包（输出到 dist\）
powershell -ExecutionPolicy Bypass -File scripts\build_release.ps1
```

产物：

- `files\dxgi.dll` —— 透明代理（HDR 管线与输入转发客户端）
- `files\sde_input_helper.exe` —— 高完整性输入辅助进程
- `files\sde_service.exe` —— UAC 守护服务与计划任务注册
- `files\sde_diag.exe` —— 只读诊断工具

构建通过 `vswhere.exe` 定位 MSVC 工具链，启用 `/guard:cf`、静态链接 CRT，并传入 `/Brepro`，
因此同一份源码会产生字节一致的二进制，发布包的 SHA-256 可被校验。

---

## 仓库结构

```text
SteamVR-Desktop-Enhance/
├── files/                  预编译二进制与配置模板
├── installer/              Inno Setup 脚本与计划任务注册脚本
├── scripts/                build_release.ps1
├── src/                    C++ 与 MASM 源码、build.cmd
├── legacy/                 已归档的 1.x 脚本，已被安装程序取代
├── CHANGELOG.md
└── LICENSE
```

---

## 许可证与致谢

MIT。HDR 捕获与色调映射管线源自
[wliked69/SteamVR-Desktop-HDR-Fix](https://github.com/wliked69/SteamVR-Desktop-HDR-Fix)；本仓库
在其基础上增加了安装程序、管理员窗口输入组件、UAC 守护与诊断工具。SteamVR 是 Valve
Corporation 的商标，本项目与 Valve 无隶属关系，也未获其背书。
