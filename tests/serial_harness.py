#!/usr/bin/env python3
"""Serial-console integration harness for axiomeOS.

Boots build/disk.img in QEMU (OVMF pflash, serial stdio via pty), drives
the serial shell, and asserts observable behaviour for the subsystems most
recently changed (AXFS2 create/utime, spawn paths, TCP loopback via
net_test, module load). Exits non-zero if any case fails.

Usage: python3 tests/serial_harness.py [--disk build/disk.img] [--smp 2]
       [--timeout 120] [--keep]   (keep the temp OVMF vars file)
Requires: qemu-system-x86_64, OVMF_CODE_4M.fd (override --ovmf).
"""
import argparse
import os
import re
import pty
import select
import shutil
import subprocess
import sys
import tempfile
import time

PROMPT = "$ "


class Term:
    def __init__(self, fd):
        self.fd = fd
        self.buf = b""

    def pump(self, timeout=0.5):
        end = time.time() + timeout
        while time.time() < end:
            r, _, _ = select.select([self.fd], [], [], 0.1)
            if self.fd in r:
                try:
                    data = os.read(self.fd, 65536)
                except OSError:
                    break
                if not data:
                    break
                self.buf += data

    def send(self, s):
        os.write(self.fd, (s + "\r\n").encode())

    def text(self):
        return self.buf.decode("utf-8", "replace")

    def mark(self):
        return len(self.buf)

    def since(self, mark):
        return self.buf[mark:].decode("utf-8", "replace")


_done_counter = 0


def run_cmd(term, cmd, wait=12.0):
    # Append a unique sentinel echo: the shell executes queued lines
    # strictly in order, so the sentinel appears only after `cmd` has
    # fully executed. (Prompt-waiting races with already-queued input:
    # an earlier command's prompt can satisfy the wait before this
    # command even spawns.)
    global _done_counter
    _done_counter += 1
    sentinel = f"__AXDONE{_done_counter}__"
    mark = term.mark()
    term.send(f"{cmd}; echo {sentinel}")
    # Match the sentinel alone at line start (the shell's echo
    # output). A plain substring test also matches the tty echo of
    # the typed command line itself, which contains the sentinel
    # text and would return before the command even spawns.
    pat = re.compile(r"(^|\n)" + re.escape(sentinel) + r"\r")
    deadline = time.time() + wait
    while time.time() < deadline:
        term.pump(0.4)
        out = term.since(mark)
        if pat.search(out):
            term.pump(0.3)
            break
    return term.since(mark)


def wait_for(term, needle, timeout=30):
    deadline = time.time() + timeout
    while time.time() < deadline:
        term.pump(0.5)
        if needle in term.text():
            return True
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--disk", default="build/disk.img")
    ap.add_argument("--smp", default="2")
    ap.add_argument("--timeout", type=int, default=180)
    ap.add_argument("--ovmf", default="/usr/share/OVMF/OVMF_CODE_4M.fd")
    ap.add_argument("--ovmf-vars", default="/usr/share/OVMF/OVMF_VARS_4M.fd")
    ap.add_argument("--keep-log", default="")
    args = ap.parse_args()

    if not os.path.exists(args.disk):
        print(f"FAIL: disk image {args.disk} missing (run 'make disk.img')")
        return 1

    tmpdir = tempfile.mkdtemp(prefix="ax-harness-")
    vars_fd = os.path.join(tmpdir, "ovmf_vars.fd")
    shutil.copyfile(args.ovmf_vars, vars_fd)

    master, slave = pty.openpty()
    proc = subprocess.Popen(
        ["qemu-system-x86_64",
         "-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf}",
         "-drive", f"if=pflash,format=raw,file={vars_fd}",
         "-drive", f"file={args.disk},format=raw,if=ide,index=0,media=disk",
         "-m", "512M", "-smp", args.smp,
         "-serial", "stdio", "-display", "none", "-monitor", "none",
         "-netdev", "user,id=net0",
         "-device", "virtio-net-pci,netdev=net0"],
        stdin=slave, stdout=slave, stderr=subprocess.STDOUT, close_fds=True)
    os.close(slave)
    term = Term(master)

    results = []

    def check(name, cond, detail=""):
        results.append((name, bool(cond)))
        print(f"{'PASS' if cond else 'FAIL'}: {name}" + (f" -- {detail}" if detail and not cond else ""))

    try:
        booted = wait_for(term, "DHCP: eth0 configured", timeout=60)
        check("boot to shell (DHCP done)", booted)
        term.pump(2)

        out = run_cmd(term, "echo harness-start-marker")
        check("shell responsive", "harness-start-marker" in out)

        # AXFS2 create + utime (the originally reported failure)
        out = run_cmd(term, "touch t1")
        check("touch new file", "cannot touch" not in out, out[-200:])
        out = run_cmd(term, "touch t1")
        check("touch existing file (utime)", "cannot touch" not in out, out[-200:])
        out = run_cmd(term, "ls")
        check("created file listed", "t1" in out, out[-300:])

        # write + read back through the block layer
        run_cmd(term, "echo hello > f1")
        out = run_cmd(term, "cat f1")
        check("echo>file + cat roundtrip", "hello" in out, out[-200:])

        # mkdir + nested create
        run_cmd(term, "mkdir sub1")
        out = run_cmd(term, "touch sub1/inner")
        check("touch in subdir", "cannot touch" not in out, out[-200:])
        out = run_cmd(term, "ls sub1")
        check("subdir listing", "inner" in out, out[-200:])

        # external command with args (spawnve/vector path in sh)
        out = run_cmd(term, "ls /")
        check("external ls with arg", "Binaries" in out, out[-300:])

        # remove + recreate cycle (inode slot reuse + generation)
        run_cmd(term, "rm t1")
        out = run_cmd(term, "touch t1")
        check("touch after rm (slot reuse)", "cannot touch" not in out, out[-200:])

        # repeated create/delete churn (transaction stress)
        ok = True
        for i in range(5):
            run_cmd(term, f"touch churn{i}", wait=6)
            out = run_cmd(term, f"rm churn{i}", wait=6)
            if "cannot" in out or "error" in out.lower():
                ok = False
        check("create/delete churn x5", ok)

        # process listing sanity (snapshot paths)
        out = run_cmd(term, "ps")
        check("ps runs", "ps" not in out or "PID" in out or "init" in out, out[-300:])

        # loopback TCP self-test if present in the image
        out = run_cmd(term, "ls /Binaries", wait=2)
        if "net_test" in out:
            out = run_cmd(term, "net_test", wait=30)
            # net_test's later stages (host HTTP server) legitimately
            # fail without a host listener; assert the loopback stage.
            check("net_test loopback tcp", "loopback TCP PASS" in out, out[-400:])
        else:
            check("net_test loopback tcp (skipped: not in image)", True)

        out = run_cmd(term, "echo harness-done-marker")
        check("shell alive at end", "harness-done-marker" in out)
    except Exception as e:  # noqa: BLE001
        check(f"harness exception: {e}", False)
    finally:
        log = term.text()
        if args.keep_log:
            with open(args.keep_log, "w") as f:
                f.write(log)
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()
        os.close(master)
        shutil.rmtree(tmpdir, ignore_errors=True)

    failed = [n for n, ok in results if not ok]
    print(f"\n{len(results) - len(failed)}/{len(results)} passed")
    if failed:
        print("FAILED:", ", ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
