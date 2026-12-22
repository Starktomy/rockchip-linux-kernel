# C1 Android 容器：内核接口从哪来、给谁用

主分支 `c1/myt-6.1.141`，基线 Rockchip `develop-6.1` 的
`b4ef083dc0c3608e744deabb43dc6b781aadbe6e`，配置
[`c1_myt_defconfig`](../../../../arch/arm64/configs/c1_myt_defconfig)。
容器使用宿主内核。镜像里的 Android 进程通过设备节点、ioctl、挂载和系统调用
使用内核；这些接口大多编入 Image，并不对应一组需要装载的 .ko。

## 哪些来自 Android

| 接口 | 本分支的来源和改动 | 兼容对象 |
| --- | --- | --- |
| Binder | Android 的 IPC 驱动，Linux 和 Rockchip 6.1 已有。保留基线 [drivers/android](../../../../drivers/android)，配置 36 个静态设备，关闭 BinderFS | 框架与系统服务用 binder；传统 HIDL 硬件服务用 hwbinder；部分厂商服务用 vndbinder。现代 AIDL HAL 也可用 binder |
| ashmem | 从 Android Common `498f91c17b0822a09aede17d26a63bf8c6813725` 回移，适配 6.1 的 VMA 接口，见 `71aa46fe5` | 仍打开 /dev/ashmem、调用 ASHMEM_* ioctl 的用户空间。开启 memfd 不会自动提供这个设备 |
| DMA heap 页池 | 从 Android Common android14-6.1 引入 page_pool，适配清零、回收和 DMA32 分池，见 `ed166f990` | 缓解图形、视频缓冲区反复分配的开销，提供 total_pools_kb 统计。属优化，未证明是启动条件 |
| ION | 旧 Android 分配接口。用 Linux DMA heap 实现[兼容层](../../../../drivers/dma-buf/heaps/ion_compat.c)，见 `36dc26c1a` | 旧库通过 /dev/ion 查询堆、按掩码分配并取得 dma-buf FD。只支持 HEAP_QUERY、ALLOC，不是完整的旧式 handle API |

每个 Binder 设备有独立的服务管理器。第 1 槽把宿主 binder1、2、3 映射为容器
binder、hwbinder、vndbinder；第 2 槽用 4、5、6，以此类推。36 个设备给出
12 组三元组，不能据此承诺 12 台同时开机。隔离还取决于运行时限制各容器可见的设备。

## 哪些来自 Linux 或容器适配

| 能力 | 用途与边界 |
| --- | --- |
| SELinux | Linux 安全模块。Android 自带策略、标签和装载流程，限制应用、系统服务、设备和 Binder 之间的访问。策略文件属于镜像，不是内核驱动 |
| SELinux namespace | 从 Stephen Smalley 的实验内核 `1d9c9c83eb15443d8c4d8f91baa97fb25666c6c2` 回移，见 `cc3724be9`、`f284d74b8`。子空间单独挂载 selinuxfs、加载策略并执行父约束。普通 PID / mount namespace 不会自动提供它 |
| loop、dm-linear、ext4 | loop 把 super.img 等普通文件变成块设备；Android init 解析动态分区元数据，用 dm-linear 映射 system、vendor 等逻辑分区，再挂 ext4。userdata.img 也可经 loop 挂为 /data。dm-verity、dm-crypt 编入不代表每次启用 |
| xattr、quota、FUSE | security.selinux 扩展属性存文件标签；quota 做容量统计与限制；FUSE 供 Android 用户态文件系统和共享存储使用 |
| OverlayFS、MYT_FS | Docker overlay2 使用普通 OverlayFS。自建的 MYT_FS 是基于 OverlayFS 的可选目录挂载兼容实现，注册名 erofs，不是标准块设备 EROFS。见 `d72de1d23`，不能替代 ext4 动态分区 |
| cgroup、namespace、seccomp | 宿主做进程、挂载、网络和资源管理。Android 的任务分组与 /acct 等还依赖运行时挂载布局。只编译内核选项不够 |
| PSI、BPF、netfilter | 分别供内存压力监测（如 lmkd）、网络统计与过滤等使用。具体路径由镜像配置和用户空间服务决定 |

原厂 C1 把 SELinux 空间建立关联到 PID namespace 创建。主配置从 c1ns3 起
开启 SECURITY_SELINUX_PIDNS：在新 PID 1 可运行前给它单独的状态，父进程
凭据不变。clone 与 unshare 后首次 fork 两条路径均适用。原厂调用路径未见
检查返回值，这里遇父策略禁止或配额耗尽则拒绝创建；首次 fork 失败需重新创建
PID 空间。仅宿主有 maxns/maxnsdepth，主配置限制 policyvers 和解析上限为 33。
普通后代继承，外部 setns 或 docker exec 不自动切换策略。

c1ns3 用原 /init、独立挂载空间和 procfs，不传宿主 selinuxfs。子状态初始未加载
策略，由 Android 自行加载并切到 Enforcing，仍需验收。旧 c1ns2 的
[c1-preinit](c1-preinit.c) 只用于未启用自动创建的配置。见[构建和测试](README.md)。

## Android 14、Rockchip Linux 和原厂 C1 对照

对照 [TinkerBoard Android 14 的 Rockchip 6.1.141](https://github.com/TinkerBoard-Android/rockchip-android-kernel/tree/8ff520d9f64b84f9789f591fa180454a2c861dd4)
与文首 Linux 基线的 Git 对象，并在原厂 C1 采样。该 Android 快照的 drivers、fs、
security、kernel 目录未见下表这些 MYT 私有名称。相同文件或接口只能说明可以复用，
无法判定厂商从哪个仓库派生。

| 项目 | 参考和本分支实现 | 验证边界 |
| --- | --- | --- |
| SELinux | TinkerBoard 的 security/selinux/Kconfig、hooks.c 和 kernel/nsproxy.c 与 Linux 基线一致。selinuxfs.c 只换了 VMA 标志写法。Android Common android14-6.1 也没有 SECURITY_SELINUX_NS。策略空间来自前述独立移植 | 原厂新 PID 空间中重挂的 selinuxfs 有独立设备号；单独换 mount 空间不够。AOSP 负责用户态加载 |
| Binder | 原厂有 binder_set_nice，和 Linux 基线一致。Android 分支另有 binder_do_set_priority、binder_transaction_priority 和 vendor hooks，本分支保留 Linux 版本 | 两个 Binder 服务管理器和跨进程调用通过，不代表所有调度行为一致 |
| [common_qcwcn](../../../../drivers/net/wireless/mac80211_hwsim.c) | 两个 BSP 的 mac80211_hwsim.c 和 .h 完全一致。WLAN_VENDOR_QCWCN 复用同一模拟器，选择 C1 的类名、设备名和 Generic Netlink family。与标准 HWSIM 配置互斥 | 真机与 VM 的 CNSS_PCI v1、最大属性 25、GET_RADIO 返回 phy0/phy1、各一信道、支持 P2P。不是高通物理网卡；未测 Android Wi-Fi HAL 或射频 |
| [mytfs](../../../../fs/mytfs/mytfs.c) | 共享 OverlayFS 的 VFS 实现，独立的目录挂载类型 erofs、类型值 0xe0f5e1e2、扩展属性和八个模块参数。原厂未列出 Android 分支的 override_creds 参数 | 真机临时目录与 VM 验证硬链接复制、重命名、白化删除和底层文件不变。仅 VM 改过参数，验证不影响 Docker 的 overlay。未复刻原厂挂载显示定制；不支持标准块 EROFS |
| [xh2a_drv](../../../../drivers/pci/houmo/xh2a_drv.c) | Houmo 加速卡，不是 RK3588 的板载 NPU。扫描 1f6b:0c00、1ec8:0c00，计数见 xh2a_ctl0/detected_functions。控制节点接受 24 字节加锁和解锁请求 | 真机未装卡，掩码 0 返回成功，1 返回 ENODEV。存在匹配硬件时非空请求返回 EOPNOTSUPP。无 PCI 绑定、卡锁、固件、IPU、HDMA、RPMsg 或运行时电源管理 |
| hide_lsm、time_spoof_lsm | 不实现这两个私有 LSM。标准 Linux mount 和 time namespace 用于挂载和时间域隔离，后者可隔离 monotonic/boottime 偏移，不虚拟化 CLOCK_REALTIME | VM 实测私有只读挂载不传播、时间空间不同、实时时钟共享。没有改变系统时钟，也不能据此推断与私有钩子等价 |

Android 用户态可参考 AOSP 的
[first_stage_init.cpp](https://android.googlesource.com/platform/system/core/+/refs/heads/android14-release/init/first_stage_init.cpp)
和 [selinux.cpp](https://android.googlesource.com/platform/system/core/+/refs/heads/android14-release/init/selinux.cpp)：
挂载 selinuxfs、进入 selinux_setup、读取和加载策略、设置执行模式。VM 的测试版
/init 只核验内核接口。四份样本策略均能装入，但日志中的未知权限仍按策略拒绝；
没有运行 Android 整套服务或验证每条授权。

TinkerBoard 还提供 net/netfilter/xt_quota2.c、drivers/misc/uid_sys_stats.c 和
drivers/usb/gadget/function/ 下的 f_accessory.c、f_audio_source.c。
原厂配置中存在这些选项，仅凭配置不能确认原厂链接或容器实际使用，暂列为候选。

## 哪些取决于板子和 vendor 镜像

| 能力 | 兼容对象 |
| --- | --- |
| DMA-BUF、DMA heaps、sync_file | Linux 共享缓冲区和同步机制。分配器给出 FD，GPU、显示和视频驱动导入同一块内存，fence 表示操作完成。正式配置选择 Rockchip Android 的四个 system 和两个 CMA 出口，见下文。仅设备名一致不足以保证缓存一致性和设备可访问性 |
| Mali、DRM、IOMMU | Mali 用户态库要匹配 /dev/mali0 的 ioctl 版本和 CSF 固件。用 Rockchip `6a5516669040f4734b5a17bf347c5d78977498a5` 的 g18p0 / UK 1.18 适配该接口，见 `7399c9cdf`。DRM 提供显示接口，IOMMU 映射设备地址。gpu_mem_total 是统计事件，不负责绘制 |
| MPP、RGA、OP-TEE | Rockchip MPP 供视频编解码；RGA 做图像拷贝、缩放和格式转换；OP-TEE 提供可信应用通信。真实能力取决于设备树、固件、用户态库和服务是否匹配 |

换全志等 SoC 时可复用 Binder、ashmem、策略隔离和存储测试；图形与媒体路径要按
新板 BSP 和 Android vendor HAL 重新匹配。重命名设备节点无法转换 ioctl 协议。
QEMU 测试覆盖接口和选定的拒绝行为，不能代替板端 Android 开机、显示和编解码验收。

## C1 的 Rockchip DMA heaps

在 `drivers/dma-buf/heaps/`，Rockchip Linux 基线就包含
[rk_system_heap.c](https://github.com/rockchip-linux/kernel/blob/b4ef083dc0c3608e744deabb43dc6b781aadbe6e/drivers/dma-buf/heaps/rk_system_heap.c)
和 [rk_cma_heap.c](https://github.com/rockchip-linux/kernel/blob/b4ef083dc0c3608e744deabb43dc6b781aadbe6e/drivers/dma-buf/heaps/rk_cma_heap.c)，
但基线 Makefile 选择通用文件。原厂 6.1.141 的 `modules.builtin` 和内核初始化符号
都指向 `page_pool`、`rk_system_heap`、`rk_cma_heap`。这些是内建对象，
不用加载同名 .ko。不要同时开启另一个框架 `DMABUF_HEAPS_ROCKCHIP`。

选用 TinkerBoard 公开 Rockchip Android 内核的
[同步回收版本](https://github.com/TinkerBoard-Android/rockchip-android-kernel/tree/fb2d52f3411303705fbe69b532c2dc94458de9d4/drivers/dma-buf/heaps)
作为驱动移植参考，宿主仍基于 Rockchip Linux 6.1.141。该参考快照当时是
6.1.118；两个驱动的初始化行号 824、619 和原厂一致。较新的
[Android 6.1.141 快照](https://github.com/TinkerBoard-Android/rockchip-android-kernel/tree/8ff520d9f64b84f9789f591fa180454a2c861dd4/drivers/dma-buf/heaps)
保留相同 CMA 文件，system 则已改用异步工作队列。原厂释放函数直接清零并归还页池。
这些证据能区分两种回收路径，不能确定 MYT 的私有提交。

- [Kbuild](../../../../drivers/dma-buf/heaps/Makefile) 仅在 C1 和 PAGE_POOL
  同时启用时选择 RK 驱动。旧的无页池实验配置继续用通用驱动。
- [system](../../../../drivers/dma-buf/heaps/rk_system_heap.c) 默认按 8/4/0 阶分配；
  4 KiB 页且启用 SWIOTLB 段限制时上限为 6 阶。RK3588 通过 SiP 读 DDR 地址映射，
  将零阶页按最多八个 bank 交错排列。无固件映射时使用默认位移 12、掩码 7。
  普通区与 DMA32 分池，同区缓存与写合并出口共用页池，统计只计一次。
  按 [Rockchip 修复](https://github.com/rockchip-linux/kernel/commit/1f5d7a391647193768b3e72a510fb2debc737d13)
  去掉 DMA32 分配的 HIGHMEM 标志，并校验块末地址。保留 ION 连续分配及非整块尾页处理。
- [CMA](../../../../drivers/dma-buf/heaps/rk_cma_heap.c) 的两个出口共用默认 CMA 区。
  NO_GKI 的 GET_PHYS 只接受同一缓存 CMA 堆导出的 FD。两个驱动在配置好 DMA
  设备后才允许分配，写合并出口在导出缓冲区前检查首次 DMA 映射结果。
  保留 Linux BSP 的内建堆生命周期，未引入 Android 的动态堆注销接口。

QEMU 检查 4 KiB 和 283 页缓冲区、非整页长度、偏移重映射、越界拒绝、
CMA FD 归属和页池复用。它不验证真实的 SiP 返回值、GPU/MPP 导入或 DMA 一致性。

## C1 触摸、按键和客户端

[lginput](../../../../drivers/lginput/lginput.c) 按原厂主机接口独立实现。
原厂内嵌配置虽写 LGINPUT=n，内建清单、初始化符号和实机 evdev 却都有它。
集成配置显式启用。原厂按私有实例状态选设备；这里用独立次设备号，
不用修改公共 evdev。两边都提供 0–29 号的 LG TouchScreen 和 LG KeyBoard。
总线号为索引，厂商号从 0x1234 / 0x1235 起，产品号从 0x5678 起，逐组递增。
控制器和 evdev 由宿主绑定；不要根据 event 后缀或 Binder 编号推断输入索引。

- 第 0 组为 /dev/myinput，后续为 /dev/myinput1 至 /dev/myinput29。
  [映射工具](input-map.c) 把选中的控制器映射为容器的 /dev/myinput。
  仅在镜像或配套服务需要时使用。槽位分配、设备权限由启动器负责。
- 控制节点以一次 write 提交完整 81 字节。**成功返回 0**，不要循环补写。
  长度不对时也返回 0 且不处理。read 请求 81 字节会复制本组最近的帧。
  最后一个写端关闭时释放按键和触点并清除缓存。尺寸保留，启动器应先设定它。
- 首字节 1 是按键：随后为编号 1–5（音量加、音量减、返回、主页、菜单）
  和按下标志，零为松开。首字节 2 是触摸：后接十条 8 字节记录，
  依次为有效标志、触点号 1–10、动作 1 按下或移动 / 2 抬起、大小、
  小端 16 位 X、Y。跟踪 ID 为触点号减一。整批只同步一次。
- 初始 X/Y 最大值为 720/1280。ioctl 0x40087201 接收两个 u32 最大值。
  自建驱动拒绝无效编号、动作和超过 16 位或为零的尺寸。
- 原厂 Q14 V3 试验在框架就绪后，仅看到 /dev/input/event0 为 pmic_pwrkey；
  没有给容器传入 myinput。宿主 myproxy 持有 uinput 描述符。不能从这一点
  推断远程操作一定经过哪个设备，或把客户端 LGCtrlV01 报文直接写入控制节点。
  同测只比较原厂设备元数据；主动事件和隔离断言限于 QEMU。

[板端导入测试](media-import.py) 在原厂 C1 识别 renderD128 为 rockchip、
renderD129 为 rknpu。六个 heap 均可向两个 DRM 节点、RKVDEC、RKVENC 和
Mali 导入同一 FD，释放后 CPU 数据一致。Mali 测试只导入并释放待映射对象，
不提交 GPU 作业。此结果属于原厂板；自建内核仍需板端复测。
