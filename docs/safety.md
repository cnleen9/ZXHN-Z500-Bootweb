# 写入安全审查（防越界 / 防变砖）

更新时间：2026-12-23  
审查对象：`bootweb-v2/`（裸机 ZX279128S / ZXHN Z500）

结论：**所有 NAND 擦除/写入路径都经过固定白名单区域约束，不存在由用户输入直接决定 Flash 偏移的写接口。** 布局表带编译期静态断言和运行时自检，写入函数内部再次检查范围/对齐/受保护标志，HTTP 上传缓冲区带 16 MiB 钳制。未发现可以把数据写进受保护分区（`mtd1`/U-Boot、shim、`tag`、`wifi`、`cfg`、`kernel1`、`rootfs`、`slot2_fs_copy`、`rootfs_data`、`slot_b`）的路径。

## 1. 写入路径与边界

| 入口 | 写入区域 / 偏移 | 大小约束 | 写前校验 |
|---|---|---|---|
| `POST /api/upgrade/zwrt` | `openwrt 0x3400000` → `kernel2 0x2000000` → `slot2_vhdr 0x33e0000`；原厂状态下最后擦 `slot1_commit 0x1ae0000` | root ≤ 8 MiB，kernel ≤ `0x380000`，vhdr = 512 B，上传 ≤ 16 MiB RAM | tar 完整性、唯一 4 个成员、`CONTROL` 板型、kernel slot marker/uImage、squashfs 大小、Slot2 fs copy CRC、vendor header CRC 与 kernel1 CRC |
| `POST /api/switch/stock` | `slot1_commit 0x1ae0000` 写 512 B（先整块擦 128 KiB） | 固定区域 | BWMETA 中 Slot1 vhdr 已备份；按 `kernel1@0x700000` 预检 uImage magic 与 kernel CRC |
| `POST /api/switch/zwrt` | 仅擦 `slot1_commit 0x1ae0000`（128 KiB） | 固定区域 | Slot2 vhdr + kernel2 CRC 预检；Slot2 fs copy CRC == `0xe1ba9911` |
| `POST /api/slot1-vhdr` | 只写 `BWMETA`（`0x7ee0000` 128 KiB 内 4 KiB 追加记录） | 上传必须恰好 512 B | vhdr 结构、kernel1 uImage magic、kernel1 CRC |
| `POST /api/bootweb/upgrade` | `slot_c_bootweb 0x7ec0000–0x7ee0000`（`0x20000`，1 个 128 KiB 块） | 镜像 `0x800 < len ≤ 0x20000`，payload ≤ `0x1f800` | `ZSWC v2` 头 CRC、board_id、payload CRC、payload 长度与上传长度严格相等 |
| `bw_meta_save()` | `BWMETA 0x7ee0000–0x7f00000`（1 个擦除块） | 32 × 4 KiB 记录，写两页 | 仅当 `bw_layout_write_allowed(..., BW_WRITE_META)` 通过；写后整条 4 KiB 回读比对 |
| 备份下载 | 只读整片 / 分区 / 别名 | — | 只读路径，不写 NAND |

受保护区域（`mtd1_bootloader`、`tag`、`wifi`、`usercfg`、`defcfg`、`kernel1`、`rootfs`、`slot2_fs_copy`、`rootfs_data`、`slot_b`）以及未分配的 5 MiB 空洞（`0x1b00000–0x2000000`）均无 `BW_WRITE_*` 写类别，`bw_layout_write_allowed()` 一律拒绝。

## 2. 已实施的加固措施

1. **布局表自检与编译期断言**（`src/layout.c`、`src/bw_meta.c`）
   - 断言槽 C 头/payload/BWMETA 的衔接：`payload_off + payload_max == BWMETA_OFF == slotc_off + image_size`，且 `image_size + BWMETA_SIZE == 1 MiB`，`BWMETA` 恰好一个 128 KiB 擦除块。
   - 断言 `kernel2 → slot2_fs_copy → slot2_vhdr → openwrt → rootfs_data` 无重叠。
   - 运行时 `bw_layout_self_check()` 检查每个区域在 Flash 内、按擦除块对齐、无两两重叠、受保护区域写类别必须为 0、可写区域必须带 `WRITABLE` 且非 `PROTECTED`；任一失败所有写入直接拒绝。
   - `bw_layout_write_allowed()` 额外检查 Flash 范围、区域标志和布局自检结果，避免未来表项配置错误时误放行。
2. **擦除/写入原语**（`src/bw_flash.c`）
   - `bw_flash_erase_region()` 校验 Flash 范围、禁止 protected/非可写、强制区域偏移/大小按 128 KiB 对齐，并对整区再跑白名单检查，保证擦除循环不会跨区。
   - `bw_flash_write_region_offset()` 校验 Flash 范围与页对齐；最后一个不足页的编程不会越过区域末尾。
   - `bw_flash_write_slotc_image()` 内部再次校验 `ZSWC v2` 头/payload CRC/长度；每个待擦除块、首块 payload、首块头页都单独经过 `BW_WRITE_SLOTC` 白名单检查后才操作 NAND。
3. **BWMETA**（`src/bw_meta.c`）
   - 写前检查 `BWMETA` 区域白名单；`slot_offset()` 拒绝越界槽号。
   - 写入校验为整条 4 KiB 回读逐字节比对，断电导致的半写记录不会在 RAM 中被当作已提交记录。
4. **NAND 底层**（`src/nand_w25n01gv.c`）
   - 页编程、块擦除、OOB 读显式检查 `offset > BW_FLASH_SIZE - size`，不依赖对齐或 `< FLASH_SIZE` 的间接保证。
   - 缓存读取使用 `len > cache_size - col` 形式避免溢出。
5. **HTTP 上传/响应边界**（`src/bw_net.c`）
   - `http_start_upload()` 将 `max_len` 钳制到 `BW_RAM_UPLOAD_SIZE`（16 MiB），确保上传缓冲不会越过 `0x44000000–0x45000000`。
   - `Content-Length` 解析拒绝多余尾部和冲突的重复头；请求头 `pbuf_copy_partial` 返回值有校验。
   - 小响应 `http_send_ex()` 检查 `body_len ≤ 0xFFFF`，避免 `uint16_t` 截断。

## 3. 残余风险（只会导致“当前槽无效”，不会越界）

- **槽 C 自升级中途断电**：自升级会先擦除槽 C 首块（含旧头页），最后才写新头页；若在写头页前断电，槽 C 头失效，shim 回退槽 B 正常启动（ZWRT/原厂链路），此时需要从原厂 U-Boot 通过 TFTP 重新写入槽 C。**`mtd1` block0 的 U-Boot、mtd1 block1 的 shim、`BWMETA` 均不受影响。**
- **Slot2 sysupgrade 中途断电**：`openwrt`/`kernel2`/`slot2_vhdr` 可能不完整，cspboot 不会选中无效 Slot2；按住 reset 仍可由 shim 从槽 C 进入 bootweb 重刷。不触碰 `mtd1`、`rootfs_data`、`slot2_fs_copy`、用户/默认配置。
- **`/api/switch/stock` 写提交块中途断电**：Slot1 头可能缺失，cspboot 回退到已通过预检的 Slot2（ZWRT）；`BWMETA` 仍保留 Slot1 vhdr 备份，恢复供电后可通过 bootweb 再次切回原厂。
- **`/api/switch/zwrt` 擦提交块后断电**：此时 Slot2 已通过 kernel/fs CRC 预检，上电直接启动 ZWRT，符合预期。

> 注意：上述残余风险只覆盖 bootweb 自身写入路径。若从 U-Boot 串口手动写入错误偏移（例如误写 `mtd1` block0 或槽 B），仍可能破坏 boot chain；请严格遵循 [installation.md](installation.md) 的固定命令与校验。

## 4. 验证结果

- 主机单测：`sh tools/test_host.sh`；布局测试覆盖全部 17 个区域、受保护区域拒绝所有写类别、跨区/空洞/Flash 末尾溢出拒绝、槽 C 与 BWMETA 精确边界。
- 交叉编译：`sh tools/build_wsl.sh`；构建脚本检查 payload 不超过 `0xdf800`。
- 上板验证：bootweb 自升级写入、槽 C 回读逐字节一致、整片备份 footer 与 1024 块 CRC 全通过、真实 sysupgrade 刷写后 cspboot 校验 `verify kernel success` / `verify fs success`。
- 曾发现并验证修复的硬件/驱动问题：冷启动 PHY 厂商初始化、SPI 高速时钟 bit20、蓝灯 GPIO0 line12；细节见 [testing.md](testing.md)。