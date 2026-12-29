# 变更说明：CH9329 鼠标扩展支持 & HID 设备切换竞态修复

> 日期：2026-12-29
> 目标分支：`main`（已推送至 `TechxArtisanStudio/Openterface_QT`）
> 提交：`511973b`（鼠标扩展）、`06e742f`（HID 竞态修复）、`57f05be`（合并上游 `origin/main`）
> 参考来源：`Openterface_Rust` `be5a275` / `e62c174`、`Openterface_KM` `docs/ch9329-mouse-extension.md`

---

## 1. 变更概述

本轮改动包含两部分：

1. **功能对齐**：参照 Rust 版实现与 KM 协议文档，在 Qt 客户端补齐 CH9329 鼠标扩展能力——鼠标侧键 Back / Forward（Button 4 / 5）与横向滚轮（AC Pan），并加入固件能力门控与老固件回退。
2. **稳定性修复**：修复 kvmgo（MS2130S）→ minikvm（MS2109）热插拔切换时偶发闪退（`0xc0000005`）的 HID 芯片对象生命周期竞态。

两部分相互独立，可分别回退。

---

## 2. 功能变更：CH9329 鼠标扩展

### 2.1 协议约定

扩展**不增加帧长、不改动校验和**，复用 legacy 协议中固定为 0 的字段：

| 帧 | 命令 | Payload 长度 | `data[0]` | `data[1] buttons` | 其余字段 |
|---|---|---|---|---|---|
| 绝对鼠标 | `0x04` | 7 B | `hpan`（int8，正=向右 pan） | bit0 左 / bit1 右 / bit2 中 / **bit3 Back(0x08)** / **bit4 Forward(0x10)** | `x,y` uint16 LE，`wheel` |
| 相对鼠标 | `0x05` | 5 B | `hpan` | 同上 | `dx, dy, wheel` |

- **能力门控**：`GET_INFO (0x01)` 应答及固件主动上报的 `0x81` 帧中，`data[4] & 0x01`（`OP_CH9329_CAP_MOUSE_EXT`）为 1 时才启用扩展帧；老固件 / 原版 CH9329 返回 0，继续发送 legacy 帧（`data[0]` 为模式字节 `0x02` / `0x01`）。
- 固件不支持扩展时，即使收到扩展帧也只回 ACK 而不实现功能，因此必须严格依赖能力位，不能靠 ACK 判断。

### 2.2 分层实现

| 层次 | 文件 | 变更 |
|---|---|---|
| Core 子模块 | `third_party/Openterface_Core` | `5999311` → `b2abc57`，引入 `op_input_build_mouse_{rel,abs}_ext`、`OP_CH9329_CAP_MOUSE_EXT` |
| 能力解析 | `serial/ProtocolAdapter.{h,cpp}` | 新增 `getInfoCapabilities()`，统一解析 `0x01/0x81` 的 `data[4]`（`rawPacket[9]`），短帧返回 0 |
| 协议层 | `serial/protocol/SerialProtocol.{h,cpp}` | `ResponseResult::capabilities`、`IProtocolResponseHandler::onGetInfoCapabilities()`、`getInfoCapabilitiesReceived` 信号 |
| 串口层 | `serial/SerialPortManager.{h,cpp}` | 转发 `getInfoCapabilitiesReceived` 信号；`0x81` 主动上报同样进入 `processRawData()` 分发 |
| 业务编排 | `host/HostManager.cpp` | 连接能力位与断连事件，驱动 `MouseManager::setMouseExtension(bool)`；透传完整按钮位图与横向增量 |
| 输入采集 | `ui/inputhandler.cpp` | `getMouseButton()` 显式映射 `Qt::BackButton/XButton1 → 0x08`、`ForwardButton/XButton2 → 0x10`；按住/释放按 `event->buttons()` 维护位图；滚轮同时读取 `angleDelta().x()` |
| 事件 DTO | `target/mouseeventdto.h` | 新增 `buttonMask`、`horizontalWheelDelta`，保留原有单值接口以兼容脚本层 |
| 帧构建 | `target/InputAdapter.{h,cpp}` | 新增 `buildMouseRelExtBody`、`buildMouseAbsExtBody`，调用 Core 扩展构建器并沿用 `bodyOf()` 去掉校验和 |
| 发送与限流 | `target/MouseManager.{h,cpp}` | 以位图维护 `currentMouseButton`；滚轮/横向增量累加与 `±127` 分包；单 flush 最多 8 包；能力位开启时统一发扩展帧（`data[0]=hpan`，空闲为 0）；关闭扩展时先用扩展帧释放 Back/Forward 位，避免粘键 |

### 2.3 兼容性设计

- **老固件 / 原版 CH9329**：`capabilities=0` → 强制 `hpan=0`、按钮掩码 `& 0x07`，发送与改动前一致的 legacy 帧。
- **防粘键**：`setMouseExtension(false)` 与 `releaseAllButtons()` 均发送带完整按钮位图的释放帧；关闭扩展时先释放侧键位再切回 legacy 布局，避免 `data[0]` 模式字节被新固件误读为 AC Pan。
- **脚本层**：`scripts/KeyboardMousePackets.*` 与 `ui/videopane.cpp` 未改动，现有脚本行为不变。

### 2.4 新增单元测试

`tests/unit/tst_mouse_extension.cpp`（已注册到 `tests/unit/CMakeLists.txt`），共 13 个用例，覆盖：

- 扩展 / legacy 帧字节布局与帧长（`0x04` 13 B、`0x05` 11 B）
- `GET_INFO` 能力位解析（含短帧回退）
- Qt 按钮映射与实际切换顺序
- 滚轮 / 横向滚动增量转换、`±127` 分包与每 flush 8 包上限
- 绝对 / 相对模式扩展帧、关闭扩展释放侧键、全释放与增量累加

测试中发现并修复了两处实现缺陷：`setMouseExtension(false)` 释放帧仍携带 Back/Forward 位；`wheel/hpan` 行数在分包前被 `int8_t` 提前截断。

---

## 3. 稳定性修复：MS2130S → MS2109 切换闪退

### 3.1 现象与根因

- Windows 错误报告：`0xc0000005`，模块 `openterfaceQT.exe`，RVA `0x1dca2f`。
- `addr2line` 定位：`Ms2130sChip::read4Byte()` → `video/videohidchip.cpp:227`（`m_transport->sendDirect` 虚函数表解引用）。
- 触发时序：后台轮询线程正在 `MS2130S reading addr=0xFA8D` 时，主线程因热插拔自动切换到 MS2109 并调用 `VideoHid::detectChipType()`；`m_chipImpl` 原为 `std::unique_ptr<VideoChip>`，`m_chipImpl = std::move(newChip)` 直接析构了旧 `Ms2130sChip`，而 `usbXdataRead4Byte()` 只做 `if (m_chipImpl)` 判断便无锁调用 `m_chipImpl->read4Byte()`，导致 use-after-free。
- 原有 `m_chipMutex` 只保护「交换」瞬间，未覆盖「使用」过程。

### 3.2 修复方案

| 文件 | 变更 |
|---|---|
| `video/videohid.h` | `m_chipImpl` 由 `unique_ptr<VideoChip>` 改为 `shared_ptr<VideoChip>`；新增 `chipSnapshot()` 在 `m_chipMutex` 下拷贝共享指针 |
| `video/videohid.cpp` | 所有寄存器读写、HDMI 状态、芯片检测、固件检查均先取 `chipSnapshot()`，锁外执行 USB I/O；`detectChipType()` / `stop()` 补齐未加锁的 `m_chipType`、`m_chipImpl` 访问；修正 ChipDetector 返回 `UNKNOWN` 时保留旧芯片类型被覆盖的问题 |
| `video/videohid_register.cpp` | 统一改用快照访问芯片寄存器地址与类型（GPIO0、SPDIFOUT、固件版本、HDMI 状态等） |
| `video/videohid_eeprom.cpp` | 固件写入路径使用快照，避免热插拔中途更换芯片对象 |
| `video/videohid.cpp` | `switchToHIDDeviceByPortChain()` 在关闭 transport → 重开 → `detectChipType()` 期间持有 `m_registerIoMutex`，串行化在途寄存器 I/O，防止旧芯片命令误发到新设备句柄 |

---

## 4. 验证结果

| 项目 | 结果 |
|---|---|
| 构建 | `build-debug.bat shared`（`USE_SHARED_FFMPEG=ON`）成功生成 `build/Debug/openterfaceQT.exe`，`windeployqt` 部署 34 个 DLL |
| 单元测试 | `tst_mouse_extension.exe` 13/13 通过；`ctest` 16/16 通过 |
| 鼠标扩展实机验证 | 设备 `GET_INFO 57 ab 00 81 08 01 01 01 06 01 00 00 00 95` 上报 `capabilities=0x1`，日志 `Mouse extension enabled`，侧键 Back/Forward 与横向滚轮测试通过 |
| 切换竞态实机验证 | 日志 `11:37:11.742`：`Switching HID device` → `Chip type changed from MS2130S to MS2109`，在途 `MS2130S reading addr=0xFA8D` 后平稳过渡到 `MS2109 ... 0xFA8C`，无崩溃；程序随后正常退出（退出码 0） |
| 崩溃事件核对 | Windows 应用程序事件日志仅保留修复前 11:23 的两次错误记录，修复后无新增崩溃 |
| 能力门控回退 | 切换至 MS2109 设备后 `GET_INFO capabilities=0x0`，日志 `Mouse extension disabled` |

---

## 5. 备注与后续事项

1. **水平滚动方向**：不同目标操作系统对 AC Pan 符号的解释可能不同；KM 协议文档提示部分系统方向会反转，如需适配可在 `MouseManager` 增加反转开关。
2. **构建环境**：本机 `-j4` 会触发 MinGW `cc1plus out of memory`，且 `build-debug.bat` 的 `<2 GB 虚拟内存` 检查在空闲约 1.9 GB 时会拦截编译；可用 `BUILD_JOBS=1` 或直接 `cmake --build ... -- -j1`。
3. **上游同步**：`57f05be` 合并了上游 5 个提交（MF 摄像头修复与 v0.5.35 版本升级），与本次改动无文件冲突。
4. **相关仓库**：`Openterface_Rust` 与 `Openterface_KM` 均已同步到各自 `origin/main`，无待推送提交。
