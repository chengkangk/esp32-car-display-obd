# ESP32 Car Display OBD

本仓库用于 **ESP32-S3-Touch-AMOLED-1.75-B** 的 OBD 汽车摆件产品。基础产品继续在独立仓库维护；本仓库的开发、配置、构建、素材和发布互不自动同步。

## 当前状态

2026-11-03 建立独立工程并完成第一轮原型。2026-11-04 完成本板整片备份、仅应用区首次试烧及启动日志验证。新入口 `firmware/obd-1.75b` 包含独立 OBD 核心、手机网页和圆屏界面，首次试烧使用 MR2 的 720 帧汽车素材与 8 帧中央动画。当前开发版已改为独立 SD 卡素材包和双仪表，尚未烧录验收。设备按充电口朝下使用。真实 OBD 尚未接入，其他交互与长期表现尚未验收，当前处于原型阶段。开发进度见 [原型开发](docs/obd-development-2026-11-03.md)，本板证据、备份及实物反馈见 [首次试烧](docs/obd-first-flash-2026-11-04.md)。

- 来源提交：`0babe97552103a3295fad2a29f7969b9496fe506`。
- 来源分支：`codex/multiple-car-apps-2026-11-03`。
- 产品信息与迁移范围：[product.json](product.json)。
- 需求基线：[OBD 需求分析](docs/OBD需求分析文档-20261103.md)。
- 仓库维护规则：[AGENTS.md](AGENTS.md)。
- 分离记录与后续入口：[双产品仓库分离记录](docs/repository-split-2026-11-03.md)。

## 1.75-B 开发版 SD 素材

固件启动时通过本板 BSP 挂载 SD 卡，关闭挂载失败自动格式化。四个包独立读取，缺包时检查对应文件并重启。车辆与轮毂使用基线 JPEG，刻度与特效使用 zlib 压缩的 BGRA 像素。文件使用本板的 `OBDSD001` 格式，即使路径同名也不能直接使用其他板型的素材包。

| 卡根目录下的路径 | 内容 |
|---|---|
| `cars/frames.carpack` | MR2 720 帧，保留首帧并倒序其余帧 |
| `obd/wheel.bin` | 320×320 轮毂 360 帧 |
| `obd/gauge.bin` | 466×466 刻度 49 帧，目标位为第 30 帧 |
| `obd/perfect.bin` | 466×466 透明特效 33 帧，按 3 秒播放 |

在本仓库中把两个压缩包分别解到同一设计目录下的 `obd` 与 `刻度` 子目录，保留包内目录层级。以下命令需要 Python 和 Pillow，只生成本地文件，输出目录使用新路径。

```powershell
python tools/prepare_obd_material.py --car assets/source/obd-mr2-2026-11-04/car --design artifacts/obd-design-20261231 --output artifacts/obd-sd-dashboard/card
```

生成的 `card` 目录对应卡根目录，同级 `card.json` 记录帧序及 SHA-256。仅换车时省略 `--design` 并指定新输出目录，只需更换车辆包。固件构建不再传入素材包。

当前 MR2 中等尺寸版本使用 448×368 原图，在电脑端等比例缩至约 121% 的原展示尺寸并去掉顶部黑边，输出 368×272 JPEG。设备按原像素显示，不在播放时做缩放。其它车型默认仍输出 360×250。重新生成当前车辆包可以使用以下命令：

```powershell
python tools/prepare_obd_material.py --car assets/source/obd-mr2-2026-11-04/car --mr2-medium --output artifacts/obd-auto-121/card
```

持续旋转时，串口约每 3 秒报告一次 `car UI frames`、统计时长、SD 读取含 CRC 的平均耗时和 JPEG 平均解码耗时。帧数表示 LVGL 接收的新车辆帧数，面板实际刷新率需要另外测量。

### 通过 USB 安装到板载 SD 卡

使用带安装功能的 1.75-B 固件、可写的 FAT 卡和带 pyserial、esptool 的 Python 环境。先枚举串口，核对实测设备身份，将本次确认的端口和 MAC 分别赋给 `$port` 和 `$mac`。关闭串口监视器后执行以下命令，输出记录使用新文件名。

```powershell
python tools/install_obd_sd_material.py --port $port --expected-mac $mac --root artifacts/obd-sd-dashboard/card --output artifacts/obd-install.json
```

默认安装四个包。可用 `--only car` 单独换车，或用 `--only wheel gauge perfect` 更新仪表。工具先核对本地清单、包头、帧索引和分帧 CRC，然后复位设备并在素材打开前通过 USB 握手。正常连接电脑启动时，固件会等待约 1 秒。安装期间界面尚未启动，请保持供电。

每个文件独立提交。设备将分块数据写入同目录的 `.obdpart` 临时文件，同步并关闭后重新打开，核对索引和完整 SHA-256。成功后才改名为正式文件，旧包保留一份 `.obdprev`。若两次改名之间掉电，启动时会尝试恢复旧包。传输中断后，已完成的文件仍然有效，未完成的临时文件不会参与播放。可根据输出记录用 `--only` 重传剩余文件。安装结束后重新启动，检查 `obd_sd` 日志中的各文件帧数以及 `UI ready`。

从 SETTINGS 选择 RPM，左右滑动切换数字与轮毂仪表，单击打开 SETTINGS。长按 1 秒编辑 Perfect，点选数字后上下滑动逐位调整，再长按 1 秒保存并返回原仪表。车辆页的左右滑动保留给 Auto 和 Touch。

## 开发入口

打开 `esp32-car-display-obd.code-workspace`。工作区只打开本仓库，不预设串口、构建目录或烧录任务。

新原型使用 ESP-IDF 6.0.2、厂家 BSP 3.0.1 和 LVGL 9.4.0，构建目录固定为本仓库 `build-obd`。`tools/build_obd_app.ps1` 只提供 `build`、`menuconfig`、`reconfigure`、`size`，不提供烧录操作。工具链可共享已安装版本，产品依赖、sdkconfig 和构建缓存独立保存。

在设备的 **Settings → Wi-Fi** 打开 WLAN 页面。开启 Wi-Fi 后，页面会扫描附近网络，右上角可以刷新列表。点选加密网络后，用屏幕键盘输入密码并按确认键连接。连接成功后，设备保存网络配置，Wi-Fi 开关状态也会跨重启保留。`menuconfig` 中的 SSID 和密码可作为开发时的初始配置，存于被忽略的 `build-obd/sdkconfig`。

新板专用部署入口为 `backup_obd_device.py`、`flash_obd_app.py` 和 `capture_obd_startup.py`，均要求显式指定目标；烧录入口要求本板已验证备份并只写实测 factory 应用区。整片读取优先采用本次已成功的 esptool 官方 CLI + legacy stub1 +921600 连续读取，再由备份入口 `--import-read` 核对本地/设备摘要并生成 manifest；分块入口仅用于排查。构建输出中的通用 `idf.py flash` 命令会包含其他分区，不能用它替代本次受保护应用更新流程。后续设备会话仍重新识别，不固定使用本次 COM15。

用户已确认充电口朝下时方向与基本点击正常，Auto 明显流畅。2026-11-05 用户补充发现底部仍有白边，当前实物状态见产品配置与试烧记录。

继承的 `firmware/s3-car-app`、相关 BSP 补丁和历史文档仍属于 **1.8 V2 来源实现**，仅供移植参考，不代表支持 1.75-B。旧 S3 构建、应用烧录、整片备份、SD 安装和 QOI 生成入口已在本仓库禁用，待新板适配时建立对应入口。

新板采用 1.75 英寸 466×466 圆屏，硬件适配应以该型号官方资料及实际设备为准：[官方产品资料](https://www.waveshare.com/esp32-s3-touch-amoled-1.75.htm)。Flash、PSRAM、MAC 和分区布局尚未实测，不继承旧板的设备信息和烧录地址。

## 独立维护

- 本地仓库不配置远程地址，不会直接向基础产品远程推送。后续发布到单独远程仓库。
- 厂家源码、下载组件、生成资源和构建目录必须在本仓库独立准备，不链接回基础产品的可写目录。
- 可以共用工具链安装；工具链不等于产品构建缓存，准备环境时应按本仓库重新配置。
- 未复制旧设备备份、烧录产物、构建缓存、工具链及旧板被忽略的厂家源码。
- 当前 Clock 的 8 张源图片和 8 个 RGB565 文件仅作为本地参考副本保留，仍遵守素材忽略规则；不代表完成圆屏适配。汽车 JPEG/QOI 包未迁移。
- 公共问题按需人工移植修复，分别进行必要验证和发布，不自动同步两个仓库。

基础产品原 README 和操作规范已保存在 `docs/base-product-readme-2026-11-03.md` 与 `docs/base-product-agents-2026-11-03.md`，仅作为历史资料。本文及本仓库 `AGENTS.md` 是当前入口。
