# 更新日志

本项目的变更记录遵循 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/) 规范，版本号遵循语义化版本。

## [2.0.3] - 2026-12-07

### 修复
- **点击管理员窗口仍会被弹回窗口切换器**（2.0.1 与 2.0.2 的诊断方向是错的）。
  触发者不是 `Win+Tab`：SteamVR 桌面视图会先用 `OpenProcess(PROCESS_QUERY_INFORMATION)`
  探测前台窗口所属的进程，据此判断能否与它交互。中等完整性进程对高完整性目标调用该 API
  会被系统以 `ERROR_ACCESS_DENIED` 拒绝，SteamVR 随后在 `vrdashboard.txt` 中记录
  `Will not cache name for PID: <pid>, reason: 5` 与
  `Unable to interact with foreground window. Displaying window switcher.`，并显示它自己的
  窗口切换器（外观接近任务视图，但并非 Windows 的 Win+Tab）。

  现在代理会 hook 桌面视图进程内的 `OpenProcess`：仅当请求是纯查询掩码、且系统返回
  `ERROR_ACCESS_DENIED` 时，改用 `PROCESS_QUERY_LIMITED_INFORMATION` 重试。该权限对高完整性
  目标是被授予的，且足以完成桌面视图所需的全部查询（`QueryFullProcessImageName`、
  `GetModuleFileNameEx`、`OpenProcessToken` + `GetTokenInformation` 均已实测通过）。
  带写权限的请求（`PROCESS_VM_WRITE`、`PROCESS_DUP_HANDLE` 等）永不降级，仍然失败；
  仅在输入桥可用（`enable_admin_input=1` 且辅助进程已握手）时才生效，否则保留 SteamVR
  原有的切换器兜底。

### 移除
- 删除 2.0.1 引入的 `Win+Tab` 识别/吞掉逻辑与 2.0.2 的键盘批次采样：桌面视图从不通过
  `SendInput` 发送该组合键，日志中也从未出现过任何键盘批次。

## [2.0.2] - 2026-12-07

> 本版无效，真实原因见 [2.0.3]。以下内容仅作历史记录。

### 修复
- **2.0.1 的任务视图抑制未生效**：原实现只按虚拟键码（`wVk`）识别 `Win+Tab`，而桌面视图
  也可能用扫描码发送（置 `KEYEVENTF_SCANCODE` 时 `wVk` 为 0）。现在统一做归一化，
  虚拟键码与扫描码两种形式都能识别。

### 诊断
- 新增有界采样：拦截到「仅扫描码」或「含 Win/Tab 键」的键盘批次时，把前 16 条
  （`batch n=… | vk=… sc=… f=…`）写入代理日志，用于确认真实的触发形式。
  普通打字不会占用这些名额。

## [2.0.1] - 2026-12-07

> 本版无效，真实原因见 [2.0.3]。以下内容仅作历史记录。

### 修复
- **点击管理员窗口会被弹回任务视图**。SteamVR 1.21 起增加了一条兜底逻辑：桌面视图中
  若有「SteamVR 无法交互的窗口」获得输入焦点，它会主动合成一次 `Win+Tab` 弹出任务视图，
  把激光鼠标的控制权交还用户（官方更新说明：*Display Task View if a non-interactable
  window gains input focus in Desktop View*）。该判断基于窗口完整性级别，与本程序的输入
  转发无关，因此在启用了「桌面视图操作管理员窗口」后依然会触发，等于把用户刚点开的窗口
  又踢出去。
  现在当 `enable_admin_input=1` 时，代理会识别并吞掉这一组合（合成 `Win+Tab`），因为窗口
  此时已经可以正常交互，兜底已无意义。物理键盘的 `Win+Tab` 不经过 `SendInput`，不受影响；
  其他合成组合键（如「显示桌面」按钮的 `Win+D`）原样放行，并在日志中留一条记录，便于
  定位不同的触发形式。

## [2.0.0] - 2026-12-07

本版把项目从「一堆 PowerShell 脚本 + 手工复制 DLL」改造为标准 Windows 桌面程序，并更名为
**SteamVR Desktop Enhance**（原 SteamVR Desktop HDR Fix）。

### 新增
- **标准安装/卸载程序**（Inno Setup）：写入「应用和功能」、自动定位 SteamVR、按功能勾选安装，
  卸载时精确还原（含第三方 `dxgi.dll` 的 `.orig.bak` 备份还原）。
- **安装向导提供功能简介页**：逐条说明三个组件的作用与系统影响，并支持中英文界面
  （随系统语言自动选择，可手动切换）。
- **三项功能改为独立复选框**：HDR 色彩修复、管理员窗口输入、UAC 抑制可任意组合；未勾选
  管理员窗口输入时自动注销计划任务并结束辅助进程，未勾选 UAC 抑制时不注册服务。
- **可选「SteamVR 运行期间临时抑制 UAC 提权提示」**：新增 `sde_service.exe` 后台服务
  （`SteamVRDesktopEnhance`，LocalSystem，延迟自动启动）。检测到 SteamVR 启动时把
  `ConsentPromptBehaviorAdmin` 压到 `0`，SteamVR 退出后**还原为进入前的原值**（原值连同
  「是否存在该值」一起持久化在 `HKLM\SOFTWARE\SteamVRDesktopEnhance`，服务崩溃后重启也会补还原）。
  只改这一项，绝不触碰 `EnableLUA`（不需要重启，也不会关闭 UAC 本身）。
- 服务附带 `selftest`（申请→核对→还原）与 `once`（一次性诊断）两个子命令。

### 改进
- 全部组件统一改名：安装目录 `%ProgramFiles%\SteamVR Desktop Enhance`，服务
  `SteamVRDesktopEnhance`，计划任务 `SteamVRDesktopEnhanceInput`，配置
  `steamvr_desktop_enhance.ini`，日志 `steamvr_desktop_enhance.log`。
- 安装程序自带从 1.x 的迁移：清理旧计划任务 `SteamVRHdrFixInputHelper`、
  `%ProgramFiles%\SteamVR-HDR-Fix\` 与 `HKLM\SOFTWARE\SteamVRHdrFix`。
- 开始菜单只保留「卸载」一项：诊断工具是命令行排错程序，不再创建快捷方式
  （升级时自动清理旧版留下的那个）。

### 修复
- **安装程序弹出「无法自动关闭所有应用程序」并卡住**：Inno 默认会自己扫描被占用的文件，
  但它关不掉我们的服务、输入辅助进程和正在运行的 SteamVR，只能弹「重试 / 忽略 / 取消」。
  现在关闭该检测（`CloseApplications=no`），改由 `PrepareToInstall` 在拷贝前精确停服务、
  结束辅助进程；若 `dxgi.dll` 仍被 SteamVR 主进程锁定，会询问是否自动关闭 SteamVR
  （静默安装则直接关闭），彻底不再出现该对话框。卸载路径同样处理。
- **升级时服务二进制被锁、覆盖静默失败**：`[Run]` 之前先 `sc stop` 并结束残留进程，
  保证新版本真正落盘（此前升级后仍在跑旧服务）。
- PowerShell 脚本统一带 UTF-8 BOM：PowerShell 5.1 读取无 BOM 的 UTF-8 脚本会按 ANSI
  解码，中文字符串被撕碎后报「字符串缺少终止符」，导致计划任务注册静默失败。

## [1.1.2] - 2026-12-07

### 修复
- **桌面视图仍然无法操作管理员窗口：钩子打在了错误的模块上**。此前把 `SendInput` 的 IAT 钩子写死在 `vrdesktop.dll`。SteamVR 实际有两个可互换的桌面视图模块——`vrdesktop.dll` 与 `vrdesktop_graphics_capture.dll`（拆分捕获路径时使用），两者都导入 `USER32!SendInput`、都含 `SendInput failed` 字符串。本机加载的是后者，于是钩子从未安装：日志里管道连上了、helper 验签通过、HDR 也生效，唯独没有任何拦截记录。
  现在改为枚举进程内全部模块，凡导入 `USER32!SendInput` 的模块一律打钩，并在日志里点名（`SendInput IAT hooked in N module(s): <模块名>`）；之后加载的模块由 `LdrRegisterDllNotification` 补齐。
- **钩子静默失败**。原先 `GetModuleHandleW("vrdesktop.dll")` 返回空时一行日志都不写，故障表现是“一切看起来正常但完全不生效”。现在若 6 秒内没有任何模块被钩住，会明确记录一条等待桌面视图模块加载的提示。

### 改进
- 诊断工具同时识别新旧两种钩子日志关键字，避免升级后误判为未安装。

## [1.1.1] - 2026-12-07

### 修复
- **安装脚本在没有对应盘符的机器上直接崩溃**：`Find-SteamVRBinDir` 会盲扫 `C:`~`G:`，而 `$ErrorActionPreference='Stop'` 下 `Join-Path` 遇到不存在的驱动器（例如没有 F 盘的机器）会抛终止错误，导致安装卡在「定位 SteamVR 目录」这一步并整体失败。改为纯字符串拼接（`Join-ChildPath`）并只探测真实存在的盘符；卸载脚本中的同一份复制粘贴代码一并修复。
- **诊断工具把正常运行的计划任务误判为「已禁用」**：Task Scheduler 的 `<Settings><Enabled>` 默认值就是 `true`，而 `Register-ScheduledTask` 生成的 XML 通常根本不写该节点。原实现要求显式出现 `<Enabled>true</Enabled>` 才算启用，于是任务明明在运行也会报 `TASK_MISSING_OR_DISABLED`。改为「仅在 `<Settings>` 段内显式出现 `false` 时判定为禁用」，触发器自身的 `<Enabled>` 不再参与判定。
- **诊断结论会被历史日志污染**：代理日志跨进程、跨版本追加，上一版构建残留的 `IAT SendInput patched` / `connected to helper` 会让新会话的检查误报为正常。现在只统计最近一次 `Input forward: initialized` 之后的日志内容。

### 改进
- 代理日志增加 1 MB 上限（`_chsize_s` 原地轮转），长期使用不会无限增长。
- `scripts/build_release.ps1` 的版本号改为从 `src/version.h` 解析，避免打包文件名与二进制实际版本漂移。

## [1.1.0] - 2026-12-06

### 新增
- **可选「桌面视图可操作管理员窗口」功能**：
  - 新增高完整性常驻输入辅助进程 `vrdashboard_input_helper.exe`（由计划任务 `SteamVRHdrFixInputHelper` 以当前交互用户 `RunLevel=Highest` 登录自启，不弹 UAC），并固定部署在受管理员 ACL 保护的 `%ProgramFiles%\SteamVR-HDR-Fix\` 目录。
  - 新增客户端输入转发模块（`src/input_forward.cpp`）：仅在 `vrdashboard.exe` 内通过 `LdrRegisterDllNotification` 对 `vrdesktop.dll` 的 `USER32!SendInput` IAT 槽位做幂等钩子；仅当前台窗口或光标目标窗口属于高完整性/受保护进程（或当前存在未抬起的粘滞按压态）时，才通过消息模式命名管道异步转发给辅助进程；普通窗口与游戏 100% 走原版 `SendInput`。
  - 多重安全加固与防卡键：客户端路径写死在只读 `HKLM\SOFTWARE\SteamVRHdrFix\AllowedClientPath`、Valve Authenticode 签名校验、同用户 SID / 同会话检验、服务端双向验证、拒绝非 `Default` 安全桌面、拖拽跨窗口按压粘滞及断线/卸载自动补发 `UP` 事件。
- **只读诊断工具 `steamvr_hdr_fix_diag.exe`**：无需佩戴头显即可一键检查 SteamVR 路径、代理 DLL 特征、INI 开关、HKLM 白名单、辅助进程运行态、计划任务 XML 与日志关键字，并输出明确的 `VERDICT` 与下一步建议。
- **独立发布打包脚本 `scripts/build_release.ps1`**：自动构建并生成 `dist\SteamVR-Desktop-HDR-Fix-v1.1.0.zip` 与 SHA256。
- **统一版本横幅**：新增 `src/version.h`，`dxgi.dll`、`vrdashboard_input_helper.exe` 与 `steamvr_hdr_fix_diag.exe` 启动时统一输出 `1.1.0` 版本信息。

### 改进
- `src/build.cmd` 改用 `vswhere.exe` 自动探测 MSVC 工具链（兼容 Visual Studio 2022/2026 及独立 Build Tools），全二进制启用 `/guard:cf`（Control Flow Guard）与静态 CRT（`/MT`）。
- `scripts/install_steamvr_hdr_fix.ps1` 支持 `-EnableAdminInput` / `-DisableAdminInput` 无人值守参数，使用交互桌面用户身份注册计划任务，并在安装结束前自动运行一次诊断工具。
- `scripts/uninstall_steamvr_hdr_fix.ps1` 优先无条件清理计划任务、辅助进程、`%ProgramFiles%\SteamVR-HDR-Fix\` 与 `HKLM\SOFTWARE\SteamVRHdrFix`，不再因找不到 SteamVR 目录而残留提权组件。

## [1.0.0] - 2026-12-05

### 新增
- 首发发布轻量级 x64 透明代理 `dxgi.dll`（仅在 `vrdashboard.exe` / `DesktopPlus.exe` 内激活，对其余进程 100% 透传系统 `C:\Windows\System32\dxgi.dll`）。
- 自动将 HDR 显示器上的 `IDXGIOutput1::DuplicateOutput` 升级为 `IDXGIOutput5::DuplicateOutput1`（FP16 scRGB / 10-bit），实时读取 Windows SDR 内容亮度，执行亮度保持型广色域压缩 + ITU-R BT.2390 EETF 色调映射 + 可选 Windows HDR Calibration `.icc`（`MHC2`）校色矩阵 + 8-bit 三角抖动。
- 支持 `steamvr_hdr_fix.ini`（UTF-16 LE）~1.5 秒实时热重载及一键安装 / 卸载脚本。
