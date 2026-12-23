# 从原厂固件刷入 Bootweb 教程（含安全校验与失败回退）

更新时间：2026-12-23  
适用范围：ZXHN Z500（ZX279128S），当前由原厂固件（Slot 1）启动。  
刷写入口：原厂 U-Boot 串口 + TFTP；原厂 Linux 系统无需安装任何组件。

> 刷入后的默认行为：**正常上电/复位仍走槽 B 的原厂 stage2 → 原厂 U-Boot → 原厂 Linux**，不会改变原厂启动结果；只有在启动时按住 reset 约 2 秒，或在 shim 的 `press 'b'` 窗口（约 2 秒）内从串口发送 `b`，才会校验并进入槽 C 的 bootweb。

---

## 1. 刷写对象与绝对写边界

本次首次安装只写两个区域：

| 区域 | Flash 偏移 | 操作 | 说明 |
|---|---:|---|---|
| `mtd1` block1 | `0x20000`～`0x3ffff` | 擦除 128 KiB，写入 6,144 B（`0x1800`） | 写入打包好的 `mtd1-block1-serial.bin`：原厂 `128s` 头页 + 4 KiB P3 shim 页 |
| 槽 C（`slot_c`） | `0x7e00000`～`0x7e3ffff` | 擦除 256 KiB（2 个块），写入 114,794 B（`0x1c06a`） | `bootweb-v2-slotc.bin` 从 `0x7e00000` 开始写；payload 位于 `0x7e00800` |

**绝对不要写以下区域：**

| 区域 | 偏移 | 原因 |
|---|---:|---|
| `mtd1` block0（SPL / 原厂 U-Boot 前半） | `0x00000`～`0x1ffff` | 写坏后连 U-Boot 都进不去，只能走 `BTL#` XMODEM 或外部编程器 |
| U-Boot 环境变量区 | `0xc0000`～`0xdffff` | 本次不需要 `saveenv`；不要写 |
| `BWMETA` | `0x7ee0000`～`0x7efffff` | bootweb 私有元数据区；首次安装不动，槽 C 擦除范围 `0x40000` 不会碰到它 |
| 槽 B（`slot_b`，原厂 stage2 副本） | `0x7f00000`～`0x7ffffff` | shim 的只读兜底副本，刷写失败时靠它回退原厂启动 |
| `kernel1` / 原厂 `rootfs` / `slot1_commit` / `kernel2` / `slot2_vhdr` / `openwrt` / `rootfs_data` 等 | — | 首次安装 bootweb 不需要触碰任何系统/数据分区 |

刷写顺序原则：**先写槽 C 并回读校验通过，最后才写 `mtd1` block1 shim；两项都 `cmp.b` 一致后才允许 reset/重启。**

- 槽 C 写入时原厂 U-Boot 并不使用槽 C，即使中途失败也不影响原厂启动。
- `mtd1` block1 是当前 SPL 一定会读取的 stage2 入口；写入前必须确认 TFTP、长度、CRC32 都正确，写入后必须 `cmp.b` 通过再重启。
- 槽 C 擦除上限：任何情况下不得超过 `0x7e00000 + 0xee000`（即不能触及 `BWMETA 0x7ee0000`）；当前镜像只擦 `0x40000`，安全余量充足。

---

## 2. 准备：文件、校验值与工具

### 2.1 刷机文件（来自 Release 附件）

| 文件 | 大小 | SHA256 | 用途 |
|---|---:|---|---|
| `bootweb-v2-dev.bin` | 112,746 B（`0x1b86a`） | `B2D7ABF9082A319A2E6C9398DC369958979170A75B486E0E972AC9BA8A979B92` | 仅用于 RAM 启动 bootweb 做首次整片备份，不写 Flash |
| `bootweb-v2-slotc.bin` | 114,794 B（`0x1c06a`） | `921FAF350083E1F0BBF8423CDDC536E4A57B9A97E392705F562B8879B97E31A2` | 槽 C 正式镜像（ZSWC v2） |
| `mtd1-block1-serial.bin` | 6,144 B（`0x1800`） | `15BAC9AA92289152E01123F957650B09575FA3EC381280FC16622E6F48CFB225` | `mtd1` block1 打包文件（原厂 `128s` 头页 + 4 KiB shim 页） |

补充内部校验值：

- `bootweb-v2-slotc.bin`：ZSWC v2，build `v2-stage-b`，board `zx279128s-z500`；payload 长度 `0x1b86a`（112,746 B），payload CRC32 `0x25db9559`，头 CRC32 `0x3b5b3629`，整文件 CRC32 `0xcaa0c616`。
- `bootweb-v2-dev.bin`：裸 payload，CRC32 `0x25db9559`。
- `mtd1-block1-serial.bin`：整文件 CRC32 `0x87b4202a`，开头 2 KiB 仍是原厂 stage2 头（`+0x10` 为 `128s`，长度 `0x50000`）。

> 如果重新编译过 bootweb，必须先重新生成/同步上述文件，并重新计算本表 SHA256 与长度后再刷；不要拿旧哈希套新文件。TFTP 下每个文件的长度就是 U-Boot `nand write` 的精确长度（十六进制）。

PowerShell 核对示例：

```powershell
Get-FileHash -Algorithm SHA256 `
  .\bootweb-v2-dev.bin, `
  .\bootweb-v2-slotc.bin, `
  .\mtd1-block1-serial.bin

Get-Item .\bootweb-v2-dev.bin, `
  .\bootweb-v2-slotc.bin, `
  .\mtd1-block1-serial.bin | Select-Object Name, Length
```

### 2.2 串口、网络与 TFTP

- USB-TTL 串口：如 `COM7`（按实际端口选择），`115200 8N1`，无流控；全程抓日志。
- 网线：接法与现有测试环境一致（PC ↔ 设备 WAN/测试网口；以 U-Boot 下 `ping` 通为准）。
- PC 静态地址示例：`192.168.10.128/24`；U-Boot 临时地址：`192.168.10.244/24`。
- TFTP 服务器：根目录指向存放三个刷机文件的目录（例如 `D:\tftp`），UDP 69，防火墙放行；服务必须先启动。
- DHCP：当前 bootweb 版本是 WAN 口 DHCP 客户端（固定 `192.168.1.1` 尚未启用），测试网段需要有 DHCP 服务器；否则第 4 步 RAM 启动后拿不到管理 IP。以串口打印的实际地址为准。
- 供电稳定：刷写期间不要拔电、不要按 reset、不要触碰网线；建议使用可靠电源。

---

## 3. 进入原厂 U-Boot 并做只读预检

### 3.1 进入 U-Boot 提示符

1. 打开串口监听后给设备上电（或复位）。
2. 看到 `*** Press 1 means entering boot mode***` 时通过串口发送 `1`。
3. 出现密码提示时发送原厂 boot-mode 密码：`5cE080@fyBD`（适用于 ZXHN Z500 原厂固件；若设备版本不同，以实际提示/备份资料为准）。
4. 出现 `=>` 提示符后确认串口可交互。

### 3.2 配置临时网络并 ping 通 PC

```text
setenv ipaddr 192.168.10.244
setenv serverip 192.168.10.128
setenv netmask 255.255.255.0
ping 192.168.10.128
```

`ping` 应返回 `is alive`。**不要执行 `saveenv`**，避免改写 `0xc0000` 的 U-Boot 环境区；这里只需要 RAM 中的临时变量。

### 3.3 只读检查原厂头与槽 B 兜底（强烈建议）

以下命令只读、不写。如果 `md.b` 的 4 个字节不是 `31 32 38 73`（ASCII `128s`），或者槽 B payload CRC 不是 `0x5523f32e`，**立即停止刷写**，先保存串口日志并检查设备状态。

```text
nand read 0x44000000 0x20000 0x800
md.b 0x44000010 4
```

预期：`md.b` 显示 `31 32 38 73`，ASCII 列为 `128s`。这正是原厂 stage2 头页 magic，说明 `mtd1` block1 头页格式正确。

```text
nand read 0x44000000 0x7f00000 0x800
md.b 0x44000010 4
```

预期同样看到 `128s`。

```text
nand read 0x44000000 0x7f00800 0x50000
crc32 0x44000000 0x50000
```

预期 CRC32 为 `5523f32e`。这是原厂槽 B stage2 的兜底校验值，必须保持有效；后续刷写流程不会写入 `0x7f00000`。

---

## 4. 首次刷写前备份：RAM 启动 bootweb，下载整片 `.bwbak`

这一步不写 Flash。先用 U-Boot 把裸 payload `bootweb-v2-dev.bin` 放到 RAM 运行 bootweb，通过只读 HTTP 接口下载整片 128 MiB 备份，作为任何失败情况的最终还原底稿。

### 4.1 TFTP 加载到 RAM 并启动

```text
tftp 0x43000000 bootweb-v2-dev.bin
```

预期输出包含 `Bytes transferred = 112746 (1b86a hex)`。可选校验 RAM 中整文件 CRC32（应与 PC 端一致）：

```text
crc32 0x43000000 0x1b86a
```

预期结果：`0x25db9559`。确认无误后启动：

```text
go 0x43000000
```

不要按 reset，也不要断电。串口会出现 bootweb 启动日志：蓝灯 200 ms 闪烁，WAN 口发 DHCP；网络/HTTP 初始化成功后蓝灯长亮。当前版本仍是 **WAN 口 DHCP 客户端**（固定 `192.168.1.1` 尚未切换），以串口实际打印的 DHCP 地址为准。看到管理 IP 后停止等待。

### 4.2 下载并验证整片备份

在 PC 的 PowerShell 中执行（若 DHCP 地址不同，替换 IP）：

```powershell
curl.exe -fL --retry 2 -o z500-pre-bootweb.bwbak http://192.168.10.90/api/backup/full
(Get-Item .\z500-pre-bootweb.bwbak).Length
```

预期文件大小：`134225920` 字节（128 MiB + 8 KiB footer）。然后做完整性校验：

```powershell
python .\bootweb-v2\tools\verify_bwbak.py .\z500-pre-bootweb.bwbak --list
```

预期输出包含：

```text
OK: footer CRC + 1024 block CRCs valid; created_at=... regions=16
```

并列出 16 个区域（`mtd1_bootloader`、`tag`、`wifi`、`usercfg`、`defcfg`、`kernel1`、`rootfs`、`slot1_commit`、`kernel2`、`slot2_fs_copy`、`slot2_vhdr`、`openwrt`、`rootfs_data`、`slot_c_image`、`bwmeta`、`slot_b`）。若任何一项失败（大小不对、footer CRC 或块 CRC 失败），**不要继续刷机**，先重新下载/排查 PC 网络和 HTTP 链路。

再把关键原始区域单独导出，连同 `.bwbak` 一起复制到另一台电脑或 NAS 保存：

```powershell
python .\bootweb-v2\tools\verify_bwbak.py .\z500-pre-bootweb.bwbak `
  --extract mtd1_bootloader .\mtd1-before-bootweb.bin

python .\bootweb-v2\tools\verify_bwbak.py .\z500-pre-bootweb.bwbak `
  --extract slot_b .\slot-b-before-bootweb.bin
```

> 注意：`.bwbak` 全量备份包含原厂全部系统分区，体积约 128 MiB，请离线保留至少一份。

### 4.3 退出 RAM bootweb，回到原厂 U-Boot

可发送 HTTP 重启请求（或手动断电重新上电）：

```powershell
curl.exe -f -X POST http://192.168.10.90/api/reboot
```

此时 Flash 尚未写入 shim，设备重新启动后仍进入原厂启动流程。再次在 `Press 1` 提示时发送 `1` 并输入 boot-mode 密码（`5cE080@fyBD`）进入 `=>`，重新执行 3.2 的临时网络配置和 `ping`。

---

## 5. 正式刷写：先槽 C，最后 shim

以下每条命令都等串口重新出现 `=>` 后再输入下一条。所有长度参数必须使用十六进制且与实际 TFTP 字节数一致。

### 5.1 刷写槽 C（`0x7e00000`）

```text
tftp 0x44000000 bootweb-v2-slotc.bin
```

预期输出包含 `Bytes transferred = 114794 (1c06a hex)`。校验 RAM 中整文件 CRC32：

```text
crc32 0x44000000 0x1c06a
```

预期整文件 CRC32：`0xcaa0c616`。确认无误后执行：

```text
nand erase 0x7e00000 0x40000
nand write 0x44000000 0x7e00000 0x1c06a
nand read 0x44100000 0x7e00000 0x1c06a
cmp.b 0x44000000 0x44100000 0x1c06a
```

验收要点：

- `nand erase` 输出擦除完成（`complete`/`ok`），擦除范围只有 `0x7e00000`～`0x7e3ffff`，不会触及 `0x7ee0000` 的 `BWMETA` 和 `0x7f00000` 的槽 B。
- `nand write` 输出 `written: ok`。
- `cmp.b` 输出应为 `Total of 114794 bytes were the same`（或等价 `0 byte difference` / `were the same`）。

可选确认槽 C 头字节（回读缓冲区 `0x44100000`）：

```text
md.b 0x44100000 0x20
```

预期前 16 字节为：

```text
5a 53 57 43 02 00 00 00 6a b8 01 00 59 95 db 25
```

即 magic `ZSWC`、version 2、payload 长度 `0x1b86a`、payload CRC32 `0x25db9559`。若 `cmp.b` 不一致或头字节异常，**不要继续写 shim**；重新执行 TFTP/写槽 C，必要时停止刷机（原厂启动完全不受槽 C 影响）。

### 5.2 刷写 `mtd1` block1 shim（`0x20000`）

确认槽 C 回读校验通过后，再刷 shim：

```text
tftp 0x44000000 mtd1-block1-serial.bin
```

预期输出包含 `Bytes transferred = 6144 (1800 hex)`。校验 RAM 中整文件 CRC32：

```text
crc32 0x44000000 0x1800
```

预期 CRC32：`0x87b4202a`。确认无误后执行：

```text
nand erase 0x20000 0x20000
nand write 0x44000000 0x20000 0x1800
nand read 0x44100000 0x20000 0x1800
cmp.b 0x44000000 0x44100000 0x1800
```

验收要点：

- `nand erase 0x20000 0x20000` 只擦除 `mtd1` 的第二个 128 KiB 块（`0x20000`～`0x3ffff`），不会改动 `0x00000`～`0x1ffff` 的 block0，也不会改动 `0xc0000` 的 env。
- `mtd1-block1-serial.bin` 是“原厂 `128s` 头页 + 4 KiB shim 页”的打包文件；**不要**把裸 `shim_flash_bootweb.bin` 直接写到 `0x20000` 覆盖掉头页。
- `cmp.b` 必须输出 `Total of 6144 bytes were the same`（或 `were the same`）。
- 可选确认头页 magic：`md.b 0x44100010 4` 显示 `31 32 38 73`（`128s`）。

> 这里是最关键的防变砖步骤：**在 `cmp.b` 通过前不要按 reset、不要重启、不要断电**。如果传输/写入/校验失败，保持供电，重新 TFTP → `nand write` → `nand read` → `cmp.b`，直到通过；如果 block1 已经被擦除且暂时写不进去，切勿反复重启，因为 SPL 找不到 `128s` stage2 头时会落入 `BTL#` 救砖控制台（见第 7 节）。

---

## 6. 刷后验证

### 6.1 验证原厂默认启动不受影响

两项 `cmp.b` 都通过后，在 U-Boot 输入：

```text
reset
```

**不要**按物理 reset 键，也不要在串口发送 `b`。正常流程：

1. shim 启动后打印 `[shim] press 'b' for slot C bootweb (waiting)...`；
2. 约 2 秒内无输入，打印 `[shim] no key -> skip slot C, use slot B`；
3. 槽 B CRC OK，进入原厂 stage2/U-Boot，随后原厂 Linux 正常启动，原厂 Web/服务按原样可用。

这一步证明 shim 已正确安装，且默认启动链没有改变。若这里不能回到原厂，按第 7 节处理，不要继续反复断电。

### 6.2 验证进入 bootweb

两种进入方式任选其一：

- **物理 reset 键**：按住 reset 上电/复位并保持约 2 秒，直到串口打印 `RESET PRESSED` / `probing slot C bootweb` 再松开（shim 启动后约 2 秒内连续采样 5 次，至少 4 次为低电平才判定按下）；
- **串口按键**：正常上电，在 shim 打印 `press 'b' for slot C bootweb (waiting)...` 后约 2 秒窗口内，从串口发送字符 `b`。

预期串口日志关键点：

```text
[shim] ZWRT chain-load shim (P3 v2 slot-C selector)
[shim] slot C: magic=0x4357535a version=0x2 len=0x1b86a crc32=0x25db9559
...
[shim] slot C: payload CRC OK
```

随后跳转槽 C bootweb：

- 蓝灯以 200 ms 间隔闪烁；
- 网络/HTTP 初始化成功后蓝灯长亮；
- WAN 口 DHCP 成功，串口打印地址。

PC 侧验证：

```powershell
curl.exe -I http://<bootweb-ip>/
curl.exe -s http://<bootweb-ip>/api/status
curl.exe -s http://<bootweb-ip>/api/partitions
```

`/` 返回 HTTP 200；`/api/status` 返回型号/启动槽等状态；`/api/partitions` 应仍为 16 个区域且 `slot_b`、`mtd1_bootloader` 等受保护区域为只读。此步骤只读取，不应触发任何 Flash 写入。

---

## 7. 失败回退与救砖方法

### 7.1 常见失败场景

| 场景 | 结果 | 回退/恢复方法 |
|---|---|---|
| TFTP 失败、文件大小不对、CRC32 不对 | 尚未写 Flash | 不执行 `nand erase/write`；修正 TFTP/文件后重新开始 |
| 槽 C 写入/回读 `cmp.b` 失败 | 原厂启动不受影响（槽 C 不参与原厂启动） | 保持供电，重新 TFTP → 写槽 C → 回读 `cmp.b`；必要时暂不刷 shim，reset 回原厂 |
| 槽 C 头坏、长度超限或 payload CRC 失败 | shim 自动打印 fallback，跳槽 B 原厂启动 | 原厂启动后重新进原厂 U-Boot，重刷槽 C；或先保留当前状态使用原厂 |
| bootweb 自升级中途断电/写坏槽 C | 槽 C 首块头失效，shim 回退槽 B；`mtd1`/shim/BWMETA/槽 B 不受影响 | 重新进原厂 U-Boot，重刷槽 C；bootweb 自升级也不触碰 `mtd1` |
| 想临时回原厂 | 不需要操作 | 正常上电/复位不按 reset、不发 `b`，默认就是槽 B 原厂启动链 |
| 写 shim block1 擦除/写入中途断电或 `cmp.b` 失败 | 最坏情况 SPL 找不到有效 stage2 头，进入 `BTL#` 串口救砖控制台；若头有效但 shim 内容坏，可能停在 shim 阶段 | 保持供电，首选原 U-Boot 重试写入并 `cmp.b`；无法进 U-Boot 时按 `BTL#` 救砖流程处理（见 7.3） |
| 误写 `mtd1` block0 或槽 B | 原有 U-Boot/兜底 chain 被破坏，可能无法自行启动 | 停止上电循环，使用完整备份 + `BTL#`/外部编程器恢复；本教程命令不会写这些区域 |

### 7.2 通过预备份彻底卸载 shim（恢复纯原厂 `mtd1` block1）

如果只是不想保留 shim，并且第 4 步的预备份完好，可以把原始 `mtd1` block1（128 KiB）写回（写入前确认设备能进原厂 U-Boot）：

1. 从 `.bwbak` 中导出原始 `mtd1_bootloader`（若第 4.2 步已导出可跳过）：

```powershell
python .\bootweb-v2\tools\verify_bwbak.py .\z500-pre-bootweb.bwbak `
  --extract mtd1_bootloader .\mtd1-before-bootweb.bin
```

2. 截取原始 `mtd1` 的 block1（偏移 `0x20000`，长度 `0x20000`）生成恢复文件，并核对长度必须为 `131072`：

```powershell
python -c "d=open('mtd1-before-bootweb.bin','rb').read(); b=d[0x20000:0x40000]; open('mtd1-block1-original.bin','wb').write(b); print(len(b))"
```

3. 把 `mtd1-block1-original.bin` 放进 TFTP 根目录，在原厂 U-Boot 下执行：

```text
tftp 0x44000000 mtd1-block1-original.bin
nand erase 0x20000 0x20000
nand write 0x44000000 0x20000 0x20000
nand read 0x44100000 0x20000 0x20000
cmp.b 0x44000000 0x44100000 0x20000
```

4. 只有 `cmp.b` 报告 `Total of 131072 bytes were the same` 后才 reset。恢复后 SPL 直接执行 `mtd1` 内原始 stage2；槽 C 中残留的 bootweb 镜像不会生效（也可以之后用原厂 U-Boot 擦除槽 C，但非必须）。

> 该卸载步骤是基于预备份的恢复操作，建议在熟悉 U-Boot 写块时使用；不熟悉时可保留 shim——正常启动已经是原厂路径，风险最小。

### 7.3 `BTL#` 救砖控制台（mtd1 头页损坏时）

如果 `mtd1 0x20000` 的头页 magic 无效（例如 block1 擦除后没写头就重启），SPL 会在串口进入 `BTL#` 控制台（此前真机确认可以进入）。处理原则：

1. 保持供电和串口连接，保存完整 `BTL#` 启动日志；
2. `BTL#` 支持 XMODEM 接收恢复镜像，按串口 `BTL#` 实际提示发送恢复文件；
3. **注意**：完整 XMODEM 恢复命令/参数尚未在公开文档中重新现场验证；若不确定，不要反复盲试不同文件，先保留日志并联系维护者/使用外部编程器读取和恢复 `mtd1`；
4. 事先保留第 4 步的整片 `.bwbak` 和 `mtd1_bootloader` 导出文件，是这类情况最可靠的恢复底稿。

---

## 8. 自动化脚本说明（可选）

- **RAM 加载备份**：仓库只提供手动 U-Boot 命令的详细步骤（第 4 步）；可以用串口脚本按 `Press 1` → 密码 → `setenv` → `ping` → `tftp 0x43000000 bootweb-v2-dev.bin` → `go 0x43000000` 自动化。
- **自动刷写**：`tools/flash_bootweb_uboot.py` 会自动等待 `Press 1`、输入密码（`--password` 或环境变量 `Z500_BOOT_PASSWORD`）、配置 IP、ping、依次执行槽 C 与 `mtd1-block1-serial.bin` 的 TFTP/擦除/写入/回读/`cmp.b`，最后 reset 并自动发送 `b` 进入 bootweb。脚本只接受符合校验的文件（槽 C 必须为 ZSWC v2，shim 必须为 6,144 B 且头页含 `128s`）。
  - **重要**：该脚本**不包含**第 4 步的首次整片备份，也不做 PC 侧 SHA256 核对；运行脚本前必须手动完成第 4 步备份，并用第 2.1 节哈希表核对文件。
  - 脚本检查 TFTP 的 `bytes transferred` 与 `cmp.b` 的 `were the same`，任一步失败即退出；看到 `BAIL` 时不要重启设备，按输出日志和本教程第 7 节排查。
  - 脚本里的默认 IP（`192.168.10.244` / `192.168.10.128`）和串口 `COM7` 按实际 PC 环境通过参数调整；boot-mode 密码可使用本文档中的 `5cE080@fyBD`，脚本不硬编码密码，建议通过环境变量或 `--password` 传入，避免把其他设备的密码写入仓库。

---

## 9. 刷写验收清单

- [ ] 三个 TFTP 文件大小与 SHA256 与 2.1 表一致；
- [ ] 刷前已备份 `.bwbak`（134,225,920 B），`verify_bwbak.py` 报告 footer CRC + 1024 块 CRC 全通过，并已复制到离线位置；
- [ ] 刷 shim 前已确认槽 B 头 `128s` 且 payload CRC32 为 `0x5523f32e`；
- [ ] 槽 C：TFTP `114794` B / CRC32 `0xcaa0c616` / `nand write written: ok` / 回读 `cmp.b` 一致；
- [ ] shim：TFTP `6144` B / CRC32 `0x87b4202a` / `nand write written: ok` / 回读 `cmp.b` 一致；
- [ ] `reset` 不带按键、不发 `b` → 原厂正常启动；
- [ ] 按住 reset 或串口 `b` → shim 校验槽 C 头 `magic 0x4357535a / version 2 / len 0x1b86a / crc32 0x25db9559` 通过 → bootweb 蓝灯闪烁后长亮 → HTTP 200；
- [ ] 串口全程日志已保存。