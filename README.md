# SteamVR 桌面视图 HDR 颜色修复工具

本工具用于修复电脑开启 **Windows HDR** 后，在 **SteamVR 菜单中打开原生“桌面”视图** 时画面严重过曝、发白、泛灰或色彩失真的问题（兼容任意品牌 VR 头显与 NVIDIA / AMD / Intel 显卡）。

- **不修改 SteamVR 任何原版文件**：仅在 `SteamVR\bin\win64\` 下放置轻量级 x64 透明代理 `dxgi.dll`。
- **零游戏干扰 / 不碰反作弊**：仅对 **`vrdashboard.exe`**（SteamVR 桌面视图，及可选的 `DesktopPlus.exe`）激活；同目录下的 `vrcompositor.exe`、`vrserver.exe`、`vrmonitor.exe` 与所有 VR 游戏 100% 透传系统原版 `C:\Windows\System32\dxgi.dll`。
- **专业画质管线**：亮度保持型广色域平滑压缩（Rec.2020/P3 → sRGB）+ **ITU-R BT.2390 EETF** 色调映射 + 8-bit 静态三角抖动，同时支持可选加载 Windows HDR Calibration（`.icc` / `MHC2`）校色文件。
- **2 秒实时热重载**：修改 `steamvr_hdr_fix.ini` 保存后约 2 秒内实时刷新画面，无需重启 SteamVR。
- **完全开源**：附带完整未混淆 C++/ASM 源码与一键编译脚本。

---

## 目录结构

```text
SteamVR-桌面HDR修复/
├── README.md                             # 本说明文档
├── LICENSE                               # MIT 开源许可证
├── 一键安装SteamVR桌面HDR修复.cmd        # 自动探测 SteamVR 目录并安装
├── 一键卸载SteamVR桌面HDR修复.cmd        # 一键卸载，完全恢复原状
├── files/
│   ├── dxgi.dll                          # 预编译好的 x64 透明代理 DLL
│   └── steamvr_hdr_fix.ini               # 配置文件模板
├── scripts/
│   ├── install_steamvr_hdr_fix.ps1       # 安装脚本源码
│   └── uninstall_steamvr_hdr_fix.ps1     # 卸载脚本源码
└── src/                                  # 完整 C++/ASM 源码与编译脚本
    ├── dxgi_proxy.cpp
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

## 自行从源码编译

本机安装 Visual Studio 2022（含 C++ 桌面开发组件或 Build Tools）后，直接双击运行 `src\build.cmd` 即可在本地从头编译生成 `files\dxgi.dll`。
