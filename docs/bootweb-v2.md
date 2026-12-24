# bootweb v2 设计与接口说明

更新时间：2026-12-23  
适用硬件：ZXHN Z500（ZX279128S / W25N01GV 128 MiB SPI-NAND）

## 1. 定位与运行方式

bootweb v2 是一个独立的裸机恢复/刷写环境，不依赖原厂 U-Boot 的网络、NAND 或命令实现：

- **槽 C 冷启动**：P3 shim 校验槽 C 头与 payload CRC 后，将 payload 搬到 `0x43000000` 并跳转；
- **RAM 运行**：在 U-Boot 下 `tftp 0x43000000 bootweb-v2-dev.bin` 后 `go 0x43000000`（用于首次只读整片备份、测试和刷前验证）；
- **默认原厂启动**：不按 reset、串口不发 `b` 时，shim 走槽 B 原厂 stage2，bootweb 不参与启动。

当前版本构建标识 `v2-stage-b`，裸 payload 约 110 KiB，槽 C 镜像 114,794 B。Web UI 为单页 HTML，gzip 压缩后约 5.6 KiB。

## 2. 已实现功能

### 2.1 存储与网络

- 原生 `zx-qspi` + Winbond W25N01GV SPI-NAND：页读取、页编程、块擦除、回读。
- 冷启动高速 SPI 初始化：在 `bw_spifc_init()` 中置位 `TOPCRM_CLK_SEL(0x9400000c) bit20`，修复绕过原厂 U-Boot 后 SPI 仅约 12.5 MHz 的问题；同时实现 32 位对齐的 FIFO 读取路径。
- 原生 GMAC/PHY/MDMA 驱动 + lwIP 2.x；支持复位/启动期间独立初始化 PHY 厂商寄存器（C22 间接访问 reg16/reg17、reg22 bit15），修复冷启动 WAN link up 但 RX DMA 无帧的问题。
- 管理面：当前为 **WAN 口 DHCP 客户端 + HTTP :80**；串口打印 DHCP 获取到的管理地址。固定 `192.168.1.1/24` 的 LAN-only 模式及 DHCP Server 尚未切换。
- 指示灯：进入 bootweb 时蓝灯（GPIO0 line 12，低有效）200 ms 闪烁，网络/HTTP 就绪后长亮。
- 串口控制台与诊断命令（`net`、`bench`、`crc32`、`nand_read` 等），用于现场观察和测速。

### 2.2 备份（只读）

| 接口 | 说明 |
|---|---|
| `GET /api/backup/full` | 下载整片 `.bwbak`：128 MiB Flash 数据 + 8 KiB footer（16 区域表 + 1024 个 128 KiB 块 CRC32 + footer CRC） |
| `GET /api/backup/part/<name>` | 流式下载单个区域；支持 `slot1-vhdr` / `slot2-vhdr` 别名 |

`.bwbak` 文件大小固定为 `134,225,920` 字节（`0x8000000 + 0x2000`）。主机工具：

```sh
python3 bootweb-v2/tools/verify_bwbak.py z500-full.bwbak --list
python3 bootweb-v2/tools/verify_bwbak.py z500-full.bwbak --extract mtd1_bootloader mtd1.bin
python3 bootweb-v2/tools/verify_bwbak.py z500-full.bwbak --extract slot_b slot-b.bin
python3 bootweb-v2/tools/verify_bwbak.py z500-full.bwbak --extract-all out_dir/
```

`verify_bwbak.py` 会校验文件长度、footer magic/布局、footer CRC 以及全部 1024 个块的 CRC32，任意失败返回非 0。

实测冷启动备份速度（SPI 高速时钟修复后）：`rootfs` 备份 1.44 s（约 11.95 MB/s），整片备份 11.97 s（约 11.2 MB/s）。

### 2.3 标准 sysupgrade 固件刷写

`POST /api/upgrade/zwrt[?reboot=1]` 直接接受标准 `*-squashfs-sysupgrade.bin` 原文件，不要求额外 `.zwfw` 包装：

- 在 RAM 上传缓冲区接收固件（上传上限 16 MiB）；
- 解析并校验标准 tar 中的 `CONTROL`（板型 `zte_zxhn-z500` 等）、`kernel`（uImage / slot marker）、`root`（squashfs 大小/格式）、`slot2 fs copy` CRC、`vendor_header` 结构/CRC 与 kernel1 CRC；
- 按固定顺序写入：`openwrt@0x3400000` → `kernel2@0x2000000` → `slot2_vhdr@0x33e0000`；
- 如果当前原厂 Slot 1 仍生效，最后擦除 `slot1_commit@0x1ae0000` 将启动切到 Slot 2；
- 不修改 `kernel1`、原厂 `rootfs`、`mtd1`、`slot_b`、`rootfs_data` 和用户/默认配置分区。

### 2.4 原厂 ↔ ZWRT 切换

| 接口 | 行为 |
|---|---|
| `POST /api/switch/zwrt[?reboot=1]` | 预检 Slot 2 版本头、kernel2 CRC、Slot 2 fs copy CRC（期望 `0xe1ba9911`）；只擦 `slot1_commit@0x1ae0000`（128 KiB） |
| `POST /api/switch/stock[?reboot=1]` | 需要 `BWMETA` 中已有 Slot 1 vhdr 备份；预检 `kernel1` uImage magic 与 kernel CRC；擦除并写回 512 B Slot 1 版本头到 `slot1_commit@0x1ae0000` |
| `POST /api/slot1-vhdr` | 手动上传 512 B 原厂 Slot 1 版本头（校验 `kernel1` uImage magic 与 kernel CRC 后存入 `BWMETA`） |

所有切换都先预检再改提交块；掉电只会导致当前选择的槽无效，cspboot 会回退到另一个已通过预检的槽。

### 2.5 bootweb 自升级

`POST /api/bootweb/upgrade[?reboot=1]` 接收 `bootweb-v2-slotc.bin`（ZSWC v2 镜像）：

1. 校验bootweb 块长度上限 `0x800 < len ≤ 0x20000`、payload ≤ `0x1f800`；
2. 校验 ZSWC v2 magic、version、header_len=`0x800`、header CRC32、board id `zx279128s-z500`、payload 长度与 payload CRC32，上传长度必须与镜像长度严格一致；
3. 先擦写并回读校验后续块，最后才写槽 C 首块（含头页）；
4. 不触碰 `BWMETA`、`mtd1`、槽 B 或任何系统分区。

**断电语义**：若在写首块头页前断电，槽 C 头失效，shim 下次启动自动回退槽 B（原厂或 ZWRT），不会变砖；重新从原厂 U-Boot 刷槽 C 即可恢复 bootweb。若在首块写入过程中断电，同样由 shim 的 CRC/头校验发现并回退，不会执行半写镜像。

### 2.6 HTTP API 汇总

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/` | 中文 Web UI（gzip） |
| GET | `/api/status` | 型号、当前 IP、启动槽、Slot 1/2 版本头状态、Slot 1 vhdr 备份状态、BWMETA 序号、写模式等 |
| GET | `/api/logs` | 最近一次操作 `last_op` / `last_rc` / `last_msg` |
| GET | `/api/partitions` | 17 个 Flash 区域（偏移、大小、标志、是否可写） |
| GET | `/api/backup/full` | 整片 `.bwbak` 下载（只读） |
| GET | `/api/backup/part/<name>` | 单分区下载（只读） |
| POST | `/api/upgrade/zwrt[?reboot=1]` | 上传标准 sysupgrade 并刷写到 Slot 2 |
| POST | `/api/switch/stock[?reboot=1]` | 切回原厂 Slot 1 |
| POST | `/api/switch/zwrt[?reboot=1]` | 切到 ZWRT Slot 2 |
| POST | `/api/slot1-vhdr` | 上传 512 B 原厂 Slot 1 版本头 |
| POST | `/api/bootweb/upgrade[?reboot=1]` | 上传 ZSWC v2 镜像执行槽 C 自升级 |
| POST | `/api/reboot` | 延迟 1.5 s 重启 |

## 3. Flash 布局与固定白名单

写入目标只能是下表中有 `WRITABLE` 的区域；偏移和长度完全由服务端固定，HTTP 请求不能指定任意 Flash 偏移：

| 区域 | 偏移 | 大小 | 写类别/用途 |
|---|---:|---:|---|
| `openwrt` | `0x03400000` | `0x00800000` | sysupgrade rootfs |
| `kernel2` | `0x02000000` | `0x00380000` | sysupgrade kernel |
| `slot2_vhdr` | `0x033e0000` | `0x00020000` | sysupgrade Slot 2 版本头（仅写 512 B） |
| `slot1_commit` | `0x01ae0000` | `0x00020000` | 原厂/ZWRT 切换提交块（仅写 512 B） |
| `slot_c_uboot` | `0x07e00000` | `0x000c0000` | A/B 自定义 U-Boot（受保护） |
| `slot_c_bootweb` | `0x07ec0000` | `0x00020000` | bootweb 自升级（2 KiB 头 + payload） |
| `bwmeta` | `0x07ee0000` | `0x00020000` | bootweb 私有元数据（单块追加日志） |

`mtd1_bootloader`、`tag`、`wifi`、`usercfg`、`defcfg`、`kernel1`、`rootfs`、`slot2_fs_copy`、`rootfs_data`、`slot_b` 以及未分配空洞全部禁止写入。布局表位于 `bootweb-v2/src/layout.c`，编译期用 `_Static_assert` 保证槽 C/BWMETA/槽 B 与 Slot 2 区域不重叠，启动时 `bw_layout_self_check()` 再做运行时校验。

## 4. BWMETA 元数据

- 位置：`0x7ee0000`～`0x7efffff`（128 KiB，恰好一个擦除块）；
- 结构：32 个 4 KiB 记录槽，追加写入，带序号/校验；
- 内容：Slot 1 版本头备份、切换状态、最近操作/自升级状态等；
- 写入时检查白名单，写完整条 4 KiB 回读逐字节比对，避免半写记录被当成有效记录；
- bootweb 自升级和 sysupgrade 主流程不会覆写 `BWMETA` 区域之外的数据。

## 5. 构建与测试

```sh
# 主机侧单元测试
sh bootweb-v2/tools/test_host.sh [path/to/squashfs-sysupgrade.bin ...]

# 交叉编译（默认工具链路径可通过 TC 覆盖）
TC=/path/to/arm-openwrt-linux/bin sh bootweb-v2/tools/build_wsl.sh
```

构建流程先运行 `tools/build_ui.py`（压缩 `web/index.html` 生成 `include/bw_ui_gz.h`，限制 gzip ≤ 15 KB），再编译全部 C 源文件和 lwIP，链接到 `0x43000000`，输出 `bootweb-v2/build/bootweb-v2-dev.bin` 并用 `tools/mk_zswc.py` 生成 `bootweb-v2-slotc.bin`。构建脚本会检查 payload 不超过 `0xdf800`。