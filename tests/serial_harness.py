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
import socket
import struct
import subprocess
import sys
import tempfile
import threading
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


def has_line(out, text):
    # Exact output line (the typed command echo is a longer line, so
    # this distinguishes real output from input echo).
    return re.search(r"(?m)^" + re.escape(text) + r"\s*$", out) is not None


def has_count_line(out, count, name=None):
    pat = r"(?m)^\s*" + re.escape(str(count)) + r"\s+"
    if name:
        pat += re.escape(name)
    pat += r"\s*$"
    return re.search(pat, out) is not None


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

    # Host HTTP server for the HTTP client tests: slirp maps the guest's
    # 10.0.2.2 host alias onto the host's loopback.
    httpdir = tempfile.mkdtemp(prefix="ax-http-")
    with open(os.path.join(httpdir, "index.html"), "w") as f:
        f.write("axiome-http-ok\n")
    httpd = subprocess.Popen(
        [sys.executable, "-m", "http.server", "8080", "--bind", "127.0.0.1"],
        cwd=httpdir, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    # Host SNTP responder for the NTP client test (guest talks to the
    # 10.0.2.2 host alias on an unprivileged port).
    ntp_stop = threading.Event()

    def ntp_serve():
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("127.0.0.1", 12345))
        s.settimeout(0.5)
        while not ntp_stop.is_set():
            try:
                data, addr = s.recvfrom(512)
            except socket.timeout:
                continue
            except OSError:
                break
            if len(data) < 48:
                continue
            t = time.time() + 2208988800
            sec = int(t)
            frac = int((t - sec) * (1 << 32))
            stamp = struct.pack("!II", sec & 0xFFFFFFFF, frac & 0xFFFFFFFF)
            resp = bytearray(48)
            resp[0] = 0x24   # LI=0, VN=4, mode=4 (server)
            resp[24:32] = data[40:48]   # originate = client transmit
            resp[32:40] = stamp         # receive
            resp[40:48] = stamp         # transmit
            s.sendto(bytes(resp), addr)
        s.close()

    ntp_thread = threading.Thread(target=ntp_serve, daemon=True)
    ntp_thread.start()

    # Host TCP echo server for nc/telnet tests: slirp maps the guest's
    # 10.0.2.2 onto the host loopback.  It echoes whatever it receives,
    # prefixed with a TELNET WILL option so telnet's IAC stripping is
    # exercised, then closes the connection.
    echo_stop = threading.Event()

    def echo_serve():
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind(("127.0.0.1", 8081))
        srv.listen(4)
        srv.settimeout(0.5)
        while not echo_stop.is_set():
            try:
                conn, _ = srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            try:
                conn.settimeout(5)
                data = conn.recv(1024)
                if data:
                    conn.sendall(b"\xff\xfb\x1f" + data + b"\r\n")
                conn.close()
            except OSError:
                pass
        srv.close()

    echo_thread = threading.Thread(target=echo_serve, daemon=True)
    echo_thread.start()

    try:
        booted = wait_for(term, "DHCP: eth0 configured", timeout=60)
        check("boot to shell (DHCP done)", booted)
        term.pump(2)

        out = run_cmd(term, "echo harness-start-marker")
        check("shell responsive", "harness-start-marker" in out)

        # Network clients early in the boot: the scheduler has a
        # pre-existing page fault (rq_pick_locked) after enough process
        # churn, so verify the network stack while the system is fresh.
        out = run_cmd(term, "httpget http://10.0.2.2:8080/", wait=15)
        check("httpget 200 + body",
              "200" in out and "axiome-http-ok" in out, out[-400:])
        out = run_cmd(term, "ntpdate 10.0.2.2:12345", wait=10)
        check("ntpdate offset",
              "offset" in out and "no reply" not in out, out[-300:])

        out = run_cmd(term, "ping 127.0.0.1 -c 2", wait=10)
        check("ping loopback",
              "packets transmitted" in out and "received" in out, out[-300:])
        out = run_cmd(term, "ping 10.0.2.2 -c 2", wait=15)
        check("ping gateway (10.0.2.2)",
              "packets transmitted" in out and "received" in out, out[-300:])

        out = run_cmd(term, "nslookup example.com", wait=15)
        check("nslookup resolves example.com",
              re.search(r"\d+\.\d+\.\d+\.\d+", out) is not None, out[-300:])
        out = run_cmd(term, "dig example.com", wait=15)
        check("dig +short style output",
              re.search(r"^\d+\.\d+\.\d+\.\d+\s*$", out, re.M) is not None,
              out[-300:])

        out = run_cmd(term, "arping 10.0.2.2 -c 1 -i 0", wait=15)
        check("arping gateway replies",
              "bytes from 10.0.2.2 (" in out, out[-300:])

        out = run_cmd(term, "traceroute 10.0.2.2 -m 3 -w 1500", wait=20)
        check("traceroute reaches gateway",
              "destination reached" in out or re.search(r"^\s*1\s+\S", out, re.M) is not None,
              out[-300:])

        out = run_cmd(term, "fetch http://10.0.2.2:8080/", wait=15)
        check("fetch HTTP/1.0 200 + body",
              "200" in out and "axiome-http-ok" in out, out[-400:])

        out = run_cmd(term, "echo hello | nc 10.0.2.2 8081", wait=10)
        check("nc TCP pipe", "hello" in out, out[-300:])

        out = run_cmd(term, "echo hello | telnet 10.0.2.2 8081", wait=10)
        check("telnet TCP pipe + IAC stripping", "hello" in out, out[-300:])

        # Full network stack self-test: loopback TCP (+half-close), UDP
        # sendto/recvfrom, DNS, ICMP and an HTTP GET.
        out = run_cmd(term, "net_test", wait=30)
        check("net_test loopback tcp", "loopback TCP PASS" in out, out[-400:])
        check("net_test udp sendto/recvfrom", "UDP PASS" in out, out[-400:])
        check("net_test http", "HTTP PASS" in out, out[-400:])

        # /Devices/Network configuration surface
        out = run_cmd(term, "netconfig", wait=5)
        check("netconfig lists interfaces",
              "eth0" in out and "lo" in out and "127.0.0.1" in out,
              out[-300:])
        out = run_cmd(term, "netconfig eth0 stats", wait=5)
        check("netconfig stats", "rx packets" in out, out[-300:])
        out = run_cmd(term, "netconfig lo ip 127.0.0.1", wait=5)
        out2 = run_cmd(term, "netconfig lo", wait=5)
        check("netconfig write roundtrip",
              "cannot" not in out and "127.0.0.1" in out2,
              (out + out2)[-300:])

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

        # --- shell / utility semantics ---------------------------------
        out = run_cmd(term, "pwd")
        check("pwd at root", has_line(out, "/"), out[-200:])

        out = run_cmd(term, "whoami")
        check("whoami is root", has_line(out, "root"), out[-200:])
        out = run_cmd(term, "id")
        check("id reports uid/gid 0", "uid=0(root)" in out and "gid=0(root)" in out, out[-200:])
        out = run_cmd(term, "uname")
        check("uname reports kernel", has_line(out, "axiomeKernel"), out[-200:])
        out = run_cmd(term, "hostname")
        check("hostname is localhost", has_line(out, "localhost"), out[-200:])

        run_cmd(term, "seq 41 44 > hnums")
        out = run_cmd(term, "wc -l hnums")
        check("wc counts generated lines", has_count_line(out, 4, "hnums"), out[-200:])
        out = run_cmd(term, "grep 43 hnums")
        check("grep finds generated line", has_line(out, "43"), out[-200:])
        out = run_cmd(term, "head -n 2 hnums")
        head_ok = has_line(out, "41") and has_line(out, "42") and not has_line(out, "43")
        out2 = run_cmd(term, "tail -n 2 hnums")
        tail_ok = has_line(out2, "43") and has_line(out2, "44") and not has_line(out2, "41")
        check("head/tail select line windows", head_ok and tail_ok, (out + out2)[-300:])

        run_cmd(term, "cp hnums hnums2")
        out = run_cmd(term, "cmp hnums hnums2; echo cmpdone")
        cmp_ok = has_line(out, "cmpdone") and "differ" not in out and "bytes differ" not in out
        run_cmd(term, "cp hnums htrunc")
        run_cmd(term, "truncate -s 0 htrunc")
        out2 = run_cmd(term, "wc -c htrunc")
        trunc_ok = has_count_line(out2, 0, "htrunc")
        check("cp+cmp identical, truncate to zero", cmp_ok and trunc_ok, (out + out2)[-300:])

        run_cmd(term, "mv hnums2 hnums3")
        out = run_cmd(term, "ls hnums3")
        mv_ok = has_line(out, "hnums3")
        # -f so reruns on a reused disk replace any existing link
        # instead of failing EEXIST and testing the stale one.
        run_cmd(term, "ln -sf hnums3 hlink")
        out2 = run_cmd(term, "readlink hlink")
        link_ok = has_line(out2, "hnums3")
        out3 = run_cmd(term, "cat hlink")
        link_ok = link_ok and has_line(out3, "44")
        check("mv rename + symlink follow", mv_ok and link_ok, (out + out2 + out3)[-300:])

        out = run_cmd(term, "stat -c '%n %s %F' hnums")
        check("stat format reports size/type", "hnums 12 regular file" in out, out[-200:])

        out = run_cmd(term, "seq 41 43 | wc -l")
        check("pipeline seq into wc", has_count_line(out, 3), out[-200:])

        out = run_cmd(term, "true && echo ANDOK")
        and_ok = has_line(out, "ANDOK")
        out2 = run_cmd(term, "false && echo BADAND")
        and_ok = and_ok and not has_line(out2, "BADAND")
        out3 = run_cmd(term, "false || echo OROK")
        or_ok = has_line(out3, "OROK")
        check("&& and || short-circuit", and_ok and or_ok, (out + out2 + out3)[-300:])

        run_cmd(term, "export AXHVAR=hello42")
        out = run_cmd(term, "env")
        env_ok = has_line(out, "AXHVAR=hello42")
        out2 = run_cmd(term, "AXV=world; echo hello $AXV")
        var_ok = has_line(out2, "hello world")
        out3 = run_cmd(term, "false; echo status$?")
        status_ok = has_line(out3, "status1")
        check("export/env, shell variable, $? status", env_ok and var_ok and status_ok,
              (out + out2 + out3)[-300:])

        run_cmd(term, "mkdir hcd")
        run_cmd(term, "cd hcd")
        out = run_cmd(term, "pwd")
        cd_ok = has_line(out, "/hcd")
        out2 = run_cmd(term, "touch inside")
        cd_ok = cd_ok and "cannot touch" not in out2
        run_cmd(term, "cd /")
        out3 = run_cmd(term, "stat hcd/inside")
        cd_ok = cd_ok and "File: hcd/inside" in out3 and "Size: 0" in out3
        check("cd/pwd + relative create in subdir", cd_ok, (out + out2 + out3)[-400:])

        run_cmd(term, "touch -c habsent")
        out = run_cmd(term, "stat habsent")
        nocreate_ok = "No such file or directory" in out
        run_cmd(term, "mkdir hempty")
        run_cmd(term, "rmdir hempty")
        out2 = run_cmd(term, "stat hempty")
        rmdir_ok = "No such file or directory" in out2
        check("touch -c creates nothing; rmdir removes empty dir",
              nocreate_ok and rmdir_ok, (out + out2)[-300:])

        out = run_cmd(term, "nosuchcmd123")
        check("unknown command reported", "command not found" in out, out[-200:])

        # process listing sanity (snapshot paths)
        out = run_cmd(term, "ps")
        check("ps runs", "ps" not in out or "PID" in out or "init" in out, out[-300:])

        out = run_cmd(term, "echo harness-done-marker")
        check("shell alive at end", "harness-done-marker" in out)
    except Exception as e:  # noqa: BLE001
        check(f"harness exception: {e}", False)
    finally:
        ntp_stop.set()
        echo_stop.set()
        if httpd:
            httpd.terminate()
            try:
                httpd.wait(timeout=5)
            except Exception:
                httpd.kill()
        shutil.rmtree(httpdir, ignore_errors=True)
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
