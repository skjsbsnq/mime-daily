# mime-daily

`mime-daily` 是 [`vexcited/mime`](https://github.com/vexcited/mime) 的 Linux/KVM Windows 兼容层分支。它在 Linux 宿主机上运行 Windows 程序和游戏，重点放在日常可用性、图形性能、渲染稳定性与应用兼容性。

项目保留 Mime 轻量、原生的运行方式。Windows 客体在 KVM 中运行，宿主侧通过 Vulkan、Wayland 和 PipeWire 接入桌面、图形与音频。本分支持续吸收上游改进，同时把高风险路径放进清晰的能力探测、回退和开关边界里，让桌面应用可以长时间稳定运行。

## 你会得到什么

- **更适合日常桌面使用**。Steam、豆包工作、ANGLE、AutoCAD、Mewgenics、UU 远程，以及 Paradox 系列的 HOI4、EU4、EU5、Victoria 3 都有针对性的窗口、输入或渲染适配。
- **兼顾 x64 与 WOW64**。常见的 64 位程序和依赖 32 位组件的程序可以在同一套 C: 盘环境中运行。
- **更平稳的图形体验**。着色器缓存、D3D 上传、Vulkan 资源放置和宿主等待路径都围绕减少卡顿、缩短首次预热和稳定帧间隔设计。
- **边界清楚的实验能力**。可能影响兼容性的路径默认关闭，只有显式开关、硬件能力和运行时检查同时满足时才会启用。

## 相对上游 `vexcited/mime` 的改进

`mime-daily` 以保持上游兼容面为前提，集中强化日常桌面最容易遇到的路径。下面的表格概括了两者的定位差异。

| 方向 | 上游 `vexcited/mime` | `mime-daily` 的侧重点 |
| --- | --- | --- |
| 图形后端 | 提供 Vulkan、D3D、OpenGL 兼容基础 | 在 D3D11、D3D12、OpenGL 和 Vulkan 之间补齐缓存、同步、上传与回退护栏 |
| 着色器与管线 | 具备基本翻译和运行能力 | 使用带构建与驱动身份校验的磁盘缓存，减少重复编译并避免旧缓存污染 |
| VRAM 处理 | 提供 KVM 与 Vulkan 资源通路 | 按 VM 管理事务化 VRAM 窗口，失败时回到普通 RAM 路径，避免跨 VM 共享状态 |
| Windows 应用 | 面向通用 Windows 程序 | 针对 Steam、豆包工作、ANGLE、Paradox 游戏、AutoCAD、Mewgenics 和 UU 远程补强窗口与渲染细节 |
| 桌面整合 | 提供 Wayland 基础支持 | 处理 Cutefish 分数缩放、首帧、应用身份、窗口居中和输入坐标的一致性 |
| 宿主与内核 | 提供 KVM 宿主和 Windows 兼容内核 | 进一步收紧内存、固件、二进制接口（ABI）与等待路径，降低常驻开销并提高异常时的可恢复性 |
| 安全边界 | 提供 Mime 自己的运行目录 | 保持 C: 盘隔离，不把宿主 XDG 用户目录自动映射进客体，并让持久化写入真正落盘 |
| 实验开关 | 由具体能力决定 | 对缓存、VRAM 和 D3D 上传提供明确的环境变量，默认选择保守路径 |

## 性能优化做了什么

以下内容按功能说明实现方式和使用收益，实际效果会随 GPU、驱动、桌面和工作负载变化。

### D3D11

- 延迟上下文、清屏和常量缓冲使用更明确的工作切片，清除操作按页边界处理，减少跨页访问和临时分配。
- 异步管线链接有状态协调。驱动或扩展不满足条件时会回到同步路径，避免把编译竞态变成黑屏或设备丢失。
- 本地动态缓冲和快速上传由 `MIME_D3D11_VRAM_UPLOAD=1` 控制。默认路径保持原有的 RAM 上传语义，验证通过后再让离散 GPU 使用本地显存。

这些处理的目标是减少映射和提交时的停顿，让策略游戏的大量常量更新和窗口切换更平滑。

### D3D12

- 延迟回收和队列顺序保持一致，资源在 GPU 真正完成后才回收。
- 小块更新可以走有界的内联命令，大块上传使用经过对齐检查的预算，并在容量不足时回到原有上传路径。
- `MIME_D12_VRAM_UPLOAD=1` 只在显式启用且设备满足离散 GPU 条件时生效。

这样可以降低上传路径的同步开销，同时把队列生命周期和兼容性风险留在可控范围内。

### OpenGL 与着色器

- GLSL 磁盘缓存把构建身份和着色器转换 ABI 纳入键值。写入先完成 `fsync()`，再用原子重命名替换旧文件。
- Vulkan 管线缓存同时校验设备 UUID、驱动 UUID 和管线 UUID。换驱动或换设备后会自然失效，避免读取不兼容的二进制。
- 固定功能管线提供常用变体缓存。链接反射会裁掉没有使用的内建输入，减少无意义的接口和编译工作。
- 大型纹理传输分块，缓存回收在锁外执行，减少长时间持锁造成的抖动。

首次启动时可以更快完成着色器预热，后续启动也更少遇到突然的编译尖峰。需要诊断时可通过环境变量关闭缓存，复现过程更容易。

### Vulkan 与 VRAM

- VRAM 窗口属于单个虚拟机，资源注册、释放和失败回滚在同一事务边界内完成，不使用跨 VM 的全局槽位。
- 只有 `MIME_VK_VRAM=1` 且设备通过放置能力探测时才启用本地显存窗口。探测失败、分配失败或设备丢失都会回到普通 RAM 映射。
- 物理段使用写合并映射和写时复制（COW）保护，拒绝把 RAM 段与设备段混在同一事务里，确保保护属性可以完整恢复。

用户看到的结果是更少的额外复制、更稳定的显存回收和更清晰的失败行为。默认关闭的路径不会改变普通硬件上的既有工作方式。

### Linux 宿主与 NT 内核

- PipeWire 等宿主服务使用事件等待，避免空闲时反复轮询。
- cgroup v2 的 swap 记账保持细粒度更新，固定 GPU 内存不参与 swap，减少压力下的抖动。
- 固件和 EDID 通过有界的数据封装传给客体，启动 ABI 保持固定大小，需要扩展时使用尾部数据。
- 宿主与客体共享必要的硬件能力检查，PCI、CPUID 和内存属性只暴露经过验证的部分。

这些改动降低了宿主常驻开销，也让内存紧张、驱动异常和设备重置时的行为更可预测。

## 桌面与应用适配

- **Steam**。处理应用身份、首帧、清屏、手柄转发和游戏启动链路，Steam 启动的子进程可以使用同一套 Mime 环境。
- **豆包工作与 ANGLE**。保留应用身份和窗口呈现顺序，兼容 ANGLE 的清屏、屏障和常量缓冲使用方式。
- **Paradox 游戏**。HOI4、EU4、EU5 和 Victoria 3 的 D3D9、D3D11、D3D12 资源更新、窗口切换与输入路径都有专门适配和验证。
- **AutoCAD**。窗口面板、动态输入提示和字体继承路径按桌面行为处理。
- **Mewgenics**。全屏宽高比、画面居中和鼠标坐标保持一致，避免黑边场景下指针漂移。
- **UU 远程**。安装器依赖的 ACL 与系统服务调用保持可用。
- **Cutefish**。支持分数缩放和窗口居中，缓冲区尺寸按物理像素计算，减少首帧闪烁和点击偏移。
- **x64 与 WOW64**。同一台虚拟机同时维护 x64、x86 和 WOW64 所需的系统组件，应用可以按自身位宽启动。

## 安全、隔离与同步原则

- **C: 盘严格隔离**。Windows 看到的是 Mime 自己的数据树。项目不会把宿主的 XDG 文档、下载或配置目录自动变成客体可见的文件夹。
- **真实持久化**。需要确保数据落盘的写入会调用 `fsync()`，完成后再原子替换目标文件。缓存损坏时只丢失缓存，不会把半写文件当成有效结果。
- **精简系统清单与自建 DLL**。系统组件由仓库自己的构建规则生成，清单和导出面保持最小化，减少意外依赖和升级时的二进制接口变化。
- **按虚拟机管理 VRAM**。每个虚拟机独立拥有 VRAM 事务状态，设备失败只影响当前实例，不污染其他实例。
- **实验路径显式开启**。缓存、VRAM 和本地显存上传都可以逐项关闭或开启。遇到回归时清除变量并重新启动即可回到保守路径。
- **谨慎同步上游**。优先跟进通用兼容性和安全修复，涉及全局宿主状态、忙等轮询、ABI 扩张或不可逆回收语义的改动会先保留本地边界，再逐项验证。

## 快速开始

### 环境准备

运行需要 x86_64 Linux、启用 KVM，且当前用户可以读写 `/dev/kvm`。构建工具使用 Clang/LLVM、LLD、CMake 和 Ninja。宿主图形与音频依赖 Wayland、libxkbcommon、PipeWire 和 Vulkan ICD loader。Arch Linux 可以安装相应的 `base-devel`、`clang`、`llvm`、`lld`、`cmake`、`ninja`、`wayland`、`libxkbcommon` 和 `libpipewire` 软件包。NixOS 用户可以直接使用仓库提供的开发环境。

### 构建

默认会使用 CMake 记录的资产版本。需要使用本地检出的图标或音频资产时，分别传入 `MIME_ICONS_DIR` 和 `MIME_AUDIO_DIR`。

```sh
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DMIME_ICONS_DIR=/absolute/path/to/mime-icons \
  -DMIME_AUDIO_DIR=/absolute/path/to/mime-audio
cmake --build build --target mime -j"$(nproc)"
```

只构建宿主程序时，`mime` 是最常用目标。仓库也提供 `rom`、`guest` 和 `regc` 等构建目标，具体目标会随平台和配置启用情况变化。

### 日常使用

```sh
# 第一次准备 C: 盘和 Windows 系统文件
mime setup

# 启动和查看状态
mime up
mime status

# 运行 Windows 程序、文档或 URL
mime run ~/program.exe
mime run notepad

# 结束当前 VM
mime down
```

首次启动需要读取主机硬件信息时，可以用 `sudo mime up`。之后普通用户启动会复用已缓存的硬件快照。也可以单独执行 `sudo mime hw-capture`，再用 `mime up` 启动。需要强制结束时使用 `mime down --force`。

常用的其他命令如下。

| 命令 | 用途 |
| --- | --- |
| `mime run --admin <target>` | 以管理员权限打开目标 |
| `mime run --protocols <schemes> <target>` | 为 URL 或协议关联指定允许的 scheme |
| `mime apps` | 列出可由 `mime run` 按名称打开的应用 |
| `mime apps --installed` | 列出客体中已安装的程序 |
| `mime apps --scheme` | 列出已注册的 URL 协议 |
| `mime config` | 查看当前设置 |
| `mime config get <name>` | 查看单项设置 |
| `mime config set <name> <value>` | 修改设置 |
| `mime version` | 查看 Mime 版本 |

## 运行时开关

下面的开关都是用户可见的环境变量。未设置时使用默认行为。建议一次只改变一个变量，验证结束后清除变量并执行 `mime down` 再启动。

| 环境变量 | 默认行为 | 设置方式 | 作用 |
| --- | --- | --- | --- |
| `MIME_GL_GLSL_CACHE` | 开启 | `0` 关闭 | 关闭 GLSL 磁盘缓存，用于诊断着色器编译问题 |
| `MIME_GL_PIPELINE_CACHE` | 开启 | `0` 关闭 | 关闭带设备和驱动身份校验的 Vulkan 管线缓存 |
| `MIME_GL_FFP_VARIANTS` | 开启 | `0` 关闭 | 关闭固定功能管线变体缓存 |
| `MIME_GL_WAVE4_FORMATS` | 开启 | `0` 关闭 | 关闭较新的深度与格式路径，回到保守实现 |
| `MIME_VK_VRAM` | 关闭 | `1` 开启 | 在硬件放置能力可用时启用每个虚拟机的 Vulkan VRAM 窗口 |
| `MIME_D3D11_VRAM_UPLOAD` | 关闭 | `1` 开启 | 允许 D3D11 使用本地动态缓冲和快速上传 |
| `MIME_D12_VRAM_UPLOAD` | 关闭 | `1` 开启 | 在支持的离散 GPU 上启用 D3D12 本地显存上传 |

例如，临时测试 GLSL 缓存可以这样运行。

```sh
MIME_GL_GLSL_CACHE=0 mime run ~/program.exe
```

D3D11、D3D12 和 Vulkan 的显存路径都建议先在单独的运行环境中验证。硬件不支持时，开关会保持原有路径或自动回退。

## 上游与许可证

本项目感谢 [`vexcited/mime`](https://github.com/vexcited/mime) 及其贡献者。`mime-daily` 会持续同步有价值的上游改动，并保留本分支对稳定性、隔离和可回退性的取舍。

本项目采用 **GNU Lesser General Public License 2.1 or later（LGPL-2.1-or-later）**，详见 [`LICENSE`](LICENSE)。
