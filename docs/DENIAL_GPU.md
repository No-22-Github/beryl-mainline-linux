# Beryl 上的 Denial Mobile 0.7.7-1

桌面使用 PowerVR BXM-8-256、DDK 25.1 和 Vulkan 1.3.303。保留 Debian 包的 Flutter 引擎、界面和设置程序。Denial 合成器和 Wayland Vulkan WSI 的源码版本锁定在 `drivers/denial/build.sh`。

## GPU 隔离与启动

`rootfs/debian13/gpu/` 是单独的文件树。默认 `GPU=auto` 沿用本机已有的
PowerVR 产物。构建基础控制台镜像可设 `GPU=0`，排除 DDK 模块、GPU 固件、
libhybris、ICD、挂载服务和 Denial 启动器。Wi-Fi 仍需原厂固件与校准数据。

`beryl-android-blobs.service` 不再由 multi-user.target 拉起。Pulsar 的
`packaging/beryl/pvr.conf` 和 Denial 的 `10-beryl-libs.conf` 依赖此服务。
服务将原厂 system、vendor 和运行时 APEX 只读挂在权限 0700 的
`/run/beryl-gpu` 下，首次使用后保留至关机。APEX 文件按来源 SHA-256 缓存。
systemd 只在 GPU 客户端的挂载命名空间映射以下路径：

- `/system/lib64`
- `/vendor/lib64`
- `/apex/com.android.runtime/lib64/bionic`

宿主上可有同名空目录。ICD 清单位于 `/opt/beryl-gpu/`，启动器显式设置
`VK_ICD_FILENAMES`。root 可运行 `beryl-gpu-run beryl-vulkan-info`。
该命令用临时 systemd 服务执行指定程序，程序具有 root 权限。
用 `findmnt -N "$(systemctl show -p MainPID --value pulsar)"` 可检查客户端挂载。

已有设备升级时需同步更新 GPU 文件树和 Pulsar 的 `run`、`pvr.conf`。
先备份现有配置，取消旧服务的开机启用链接，移走旧全局 ICD、profile.d 环境文件
及指向旧挂载点的符号链接，重启清除旧挂载。保留 `/vendor/firmware`。
下方的 Denial 部署脚本仅更新应用和兼容库，不能单独完成这次迁移。

## 构建与部署

在已有 Android 头文件、libhybris 源码和 DDK 的环境中，从仓库根目录执行

```sh
CLEAN=1 scripts/build_libhybris.sh
scripts/build_vulkan_icd.sh
scripts/build_denial_gpu.sh
scripts/deploy_denial_gpu.sh root@172.16.42.1
```

最后一步针对已安装 denial 0.7.7-1、beryl-denial 服务和原有 settings.real 的开发机，会重启桌面。程序安装到 /opt/beryl-denial。systemd 仅在服务的挂载命名空间中覆盖启动器、设置入口、q.so、ICD、GBM 和 powervr.ini。开机仍进 TTY，可用 `systemctl start beryl-denial`。另行构建 rootfs 会打包已有产物，只有镜像内已有设置程序时才配置其入口，不自动安装 Denial。

在该开发机上撤销部署可执行

```sh
mv /etc/systemd/system/beryl-denial.service.d/20-beryl-gpu.conf /opt/beryl-denial/20-beryl-gpu.disabled
systemctl daemon-reload
systemctl restart beryl-denial
```

## 真机复测

- 从图标打开设置。检查 deniald 日志中 Stagecraft 选中 PowerVR、Impeller 使用 Vulkan。检查 settings.real 的 /proc/PID/maps 包含 WSI 和 libmpvr.so。原设置入口强制 lavapipe。
- 在 1080×2400 屏幕上从 y=1800 上滑到 550，耗时 0.82 秒。约 1.65 秒内轮询 KMS CRTC framebuffer ID，排除初始等待后，变化间隔中位数 17.07 ms，P95 17.21 ms，无超过 25 ms 的间隔。此指标估计显示更新节奏，无法确认每帧内容都不同。
- 覆盖设置连续收放控制中心，检查图标、背景、文字和停手画面。四次采样中位数约 17 ms，P95 25.7–26.8 ms。最终服务进程无 Stagecraft 提交错误，/proc/pvr/status 的 HWR 计数为 0。仍存在长帧。
- Firefox ESR 临时解包测试中，默认 Wayland 环境 Canvas 2D 与 WebGL 2 像素回读通过，WebGL 使用 llvmpipe。强制 Zink 会崩溃。普通应用不继承合成器的驱动强制选项。没有验证视频解码、游戏或浏览器硬件加速。

## Pulsar 独立验证

Pulsar 通过单独的 systemd 挂载命名空间测试新 GBM 桥。运行
`scripts/build_vulkan_icd.sh` 后，把生成的 `prebuilt/hybris/libberyl_kms_gbm.so`
安装为手机上的 `/opt/pulsar/libberyl_kms_gbm.pulsar.so`。使用
`/etc/systemd/system/pulsar.service.d/gbm.conf` 中的
`BindReadOnlyPaths=/opt/pulsar/libberyl_kms_gbm.pulsar.so:/opt/hybris/lib/libberyl_kms_gbm.so`
限定覆盖范围。删除这个 drop-in，执行 systemctl daemon-reload 并重启 pulsar 即可恢复系统桥。
此变更不需要更换 GPU 固件或内核。

桥接库分别以 pthread_once 解析 GBM 和 libdrm，避免跨线程指针初始化竞态。
PRIME 导出设置 O_CLOEXEC，避免 PTY 子进程 exec 后持有帧缓冲。
导入和直接导出遇到 EINTR 会重试。使用原有预加载顺序，
要求 GBM/DRM 符号在对应库首次调用时可见。
