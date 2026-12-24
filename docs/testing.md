# 测试流程与实机结果

更新时间：2026-12-23

## 1. 主机侧测试

```sh
# 单元测试（无固件参数时只跑布局/解析/备份结构等内置测试）
sh bootweb-v2/tools/test_host.sh

# 可选传入真实标准 sysupgrade 固件，额外跑解析校验
sh bootweb-v2/tools/test_host.sh \
  zwrt-zte-zx279128s-zte_zxhn-z500-squashfs-sysupgrade.bin
```

覆盖内容：17 个 Flash 区域布局自检、受保护区域拒绝全部写类别、跨区和空洞/末尾溢出拒绝、Slot C 与 BWMETA 精确边界、`.bwbak` footer/解析、ZSWC 头生成/校验、sysupgrade tar 解析等。

## 2. 构建验证

```sh
TC=/path/to/arm-openwrt-linux/bin sh bootweb-v2/tools/build_wsl.sh
```

检查：

- `build/bootweb-v2-dev.bin` 生成成功且 ≤ `0xdf800`；
- `build/bootweb-v2-slotc.bin` 为 2 KiB `ZSWC v2` 头 + payload；
- 脚本末尾打印 `BUILD_OK` 以及两个产物的 SHA256。

## 3. 上板测试顺序

建议按以下阶段执行，前一步通过后再进入下一步：

### A. RAM 加载（只读/不改 Flash）

1. 串口连接并开始抓日志（`115200 8N1`）。
2. 原厂 U-Boot 下 `tftp 0x43000000 bootweb-v2-dev.bin` → `crc32 0x43000000 0x1b86a` 校验 CRC32 `0x25db9559` → `go 0x43000000`。
3. 观察：启动日志、蓝灯由闪烁转为长亮、WAN 链路 up、DHCP 获取地址（以串口打印为准）。
4. HTTP 检查：`GET /` 返回 200；`GET /api/status`、`/api/partitions`（16 区域，受保护标志正确）。
5. 备份检查：下载 `/api/backup/full`，大小为 134,225,920 B，`verify_bwbak.py --list` 输出 `OK: footer CRC + 1024 block CRCs valid ... regions=16`。

### B. 槽 C + shim 首次写入

1. 按 [installation.md](installation.md) 完成整片备份后，先刷槽 C 并 `cmp.b` 校验，再按 5.2 两段式刷 `mtd1` block1（先写 `0x20800` shim 页并 `cmp.b`，最后写 `0x20000` 原厂头页并 `cmp.b`）。
2. `reset` 不带按键、不发 `b`：应输出 `skip slot C, use slot B` → 槽 B CRC OK → 原厂启动正常。
3. 按住 reset 或 shim 提示 `press 'b'` 时发送 `b`：应看到 shim 打印槽 C `magic=0x4357535a version=0x2 len=0x1b86a crc32=0x25db9559` 并校验通过 → bootweb 启动 → 蓝灯闪烁后长亮 → DHCP/HTTP 正常。

### C. 备份与界面

- `rootfs` 单分区备份、整片备份；校验文件长度与 CRC。
- Web UI 上传进度、状态/日志、分区下载显示正常；页面 gzip 后约 5.6 KiB。

### D. sysupgrade 与原厂 ↔ ZWRT 切换

- 通过 Web/接口上传标准 `*-squashfs-sysupgrade.bin`，确认 HTTP 200、写入顺序 `openwrt → kernel2 → slot2_vhdr`，重启串口出现 `verify kernel success!!` / `verify fs success!!`，ZWRT 正常启动。
- 在 bootweb 中验证 `/api/switch/stock`、`/api/switch/zwrt`：切换后串口 `pdt_getimg select` 与对应槽启动符合 [architecture.md](architecture.md) 第 6 节。

### E. 槽 C 自升级

- 上传新的 `bootweb-v2-slotc.bin` 到 `/api/bootweb/upgrade`，确认返回 200、镜像长度/payload CRC 回显正确；
- 下载 `slot_c_image` 回读前 N 字节与源文件逐字节一致；
- 断电演练：在自升级中途断电，重启应回退槽 B 原厂/ZWRT，不进入半写 bootweb；恢复供电后从原厂 U-Boot 重新刷槽 C。

### F. 回退与救砖演练（可选）

- 临时破坏/擦除槽 C 头，确认 shim 自动回退槽 B；
- 按 [installation.md](installation.md) 第 7.2 节验证从预备份恢复 `mtd1` block1（如需要）；
- 不建议在非必要情况下主动制造 `mtd1 头页损坏` 场景；如触发 `BTL#`，保存完整日志。

## 4. 已完成的实机验证（Z500）

- 槽 C 冷启动网络：修复 PHY 厂商初始化后，`DHCP` 获取成功、`link_mask=4`、RX 正常；串口 `net` 与 HTTP `/` 返回 200。
- SPI 高速时钟：修复 `TOPCRM_CLK_SEL bit20` 后实测：`nand_read 1MiB` 51 ms、`quad_read 1MiB` 23 ms、`crc32 1MiB` 7 ms；HTTP `rootfs` 备份 1.44 s（约 11.95 MB/s），整片备份 11.97 s（约 11.2 MB/s）。
- LED：进入 bootweb 时蓝灯 200 ms 闪烁，网络/HTTP 就绪后长亮。
- 整片备份：134,225,920 B，footer CRC + 1024 块 CRC 校验通过。
- 槽 C 自升级：上传新镜像 HTTP 200，下载 `slot_c_image` 回读逐字节一致，`BWMETA` 序号正常递增。
- 标准 sysupgrade：真实 `squashfs-sysupgrade.bin` 上传成功，串口 `verify kernel success!!` / `verify fs success!!`。
- 原厂 ↔ ZWRT 切换：`slot1_commit` 擦除后 cspboot 稳定选择 Slot 2；写回 Slot 1 vhdr 后选择 Slot 1。
- shim 安装与安全校验：写入后 `cmp.b` 一致；槽 B payload CRC32 实测 `0x5523f32e`。
- 主机单测与布局安全检查见 [safety.md](safety.md)。

## 5. 已知限制

- 当前版本管理面为 WAN DHCP 客户端，固定 `192.168.1.1/24` + DHCP Server 的 LAN-only 模式尚未实现；若测试网段无 DHCP 服务器，需要用串口读取状态或先提供 DHCP。
- 仅验证 ZXHN Z500（ZX279128S + W25N01GV 128 MiB）硬件；其他 Flash 型号或分区布局未经确认前不要刷写。
- `BTL#` XMODEM 完整恢复流程未作为常规测试项反复演练，详见 [installation.md](installation.md) 第 7.3 节。