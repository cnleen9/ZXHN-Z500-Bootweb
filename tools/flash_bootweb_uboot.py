#!/usr/bin/env python3
"""Flash ZXHN Z500 bootweb (slot C) + P3 shim (mtd1 block1) through stock U-Boot.

Start this script before powering on the router. It waits for the stock U-Boot
"Press 1 means entering boot mode" prompt, enters the boot-mode password,
downloads both files via TFTP, writes/reads back/compares them, and (by default)
resets into bootweb by sending 'b' at the shim prompt.

Requires: pyserial (`pip install pyserial`), a TFTP server rooted at the folder
containing --slotc and --shim. The boot-mode password is read from
--password or the Z500_BOOT_PASSWORD environment variable.

SAFETY: this script only writes slot C (0x7e00000) and mtd1 block1 (0x20000).
Always take a full .bwbak backup first as described in docs/installation.md.
"""
import argparse
import os
import sys
import time

try:
    import serial
except ImportError:
    raise SystemExit("pyserial is required: pip install pyserial")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default=os.environ.get("Z500_PORT", "COM7"))
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--password", default=os.environ.get("Z500_BOOT_PASSWORD", ""))
    ap.add_argument("--ipaddr", default="192.168.10.244")
    ap.add_argument("--serverip", default="192.168.10.128")
    ap.add_argument("--netmask", default="255.255.255.0")
    ap.add_argument("--slotc", default="bootweb-v2-slotc.bin")
    ap.add_argument("--shim", default="mtd1-block1-serial.bin")
    ap.add_argument("--erase-slotc", default="0x40000",
                    help="slot C erase length, hex (must fit inside 0xe0000)")
    ap.add_argument("--no-reboot", action="store_true",
                    help="leave U-Boot at prompt after both cmp.b checks pass")
    ap.add_argument("--no-send-b", action="store_true",
                    help="reset normally (stock slot B) instead of sending 'b'")
    args = ap.parse_args()

    if not args.password:
        raise SystemExit("boot-mode password missing: pass --password or set Z500_BOOT_PASSWORD")

    slotc_hex = "0x%x" % os.path.getsize(args.slotc) if os.path.exists(args.slotc) else ""
    shim_hex = "0x%x" % os.path.getsize(args.shim) if os.path.exists(args.shim) else ""
    if not slotc_hex or not shim_hex:
        raise SystemExit("slot C or shim file not found")
    slotc_len = int(slotc_hex, 16)
    shim_len = int(shim_hex, 16)
    erase_len = int(args.erase_slotc, 16)
    if not (0 < slotc_len <= 0xe0000):
        raise SystemExit("slot C image size 0x%x out of range 0..0xe0000" % slotc_len)
    if slotc_len > erase_len or erase_len > 0xe0000 or (erase_len & 0x1ffff):
        raise SystemExit("bad --erase-slotc: must align to 128 KiB and fit 0..0xe0000")
    if shim_len != 0x1800:
        raise SystemExit("shim image must be 6144 bytes (0x1800), got 0x%x" % shim_len)

    slotc_head = open(args.slotc, "rb").read(0x20)
    if slotc_head[:4] != b"ZSWC" or slotc_head[4] != 2:
        raise SystemExit("slot C image is not a ZSWC v2 image")
    shim_head = open(args.shim, "rb").read(0x800)
    if len(shim_head) != 0x800 or shim_head[0x10:0x14] != b"128s":
        raise SystemExit("shim block1 image does not contain the stock 128s header page")

    ser = serial.Serial(args.port, args.baud, timeout=0.05)
    time.sleep(0.1)
    ser.reset_input_buffer()

    def wait_prompt(cmd, timeout=30):
        print("U-Boot CMD> " + cmd, flush=True)
        if cmd:
            ser.write((cmd + "\r").encode())
        buf = ""
        end = time.time() + timeout
        while time.time() < end:
            n = ser.in_waiting
            if n:
                buf += ser.read(n).decode("utf-8", "replace")
            else:
                time.sleep(0.03)
            lines = [x.strip() for x in buf.splitlines() if x.strip()]
            if lines and lines[-1] == "=>":
                time.sleep(0.1)
                return buf
        return buf

    def bail(msg):
        print("BAIL: " + msg, flush=True)
        ser.close()
        sys.exit(2)

    def nand_cmd(cmd, timeout, must=()):
        out = wait_prompt(cmd, timeout)
        low = out.lower()
        for word in must:
            if word.lower() not in low:
                bail("command check failed (%s): %s\n%s" % (word, cmd, out[-1500:]))
        return out

    def tftp_load(name):
        out = ""
        for _ in range(4):
            out = wait_prompt("tftp 0x44000000 %s" % name, 30)
            if "bytes transferred" in out.lower():
                return out
            time.sleep(1)
        bail("tftp failed: %s\n%s" % (name, out[-1500:]))

    print("Waiting for stock U-Boot 'Press 1' prompt (power on now)...", flush=True)
    boot = ""
    sent_one = False
    pw_sent = False
    entered = False
    end = time.time() + 900
    while time.time() < end:
        n = ser.in_waiting
        if n:
            chunk = ser.read(n).decode("utf-8", "replace")
            boot += chunk
            if len(boot) > 20000:
                boot = boot[-10000:]
            low = boot.lower()
            if not sent_one and "press 1" in low:
                ser.write(b"1")
                sent_one = True
                print("[SENT boot-mode 1]", flush=True)
            if sent_one and ("password" in low or "passwd" in low) and not pw_sent:
                ser.write((args.password + "\r").encode())
                pw_sent = True
                print("[SENT U-Boot password]", flush=True)
            lines = [x.strip() for x in boot.splitlines() if x.strip()]
            if sent_one and pw_sent and lines and lines[-1] == "=>":
                entered = True
                break
        else:
            time.sleep(0.02)
    if not entered:
        bail("no U-Boot prompt\n" + boot[-2000:])
    print("[IN U-Boot shell]", flush=True)

    for cmd in ("setenv ipaddr " + args.ipaddr,
                "setenv serverip " + args.serverip,
                "setenv netmask " + args.netmask):
        wait_prompt(cmd, 8)

    alive = False
    for _ in range(8):
        out = wait_prompt("ping " + args.serverip, 8)
        if "is alive" in out.lower():
            alive = True
            break
        time.sleep(1)
    if not alive:
        bail("ping TFTP host failed")

    # 1) Slot C first: erase, write, read back, compare
    tftp_load(os.path.basename(args.slotc))
    nand_cmd("nand erase 0x7e00000 0x%x" % erase_len, 60, ("complete", "ok"))
    nand_cmd("nand write 0x44000000 0x7e00000 " + slotc_hex, 90, ("written: ok",))
    nand_cmd("nand read 0x44100000 0x7e00000 " + slotc_hex, 60)
    nand_cmd("cmp.b 0x44000000 0x44100000 " + slotc_hex, 90, ("were the same",))

    # 2) mtd1 block1 shim last: erase, write, read back, compare
    tftp_load(os.path.basename(args.shim))
    nand_cmd("nand erase 0x20000 0x20000", 60, ("complete", "ok"))
    nand_cmd("nand write 0x44000000 0x20000 " + shim_hex, 90, ("written: ok",))
    nand_cmd("nand read 0x44100000 0x20000 " + shim_hex, 60)
    nand_cmd("cmp.b 0x44000000 0x44100000 " + shim_hex, 90, ("were the same",))

    print("BOTH_FLASHED_OK", flush=True)
    if args.no_reboot:
        ser.close()
        return

    ser.write(b"reset\r")
    buf = ""
    sent_b = False
    end = time.time() + 60
    while time.time() < end:
        n = ser.in_waiting
        if n:
            chunk = ser.read(n).decode("utf-8", "replace")
            buf += chunk
            if len(buf) > 30000:
                buf = buf[-15000:]
            if not args.no_send_b and not sent_b and "press 'b'" in buf:
                ser.write(b"b")
                sent_b = True
                print("[SENT serial key b]", flush=True)
            if "[eth] WAN link up" in buf and "bootweb>" in buf:
                break
        else:
            time.sleep(0.03)
    print(buf[-2500:], flush=True)
    ser.close()


if __name__ == "__main__":
    main()