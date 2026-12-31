#!/usr/bin/env python3
"""Minimal Kconfig-style configuration helper for axiomeKernel.

The kernel configuration lives in kernel/.config (Linux-style CONFIG_* lines).
`kernel/Kconfig` declares the available bool options and their defaults.
This script provides the small set of operations needed by the build:

  --emit-make           print CONFIG_* := y/n for make (defaults if .config
                        is missing)
  --sync-header PATH    write PATH (autoconf.h) if its content changed
  defconfig             reset .config from configs/axiome_defconfig (or
                        Kconfig defaults)
  menuconfig            prompt for each option interactively
"""

import argparse
import os
import re
import sys


def parse_kconfig(path):
    symbols = []
    current = None
    in_help = False
    with open(path) as f:
        for raw in f:
            line = raw.rstrip("\n")
            stripped = line.strip()
            if stripped.startswith("config "):
                name = stripped.split()[1]
                current = {
                    "name": name,
                    "type": "bool",
                    "default": "n",
                    "prompt": name,
                    "help": [],
                }
                symbols.append(current)
                in_help = False
                continue
            if current is None:
                continue
            if stripped.startswith("bool"):
                m = re.search(r'"([^"]*)"', stripped)
                if m:
                    current["prompt"] = m.group(1)
                in_help = False
            elif stripped.startswith("default "):
                current["default"] = stripped.split()[1]
                in_help = False
            elif stripped.startswith("help") or stripped.startswith("---help---"):
                in_help = True
            elif in_help:
                if stripped == "":
                    continue
                current["help"].append(stripped)
            elif stripped == "":
                in_help = False
    return symbols


def read_config(path):
    values = {}
    if not os.path.exists(path):
        return values
    with open(path) as f:
        for raw in f:
            line = raw.strip()
            m = re.match(r"^(CONFIG_[A-Za-z0-9_]+)=([ymn]|.*)$", line)
            if m:
                values[m.group(1)] = m.group(2)
                continue
            m = re.match(r"^# (CONFIG_[A-Za-z0-9_]+) is not set$", line)
            if m:
                values[m.group(1)] = "n"
    return values


def resolved(symbols, values, defconfig_path=None):
    defaults = {}
    for sym in symbols:
        defaults["CONFIG_" + sym["name"]] = sym["default"]

    if defconfig_path and os.path.exists(defconfig_path):
        with open(defconfig_path) as f:
            for raw in f:
                line = raw.strip()
                m = re.match(r"^(CONFIG_[A-Za-z0-9_]+)=([ymn])$", line)
                if m:
                    defaults[m.group(1)] = m.group(2)
                m = re.match(r"^# (CONFIG_[A-Za-z0-9_]+) is not set$", line)
                if m:
                    defaults[m.group(1)] = "n"

    out = {}
    for sym in symbols:
        key = "CONFIG_" + sym["name"]
        value = values.get(key, defaults.get(key, sym["default"]))
        if sym["type"] == "bool":
            value = "y" if value == "y" else "n"
        out[key] = value
    return out


def format_config(symbols, values):
    lines = [
        "# Automatically generated file; DO NOT EDIT.",
        "# axiomeKernel configuration",
        "",
    ]
    for sym in symbols:
        key = "CONFIG_" + sym["name"]
        if values.get(key) == "y":
            lines.append("%s=y" % key)
        else:
            lines.append("# %s is not set" % key)
    return "\n".join(lines) + "\n"


def format_header(symbols, values):
    lines = [
        "/* Automatically generated file; DO NOT EDIT. */",
        "#ifndef AXIOME_AUTOCONF_H",
        "#define AXIOME_AUTOCONF_H",
        "",
    ]
    for sym in symbols:
        key = "CONFIG_" + sym["name"]
        if values.get(key) == "y":
            lines.append("#define %s 1" % key)
        else:
            lines.append("/* %s is not set */" % key)
    lines += ["", "#endif /* AXIOME_AUTOCONF_H */"]
    return "\n".join(lines) + "\n"


def write_if_changed(path, content):
    old = None
    if os.path.exists(path):
        with open(path) as f:
            old = f.read()
    if old == content:
        return False
    parent = os.path.dirname(path)
    if parent:
        os.makedirs(parent, exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        f.write(content)
    os.replace(tmp, path)
    return True


def cmd_menuconfig(symbols, values):
    print("axiomeKernel configuration (y/n/blank keeps current)")
    for sym in symbols:
        key = "CONFIG_" + sym["name"]
        cur = values.get(key, sym["default"])
        if sym["help"]:
            print("\n%s" % "\n".join("  " + h for h in sym["help"]))
        while True:
            ans = input("%s [%s] (y/n): " % (sym["prompt"], "Y" if cur == "y" else "N"))
            ans = ans.strip().lower()
            if ans == "":
                break
            if ans in ("y", "yes", "1", "true"):
                cur = "y"
                break
            if ans in ("n", "no", "0", "false"):
                cur = "n"
                break
            print("Please answer y or n.")
        values[key] = cur
    return values


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kconfig", required=True)
    ap.add_argument("--config", required=True)
    ap.add_argument("--defconfig", default=None)
    ap.add_argument("--emit-make", action="store_true")
    ap.add_argument("--sync-header", metavar="PATH", default=None)
    ap.add_argument("--get", metavar="CONFIG_NAME", default=None)
    ap.add_argument("--write", action="store_true")
    ap.add_argument("command", nargs="?", choices=["defconfig", "menuconfig", "olddefconfig"])
    args = ap.parse_args()

    symbols = parse_kconfig(args.kconfig)
    if args.command == "defconfig":
        values = resolved(symbols, {}, args.defconfig)
        write_if_changed(args.config, format_config(symbols, values))
        print("wrote %s" % args.config)
        return 0

    values = resolved(symbols, read_config(args.config), args.defconfig)

    if args.command == "menuconfig":
        values = cmd_menuconfig(symbols, values)
        write_if_changed(args.config, format_config(symbols, values))
        print("wrote %s" % args.config)
        return 0

    if args.command == "olddefconfig":
        write_if_changed(args.config, format_config(symbols, values))
        print("wrote %s" % args.config)
        return 0

    if args.get:
        print(values.get(args.get, "n"))
        return 0

    if args.sync_header:
        write_if_changed(args.sync_header, format_header(symbols, values))

    if args.write:
        write_if_changed(args.config, format_config(symbols, values))

    if args.emit_make:
        for sym in symbols:
            key = "CONFIG_" + sym["name"]
            print("%s := %s" % (key, values[key]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
