"""aximage - build and verify axiomeOS `.aximage` files.

Usage:
  aximage build --root DIR --output PATH
  aximage verify IMAGE
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import deploylib


def cmd_build(args):
    deploylib.build_image(args.root, args.output)
    print("aximage: wrote %s" % args.output)
    return 0


def cmd_verify(args):
    manifest = deploylib.verify_image(args.image)
    print("aximage: %s is a valid %s image (release %s)"
          % (args.image, deploylib.DISTRIBUTION, manifest["release"]))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(prog="aximage")
    sub = ap.add_subparsers(dest="command", required=True)

    p_build = sub.add_parser("build")
    p_build.add_argument("--root", required=True)
    p_build.add_argument("--output", required=True)
    p_build.set_defaults(func=cmd_build)

    p_verify = sub.add_parser("verify")
    p_verify.add_argument("image")
    p_verify.set_defaults(func=cmd_verify)

    args = ap.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
