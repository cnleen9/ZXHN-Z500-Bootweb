# ZXHN Z500 Bootweb

面向 **ZXHN Z500（ZX279128S）** 的独立裸机恢复/刷写程序（bootweb v2）、P3 引导 shim 与配套工具/文档。理论支持中兴 Z50X 系列所有机型。

Bootweb 不依赖原厂 U-Boot 的网络和存储代码：自带 ZX279128S SPI-NAND、GMAC/PHY/MDMA、lwIP、HTTP 服务、白名单 Flash 写入和备份能力，可在原厂 U-Boot 不工作的情况下通过槽 C 冷启动，用于原厂固件恢复、ZWRT 刷写/升级、分区备份和原厂 ↔ ZWRT 切换。

> ⚠️ 本项目的写入路径只允许固定白名单区域，但刷机仍有风险。首次操作前请完整阅读 [docs/installation.md](docs/installation.md) 并做好整片备份。已实机验证 ZXHN Z500 / ZX279128S + W25N01GV 128 MiB SPI-NAND；理论支持中兴 Z50X 系列所有机型，但其他机型刷机前仍需确认对应的硬件布局、Flash 型号和分区头页，不要盲目刷写。

## 兼容范围

- **已实机验证**：ZXHN Z500（ZX279128S + Winbond W25N01GV 128 MiB SPI-NAND），对应 ZWRT 板型 `zte_zxhn-z500`。
- **原厂固件**：支持 ZXHN Z500 原厂固件——保留槽 B → 原厂 stage2/U-Boot → 原厂 Linux 的正常启动链，支持从原厂固件刷入 bootweb、启动原厂固件以及从 ZWRT 切回原厂；bootweb 不修改原厂 `kernel1` / `rootfs` 分区。其他 Z50X 机型需先确认原厂分区布局。
- **理论兼容**：中兴 Z50X 系列机型。未实机验证的 Z50X 机型需确认 Flash 型号/容量、分区布局、`mtd1` 头页和 cspboot 双槽结构后再刷写，不保证开箱即用。
- **固件兼容**：安装/升级/切换面向 [fxfall/ZWRT](https://github.com/fxfall/ZWRT) 仓库生成的 Z50X 系列标准 `*-squashfs-sysupgrade.bin`（当前实机验证 ZXHN Z500 固件）。
- **明确不支持**：硬件布局或 Flash 未确认的其他机型；不同机型的 `.bwbak`、`mtd1` block1 镜像和 bootweb 镜像不要混用。

## 功能概览

- **独立裸机运行**：不依赖 U-Boot API；通过 P3 shim 从槽 C 冷启动，或由 U-Boot TFTP 加载到 RAM（`0x43000000`）运行。
- **原生硬件驱动**：zx-qspi + Winbond W25N01GV SPI-NAND 读写/擦除；GMAC/PHY/MDMA 网络驱动；串口控制台与 `bw_*` 命令。
- **网络管理面**：lwIP 2.x，当前为 **WAN 口 DHCP 客户端 + HTTP :80**（固定 LAN-only `192.168.1.1` 尚未切换）；进入时蓝灯 200 ms 闪烁，网络/HTTP 就绪后蓝灯长亮。
- **标准固件直接升级**：直接上传标准 `*-squashfs-sysupgrade.bin`，不新增专用包装格式；校验 `CONTROL` 板型、kernel uImage、rootfs squashfs 等后写入 `openwrt → kernel2 → slot2_vhdr`。
- **整片/分区备份**：`GET /api/backup/full` 下载 `.bwbak`（128 MiB + 8 KiB footer，16 区域表 + 1024 块 CRC）；`GET /api/backup/part/<name>` 单分区流式下载；主机工具 `bootweb-v2/tools/verify_bwbak.py` 可验证并提取分区。
- **原厂 ↔ ZWRT 切换**：备份/恢复 Slot 1 版本头（`BWMETA`），写回/擦除 Slot 1 提交块，切换前做 kernel/fs CRC 预检。
- **bootweb 自升级**：上传 ZSWC v2 槽 C 镜像到 `/api/bootweb/upgrade`；校验头/payload CRC，先写后续块并回读，最后写首块头页；不触碰 `BWMETA`；中途断电由 shim 自动回退槽 B。
- **中文精简 Web UI**：单页 HTML（gzip 约 5.6 KiB），支持上传进度、状态/日志、分区下载、启动切换和自升级。
- **安全约束**：16 个固定 Flash 区域白名单 + 编译期静态断言 + 运行时布局自检 + 擦除/写入原语对齐与边界检查。

## 仓库结构

```text
.
├── bootweb-v2/              # 裸机 bootweb v2 源码与工具
│   ├── src/                 # 裸机 C 源码（启动、SPI-NAND、GMAC/PHY、lwIP、HTTP、升级、备份）
│   ├── include/             # 头文件与 lwIP 配置
│   ├── web/index.html       # 中文单页 Web UI
│   ├── tests/host_tests.c   # 主机侧布局/解析/备份单元测试
│   ├── tools/               # build_wsl.sh、test_host.sh、build_ui.py、mk_zswc.py、verify_bwbak.py
│   └── third_party/lwip/    # lwIP 2.x（保留上游 COPYING）
├── shim/                    # P3 chain-load shim 源码与打包脚本
│   ├── shim_p3_bootweb.c    # reset / 串口 'b' 门控、槽 C 校验、槽 B 回退
│   ├── shim.ld.in
│   ├── build_shim.sh
│   └── pack_mtd1_block1.py  # 打包 2 KiB 原厂头页 + 4 KiB shim 页
├── tools/
│   └── flash_bootweb_uboot.py  # 通过原厂 U-Boot 串口/TFTP 刷槽 C + shim 的辅助脚本
├── docs/
│   ├── installation.md      # 从原厂固件刷入 bootweb（含校验与失败回退）
│   ├── architecture.md      # 引导链、mtd1/槽 B/槽 C、cspboot 双槽规则
│   ├── bootweb-v2.md        # bootweb 功能、Flash 布局、HTTP API、升级/备份/自升级
│   ├── safety.md            # 写入安全审查与残余风险
│   └── testing.md           # 测试流程、验收项与实机结果
├── LICENSE                  # GPL-2.0-only（第三方 lwIP 见其自身 COPYING）
└── README.md
```

## 发布产物（Release）

Release 中提供以下可直接刷写的二进制及校验文件：

| 文件 | 大小 | 用途 |
|---|---:|---|
| `bootweb-v2-slotc.bin` | 114,794 B（`0x1c06a`） | 槽 C 正式镜像（ZSWC v2，2 KiB 头 + 裸 payload） |
| `bootweb-v2-dev.bin` | 112,746 B（`0x1b86a`） | 裸 payload，供 U-Boot `tftp 0x43000000` + `go 0x43000000` RAM 运行/备份 |
| `mtd1-block1-serial.bin` | 6,144 B（`0x1800`） | `mtd1` block1 打包文件：原厂 `128s` 头页 + 4 KiB P3 shim 页，支持 reset / 串口 `b` 进入槽 C |

每个 release 同时附带 `SHA256SUMS` 和打包压缩包；请以 release 页面附件与 `SHA256SUMS` 为准。当前版本的构建标识为 `v2-stage-b`：

- `bootweb-v2-slotc.bin`：SHA256 `921FAF350083E1F0BBF8423CDDC536E4A57B9A97E392705F562B8879B97E31A2`，payload 长度 `0x1b86a`，payload CRC32 `0x25db9559`，头 CRC32 `0x3b5b3629`
- `bootweb-v2-dev.bin`：SHA256 `B2D7ABF9082A319A2E6C9398DC369958979170A75B486E0E972AC9BA8A979B92`，CRC32 `0x25db9559`
- `mtd1-block1-serial.bin`：SHA256 `15BAC9AA92289152E01123F957650B09575FA3EC381280FC16622E6F48CFB225`，CRC32 `0x87b4202a`

## 快速开始

### 1. 从原厂固件首次刷入

完整步骤、擦写边界、校验命令和失败回退见 [docs/installation.md](docs/installation.md)。要点：

1. 原厂 U-Boot 下先只读确认槽 B 头 `128s` 且 payload CRC32 为 `0x5523f32e`；
2. 用 `bootweb-v2-dev.bin` RAM 启动一次 bootweb，下载并校验整片 `.bwbak` 备份；
3. **先写槽 C，`cmp.b` 通过后再写 `mtd1` block1 shim，`cmp.b` 通过后才重启**；
4. 刷完后默认上电仍走槽 B 原厂启动；按住 reset 上电/复位并保持约 2 秒（直到串口打印 `RESET PRESSED` / `probing slot C bootweb`），或 shim 提示 `press 'b'` 后约 2 秒内串口发送 `b`，才进入槽 C bootweb；
5. 原厂 U-Boot 的 boot-mode 密码为 `5cE080@fyBD`（适用于 ZXHN Z500 原厂固件；若设备版本不同，以实际提示/备份资料为准）。

### 2. 主机侧校验与测试

```sh
# 校验整片备份，并可选导出分区
python3 bootweb-v2/tools/verify_bwbak.py z500-full.bwbak --list
python3 bootweb-v2/tools/verify_bwbak.py z500-full.bwbak --extract mtd1_bootloader mtd1.bin

# 主机单元测试（可选传入真实 sysupgrade 固件做解析测试）
sh bootweb-v2/tools/test_host.sh [path/to/squashfs-sysupgrade.bin ...]
```

### 3. 构建 bootweb

需要 ARMv7 musl 交叉工具链（开发时使用 ZWRT/OpenWrt `arm-openwrt-linux-gcc`）、`python3` 与主机 `gcc`。默认工具链路径为 `bootweb-v2/tools/build_wsl.sh` 中的 `/root/zwrt/...`，可通过 `TC=...` 覆盖：

```sh
TC=/path/to/arm-openwrt-linux/bin sh bootweb-v2/tools/build_wsl.sh
```

产物位于 `bootweb-v2/build/`：

- `bootweb-v2-dev.bin`：裸 payload
- `bootweb-v2-slotc.bin`：`ZSWC v2` 槽 C 镜像（2 KiB 头 + payload）

### 4. 构建 shim 并打包 mtd1 block1

```sh
TC=/path/to/arm-openwrt-linux/bin sh shim/build_shim.sh
python3 shim/pack_mtd1_block1.py hdr_page.bin shim/build/shim_flash_bootweb.bin mtd1-block1-serial.bin
```

`hdr_page.bin` 为原厂 `mtd1` 的 `0x20000..0x207ff` 2 KiB 头页（要求 `+0x10` 为 `128s`），可从刷前 `.bwbak` 的 `mtd1_bootloader` 提取或从槽 B `0x7f00000` 读取。`pack_mtd1_block1.py` 将 shim 填充到 4 KiB 后与头页拼成 6,144 B 的 `mtd1-block1-serial.bin`。

### 5. 使用辅助脚本刷写（可选）

`tools/flash_bootweb_uboot.py` 封装了第 2 步之后的 U-Boot 串口 + TFTP 流程（**不做首次整片备份**，请先按安装文档完成备份并核对文件哈希）：

```powershell
$env:Z500_BOOT_PASSWORD = '5cE080@fyBD'
python tools/flash_bootweb_uboot.py `
  --port COM7 --password $env:Z500_BOOT_PASSWORD `
  --ipaddr 192.168.10.244 --serverip 192.168.10.128 `
  --slotc D:\tftp\bootweb-v2-slotc.bin `
  --shim D:\tftp\mtd1-block1-serial.bin
```

启动脚本后再给设备上电；脚本会等待 `Press 1` 提示并自动完成槽 C → shim 的写入、回读、`cmp.b` 和 `b` 键进入 bootweb。任何一步校验失败会 `BAIL` 退出，此时不要重启设备，按安装文档排查。

## 使用教程

### 1. 进入 Bootweb

刷入 shim 后，每次上电会先运行 P3 shim，由它决定进入槽 C 的 bootweb，还是继续走槽 B 的现有系统：

1. **物理 reset 键**：按住 reset 键再上电/复位，保持约 **2 秒**，直到串口打印 `RESET PRESSED` / `probing slot C bootweb` 后再松开；
2. **串口按键**：不方便按 reset 时，正常上电，在串口看到 `[shim] press 'b' for slot C bootweb (waiting)...` 后约 **2 秒**内发送 `b` 或 `B`；
3. 进入 bootweb 后，串口会输出启动日志，蓝灯先以 200 ms 间隔闪烁；网络和 HTTP 就绪后蓝灯转为常亮（详见 [LED 状态说明](#led-状态说明)）。

不按 reset 也不发送 `b` 时，shim 默认走槽 B，由 cspboot 按当前提交槽启动原厂固件或 ZWRT，不会进入 bootweb。

### 2. 连接管理页面

当前版本的管理面是 **WAN 口 DHCP 客户端 + HTTP :80**（固定 `192.168.1.1/24` 的 LAN-only 模式尚未启用）：

1. 将设备 WAN 口接入有 DHCP 服务器的网络（或测试网段），PC 接入同一网段；
2. 从串口日志中的 `DHCP ip=...`，或在上级路由器 DHCP 客户端列表中找到设备 IP；
3. 浏览器访问 `http://<设备IP>/` 打开 Bootweb 页面；
4. 页面每 5 秒自动刷新状态，右上角「刷新状态」可手动刷新。

### 3. Web 页面操作

#### 3.1 安装 / 升级 ZWRT（「升级 ZWRT」页）

- 选择标准 `*-squashfs-sysupgrade.bin` 原文件（不需要改包名，也不使用 `.zwfw` 包装）；
- 默认勾选「刷写完成后自动重启」，点击「开始升级」；
- 页面显示上传进度，上传完成后会继续校验并依次写入 `openwrt → kernel2 → slot2_vhdr`；如果当前是原厂 Slot 1，最后会自动擦除 Slot 1 提交块并切到 ZWRT；
- 不擦除 `rootfs_data`，保留已有配置；写入过程中不要断电或重启；
- 完成后等待设备重启进入 ZWRT。

#### 3.2 切换原厂 / ZWRT（「启动切换」页）

- **切换到 ZWRT**：点击后 bootweb 先预检 Slot 2 版本头、kernel2 CRC 和 fs 副本 CRC，再擦除 Slot 1 提交块并重启，cspboot 随后选择 Slot 2；接口处理约 1–2 秒，重启后等待 ZWRT 启动完成（约 25–30 秒）；
- **切换到原厂**：点击后写回 512 B 原厂 Slot 1 版本头到 Slot 1 提交块并重启，cspboot 选择原厂 Slot 1；要求元数据 `BWMETA` 中已有原厂版本头备份（首次运行 bootweb 时自动从 Slot 1 提交块备份）；
- 如果元数据中的原厂版本头丢失，可在同一页「补传原厂 Slot1 版本头」上传 512 字节 `vhdr-s1-stock.bin`，bootweb 会用当前 `kernel1` 校验 CRC 后保存到元数据。

#### 3.3 分区备份（「分区备份」页）

- **整片备份**：点击「下载整片备份（约 128 MiB）」，得到 `.bwbak`（固定 134,225,920 B，包含 128 MiB Flash 数据和 8 KiB 校验尾，覆盖全部 16 个区域），当前固件约 12 秒下载完成；
- **单分区备份**：页面下方列出 16 个区域，点击对应「下载」即可只读下载分区镜像（如 `mtd1_bootloader`、`slot_b`、`rootfs`）；
- 在 PC 上校验并提取分区：

```sh
python3 bootweb-v2/tools/verify_bwbak.py z500-full.bwbak --list
python3 bootweb-v2/tools/verify_bwbak.py z500-full.bwbak --extract slot_b slot-b.bin
```

#### 3.4 Bootweb 自升级（「Bootweb 自升级」页）

- 选择与当前硬件匹配的 `bootweb-v2-slotc.bin`（ZSWC v2，2 KiB 头 + payload）；
- 可勾选「写入完成后自动重启」，点击「写入槽 C」；
- bootweb 会校验镜像头/payload CRC，先写后续块并回读，最后提交槽 C 首块，不触碰 `BWMETA` 和系统分区；
- 若写入中途断电，槽 C 头失效时 shim 会回退槽 B 启动现有系统；需要时从原厂 U-Boot 重新刷写槽 C 镜像即可恢复；
- 自升级重启后，按住 reset 约 2 秒（或串口发送 `b`）进入新 bootweb。

#### 3.5 只重启设备

页面状态栏右侧的「重启设备」只执行延迟重启，不修改启动槽或 Flash 内容。

## LED 状态说明

bootweb 使用设备蓝色 LED（GPIO0 line 12，低电平点亮），状态如下：

| LED 状态 | 含义 |
|---|---|
| 蓝色 200 ms 周期闪烁 | bootweb 正在启动/初始化，NAND、网络、HTTP 尚未就绪 |
| 蓝色长亮 | bootweb 的网络与 HTTP 初始化完成，可以访问管理页面 |
| 蓝灯不亮或不闪烁 | 正常上电走了槽 B 原厂/ZWRT 系统，bootweb 未运行；此时 LED 由对应系统控制 |
| 闪烁后一直不长亮 | bootweb 已启动但未完成网络/HTTP 初始化，常见原因是 WAN 未获取到 DHCP 或链路未 up；检查网线和 DHCP，或查看串口日志 |

通过 U-Boot `go 0x43000000` 以 RAM 方式启动 bootweb 时，LED 状态规则相同。

## 文档索引

| 文档 | 内容 |
|---|---|
| [docs/installation.md](docs/installation.md) | 从原厂固件刷入 bootweb：文件校验、整片备份、写入边界、分步命令、刷后验收、失败回退/BTL# 救砖边界 |
| [docs/architecture.md](docs/architecture.md) | SPL → shim → 槽 B/槽 C 引导链、mtd1/槽 B/槽 C 结构、cspboot 双槽选择规则 |
| [docs/bootweb-v2.md](docs/bootweb-v2.md) | bootweb v2 功能、Flash 区域白名单、HTTP API、sysupgrade 解析、`.bwbak`、自升级设计 |
| [docs/safety.md](docs/safety.md) | 写入路径安全审查、布局断言、BWMETA 回读校验、残余风险 |
| [docs/testing.md](docs/testing.md) | 主机单测、RAM/冷启动、备份测速、sysupgrade、槽切换、自升级测试流程与实机结果 |

## 当前状态与已知限制

- 已在 ZXHN Z500 真机验证：槽 B 默认原厂启动、槽 C 冷启动进入 bootweb、WAN DHCP + HTTP、整片/单分区备份、标准 sysupgrade 写入 Slot 2、Slot 1 版本头备份、原厂 ↔ ZWRT 切换、槽 C 自升级、蓝灯指示和高 SPI 时钟。
- **网络管理面当前为 WAN DHCP 客户端**，从串口日志确认获得的 IP；固定 `192.168.1.1/24` + DHCP Server 的 LAN-only 模式尚未切换。
- bootweb 冷启动不依赖原厂 U-Boot 网络初始化；PHY 厂商初始化、SPI 时钟和 LED 由 bootweb 自己完成。
- 不提供对未验证硬件/其他 Flash 型号的兼容性保证；写入接口只接受白名单固定区域，没有任意偏移写接口。

## 免责声明

- 本项目文档中提到的原厂 boot-mode 密码来源于网络公开资料，仅供学习、研究和技术交流使用，相关权利归原权利人所有。
- 本项目仅用于学习和研究，不保证内容的准确性与适用性；因使用本项目造成的任何设备损坏、数据丢失或其他损失，由使用者自行承担。
- 如有侵权，请通过 GitHub 联系 [@cnleen9](https://github.com/cnleen9)，核实后会立即删除相关内容。

## 许可与致谢

- 本项目自有代码：`GPL-2.0-only`，见 [LICENSE](LICENSE)。
- `bootweb-v2/third_party/lwip/` 为 lwIP 2.x，遵循其目录内 `COPYING` 许可。
- 感谢 [fxfall/ZWRT](https://github.com/fxfall/ZWRT) 社区与相关开源工作对 ZX279128S 平台适配的贡献。