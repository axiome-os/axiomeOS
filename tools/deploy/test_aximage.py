"""Host-side tests for the .aximage format (aximage)."""

import json
import os
import sys
import tarfile
from io import BytesIO
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import deploylib
import aximage


def make_staging(base, release, files, minimum=None):
    """Create a staging tree with the given {relpath: bytes} files."""
    root = tempfile.mkdtemp(dir=base)
    manifest = {
        "format_version": 1,
        "distribution": "axiomeOS",
        "release": release,
        "architecture": "x86_64",
        "boot_mode": "uefi",
        "filesystem": "axfs2",
        "minimum_deploy_version": minimum or release,
        "components": ["bootloader", "kernel", "system"],
    }
    with open(os.path.join(root, "manifest.json"), "w") as f:
        json.dump(manifest, f, indent=2)
    os.makedirs(os.path.join(root, "metadata"))
    with open(os.path.join(root, "metadata", "version"), "w") as f:
        f.write(release + "\n")
    for rel, data in files.items():
        path = os.path.join(root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        if isinstance(data, str):
            data = data.encode()
        with open(path, "wb") as f:
            f.write(data)
    return root


def default_files(release):
    return {
        "boot/kernel.elf": b"kernel-" + release.encode(),
        "boot/axboot.efi": b"axboot-" + release.encode(),
        "system/bin/init": b"#!/bin/sh\n",
        "system/etc/conf": "key=%s\n" % release,
        "system/home/data": "user data\n",
    }


class ImageTests(unittest.TestCase):
    def setUp(self):
        self.base = tempfile.mkdtemp(prefix="axtest-")

    def tearDown(self):
        import shutil
        shutil.rmtree(self.base, ignore_errors=True)

    def test_build_and_verify(self):
        root = make_staging(self.base, "0.1.0", default_files("0.1.0"))
        image = os.path.join(self.base, "img.aximage")
        deploylib.build_image(root, image)
        manifest = deploylib.verify_image(image)
        self.assertEqual(manifest["release"], "0.1.0")
        self.assertEqual(manifest["format_version"], 1)
        self.assertIn("boot/kernel.elf", manifest["checksums"])

    def test_verify_rejects_checksum_mismatch(self):
        root = make_staging(self.base, "0.1.0", default_files("0.1.0"))
        image = os.path.join(self.base, "img.aximage")
        deploylib.build_image(root, image)
        bad = os.path.join(self.base, "bad.aximage")
        with tarfile.open(image) as tar:
            members = tar.getmembers()
            payload = {}
            for m in members:
                if m.isfile():
                    payload[m.name] = tar.extractfile(m).read()
        manifest = json.loads(payload["manifest.json"])
        manifest["checksums"]["boot/kernel.elf"] = "0" * 64
        payload["manifest.json"] = (
            json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode()
        with tarfile.open(bad, "w") as tar:
            for m in members:
                if m.isfile():
                    data = payload[m.name]
                    m.size = len(data)
                    tar.addfile(m, BytesIO(data))
                else:
                    tar.addfile(m)
        with self.assertRaises(deploylib.ImageError):
            deploylib.verify_image(bad)

    def test_verify_rejects_unsafe_member(self):
        root = make_staging(self.base, "0.1.0", default_files("0.1.0"))
        image = os.path.join(self.base, "img.aximage")
        deploylib.build_image(root, image)
        bad = os.path.join(self.base, "bad.aximage")
        with tarfile.open(image, "a") as tar:
            info = tarfile.TarInfo("../evil")
            info.size = 0
            tar.addfile(info)
        with self.assertRaises(deploylib.ImageError):
            deploylib.verify_image(bad)

    def test_aximage_cli(self):
        root = make_staging(self.base, "0.1.0", default_files("0.1.0"))
        image = os.path.join(self.base, "img.aximage")
        rc = aximage.main(["build", "--root", root, "--output", image])
        self.assertEqual(rc, 0)
        rc = aximage.main(["verify", image])
        self.assertEqual(rc, 0)


if __name__ == "__main__":
    unittest.main()
