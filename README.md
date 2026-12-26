# mime-daily

`mime-daily` 基于上游 [`vexcited/mime`](https://github.com/vexcited/mime) 构建，面向 Linux/KVM 桌面提供高性能、高稳定、零回退的 Windows 应用与游戏运行环境。仓库当前 `daily` 分支位于 `7325a449`，远端为 `https://github.com/skjsbsnq/mime-daily.git`。

Mime 在 KVM 虚拟机内运行 Windows 兼容内核与 DLL，宿主侧通过 Vulkan、Wayland、PipeWire 与 Linux 图形栈协作。`mime-daily` 以真实桌面应用、游戏兼容性、ABI 稳定性和可审计性能为发布主线，保留上游的 Windows API 兼容面，同时对高风险路径实施独立门控与原子回滚。

## 核心特色

### 真实桌面与应用适配

- 覆盖 Steam、豆包工作、ANGLE，以及 EU4、EU5、HOI4、Victoria 3 等 Paradox 策略游戏。
- 针对 Mewgenics、AutoCAD、UU 远程 4.52 等应用保留专用渲染、窗口与输入护栏。
- Cutefish 桌面支持 100%–200% 分数缩放。缩放结果按物理像素 1:1 舍入，实色窗口使用不透明黑底，避免穿透和首帧闪烁。
- Steam、豆包工作和 ANGLE 的清屏、屏障、常量缓冲与窗口呈现路径均纳入图形回归矩阵。

### 严格的零回退工程门禁

- 阶段 1–4 采用 620/620 独立隔离 PE 兼容性矩阵，覆盖 x64、WOW64、Labwc、Sway 与 PipeWire 音频路径。
- 性能门禁采用双盲配对 ABBA，并以反向 BAAB 复核顺序和温度影响。每个阶段保留原始样本、分位数、块符号和校验日志。
- 变更经过两路独立交叉审查。构建与回归同时覆盖 ASan、UBSan、TSan，以及宿主和客体的 ABI 探针。
- 任何失败、HOLD 或不确定的尾延迟都隔离到对应波次，发布按 generation 原子回滚。

### 安全边界、持久化与最小 ABI

- C 盘用户数据保持强隔离，不污染宿主 XDG 用户目录。
- `MIME_HC_FS_FLUSH` 走真实 `fsync()`，不会以弱化刷盘语义换取表面吞吐。
- `data/genuine-x64.manifest` 保持 32 行精简清单。自建 DLL 导出面固定为 `icu.dll` 8 项、`wlanapi.dll` 18 项、`msi.dll` 296 项。
- x64 `kernel-crt` 禁止 XMM/SSE 向量污染。原生 x64 `opengl32.dll` 保持零导入描述符。
- `MimeBootInfo` 严守 4096 字节。需要更大的 EDID 或固件数据时使用变长尾块，不改变既有 ABI 前缀。

### 渐进式能力门控与可观测性

- 高风险实验特性默认关闭，只有明确的环境变量、硬件扩展和编译条件同时满足才会启用。
- 运行时探针记录 Vulkan 设备、UUID、驱动版本、内存类型、队列状态与设备丢失闭环。
- 性能、缓存、VRAM 和图形格式路径都能通过环境变量一键切换，并可在单独的私有运行目录中回滚。

## 相对上游 `vexcited/mime` 的改进

| 模块 | 上游基线风险 | `mime-daily` 的实现与边界 |
| --- | --- | --- |
| D3D11 | 延迟上下文、CBV 和清屏路径容易受到跨页缺页、异步链接失败与本地动态缓冲竞态影响 | `D3dContextListDiscard` 放入 `.text$deferred`，守护 `clear_render_target_view` 的单 4 KiB 页对齐；DEFAULT CBV 使用延迟工作切片和 4 槽提交；异步管线链接以 `vkMxBuildSerial`/`vkMxBuildStatus` 协调，无私有扩展时自动回退同步，并覆盖失败环与设备丢失闭环；本地动态缓冲和快速上传由 `MIME_D3D11_VRAM_UPLOAD=1` 门控，同时保护 `map_streaming`、Victoria 3 分级、`ring_lock`、CBV 节流和 rgb1 清除读回。 |
| D3D12 | 直接替换上传和回收策略会破坏 R4 的 grave 生命周期、队列顺序和 R64 原子兼容 | 保留 R4 延迟回收 grave 与队列扫描，保留不超过 32 KiB 的内联 `vkCmdUpdateBuffer`，继续使用类型化 R64 原子兼容后端；物理 64 KiB 对齐的 CAS 预算上传放置仅在 `MIME_D12_VRAM_UPLOAD=1` 且设备满足条件时开启，孤儿队列溢出有兜底路径。 |
| OpenGL | 管线变体压缩、缓存校验不完整或锁内回收会引发 FFP 状态残留、长尾编译与大传输抖动 | 保持 48 个管线变体和 512 MiB 块上限，锁外回收 64 MiB 块；GLSL 磁盘缓存纳入 `SPIRV_PATCH_ABI`，Vulkan 管线缓存同时校验 UUID 与驱动，并使用 `fsync` 后原子重命名；提供 384 变体 FFP 固定管线缓存，清理纹理切换后的 F8 状态残留，并通过主机能力位透传开关；链接反射裁剪无用 `VertexIndex`/`InstanceIndex`，同时保留目标精度 Alpha 测试、深度分块和大尺寸锁分块。 |
| Vulkan 与 KVM VRAM | 上游全局 VRAM 数组在多 VM 下会冲突，失败回滚可能泄漏，跨位宽 union 也会破坏线协议 | 每个 `MimeVm` 事务化管理 2 GiB KVM VRAM 槽位。`MIME_VK_VRAM=1` 与硬件放置映射扩展组成双重门控，失败时回到现有 RAM 路径；物理段使用 Write-Combining 和双路径 COW 护栏，拒绝混合 RAM/设备段并保证保护属性往返；Vulkan 6 个联合体和 `pDstSize` 使用定宽协议修复 x64/i686 跨位宽问题。 |
| 内核与宿主 | 内存、固件和探针改动容易扩大 ABI、污染 swap 记账或误探 PCI 配置空间 | cgroup v2 swap 精细记账保留 250ms 原始采样缓存，GPU 固定内存严格零 swap；EDID 通过 128–512B 固件信封和 WMI 扩展传输，`MimeBootInfo` 仍为 4096B；宿主与客体共享 ECAM 校验并过滤空白配置，CPUID Leaf 7 EAX 精确窄化。 |

## 应用与视觉护栏

图形优化以兼容性优先。D3D11 的 `!scissors_dirty`、`!pending_clear_count` 护栏，D3D12 的 `D12QueueLock`、`D12WaitTimeline`、`init_queue`、R4 grave sweep，以及 D3D9 的 EU4 SRV 重绑和失败重试都会在上游同步时保留。Cutefish 的 100%–200% 缩放、实色黑底、Steam 和豆包工作清屏、ANGLE 呈现、EU4/EU5/HOI4/Victoria 3 的窗口与输入路径均要求确定性像素和无闪烁。

## 实测性能与质量基准

### R4 → Stage 4 v2 累计对比

下表来自独立运行目录中的 8 次隔离配对启动，每侧 4 次，指标为 Stage 4 v2 相对 R4 的 pooled 分位数变化。`p50`、`p95`、`p99` 的顺序与报告保持一致。该汇总检查独立于 Stage 4 的 G4 门禁，用于展示累计变化，不能把某个分位数的收益外推到所有工作负载。

| 指标 | 已核验变化 |
| --- | ---: |
| `host:vmm-cpu-ticks` | p50 **-7.05%** |
| `host:vmm-rss-end-kb` | p50 **-0.63%** |
| `b7:gl-draw-batch` | p50 **-11.11%**，p95 **-30.33%** |
| `b7:gl-state-toggle` | p50 **-10.71%**，p99 **-77.96%** |
| `b7:d3d11-clear-copy` | p50 **-13.30%** |
| `b7:d3d11-draw-batch` | p50 **-10.55%** |
| `b7:d3d12-copy-queue` | p50 **-12.23%**，p95 **-46.35%** |
| `b1:win32k-setpos` | p50 **-7.21%** |
| `gen-perf:vm-protect-32m` | p50 **-9.43%** |
| `b7:gl-vbo-draw` | p50 **-7.12%** |

同一份报告也记录了需要持续观察的尾部变化，例如 `b7:gl-vbo-draw` p99 为 **+45.45%**，`gen-perf:vm-protect-32m` p99 为 **+37.09%**。这正是 ABBA、反向 BAAB 和温控复核必须同时存在的原因。

### Stage 4 v2 G4 复核

Stage 4 v2 的直接复核采用 `ABBA · BAAB · BAAB · ABBA`，每个构建 8 次启动。16 次启动均通过二进制身份、31/31 系统文件、工作负载退出和 VM 日志检查，每次启动返回 57 个指标和 5,819 条记录。报告在非复现规则下给出 `GATE_G4_PASS`，其中 D3D12 copy queue p95 为 **-25.85%**，WSAPoll ready p95 为 **-10.55%**，GDI stretch-down p95 为 **+3.34%**。G4 结论不替代长期性能等价性证明，后续发布仍沿用同样的温控和反向顺序。

## 上游同步路线与取舍

同步窗口为 `167f1230..e0808e9d`，共 124 个非合并提交。`daily` 分支按四个阶段选择性同步，阶段提交里程碑如下。

| 阶段 | 合入与自研重点 | 里程碑 |
| --- | --- | --- |
| Stage 1 | 上游 W0–W2 兼容性修复，先冻结 R4 保护边界，再补齐低风险图形、D3D9、内核、Win32k、WOW64 和服务路径 | `a03310d8` |
| Stage 2 | W3–W4 的 Vulkan 回放、DXBC/DXIL、D3D11 延迟 DEFAULT CBV，以及 GL 格式、深度、immediate、Alpha 路径。冲突处按本地 ABI 自研 | `d5825dbf` |
| Stage 3 | W5 GL 持久化缓存、FFP 与链接反射，W6A Vulkan 线协议、描述符写回和状态通知。缓存加入 UUID、驱动和 `SPIRV_PATCH_ABI` 校验 | `06c66533` |
| Stage 4 | W6B Write-Combining/VRAM 基础设施、W7 D3D11/D3D12 放置与上传、W8 宿主固件、ECAM、CPUID、cgroup 与内核护栏 | `7325a449` |

### 明确排除的上游变更

下列变更触及本项目的稳定边界，保持排除或只保留经审计的局部语义。

| 变更 | 排除原因 |
| --- | --- |
| `005d8323` | OpenGL 宿主常驻轮询会抬高 `host:vmm-cpu-ticks`，与本项目的空闲 CPU 门禁冲突 |
| `db642d14` | Vulkan 自适应轮询把等待间隔推向约 1 ms，可能增加空闲 CPU 和尾延迟 |
| `7e4f3e44` | 修改 daemon 全局 NVIDIA 环境变量 `__GL_4718a5=0`，影响范围超出 Mime，且其驱动停顿解释仍是待验证假设 |
| `4aeeb6eb` | 页表发布修复可择机适配，但上游池队列和可扩展 256 项栈缓存会改变本地 RSS、回收和 ABI 护栏 |
| `0c7851b2` | WFP/BFE/UMPO 大包会扩大安全服务与导出面，只保留经测试的 SCM 依赖缓冲边界 |
| `MimeBootInfo` 扩大到 4096B 以上 | 会侵入紧邻的异常跟踪页，EDID 改走变长固件尾块 |
| 全局 NV 环境与忙等轮询路径 | 会引入跨 VM 状态、宿主 CPU 常驻或不可控尾延迟，保留本地 100ms 兜底唤醒与有界 burst |

## 快速构建

### 依赖

Linux 运行时需要 Wayland、libxkbcommon、libpipewire、curl 和 Vulkan ICD loader。构建工具使用 CMake 与 Ninja。`/dev/kvm` 需要可读写权限，通常通过加入 `kvm` 组完成。

### 离线 Release 构建

资产目录应使用已审核、可复现的离线副本。`MIME_ICONS_DIR` 和 `MIME_AUDIO_DIR` 接受相邻源码检出路径，未设置时 CMake 按固定提交获取资产。

```sh
cmake -S . -B build-release -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DMIME_ICONS_DIR=/absolute/path/to/mime-icons \
  -DMIME_AUDIO_DIR=/absolute/path/to/mime-audio
cmake --build build-release --target mime -j"$(nproc)"
```

常用目标包括 `mime`、`rom`、`guest` 和 `regc`。提供 `MIME_KERNEL_LAYOUT_MANIFEST` 时还可使用 `check-kernel-layout`。发布前应在独立构建目录重新执行目标构建、32 行 manifest 校验、导出计数校验和 620 PE 隔离矩阵。

## 日常使用

```sh
mime up
mime status
mime run ~/program.exe
mime run notepad
mime down
```

首次运行前确认 `/dev/kvm` 权限、Vulkan 驱动和 PipeWire 会话。桌面快捷方式、协议关联和应用清单遵循当前配置文件与运行时 generation。

## 运行时开关

下表列出本项目稳定特性与高风险门控直接使用的环境变量。没有设置时采用“默认值”列，任何实验开关都应在私有运行目录中验证，并在出现回归时清除变量后执行 `mime down` 再重新启动。

| 环境变量 | 默认值 | 作用 | 适用场景 |
| --- | --- | --- | --- |
| `MIME_GL_GLSL_CACHE` | 开启 | 设为 `0` 禁用强化 GLSL 磁盘缓存 | 调试着色器编译或清理缓存 |
| `MIME_GL_PIPELINE_CACHE` | 开启 | 设为 `0` 禁用带 UUID/驱动校验的 Vulkan 管线缓存 | 排查驱动缓存兼容性 |
| `MIME_GL_FFP_VARIANTS` | 开启 | 设为 `0` 禁用 384 变体 FFP 固定管线缓存 | 复现旧版固定管线状态问题 |
| `MIME_GL_WAVE4_FORMATS` | 开启 | 设为 `0` 关闭 Wave 4 深度/格式路径并回到保守路径 | 驱动不支持 D24 或分平面 blit 时 |
| `MIME_VK_VRAM` | 关闭 | 设为 `1`，并且硬件放置映射扩展可用时启用每 VM 2 GiB VRAM 窗口 | 离散 GPU、已完成放置能力探针 |
| `MIME_D3D11_VRAM_UPLOAD` | 关闭 | 设为 `1` 时允许 D3D11 本地动态缓冲和快速上传 | 已通过 map_streaming、Victoria 3、ring_lock 回归后 |
| `MIME_D12_VRAM_UPLOAD` | 关闭 | 设为 `1` 且设备为离散 GPU 时启用物理 64 KiB 对齐预算上传 | D3D12 上传放置实验，默认保持关闭 |
| `MIME_VK_SYNC_SHADERS` | 未设置 | 设置任意值强制着色器同步构建 | 诊断异步管线链接时序 |
| `MIME_VK_STATS` | 未设置 | 设置任意值开启 Vulkan 统计；`MIME_DEBUG` 也会开启 | 性能采样和问题定位 |
| `MIME_VK_NO_SPARE` | 未设置 | 设置后禁用 spare 资源路径 | 驱动资源回收与容量测试 |
| `MIME_VK_DUMP` | 未设置 | 设置后开启 Vulkan 调试输出 | 协议和提交链路诊断 |
| `MIME_VK_DUMP_SPIRV` | 未设置 | 设置后导出 SPIR-V 调试数据 | 着色器翻译审查 |
| `MIME_REQUIRE_HW_CAPTURE` | 未设置 | 设置后要求硬件捕获能力 | 视觉回归环境的能力门禁 |

### 安全回滚

1. 记录当前 generation 和开关值。
2. 执行 `mime down`，清除新增实验变量。
3. 恢复上一个已验收的 generation，删除对应私有缓存后重新执行 `mime up`。
4. 保留失败日志、温度、ABBA/BAAB 顺序和二进制哈希，避免只凭一次启动结果判断回归。

## 许可证与致谢

本项目感谢上游 [`vexcited/mime`](https://github.com/vexcited/mime) 及所有贡献者。仓库实际许可证为 **GNU Lesser General Public License 2.1 or later（LGPL-2.1-or-later）**，详见 [`LICENSE`](LICENSE)。
