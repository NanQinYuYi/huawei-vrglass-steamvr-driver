# vrglass — HUAWEI VR Glass CV10 的 SteamVR 驱动

一个自定义的 SteamVR 驱动，用于 HUAWEI VR Glass CV10：直接调用华为 `Hmd.dll` 提供显示与畸变，通过华为 6DoF 模块提供 6DoF，并把手柄 HID 映射为 SteamVR 控制器。

不依赖 NOLO / NoloClientLib / HwVRGlassLite / 华为 PCVR Assistant 的驱动代理。

## 特性

- **显示**：DirectMode，3200×1600 面板（单眼 1600×1600），90Hz；自建 D3D11 交换链，直接呈现到眼镜面板
- **畸变**：与官方驱动一致的 FTheta 多项式（系数来自 `Hmd.dll`）
- **投影**：±1.0
- **追踪**：6DoF（华为 6DoF 模块 / `VR6DOF.dll`）或 3DoF（`Hmd.dll` 的 IMU 互补滤波，位置固定在眼高）
- **控制器**：`VID_12D1&PID_3A09&MI_02` HID → 虚拟 Oculus Touch 左右手（扳机、握持、A/B/X/Y、摇杆、菜单、摇杆按下）
- **触觉**：标准 `/output/haptic` → 64 字节 HID 输出报告（report ID 2）；可选过滤 SteamVR UI 悬停触觉
- **手柄模型**：华为 VR Glass 官方手柄渲染模型 `huawei_controller_left/right`
- **界面**：`vrglass-ui.exe`——显示模式（桌面投影占位 / SteamVR）、3DoF/6DoF、眼高、触觉过滤、启动/停止/重启 SteamVR

## 目录结构

```
src/vrglass-driver/
  driver/              # 驱动
    src/vrglass_driver.cpp
    resources/         # 输入配置、渲染模型等
    build_msvc.bat
    bin/win64/         # 构建产物 + 华为运行库（不随仓库分发）
  ui/                  # 控制面板（vrglass_ui.cpp, build_ui.bat）
  openvr*.h            # OpenVR 头文件
  simplehmd-build/     # SteamVR 示例驱动（构建版，参考）
  simplehmd-ref/       # SteamVR 示例驱动（参考源码）
archive/scripts/       # 开发过程的研究/取证脚本（归档，不参与构建）
```

## 依赖

- Windows 10/11 x64
- SteamVR
- MSVC 2022（Build Tools）
- HUAWEI VR Glass CV10 + 华为 6DoF 套件（`VID_12D1&PID_3A09`，MI_02 为手柄 HID）
- 华为运行库（**不随仓库分发**，需从官方软件目录取得并放入 `driver/bin/win64/`）：
  `Hmd.dll`、`VR6DOF.dll`、`arvr_slam.dll`、`Ceres.dll`、`opencv_world452.dll`、`ControllerStatus.dll`、`HandlerDLL.dll`、`HiORBLib.dll`、`vrglass-handler.xml`、`vrglass-handler-default.xml`
- 渲染模型 `huawei_controller_left/right` 需放入 `SteamVR/resources/rendermodels/`
- 6DoF SLAM 资源（**不随仓库分发**，`VR6DOF` 通过注册表 `HKCU\Software\HuaweiPCVRAssistant\RegisterPath`
  定位）：把官方助手的 `steamVRDriver` 文件夹复制到 `driver\resources\`（驱动启动时会自动把
  `RegisterPath` 指到 `driver\resources`，其中需有 `steamVRDriver\huaweiVR\bin\win64\vrglass-handler-default.xml`
  与 `data\map\*.bin`）；或安装官方助手，驱动会复用它的目录。

## 编译

```bat
src\vrglass-driver\driver\build_msvc.bat
src\vrglass-driver\ui\build_ui.bat
```

产出 `driver\bin\win64\driver_vrglass.dll` 和 `ui\vrglass-ui.exe`。编译驱动前请先退出 SteamVR（否则 DLL 被占用，LNK1104）。

## 安装

1. 把华为运行库放入 `src\vrglass-driver\driver\bin\win64\`；
2. 注册驱动：
   ```bat
   "<SteamVR>\bin\win64\vrpathreg.exe" adddriver "<repo>\src\vrglass-driver\driver"
   ```
3. 启动 SteamVR，或运行 `ui\vrglass-ui.exe`。

## 配置（`driver/bin/win64/vrglass.ini`）

| 键 | 说明 |
|---|---|
| `eye_height` | 眼高（米，默认 1.10）；3DoF 位置 / 6DoF 基准高度；F10/F11 可调 |
| `controller_type` | `oculus_touch` 或 `vive_controller` |
| `pose_mode` | `6dof`（默认）或 `3dof` |
| `haptic_hover` | `0` 过滤 SteamVR 界面悬停触觉（默认）；`1` 还原 |
| `hid_test` | 调试用：键盘模拟 HID 按键 |

修改后重启 SteamVR 生效；控制面板会自动写入。

## 操作

- **手柄**：扳机、握持、ABXY/XY、摇杆、菜单、摇杆按下
- **归中**：XInput 手柄 Y 长按（>800ms）或 F9
- **眼高**：F10 / F11 并写入 ini
- **控制面板**：显示模式（`直接投影桌面` 为占位，未实现）、追踪模式 3DoF/6DoF、设置、开始/停止/重启 SteamVR、状态栏

## 已知限制

- 直接投影桌面模式尚未实现（界面中灰显占位）；
- 6DoF 依赖华为 6DoF 套件与 `VR6DOF.dll`；
- `vrglass-ui.exe` 默认从 `HKCU\Software\Valve\Steam` 的 `SteamPath` 找 SteamVR，找不到时回退到本地路径，可按需修改源码。

## 声明

- OpenVR 头文件来自 Valve 的 OpenVR SDK。
- 华为 `Hmd.dll` / `VR6DOF` 运行库及华为手柄渲染模型版权归华为所有，本仓库不包含这些文件。
