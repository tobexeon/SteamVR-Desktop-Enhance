# SteamVR 桌面视图 HDR 颜色修复工具

本工具用于修复电脑开启 **Windows HDR** 后，在 **SteamVR 菜单中打开原生“桌面”视图** 时画面严重过曝、发白、泛灰或色彩失真的问题（兼容任意品牌 VR 头显与 NVIDIA / AMD / Intel 显卡）。

- **不修改 SteamVR 任何原版文件**：仅在 `SteamVR\bin\win64\` 下放置轻量级 x64 透明代理 `dxgi.dll`。
- **零游戏干扰 / 不碰反作弊**：仅对 **`vrdashboard.exe`**（SteamVR 桌面视图，及可选的 `DesktopPlus.exe`）激活；同目录下的 `vrcompositor.exe`、`vrserver.exe`、`vrmonitor.exe` 与所有 VR 游戏 100% 透传系统原版 `C:\Windows\System32\dxgi.dll`。
- **专业画质管线**：亮度保持型广色域平滑压缩（Rec.2020/P3 → sRGB）+ **ITU-R BT.2390 EETF** 色调映射 + 8-bit 静态三角抖动，同时支持可选加载 Windows HDR Calibration（`.icc` / `MHC2`）校色文件。
- **2 秒实时热重载**：修改 `steamvr_hdr_fix.ini` 保存后约 2 秒内实时刷新画面，无需重启 SteamVR。
- **可选：桌面视图可操作管理员窗口**（本仓库新增）：解决 Windows UIPI 导致桌面视图点不动“以管理员身份运行”窗口的问题，详见[下文](#可选功能桌面视图操作管理员窗口)。
- **完全开源**：附带完整未混淆 C++/ASM 源码与一键编译脚本。

---

## 目录结构

```text
SteamVR-桌面HDR修复/
├── README.md                             # 本说明文档
├── CHANGELOG.md                          # 版本更新日志
├── LICENSE                               # MIT 开源许可证
├── 一键安装SteamVR桌面HDR修复.cmd        # 自动探测 SteamVR 目录并安装
├── 一键卸载SteamVR桌面HDR修复.cmd        # 一键卸载，完全恢复原状
├── files/
│   ├── dxgi.dll                          # 预编译好的 x64 透明代理 DLL
│   ├── vrdashboard_input_helper.exe      # 可选：管理员窗口输入辅助进程
│   ├── steamvr_hdr_fix_diag.exe          # 只读安装与输入通道诊断工具
│   └── steamvr_hdr_fix.ini               # 配置文件模板
├── scripts/
│   ├── install_steamvr_hdr_fix.ps1       # 安装脚本源码
│   ├── uninstall_steamvr_hdr_fix.ps1     # 卸载脚本源码
│   └── build_release.ps1                 # 一键构建与发布打包脚本
└── src/                                  # 完整 C++/ASM 源码与编译脚本
    ├── version.h                         # 版本常量与启动横幅
    ├── dxgi_proxy.cpp                    # 代理主体（HDR 色调映射 + DuplicateOutput 钩子）
    ├── input_forward.cpp                 # 可选：桌面视图输入转发（客户端侧）
    ├── input_forward.h
    ├── input_helper.cpp                  # 可选：高完整性输入辅助进程（服务端）
    ├── input_helper.manifest
    ├── input_helper.rc
    ├── input_diag.cpp                    # 只读诊断工具源码
    ├── input_ipc.h                       # 两侧共用的管道协议
    ├── proxy_log.h
    ├── proxy_asm.asm
    ├── dxgi_proxy.def
    └── build.cmd
```

---

## 修复原理

SteamVR 原生桌面视图（`vrdashboard.exe` → `vrdesktop.dll`）默认调用旧版 8-bit `IDXGIOutput1::DuplicateOutput` 抓取 Windows 桌面，当显示器开启 Windows HDR 时，DWM 输出的 HDR 画面未经正确色调映射就被截取显示，导致头显内桌面过曝发白。

本补丁通过透明代理 `dxgi.dll` 拦截 `IDXGIOutput1::DuplicateOutput`：
1. 检测到当前显示器处于 Windows HDR 模式时，临时将线程切换为 `Per-Monitor DPI Aware V2`，透明升级为 `IDXGIOutput5::DuplicateOutput1` 采集 `FP16 (scRGB)` 高动态范围桌面；
2. 实时读取 Windows 设置中的 **“SDR 内容亮度”**（`DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL`）；
3. 通过内置 D3D11 全屏像素着色器完成**亮度保持型广色域压缩** → 可选 `MHC2` ICC 色彩校准 → **ITU-R BT.2390 EETF 电影级高光滚降** + 高光自然去饱和 → **8-bit 编码友好型三角抖动**，输出标准 `BGRA8_UNORM` 画面交回 SteamVR；
4. 当显示器处于普通 SDR 模式时自动直通，零额外开销。

---

## 使用方法

### 安装
1. 前往 [Releases](../../releases) 下载最新压缩包并解压。
2. 双击 **`一键安装SteamVR桌面HDR修复.cmd`**，授予管理员权限后脚本会自动定位你的 SteamVR 安装路径（支持任意 Steam 库盘符，找不到也可手动拖入文件夹）并部署 `dxgi.dll` 与 `steamvr_hdr_fix.ini`。
3. 重新启动 SteamVR，打开 SteamVR 菜单中的“桌面”视图即可看到修复后的正常色彩。

### 卸载
双击 **`一键卸载SteamVR桌面HDR修复.cmd`**，重启 SteamVR 即可彻底清理恢复原状（或手动删除 `SteamVR\bin\win64\` 下的 `dxgi.dll` 与 `steamvr_hdr_fix.ini`）。

### 验证是否生效
打开 SteamVR 桌面视图后，查看日志文件 `%TEMP%\steamvr_hdr_fix.log`，看到类似记录即表示已生效：
```text
DuplicateOutput1(FP16/10bit) succeeded on \\.\DISPLAY1!
Tone-mapping HDR frame format=10 (3840x2160) -> BGRA8_UNORM (mode=0, ICC=0)
```

---

## 参数微调与自定义 ICC 校色（支持 2 秒实时热重载）

用记事本打开 `SteamVR\bin\win64\steamvr_hdr_fix.ini`，修改保存后 **约 2 秒自动生效，无需重启 SteamVR**：

```ini
[HDR]
tone_map_mode=0
contrast=1.0
saturation=1.0
highlight_desat=0.35
enable_icc=0
icc_strength=0.6
icc_path=
```

- `tone_map_mode`：
  - `0`：**BT.2390 平衡模式（默认）**，兼顾网页白底明亮干净与 HDR 视频高光层次；
  - `1`：**BT.2390 电影/视频模式**，高光动态范围更宽，适合在 SteamVR 桌面观看 HDR 视频；
  - `2`：经典桌面模式（纯保护 SDR 白底）。
- `contrast` / `saturation` / `highlight_desat`：对比度（`0.8~1.3`）、饱和度（`0.5~1.5`）、极高光自然去饱和强度（`0.0~1.0`）。
- `enable_icc` / `icc_strength` / `icc_path`（可选）：如果你使用微软商店的 **Windows HDR Calibration** 校准并生成了 `.icc` 文件（通常位于 `C:\Windows\System32\spool\drivers\color\`），可将 `enable_icc=1` 并填入 `.icc` 路径以叠加其 `MHC2` 色彩矩阵与峰值亮度（本文件为 **UTF-16 LE** 编码，直接支持中文路径）。

---

## 可选功能：桌面视图操作管理员窗口

### 问题

Windows 的 **UIPI（用户界面特权隔离）** 规定：中完整性（普通权限）进程不能向高完整性（管理员）
窗口注入输入。SteamVR 桌面视图的输入由 `vrdesktop.dll` 通过 `USER32!SendInput` 发出，而
`vrdashboard.exe` 是普通权限进程，因此：

- 任务管理器、`以管理员身份运行的 cmd`、regedit、设备管理器等窗口 **看得见、点不动、打不了字**；
- `SendInput` 被静默丢弃，既不会报错也不会返回失败，SteamVR 日志里只会出现 `SendInput failed`。

### 解决思路

安装一个**高完整性常驻辅助进程** `vrdashboard_input_helper.exe`（计划任务，当前用户，
`RunLevel=Highest`，登录自启，**不弹 UAC**）。代理 `dxgi.dll` 在 `vrdashboard.exe` 内只改写
`vrdesktop.dll` 的 `SendInput` 导入表项：

- 目标是**普通窗口** → 原样调用系统 `SendInput`，行为与延迟和改造前完全一致；
- 目标是**管理员窗口** → 通过命名管道把这一批 `INPUT` 交给辅助进程，由它以高完整性注入。

判定依据是「前台窗口」与「光标下的窗口」的令牌完整性级别（≥ High 才转发）。一次按压
（鼠标按下 / 按键按下）开始后整条链路都会黏在高完整性通道上，避免拖拽跨窗口时 UP 事件被
UIPI 吞掉导致按键卡死；辅助进程也会在客户端断开时自动补发所有未释放的 UP 事件。

### 启用方式

运行 `一键安装SteamVR桌面HDR修复.cmd`，在最后一步询问时输入 `y`（或加参数
`-EnableAdminInput` 无人值守安装）。脚本会：

1. 把辅助进程部署到 `%ProgramFiles%\SteamVR-HDR-Fix\`（管理员可写、普通用户只读）；
2. 写入 `HKLM\SOFTWARE\SteamVRHdrFix\AllowedClientPath`（只允许该路径的 `vrdashboard.exe` 连接）；
3. 注册计划任务 `SteamVRHdrFixInputHelper` 并立即启动；
4. 在 ini 中写入 `enable_admin_input=1`。

关闭该功能只需把 ini 里的 `enable_admin_input` 改为 `0`，**约 2 秒内生效**，无需重启 SteamVR；
彻底移除请运行一键卸载脚本（会删除进程、计划任务、目录与注册表项）。

### 安全设计

这条通道本质上是「普通权限 → 管理员权限」的输入桥，因此辅助进程做了严格限制：

- 只接受**同一用户 SID、同一会话**的连接；
- 客户端镜像路径必须与安装时记录的 `AllowedClientPath` 完全一致，且该文件必须通过
  **Valve 的 Authenticode 签名校验**（防止用户可写的 Steam 库目录被替换成恶意程序后借刀提权）；
- 管道 ACL 只授予当前用户，`PIPE_REJECT_REMOTE_CLIENTS`，单实例；
- 当活动桌面不是 `Default`（锁屏 / UAC 同意界面）时**拒绝注入**；
- 客户端也会反向校验管道服务端确实是 `%ProgramFiles%` 下那个辅助进程，避免被同用户的伪造管道服务端截获键盘输入。

### 已知限制

- **UAC 同意界面（安全桌面）无法操作**——这是 Windows 的设计，任何用户态程序都做不到；
- 「以其他用户身份运行」的窗口若属于另一个用户，能否操作取决于两个账户的完整性级别；
- 该功能默认关闭，不安装辅助进程时行为与旧版**完全一致**（日志会提示 `helper not reachable`）；
- 计划任务由管理员创建，**标准用户无法手动启动它**：如果你用任务管理器强杀了
  `vrdashboard_input_helper.exe`，需要重新登录（或重新运行安装脚本）才会恢复；
- SteamVR 更新若覆盖/清空了 `bin\win64\dxgi.dll`，重跑一次安装脚本即可。

### 用户侧验收清单（真机）

自动化测试只能覆盖到「钩子 / 协议 / 注入 / 卡键兜底」这些纯代码路径，
以下 4 项需要在真实 SteamVR + 头显 + 显示器缩放 ≥150% 的环境下自查：

1. **高 DPI 命中**：桌面视图里把光标移到后台的「任务管理器」「管理员 cmd」上，
   左键、双击、拖选、右键菜单、滚轮、键盘输入都应一次命中（若整体偏移一个缩放比例，说明
   `WindowFromPoint` 的 DPI 上下文有问题，请附日志反馈）。
2. **连发不粘滞**：在管理员窗口长按某字母键 2 秒（触发系统连发）再松开，
   随后点回普通记事本，输入应正常、不出现"所有输入都被转发"的粘滞。
3. **跨窗口拖拽**：在管理员窗口标题栏按住左键拖到普通窗口区域再松手，左键应正常弹起；
   拖拽途中直接用 SteamVR 菜单关闭桌面视图，也不应卡住按键。
4. **开关与卸载**：把 `enable_admin_input` 改成 0，2 秒内管理员窗口恢复"点不动"；
   运行一键卸载后，计划任务、`%ProgramFiles%\SteamVR-HDR-Fix`、`HKLM\SOFTWARE\SteamVRHdrFix`
   与进程应全部消失。

---

## 版本

当前版本：**v1.1.1**（完整变更记录见 [CHANGELOG.md](CHANGELOG.md)）。三个二进制启动时都会在日志首部打出
`SteamVR Desktop HDR Fix 1.1.1 (component=...)` 横幅，方便确认实际运行的是哪一版。

---

## 诊断与排错

安装脚本会把只读诊断工具部署到 `%ProgramFiles%\SteamVR-HDR-Fix\steamvr_hdr_fix_diag.exe`，
并在安装末尾自动跑一次自检。遇到「点不动管理员窗口」或怀疑补丁没生效时，**不用戴头显**，
直接在终端执行：

```powershell
& "$env:ProgramFiles\SteamVR-HDR-Fix\steamvr_hdr_fix_diag.exe" --verbose
```

它会逐项检查 SteamVR 路径、代理 DLL 特征、ini 开关、HKLM 白名单、辅助进程、计划任务 XML 与两个日志的
关键事件，最后给出一行结论：

| VERDICT | 含义 | 建议操作 |
|---|---|---|
| `READY` | 全部检查通过，且日志证明已经真实注入过高完整性窗口 | 无需处理 |
| `NOT_INSTALLED` | 找不到 SteamVR，或 `bin\win64\dxgi.dll` 缺失/是第三方 DLL | 以管理员运行一键安装 |
| `DISABLED_BY_CONFIG` | HDR 代理正常，但 `[Input] enable_admin_input=0` | 改成 1，或重跑安装脚本选 y |
| `TASK_MISSING_OR_DISABLED` | 计划任务不存在或被禁用 | 重跑安装脚本选 y |
| `TASK_NOT_HIGHEST` | 计划任务不是 `HighestAvailable` | 重跑安装脚本修复任务 |
| `HELPER_MISCONFIGURED` | 辅助进程 exe 缺失，或 HKLM 白名单与当前 SteamVR 路径不一致 | 重跑安装脚本 |
| `HELPER_NOT_RUNNING` | 配置已启用但当前会话没有辅助进程 | 重新登录，或重跑安装脚本 |
| `CLIENT_REJECTED` | 辅助进程拒绝了 `vrdashboard.exe`（路径不匹配或签名校验失败） | 看 `%TEMP%\vrdashboard_input_helper.log` 并重跑安装脚本 |
| `NEVER_INJECTED` | 部署健康，但日志里还没有真实注入记录 | 打开桌面视图点一次任务管理器再看 |

退出码：`0` = READY，`1` = 有 FAIL，`2` = 仅 WARN（未启用或尚未使用）。
`--steamvr "<路径>"` 可手动指定 SteamVR 目录（根目录或 `bin\win64` 均可）。

---

## 自行从源码编译

本机安装 Visual Studio 2022/2026（含 C++ 桌面开发组件或独立 Build Tools）后，直接双击运行
`src\build.cmd` 即可从头编译，生成三个产物：

- `files\dxgi.dll` —— 透明代理（HDR 修复 + 输入转发客户端）
- `files\vrdashboard_input_helper.exe` —— 管理员窗口输入辅助进程
- `files\steamvr_hdr_fix_diag.exe` —— 只读安装与输入通道诊断工具

脚本通过 `vswhere.exe` 自动定位任意版本/版本的 MSVC 工具链，三个二进制均启用 `/guard:cf`、
静态链接 CRT（`/MT`），无需安装 VC++ 运行库。

需要一键编译并生成 Release 压缩包（含 SHA256）时：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build_release.ps1
```

产物位于 `dist\SteamVR-Desktop-HDR-Fix-v1.1.1.zip`。
