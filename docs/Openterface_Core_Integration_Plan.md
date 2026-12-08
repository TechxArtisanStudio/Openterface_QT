# Openterface_Core 集成计划（v2）

> 更新日期：2026-12-01
> 分支：`feature/openterface-core-integration`（**未 push、未 commit**，等用户确认）
> Core 子模块：`third_party/Openterface_Core`
> 目标：用 Openterface_Core（C17 静态库）逐步替换 Openterface_QT 的硬件协议核心，全程可回退。

---

## 1. 当前状态总览

| Phase | 内容 | 状态 | 备注 |
|------|------|------|------|
| 1 | Git submodule + CMake 集成 | ✅ 完成 | `USE_OPENTERFACE_CORE` 开关 |
| 2 | Platform Backend 桥接（HID/Serial vtable） | ✅ 完成 | 含 mock 工厂注入点 |
| 3 | Input 层替换 | ✅ 完成 | 键盘/鼠标/媒体包体走 Core，legacy 回退保留 |
| 4 | Protocol 层替换（CH9329） | ✅ 完成 | checksum/包构建/解析/USB switch |
| 5 | 串口传输层接管 | 🚧 **Step 1–3 已接线；P0 已闭环；Step 4 主要项完成** | 见 §3/§4 |

> 全局状态（2026-12-01）：诊断工具 Target Plug & Play 已由用户在其修复后的固件上实测通过，P0 关闭。下一步按优先级推进 Phase 5 Step 4 或 Phase 6。
| 6 | Video Chip 检测替换 | ✅ 完成（检测/寄存器表/HID I/O 适配+开关接线；真机回归通过；`OPF_CORE_CHIP_IO=1` A/B 可选） | 见 §5 |
| 7 | Watchdog 替换 | 🚧 已实现（`OPF_CORE_WATCHDOG=1` 开关，默认旧实现）；待真机 A/B | 见 §6 |
| 8 | 清理与文档 | 🚧 第一批完成（全构建工作流 submodules、`OPF_CORE_CHIP_IO` 默认开启、HID 后端修复）；legacy 删除批次待确认 | 见 §7 |

**全局最高优先级（P0）**：诊断工具 Target Plug & Play 的 target 拔插状态读取仍不正确（用户 2026-12-01 复测反馈）。在闭环前，不进入 Phase 6/7。

---

## 2. 架构现状（已落地部分）

```
输入：KeyboardManager / MouseManager / scripts
        → InputAdapter（Core input builders，包体不含 checksum）

协议：SerialProtocol / SerialCommandCoordinator
        → ProtocolAdapter（Core checksum / parse / USB switch）

发送：SerialPortManager::sendAsyncCommand（队列/线程/限速/统计不变）
        → ProtocolAdapter::buildPacket（Core 追加 checksum）
            → op_transport_write(&m_coreTransport)      ← Phase 5 新增
                → serial backend → SerialIoBridge → SerialPortManager 唯一 QSerialPort

接收：QSerialPort::readyRead → readData()（原有解析链路不变）
        → 同时喂 Core 接收缓冲（16 KB 上限，供后续消费者）
```

关键约束：**Core 永不自行打开串口**（Windows 独占）；`SerialIoBridge` 只转发，`attach/detach` 不开关端口。

---

## 3. P0（已闭环）：诊断工具 target 拔插状态读取异常

> **状态：2026-12-02 已闭环。** 固件根因为 `USBFS_Connect` 只在 bus reset 清零、device 模式无 SOF 中断、拔线不产生 suspend；补丁 v1（suspend 超时）无效。补丁 v2 改为读取 `MIS_ST.SOF_PRES` 做总线活跃度判定（连续 N 次 GET_INFO 无 SOF → 断开），用户烧录后**状态栏已能跟随插拔**。
> 根因定位：固件 `USBFS_Connect` 只在 bus reset 时清零，target 拔线常表现为 suspend 而非 reset，导致 GET_INFO `payload[1]` 长期停留在 1（详见 KM 固件 `docs/ch9329-communication-protocol.md` 与 `APP/ch32v20x_usbfs_device.c`）。修复方向为 suspend 超时/VBUS 感知（草案见 KM 仓库 `docs/patches/target-usb-connect-state.patch`）。
> 说明：外部独立工具（`tst_target_status_live`）在部分设备状态下观察到串口零响应，属设备状态/占用问题，以用户应用内实测为准。

### 3.1 现象（用户反馈）
- 工具：DiagnosticsManager → “Target Plug & Play” 测试
- 预期：插拔 target 线缆时通过 `targetUSBStatus` 信号识别状态变化（需 2 次插入，15 秒窗口）
- 实际：状态读取不正确（“好像”读不到变化 / 值不对，待日志确认细节）

### 3.2 已排除 / 已修复
| 项 | 结论 |
|---|---|
| Phase 4 的 GET_INFO 响应解析 | 与 legacy 字节级一致（`rawPacket[6]` 语义未变），单元测试覆盖 parse 容错行为 |
| USB switch 命令/响应 | Core 生成包与 legacy 常量逐字节一致（测试断言）；响应解析失败会回退 legacy 宽松校验 |
| checksum 归属 | Step 1 后与旧算法等价（`tst_checksum_matchesLegacySum`） |
| **缺陷 A（已修）** | coordinator 的 transport 写失败曾直接返回失败、不回退直写 → 一次异常会让串口整条静默；现改为告警并回退 `QSerialPort::write` |
| **缺陷 B（已修）** | `writeBytes` 曾加 `m_serialPortMutex`，与 `readData` 持锁期间的同步发送可能同线程自锁；已去掉（与旧直写路径一致） |

修复后 `build/openterfaceQT.exe` 已重编译（2026-12-01 18:22），单元测试 9/9 通过。

### 3.3 下一步定位（按顺序）
1. **确认二进制**：`build/openterfaceQT.exe`（最新）vs `build/Debug/`（`build-debug.bat` 旧产物，可能不含 Phase 5）
2. **A/B 对比（同一二进制）**：
   - 默认启动 vs `OPENTERFACE_CORE_TRANSPORT=0` 启动
   - 若仅默认模式异常 → 锁定 transport 接线；若两者相同 → 诊断工具/设备侧既有问题
3. **抓日志**（`opf.serial.*` 类别）：
   - `Core serial transport attached to ... at N bps` / `released` / `unavailable`
   - `Transport write failed, falling back to direct port write`
   - `RX (...)` 是否有 GET_INFO(0x81) 响应
   - 诊断输出里的 `USB Status Signal: connected=...`
4. **按日志分流**：
   - 无 TX / 无 RX → 发送路径（transport 或 baud 切换竞态）
   - 有 RX 但无 `USB Status Signal` → 解析/信号链路（重点看 0x81 包内容）
   - 有信号但值不翻转 → 设备返回的 target 状态字节语义（CH9329 vs CH32V208 差异）
5. 若确认为设计缺口（例如：诊断期间周期 GET_INFO 被 `setDiagnosticsDialogActive(true)` 抑制，而同步 GET_INFO 响应不进协议解析），评估是否在诊断测试内改用 Core transport 缓冲读取或显式恢复轮询。

### 3.4 闭环标准
- [x] 用户真机验证：诊断工具 Target Plug & Play 通过（2026-12-01）
- [ ] （可选）`OPENTERFACE_CORE_TRANSPORT=0` 与默认模式 A/B 对照
- [x] 结论写入本文档 §9 变更记录

### 3.5 暂缓事项
P0 闭环前：不进入 Phase 6/7、不做 Phase 5 Step 4 的双 checksum 清理（避免叠加变量）。

---

## 4. Phase 5 明细（串口传输层）

### Step 1 — checksum 归 Core ✅
- `SerialCommandCoordinator::calculateChecksum` → `ProtocolAdapter::checksum`（异步/同步共用）
- 守卫测试：`tst_checksum_matchesLegacySum`

### Step 2 — SerialIoBridge 转发 ✅
- `core/serial_endpoint.h`（`ISerialEndpoint`：attach/detach/writeBytes/readBytes，不开关端口）
- `core/serial_io_bridge.h/.cpp`（`SerialIoBridge : ISerialIo`）
- `SerialPortManager : ISerialEndpoint`：worker 线程原样写、跨线程排队；`readData()` 喂 16 KB 上限接收缓冲
- `main.cpp` 两条启动路径安装工厂（`SerialIoBridge(&SerialPortManager::getInstance(), baud)`）

### Step 3 — 发送走 Core transport ✅（含修复）
- `ensureCoreTransportReady()`：端口就绪后 init+open transport；失败回退 legacy
- coordinator `setWriteDelegate` → `op_transport_write`；**写失败自动回退直写**（缺陷 A 修复）
- `closePortInternal` → `releaseCoreTransport()` + `detach()`；delegate 仅在状态切换时安装（性能）
- 运行时开关：`OPENTERFACE_CORE_TRANSPORT=0`

### Step 4 — 收尾 ✅ 主要项完成（2026-12-01）
- ✅ 修复 `scripts/KeyboardMouse.cpp` 既有双 checksum：新增 `scripts/KeyboardMousePackets.h`（`km_packets::keyboardBody/mouseAbsBody/mouseRelBody`，基于 InputAdapter，**body 不含 checksum**），`mouseSend` / `keyboardMouseSend` 改用它；legacy 分支保留（`#ifdef`）
- ✅ 回归测试 `tst_script_packets`（8 个用例：键盘/绝对/相对鼠标 golden、短输入、body+单次 checksum 构造出合法包）
- ⏸ 同步命令读取改走 Bridge 缓冲：暂缓（单端口 QSerialPort 直读仍满足语义；属"彻底化"可选项，避免引入新的读取竞态）
- ↔ Watchdog 收编按计划并入 Phase 7

---

## 5. Phase 6 — Video Chip 检测

### 状态：✅ 完成（2026-12-07，真机回归通过）

**已完成**
- 新增 `video/ChipControllerAdapter.h/.cpp`：Core 优先（`op_video_chip_detect_from_device`），保留 legacy 平台回退——Windows 路径 token + **345F:0001 recovery/DFU**、Linux sysfs 遍历 + 路径回退
- `video/detection/ChipDetector.cpp`：`ChipDetector::detect()` 改为委托 Adapter（原平台逻辑保留为 `detectLegacyPlatform` 作 `#else` 回退）
- 寄存器地址表经 Core：`op_video_chip_get_register_set`（MS2109/MS2109S/MS2130S）
- 测试 `tst_chip_controller`（12 用例）：三类芯片路径检测、recovery 模式、未知、标签、三套寄存器表地址与 UNKNOWN 清零

**本轮追加：HID I/O 适配层（2026-12-02）**
- 新增 `video/ChipRegisterAdapter.h/.cpp`：Core HID session（注册的 platform backend）+ `op_video_chip_controller_*`，提供 `open/detect/readRegister/writeRegister/registerSet`
- 协议级测试 `tst_chip_register`（9 用例）：read=`[rid,0xB5,ahi,alo,...]` 响应取 `[4]`；write=`[rid,0xB6,ahi,alo,value]`；芯片提示、未知芯片拒绝、生命周期
- **尚未接入 `videohid.cpp`**（默认零影响）：独立 HID 句柄与现有轮询并存存在并发风险，需真机 A/B（`OPF_CORE_CHIP_IO=1` 计划开关）后再切换

**本轮追加：videohid 接线（2026-12-03）**
- `VideoHid::usbXdataRead4Byte/usbXdataWrite4Byte`：`OPF_CORE_CHIP_IO=1` 时优先走 `ChipRegisterAdapter`，失败自动回退旧路径并重新绑定；flash 期间禁用 Core 写
- 芯片重检测时重置绑定（热插拔换路径）；默认（未设环境变量）完全走旧路径，零行为变化
- 日志关键字：`Core chip I/O enabled (OPF_CORE_CHIP_IO) for ...` / `Core chip I/O unavailable ... falling back` / `Core chip read|write failed ... falling back`

**待做**
- 真机 A/B：`OPF_CORE_CHIP_IO=1` vs 默认，比对芯片识别、分辨率/FPS、固件版本、EDID 读写、亮度/对比度调整

## 6. Phase 7 — Watchdog

### 状态：🚧 已实现（2026-12-07，开关控制，默认旧实现）

- 新增 `serial/watchdog/CoreWatchdogBridge.h/.cpp`：Core `op_watchdog_*` 状态机 + 空 transport（真实恢复仍由应用执行）；`syncState()` 补齐 Core 在“恢复耗尽→DISCONNECTED”直接赋值不回调的缺口
- `ConnectionWatchdog` 在 `OPF_CORE_WATCHDOG=1` 时改由 Bridge 驱动：错误计数/阈值/指数退避/健康探测归 Core，`performRecovery` 在每次恢复尝试的 probe 中执行；状态映射 Connected/Unstable/Recovering/Failed 并保留原信号
- 默认（未设环境变量）完全走旧实现
- 测试 `tst_core_watchdog`（8 用例）：降级/恢复阈值、成功复位、恢复探测成功、重试耗尽→断开、健康探测计错、stop 安全
- 日志关键字：`Core watchdog state machine enabled` / `degraded after N errors` / `recovering` / `recovery succeeded` / `recovery exhausted`

### 待做
- 真机 A/B：`OPF_CORE_WATCHDOG=1` vs 默认，验证拔插重连、无恢复风暴、长稳

- `WatchdogAdapter`：QTimer tick 驱动 `op_watchdog_tick`，状态机映射为 Qt 信号
- 替换 `serial/watchdog/ConnectionWatchdog.cpp` 内部状态机（公共接口不变）
- 测试：`tst_watchdog_adapter.cpp`（状态迁移、指数退避、信号、恢复）
- 真机：拔插检测、异常自恢复、长稳 1h+

## 7. Phase 8 — 清理与文档

### 状态：🚧 第一批 + 删除批次完成（2026-12-07），仅剩 Watchdog legacy 待 A/B 后删除

**已完成（第一批，不删代码）**
- 所有构建相关工作流 checkout 加 `submodules: recursive`（windows-portable / windows-arm64 / docker-ubuntu / docker-fedora / Arch），YAML 全部通过解析校验
- `OPF_CORE_CHIP_IO` 默认开启（`=0` 可关闭）——已在真机验证 Core HID 读写 0 失败
- Core Windows HID 后端修复：`GENERIC_READ + FILE_FLAG_OVERLAPPED`（与 legacy 一致）、HidD 失败重试与错误码日志、失败 3 次停用 Core 路径

**删除批次（已完成，2026-12-07）**
- CMake：submodule 缺失改为 `FATAL_ERROR`；`USE_OPENTERFACE_CORE` 不再可选（core 源文件无条件编译）
- 删除 `#else` legacy 分支：KeyboardManager / MouseManager（含头文件内联 AutoMove）/ scripts/KeyboardMouse / SerialProtocol（parse 旧实现）/ SerialCommandCoordinator / SerialPortManager（USB switch）/ ChipDetector（重复的平台检测函数）
- 删除 `serial/ch9329.h` 中死常量：`MOUSE_ABS/REL_ACTION_PREFIX`、`CMD_SWITCH_USB_TO_HOST/TARGET`、`CMD_CHECK_USB_STATUS`
- `MouseManager.h` AutoMove 与诊断工具 `sendStressMouseCommand` 改走 `InputAdapter::buildMouseAbsBody`
- 验证：全部目标编译通过；测试 13/13

**剩余**
1. 主程序链接验证（当时 exe 被运行中的实例占用）
2. Watchdog legacy 实现删除——前提：`OPF_CORE_WATCHDOG=1` 真机 A/B（拔插恢复、长稳）通过并默认开启
3. 可选的收尾：清理各文件残留的 `#ifdef USE_OPENTERFACE_CORE` 包装（宏现在恒定义）、README/架构文档


- 删除被完全覆盖的实现：`serial/ch9329.h` 中被 Core 覆盖的常量、`ProtocolAdapter` 接管后的重复逻辑、`IHIDTransport` 及两个平台实现（HID 由 Core platform backend 承载）
- 移除所有 `#ifdef USE_OPENTERFACE_CORE` 的 legacy 分支
- 文档：README/架构说明、本计划归档
- 回归：全量 ctest + Windows/Linux 编译 + 真机

---

## 8. 测试基建与现状

**命令**
```bash
cmake -S . -B build -DOPENTERFACE_BUILD_UNIT_TESTS=ON
cmake --build build --target <target> -- -j 1
ctest --test-dir build
```

**测试目标（2026-12-07，共 13 个，全部 PASS）**

| 目标 | 用例数 | 覆盖 |
|---|---|---|
| `core_link` | 9 | Core 链接、版本、HID 查表、profile |
| `platform_backend` | 22 | HID/Serial vtable 生命周期、BUSY/UNINITIALIZED、mock I/O |
| `input_adapter` | 28 | 键盘/鼠标/媒体 golden 字节、HID 查表、Macro |
| `protocol_adapter` | 23 | checksum、包构建/解析容错、USB switch、legacy 等价 |
| `serial_transport` | 14 | Core transport ↔ Bridge ↔ Stub 端点；单端口保证 |
| `script_packets` | 8 | 脚本引擎包体（无 checksum、golden 字节） |
| `chip_controller` | 12 | 芯片检测（Core+legacy 回退）、寄存器地址表 |
| `chip_register` | 9 | Core HID session 寄存器读写协议（mock HID） |
| `core_watchdog` | 8 | Core 看门狗状态机（阈值/退避/恢复探测/断开） |
| `edididentity` / `deviceinfo` / `cornerwidget_portrait` / `aspect_ratio_logic` | 既有 | 回归 |

**未自动化（需真机）**：诊断 Target P&P、USB 切换、拔插重连、长稳。

---

## 9. 变更记录

| 日期 | 内容 |
|---|---|
| 2026-12-01 | Phase 1–4 完成并验证（编译 + ctest） |
| 2026-12-01 | 串口传输可行性 spike（14 用例，端口打开次数=0） |
| 2026-12-01 | Phase 5 Step 1–3 生产接线，编译通过 |
| 2026-12-01 | 修复缺陷 A（transport 写失败不回退）与缺陷 B（writeBytes 自锁风险）；18:22 重编译 |
| 2026-12-01 | 用户复测：target 拔插状态读取仍异常 → 本文档重写，P0 待定位 |
| 2026-12-01 | 定位根因为固件 `USBFS_Connect` 状态模型（suspend 不清零）；产出固件修复草案 patch；用户修复后真机验证通过，**P0 闭环** |
| 2026-12-02 | v1（suspend）无效——实测拔线后设备持续回 01 且不产生 suspend；补丁升级 v2（`MIS_ST.SOF_PRES` 总线活跃度判定）；用户烧录后状态栏跟随插拔正常，**P0 最终闭环** |
| 2026-12-03 | videohid 接入 Core 寄存器 I/O（`OPF_CORE_CHIP_IO=1` 开关，默认旧路径，失败自动回退） |
| 2026-12-03 | CI：feature 分支启用 Linux/Windows 构建（submodule SSH→HTTPS、Windows 拉 submodules、触发分支/paths、CMake submodule 缺失回退）；两平台含 Arch 打包**全绿** |
| 2026-12-07 | 热插拔修复：target 状态兜底改为 `OPF_TARGET_STALE_FALLBACK` 默认关闭；RTS 复位前检查端口存活；重连成功时释放并重绑 transport。用户实测拔插恢复正常 |
| 2026-12-07 | 构建脚本：`build-debug.bat` 默认 4 线程（`BUILD_JOBS` 可覆盖）并固定部署 `platforms/qoffscreen.dll` |
| 2026-12-07 | Phase 7：CoreWatchdogBridge + ConnectionWatchdog 开关接入（`OPF_CORE_WATCHDOG=1`），`tst_core_watchdog` 8 用例；全量 13/13 绿 |
| 2026-12-07 | Phase 8 第一批：全构建工作流 submodules、`OPF_CORE_CHIP_IO` 默认开启、Core Windows HID 后端对齐 legacy（真机 0 失败） |
| 2026-12-07 | Phase 8 删除批次：Core 变为硬依赖、删除 Input/Protocol/Serial/ChipDetector 的 legacy 分支与死常量；测试 13/13 |
| 2026-12-08 | target 状态最终闭环：用户修复固件（最新 KM main 的 `USBFS_Connect` + BUS_RESET + 2s 活动超时实现）；应用侧 RTS 去抖改动回退；空闲 40s 实测 12/12 `targetUsbConnected=true`、0 次 RTS 复位 |

---

## 10. 工作纪律（不变）

1. 所有替换用 `#ifdef USE_OPENTERFACE_CORE` 包裹并保留 legacy 回退
2. 适配层产出的包体**不含 checksum**，由 `SerialCommandCoordinator` 统一追加
3. 每阶段验收 = 新增单元测试 + 全量 ctest + 主应用编译 + 真机手动验证
4. **未经用户确认不 commit、不 push**
5. 串口问题先用 `OPENTERFACE_CORE_TRANSPORT=0` 二分
