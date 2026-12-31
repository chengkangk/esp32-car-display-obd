---
name: obd-material-flash
description: 为 ESP32-S3-Touch-AMOLED-1.75-B OBD 车载圆屏选择车辆素材、打包 JPEG、通过 USB 安装 SD 素材并回读校验，按需安全烧录 OBD 应用固件。适用于 OBD 换车、指定车型烧录、首次四包部署或单独更新轮毂、刻度、Perfect。仅用于 esp32-car-display-obd。
---

# OBD 素材选择与烧录

在 `E:\project\esp32-car-display-obd` 使用中文。先读当前 AGENTS.md、product.json 和 Git 工作区状态，确认入口为 `firmware/obd-1.75b`。保留已有修改，不自动提交。只用本仓库 OBD 工具和独立产物，不调用 1.8 V2、三车版或旧 S3 流程，不用 QOI。

## 先确定用户目标

- 只看、选材或预览时不打开串口。只点名技能而未说明目标时，先列候选，询问车型和操作。用户已明确指定素材和操作时直接执行，不重复确认。
- “换车”“烧录这套车辆素材”默认为通过 USB 仅更新 SD 的 `car`，保持当前固件与三个仪表包。只换轮毂、刻度、特效时分别使用 `wheel`、`gauge`、`perfect`，可组合。
- “仅烧录固件”只更新应用。“新机完整部署”“烧录固件和全部素材”执行应用更新及四包安装。只要求固件和车时，SD 范围仍仅为 car。已知旧固件不支持 OBDUSB 或新尺寸时，说明升级需要，未获应用写入授权不得自行刷机。
- 所有编译、打包验证、设备操作及验证命令按仓库规则委派专用 tester（gpt-6-luna，high）。明确目录、当前版本、命令范围、验收条件、日志路径、硬件权限。单个代理独占设备和构建目录，禁止再委派、改源码配置。仅进行所需验证。每次用全新的 `artifacts/<日期>-obd-<车型>-attempt-<序号>` 作为 $run。失败时先诊断，不覆盖旧记录。

## 选择与准备

1. 用本技能目录内的 `scripts/list_materials.py` 从仓库根目录只读列出候选。无参数扫描 assets/source、car-material、assets 下压缩包和 artifacts 下的 OBD 成品车辆包。指定来源时只传用户提供的路径，可带空格。旧版目录只在明确指定时作为原图来源。清单不代表包已通过校验。
2. 按车型和实际帧序列合并重复候选，注明目录、帧数、尺寸或版本差异。压缩包先看目录内容，排除 clock、图标、刻度及轮毂。不要把同车的旧包和新包误当不同车型，也不根据名字或修改时间擅自选车。尚未选定时给简短编号选项，等用户选择，保留前一条请求中的写入范围。
3. 在 $run 下独立暂存。压缩包先检查路径，拒绝越界及链接，不执行包内脚本。只把同一辆车的一组连续数字帧放在 $car 下，避免递归混入其它 JPG。必要时复制并把 .jpeg 后缀规范为 .jpg。发现漏帧、重号、多个序列、方向不明或不支持的格式，指出具体问题后再决定。保留原件，不擅自抽帧。打包器自然排序并保留首帧、倒序其余帧，不二次倒序。新素材抽看首帧及后续不同角度，核对车型、朝向和裁切。
4. 复用已选的 `OBDSD001` 包时，$root 指向包含 cars 或 obd 的目录，清单位于同级，例如 card 和 card.json。核对清单、素材来源和所选版本。禁止使用同名的其它产品包。需要生成时按实际选择执行以下命令，变量均从本次任务取得。

```powershell
$root = Join-Path $run 'card'
python tools/prepare_obd_material.py --car $car --output $root
```

- 当前 448×368 的 MR2 中等尺寸用 `--mr2-medium`，输出 368×272，约为原展示大小的 121%。常规车型默认 360×250。当前 MR2 中等包可优先检查 `artifacts/obd-auto-121/card`，旧的完整目录可能带有小尺寸 MR2。
- 完整打包追加 `--design $design`，其下有 obd 和 刻度 两个解压目录。轮毂取 obd/轮毂/x 的 360 帧，刻度以 刻度/刻度 的 49 个状态为准，Perfect 取 obd/p的特效 的 33 帧。车辆和轮毂用 JPEG，刻度和特效用无损透明像素。优先复用已核对的仪表包，例如 `artifacts/obd-sd-dashboard/card`，可与车辆包分两次指定 root 和 --only，不能让旧车包覆盖新选择。
- 现有打包器需要 --car。只更新仪表时优先从对应成品目录选择，确实需要生成时可用本仓库车辆源在新目录临时配套生成，限定安装目标。不要将固定 MR2 720 帧的测试用例套到别的车型。
- 写前按安装脚本 `load(root, manifest, name)` 的离线逻辑预检全部计划包，尤其在完整部署的固件写入前。核对 SHA-256、帧数、包头、尺寸、索引和分帧 CRC。只有准备任务时到此停止，报告路径和摘要。

## 设备与应用

执行硬件操作前核对授权。枚举当前 COM，实时识别芯片、MAC 和 Flash 容量，结合实物或匹配的板卡记录确认 1.75-B。不得把历史端口、MAC、地址当作当前实测。多台无法区分或身份不符时停止写入。按环境选择含 pyserial、esptool 的 Python，本机可用本仓库 tools/obd-host 作为进程级 PYTHONPATH。

```powershell
python -m serial.tools.list_ports -v
python -m esptool --port $port flash-id
```

只更新 SD 时跳过以下应用步骤。需要固件时首选本仓库当前版本的已核验镜像，有影响镜像的变化再构建。构建与启动采集分别计时。

```powershell
pwsh -NoProfile -File tools/build_obd_app.ps1 -Action build
```

复用匹配实测 MAC、容量和板型且完整性通过的本板整片备份。缺少可用备份才新建并验证，$backupDir 必须是新路径。当前配置与旧备份不同本身不触发重备份。

```powershell
python tools/backup_obd_device.py --port $port --expected-mac $mac --expected-flash-mb $flashMB --output $backupDir
```

$backup 指向选定的 manifest.json。只用以下入口写匹配实测分区表的 factory 应用。核对备份与镜像、实时分区表、写前写后实际擦写范围外摘要（含未写尾部）和 esptool 唯一一次应用 MD5。保留分阶段耗时。校验不符、安全状态异常或操作失败即停止后续写入，不整片擦除、不写引导区或分区表。

```powershell
python tools/flash_obd_app.py --port $port --expected-mac $mac --backup $backup --app build-obd/car_display_obd.bin --output "$run/flash.json"
```

## 安装与核验

安装器会复位并在启动窗口核对 MAC。$packs 为授权部分的 PowerShell 字符串数组，例如仅换车用 `$packs = @('car')`，全部用 `@('car','wheel','gauge','perfect')`。始终显式传 --only。每组用不同 $record，单独留存日志。

```powershell
python tools/install_obd_sd_material.py --port $port --expected-mac $mac --root $root --only $packs --output $record
```

检查退出码、complete、实际路径集合及逐包 verified、字节数、sha256 和 sd_readback_sha256。设备同步关闭临时文件，读回完整内容核对 SHA-256 后才替换正式文件。中断后根据已完成记录和故障原因只补未成功的包。不要格式化、删除其它文件、盲目重试或因握手失败直接升级固件。

应用或素材写入成功后执行一次有界启动采集，记得释放串口。

```powershell
python tools/capture_obd_startup.py --port $port --seconds 15 --output "$run/startup.log"
```

核对所选包的加载路径和实际帧数、UI ready、panic、重启、解码错误及其它缺包。最终用中文简报所选车型、板卡身份、写入范围、实际回读、耗时和证据链接。分开说明固件校验、SD 回读、启动与实物验收。没有实物反馈不能声称画面、方向、手势或流畅度已通过。
