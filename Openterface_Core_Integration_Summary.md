# Openterface_Core 集成总结（改动与整体结构）

> 分支：`feature/openterface-core-integration`
> Core 源码：`third_party/Openterface_Core`（Git submodule，HTTPS，**硬依赖**）
> 相关文档：`Openterface_Core_Integration_Plan.md`（分阶段计划与进度）

---

## 1. 目标

用 Openterface_Core（C17 静态库）替换 Openterface_QT 中的硬件协议层，使所有 Openterface 前端（Mini-KVM / KVM-Go / KeyMod、未来 Web/iPad）共享同一套协议与状态机实现，同时保持现有 Qt 应用行为可回退、可验证。

---

## 2. 改造后的整体结构

```
┌──────────────────────────────────────────────────────────────────────┐
│ UI / MCP Server / Script Engine                                      │
│   KeyboardManager / MouseManager   Scripts(KeyboardMouse/Executor)   │
└───────────────┬──────────────────────────────────────────────────────┘
                │ 包体（无 checksum）
        ┌───────▼────────┐
        │  InputAdapter  │  target/InputAdapter
        │ (Core input.h) │  op_input_build_keyboard / mouse_rel / mouse_abs
        └───────┬────────┘  op_input_build_media / apple_fn / macro_parse
                │
┌───────────────▼──────────────────────────────────────────────────────┐
│ SerialPortManager（生命周期/线程/队列/限速/统计/热插拔）             │
│   SerialCommandCoordinator                                           │
│     · checksum        → ProtocolAdapter（Core op_ch9329_checksum）  │
│     · executeCommand  → setWriteDelegate（有 delegate 走 transport） │
└───────────────┬──────────────────────────────────────────────────────┘
                │ op_transport_write（唯一字节出口）
┌───────────────▼──────────────────────────────────────────────────────┐
│ Core transport（op_transport_t，op_native_transport_init_serial）    │
│   └─ serial backend（core/qt_serial_context）                        │
│        └─ SerialIoBridge（core/serial_io_bridge, ISerialIo）          │
│             └─ SerialPortManager（ISerialEndpoint，唯一 QSerialPort） │
└──────────────────────────────────────────────────────────────────────┘

接收：QSerialPort::readyRead → SerialPortManager::readData（原有解析链路）
      → SerialProtocol::parsePacket → ProtocolAdapter → Core op_ch9329_parse_packet
      → 同时喂 Core 接收缓冲（16KB 上限，供后续消费者）

┌──────────────────────────────────────────────────────────────────────┐
│ 视频芯片 HID                                                         │
│  VideoHid（轮询/固件/EEPROM 等保留旧实现）                          │
│    usbXdataRead4Byte / usbXdataWrite4Byte                            │
│      ├─ OPF_CORE_CHIP_IO=1（默认）→ ChipRegisterAdapter              │
│      │     Core HID session（core/qt_hid_context）+                   │
│      │     op_video_chip_controller_{detect,read,write}               │
│      └─ 失败/关闭 → 旧 chip 实现（MS2130S/2109S/2109）               │
│  芯片识别：ChipDetector → ChipControllerAdapter（Core 优先，保留      │
│            345F:0001 recovery 与 Linux sysfs 回退）                  │
└──────────────────────────────────────────────────────────────────────┘

┌──────────────────────────────────────────────────────────────────────┐
│ 连接健康监控                                                         │
│  ConnectionWatchdog                                                  │
│    ├─ OPF_CORE_WATCHDOG=1 → CoreWatchdogBridge → op_watchdog_*       │
│    │     （状态/阈值/退避归 Core；真实恢复仍由 performRecovery 执行）│
│    └─ 默认 → 旧实现（尚未切换）                                      │
└──────────────────────────────────────────────────────────────────────┘
```

---

## 3. 模块对照（原实现 → Core → 适配层）

| 原实现 | Core API | 适配层/入口 | 状态 |
|---|---|---|---|
| `target/KeyboardManager` / `MouseManager` 包构建 | `op_input_build_keyboard/mouse_rel/mouse_abs/media/apple_fn` | `target/InputAdapter` | ✅ 默认走 Core |
| `scripts/KeyboardMouse` 拼包（含双 checksum 历史问题） | 同上 | `scripts/KeyboardMousePackets.h`（`km_packets::*`） | ✅ 修复并走 Core |
| `serial/ch9329.h` 常量 + 手工 checksum | `op_ch9329_checksum` / `op_input_checksum` | `serial/ProtocolAdapter` | ✅ |
| `serial/protocol/SerialProtocol::parsePacket` | `op_ch9329_parse_packet`（保留 legacy 容错语义） | `serial/ProtocolAdapter` | ✅ |
| USB Host/Target 切换命令 | `op_ch9329_build_usb_switch_packet` | `ProtocolAdapter::usbSwitchBody` | ✅ |
| 串口字节读写 | `op_native_transport_init_serial` + `op_transport_write/read` | `core/serial_io_bridge` + `SerialPortManager::ISerialEndpoint` | ✅ 默认走 Core |
| 视频芯片识别 | `op_video_chip_detect_from_device` | `video/ChipControllerAdapter`（Core 优先 + 平台回退） | ✅ |
| 视频芯片寄存器表 | `op_video_chip_get_register_set` | `video/ChipControllerAdapter` | ✅ |
| 视频芯片寄存器读写（HID） | `op_video_chip_controller_read/write_register` | `video/ChipRegisterAdapter` | ✅ `OPF_CORE_CHIP_IO` 默认开 |
| 连接 Watchdog 状态机 | `op_watchdog_*` | `serial/watchdog/CoreWatchdogBridge` | 🚧 `OPF_CORE_WATCHDOG` 可选，待 A/B |
| 固件/EEPROM/EDID 读写 | —（Core 未覆盖） | 保留 `video/videohid*` / `video/firmware` | 保留旧实现 |

---

## 4. 分阶段改动清单

### Phase 1–2：构建与平台后端
- 新增 submodule `third_party/Openterface_Core`；CMake 现为**硬依赖**（缺失即 `FATAL_ERROR`）
- 平台后端：`core/qt_platform_backend`（HID/Serial vtable + I/O 工厂注入点）、`core/qt_hid_context`、`core/qt_serial_context`
- 两条启动路径（GUI / headless MCP）都会注册后端与串口桥

### Phase 3–4：输入与协议
- `target/InputAdapter`：键盘/鼠标/媒体/AppleFn 包体（**不含 checksum**）、HID 查表、Macro 解析
- `serial/ProtocolAdapter`：checksum、包构建/校验、`parsePacket`（严格裁剪 + 保留“checksum 错仍可用/尾字节忽略”容错）、USB switch 构建与响应解析
- 包体约定：**发送层只加一次 checksum**（历史双 checksum 已修复）

### Phase 5：串口传输接管
- `core/serial_endpoint.h` + `core/serial_io_bridge`：Core transport 复用 SerialPortManager 的唯一 QSerialPort（**绝不二次开端口**）
- `SerialPortManager`：`ISerialEndpoint` 实现（worker 线程原样写、跨线程排队、`readData` 喂接收缓冲）
- `sendAsyncCommand` → `ensureCoreTransportReady()` → `op_transport_write`
- 热插拔保护：重连成功时释放并重绑 transport；RTS 恢复前检查端口存活；target 状态超时兜底改为默认关闭（`OPF_TARGET_STALE_FALLBACK=1` 才启用）

### Phase 6：视频芯片
- `video/ChipControllerAdapter`：Core 优先识别 + 保留 345F:0001 recovery / Linux sysfs 回退；寄存器地址表走 Core
- `video/ChipRegisterAdapter`：Core HID session + `op_video_chip_controller_*`
- 接入点：`VideoHid::usbXdataRead4Byte/write4Byte`（`OPF_CORE_CHIP_IO`，**默认开启**，失败回退旧路径）
- Windows HID 后端修复：`GENERIC_READ` + `FILE_FLAG_OVERLAPPED`（与旧传输一致）、HidD 错误日志、连续 3 次失败停用 Core 路径（此前失败即重开导致风暴）

### Phase 7：Watchdog
- `serial/watchdog/CoreWatchdogBridge`：Core `op_watchdog_*`（tick 驱动、无线程、空 transport）
- `ConnectionWatchdog`：`OPF_CORE_WATCHDOG=1` 时由 Bridge 驱动，保留原有信号与 `IRecoveryHandler` 恢复动作；默认仍为旧实现
- `syncState()` 补齐 Core “恢复耗尽→DISCONNECTED 不回调”的缺口

### Phase 8：清理
- 删除 legacy `#else` 分支：KeyboardManager / MouseManager（含 AutoMove）/ scripts / SerialProtocol / SerialCommandCoordinator / SerialPortManager（USB switch）/ ChipDetector 重复平台函数
- 删除死常量：`MOUSE_ABS/REL_ACTION_PREFIX`、`CMD_SWITCH_USB_TO_HOST/TARGET`、`CMD_CHECK_USB_STATUS`
- 诊断工具压力鼠标、AutoMove 改走 `InputAdapter`
- 全部构建工作流 checkout `submodules: recursive`（Arch tarball 含 Core）

---

## 5. 运行时开关与默认值

| 开关 | 默认 | 作用 |
|---|---|---|
| `USE_OPENTERFACE_CORE` | 编译期恒定义 | Core 已是硬依赖，无关闭选项 |
| `OPENTERFACE_CORE_TRANSPORT` | 开 | `=0` 回退旧直写（诊断用） |
| `OPF_CORE_CHIP_IO` | **开** | `=0` 回退旧芯片寄存器 I/O |
| `OPF_CORE_WATCHDOG` | 关 | `=1` 启用 Core watchdog 状态机（待 A/B） |
| `OPF_TARGET_STALE_FALLBACK` | 关 | `=1` 启用“GET_INFO 9s 无响应→target 断开”兜底 |
| `OPF_TEST_PORT` / `OPF_TEST_BAUD` / `OPF_EXPECT_TARGET` | — | 真机测试工具参数（`tst_target_status_live`） |

日志关键字：
- `Core serial transport attached/released/unavailable`
- `Core chip I/O enabled` / `Core chip read|write failed ... falling back` / `Disabling Core chip I/O...`
- `Core watchdog state machine enabled` / `degraded after N errors` / `recovering` / `recovery succeeded/exhausted`

---

## 6. 行为变化与兼容性说明

1. **checksum 只加一次**：所有包体（输入/脚本）不再自带 checksum，由 `SerialCommandCoordinator` 统一追加；脚本引擎历史双 checksum 已修复
2. **Core HID 句柄**：`GENERIC_READ + OVERLAPPED`（与旧传输一致），避免 HID 类驱动独占写通道
3. **失败策略**：芯片 Core I/O 连续失败 3 次后停用至下次芯片重检测，不再每次失败重开会话
4. **热插拔**：transport 重连重绑；RTS 复位仅在端口存活时执行；避免与重枚举冲突
5. **target 状态**：根因在固件（`USBFS_Connect` 仅 bus reset 清零），已产出固件补丁 v2（`MIS_ST.SOF_PRES` 总线活跃度判定），位于 `E:\work\Openterface_KM\docs\patches\target-usb-connect-state.patch`
6. **USB switch 0x17**：KeyMod 系列固件中 0x17 是 SD switch，0x97 无响应属预期；不影响 Mini-KVM/KVM-Go 旧协议
7. **无 Core 的源码 tarball 不再支持**：打包必须包含 submodule（CI 已覆盖）

---

## 7. 测试体系

| 测试目标 | 用例数 | 覆盖 |
|---|---|---|
| `core_link` | 9 | Core 链接、版本、HID 查表、profile |
| `platform_backend` | 22 | HID/Serial vtable 生命周期与错误语义（mock） |
| `input_adapter` | 28 | 键盘/鼠标/媒体 golden 字节、HID 查表、Macro |
| `protocol_adapter` | 23 | checksum、包构建/解析容错、USB switch、legacy 等价 |
| `serial_transport` | 14 | Core transport ↔ Bridge ↔ Stub 端点，单端口保证 |
| `script_packets` | 8 | 脚本包体（无 checksum、golden） |
| `chip_controller` | 12 | 芯片检测（Core+平台回退）、寄存器表 |
| `chip_register` | 9 | Core HID session 寄存器读写协议（mock） |
| `core_watchdog` | 8 | Core 状态机阈值/退避/恢复探测/断开 |
| 原有 4 个 | — | EDID/DeviceInfo/UI 布局/宽高比（Core 未覆盖） |

- 真机工具：`tst_target_status_live`（未注册 ctest，需独占端口）
- 全量：`ctest --test-dir build/Debug` → 13/13
- CI：Linux（build-shared + Arch 打包）与 Windows Installer 全绿；所有构建工作流已 checkout submodules

---

## 8. 新增/关键文件索引

```
third_party/Openterface_Core/           # 子模块（硬依赖）

core/
├── qt_platform_backend.{h,cpp}         # HID/Serial vtable + 注册
├── qt_hid_context.{h,cpp}              # HID 后端（含 Windows/Linux 平台 I/O）
├── qt_serial_context.{h,cpp}           # 串口后端（QSerialPort）
├── serial_endpoint.h                   # ISerialEndpoint（不开关端口）
└── serial_io_bridge.{h,cpp}            # Core transport ↔ SerialPortManager

target/
├── InputAdapter.{h,cpp}                # Core input 封装（包体无 checksum）

serial/
├── ProtocolAdapter.{h,cpp}             # Core CH9329 封装
└── watchdog/CoreWatchdogBridge.{h,cpp} # Core watchdog 桥

video/
├── ChipControllerAdapter.{h,cpp}       # 芯片识别 + 寄存器表
└── ChipRegisterAdapter.{h,cpp}         # Core HID session 寄存器读写

scripts/KeyboardMousePackets.h          # 脚本包体构建（km_packets）

tests/core_integration/                 # 9 个 Core 测试 + mock/ + 真机工具
```

---

## 9. 遗留事项

1. **Phase 7 A/B**：`OPF_CORE_WATCHDOG=1` 真机验证拔插恢复/长稳；通过后默认开启并删除旧 Watchdog 实现
2. 清理残留 `#ifdef USE_OPENTERFACE_CORE` 包装（宏已恒定义）
3. README / 架构文档补充 Core 层说明
4. 固件侧建议：target VBUS 感知（最可靠）以彻底解决 target 拔插判定

---

## 10. 变更记录

| 日期 | 内容 |
|---|---|
| 2026-12-01 | Phase 1–4 完成；串口传输可行性验证 |
| 2026-12-01 | Phase 5 Step 1–3 接线；修复 transport 写失败不回退、writeBytes 自锁风险 |
| 2026-12-02 | P0（target 拔插）根因定位；固件补丁 v1→v2（SOF 判定） |
| 2026-12-03 | Phase 6 检测/寄存器表/HID I/O 适配；CI 两平台启用并全绿 |
| 2026-12-07 | 热插拔修复；Phase 7 Watchdog（开关）；Core HID 后端修复（真机 0 失败）；Phase 8 第一批 + 删除批次 |
