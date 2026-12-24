# 引导链与 Flash 架构

更新时间：2026-12-23  
硬件：ZXHN Z500（ZX279128S，ARMv7 Cortex-A9，Winbond W25N01GV 128 MiB SPI-NAND）

## 1. 启动链总览

```text
BootROM
  └─ SPL（mtd1 0x00000 头 + 0x00800 起 stage1 payload）
       └─ 读取 mtd1 0x20000 的原厂 stage2 头（magic "128s"，长度 0x50000）
            └─ 将 flash 0x20800 起 0x50000 字节搬到 RAM 0x47F00000 并跳转
                 └─ P3 v4 shim（位于 0x47F00000）
                      ├─ reset 按住，或窗口内发送 'c'
                      │    └─ 读槽 C bootweb 0x7EC0000（ZSWC v2 → RAM 0x43000000）
                      │         → 校验失败则回退槽 B
                      ├─ 窗口内发送 'b'/'s'
                      │    └─ 直接读槽 B 0x7F00800 + 0x50000 → 原厂 stage2
                      └─ 无按键（默认）
                           └─ 读取槽 C A/B 自定义 U-Boot（0x7E00000 / 0x7E60000）
                                → BWUB 头 + payload CRC 校验，选择有效最高 seq
                                → 搬到 0x47F00000；全部无效则回退槽 B
```

关键点：

- `mtd1` 中原厂 stage2 的入口已被 shim 替换，但 `0x20000` 头页仍保留原厂 `128s` magic 和长度 `0x50000`，因此 SPL 仍按原流程搬运并跳转到 shim。
- 槽 C bootweb 无效、A/B U-Boot 都无效或 CRC 失败时，shim 自动回退槽 B；按 reset 请求 bootweb 但 bootweb 损坏时也回退槽 B，不会停住。
- 槽 B 是原厂 stage2 的完整副本，必须保持只读，不可被 `rootfs_data` 等分区覆盖。
- shim 页为 8 KiB（`0x20800..0x227ff`），仍必须两段式写入；若 `mtd1 0x20000` 头页 magic 无效（例如擦除后未写头），SPL 会进入串口 `BTL#` 救砖控制台（XMODEM 路径），这是最后兜底。刷写 shim 必须采用两段式顺序：先写 `0x20800` 的 4 KiB shim 页并回读校验，最后写 `0x20000` 的 2 KiB 原厂头页并回读校验；禁止用旧的一次性 `nand write ... 0x20000 0x1800`，否则在“头页已写、shim 未写完”时断电会让 SPL 跳入残缺 shim，无法自动回退槽 B，通常需外部编程器恢复。详见 [installation.md](installation.md) 第 5.2 节。
- P3 v4 默认走槽 C A/B 自定义 U-Boot（由它引导 ZWRT 或原厂）；槽 C 两份 U-Boot 都无效时回退槽 B。reset 或串口 `c` 进入槽 C bootweb，串口 `b` 强制槽 B。

## 2. mtd1（Bootloader，1 MiB：`0x00000000`～`0x000fffff`）

| 偏移 | 大小 | 内容 |
|---|---:|---|
| `0x00000`～`0x007ff` | `0x800` | stage1 头页（`+0x10` magic `128s`，`+0x14` 长度 `0x6000`） |
| `0x00800`～`0x067ff` | `0x6000` | stage1 / SPL payload |
| `0x06800`～`0x1ffff` | `0x19800` | 填充 |
| `0x20000`～`0x207ff` | `0x800` | stage2 头页（`+0x10` magic `128s`，`+0x14` 长度 `0x50000`） |
| `0x20800`～`0x707ff` | `0x50000` | 原厂 stage2 payload；当前开头 4 KiB 为 P3 shim，其余保持原厂/填充 |
| `0x70800`～`0x7083f` | `0x40` | 版本信息块 |
| `0x70840`～`0xbffff` | `0x4f7c0` | 未使用 |
| `0xc0000`～`0xdffff` | `0x20000` | U-Boot 环境变量区 |
| `0xe0000`～`0xfffff` | `0x20000` | env 冗余/预留 |

当前 P3 v4 shim `shim_p3_uboot.c` 链接到 `0x47F00000`，编译产物 5,752 B，打包进 `mtd1` 的 8 KiB 页（`0x20800`～`0x227ff`，不足部分填 `0xff`）。`mtd1-block1-uboot-8k.bin` 由原厂 2 KiB 头页 + 该 8 KiB 页组成，总共 `0x2800` 字节。旧的 4 KiB `shim_p3_bootweb.c` 路径保留作历史版本。

## 3. 槽 B（原厂 stage2 副本，1 MiB：`0x07f00000`～`0x07ffffff`）

| 项目 | 值 |
|---|---|
| 头 | `0x7f00000`，`0x800` 字节，magic `128s`，长度 `0x50000` |
| payload | `0x7f00800` 起 `0x50000` 字节 |
| payload CRC32 | `0x5523f32e` |
| 用途 | shim 未选择槽 C、或槽 C 校验失败时加载，恢复原厂启动链 |
| 权限 | 只读兜底；bootweb 布局中标记为 `PROTECTED | HIDDEN`，任何写接口都不能写 |

## 4. 槽 C（bootweb + 自定义 U-Boot，1 MiB：`0x07e00000`～`0x07efffff`）

| 区域 | 偏移 | 大小 | 说明 |
|---|---:|---:|---|
| U-Boot Copy A/B | `0x7e00000`–`0x7ebffff` | `0xc0000`（768 KiB） | 各 384 KiB：2 KiB BWUB 头 + 自定义 U-Boot payload；受保护 |
| bootweb | `0x7ec0000`–`0x7edffff` | `0x20000`（128 KiB，1 擦除块） | ZSWC v2 头 `0x800` + payload ≤ `0x1f800`（126 KiB），自升级只写此块 |
| `BWMETA` | `0x7ee0000` | `0x20000`（128 KiB，1 擦除块） | bootweb 私有追加式元数据日志（32 × 4 KiB 记录） |
| 槽 C 总计 | — | `0x100000`（1 MiB） | 与 `slot_b@0x7f00000` 无缝衔接 |

当前 bootweb 镜像 `bootweb-v2-slotc.bin` 为 114,598 B（payload 112,550 B），远低于 128 KiB 块上限。`ZSWC v2` 头包含 header CRC、board id `zx279128s-z500` 和 payload CRC32，shim 与 bootweb 自升级接口都会校验。

## 5. 完整 Flash 区域表（bootweb 白名单）

| 区域 | 偏移 | 大小 | 写权限 |
|---|---:|---:|---|
| `mtd1_bootloader` | `0x00000000` | `0x00100000` | 受保护 |
| `tag` | `0x00100000` | `0x00100000` | 受保护 |
| `wifi` | `0x00200000` | `0x00100000` | 受保护 |
| `usercfg` | `0x00300000` | `0x00200000` | 受保护 |
| `defcfg` | `0x00500000` | `0x00200000` | 受保护 |
| `kernel1`（原厂） | `0x00700000` | `0x00380000` | 受保护 |
| `rootfs`（原厂） | `0x00a80000` | `0x01060000` | 受保护 |
| `slot1_commit` | `0x01ae0000` | `0x00020000` | 可写（切换原厂/ZWRT） |
| `kernel2`（ZWRT） | `0x02000000` | `0x00380000` | 可写（升级） |
| `slot2_fs_copy` | `0x02380000` | `0x01060000` | 受保护（仅校验用） |
| `slot2_vhdr` | `0x033e0000` | `0x00020000` | 可写（升级） |
| `openwrt`（ZWRT rootfs） | `0x03400000` | `0x00800000` | 可写（升级） |
| `rootfs_data` | `0x03c00000` | `0x04200000` | 受保护 |
| `slot_c_uboot` | `0x07e00000` | `0x000c0000` | 受保护（A/B 自定义 U-Boot） |
| `slot_c_bootweb` | `0x07ec0000` | `0x00020000` | 可写（仅自升级） |
| `bwmeta` | `0x07ee0000` | `0x00020000` | 可写（仅元数据） |
| `slot_b` | `0x07f00000` | `0x00100000` | 受保护（原厂兜底） |

未分配空洞（如 `0x01b00000`～`0x02000000` 的 5 MiB 空洞）不属于任何可写区域，写入请求会被拒绝。只有 `slot1_commit`、`kernel2`、`slot2_vhdr`、`openwrt`、`slot_c_bootweb`、`bwmeta` 可写，且每个接口都有固定偏移/长度/内容校验（详见 [safety.md](safety.md)）。

## 6. cspboot 双槽选择规则（原厂 ↔ ZWRT 切换依据）

Z500 原厂 cspboot 根据 Slot 1 / Slot 2 版本头（`vendor_header`）选择启动槽，已通过串口日志确认：

- 两个版本头都有效时：选择 **Slot 1**（原厂）：
  - `kernel1@0x700000` + `rootfs@0xa80000` + 版本头 `slot1_commit@0x1ae0000`
  - 串口输出 `pdt_getimg select = 0`
- 擦除 **Slot 1 提交块** `0x01ae0000`（128 KiB）后：稳定选择 **Slot 2**（ZWRT）：
  - `kernel2@0x2000000` + cspboot fs `@0x2380000` + 版本头 `@0x33e0000`
  - 串口输出 `pdt_getimg select = 1`、`verify kernel success!!`、`verify fs success!!`

因此：

- **切到 ZWRT**：擦除 `slot1_commit@0x01ae0000`（槽 C bootweb 会先预检 Slot 2 vhdr/kernel CRC 和 fs 副本 CRC）。
- **切回原厂**：写回 `slot1_commit@0x01ae0000` 的 512 B 版本头（bootweb 在切到 ZWRT 时已将 Slot 1 vhdr 备份在 `BWMETA` 中，并预检 `kernel1` uImage magic 与 kernel CRC）。
- `kernel1` 和原厂 `rootfs` 本身始终保持不动，这是最重要的恢复边界。

## 7. 串口与指示灯约定

- 调试串口：`115200 8N1`（实际端口号随主机枚举，例如 `COM7`）。
- 进入槽 C bootweb 的两种方式：
  1. 按住 reset（GPIO0 line 6，低有效）上电/复位并保持约 2 秒（shim 连续采样 5 次，至少 4 次为低才判定按下）；
  2. 正常上电，在 shim 提示后约 2 秒窗口内通过串口发送 `c` / `C`。
- 串口发送 `b` / `B`（或兼容的 `s`）：强制走槽 B 原厂 stage2。
- 不按键：默认选择槽 C A/B 自定义 U-Boot；槽 C 两个副本都无效时回退槽 B。
- bootweb LED：蓝灯为 GPIO0 line 12（低有效）。进入 bootweb 后蓝灯 200 ms 间隔闪烁；网络与 HTTP 初始化成功后停止闪烁并长亮。