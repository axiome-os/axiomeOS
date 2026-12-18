"""Host-side tests for the axupdate commands."""

import json
import os
import shutil
import sys
import tarfile
from io import BytesIO
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import deploylib
import axupdate


def make_staging(base, release, files, minimum=None):
    """Create a staging tree with the given {relpath: bytes} files."""
    import json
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


class UpdateTests(unittest.TestCase):
    def setUp(self):
        self.base = tempfile.mkdtemp(prefix="axupdate-")

    def tearDown(self):
        shutil.rmtree(self.base, ignore_errors=True)

    def build(self, name, release, files, minimum=None):
        root = make_staging(self.base, release, files, minimum=minimum)
        image = os.path.join(self.base, name + ".aximage")
        deploylib.build_image(root, image)
        return image

    def test_apply_preserves_user_data(self):
        old_files = default_files("0.1.0")
        old = self.build("old", "0.1.0", old_files)
        new_files = {
            "boot/kernel.elf": b"kernel-0.2.0",
            "boot/axboot.efi": b"axboot-0.2.0",
            "system/bin/init": b"#!/bin/sh\nnew\n",
            "system/etc/conf": "key=old-preserved\n",
            "system/home/data": "user data\n",
        }
        new = self.build("new", "0.2.0", new_files, minimum="0.1.0")
        work = os.path.join(self.base, "work")
        rc = axupdate.main(["apply", old, new, "--work", work])
        self.assertEqual(rc, 0)
        result = os.path.join(work, "axiomeOS-0.2.0.aximage")
        # system/etc/conf from the old image is preserved in the result.
        with tarfile.open(old) as tar:
            conf_old = tar.extractfile("system/etc/conf").read()
        with tarfile.open(result) as tar:
            conf_result = tar.extractfile("system/etc/conf").read()
        self.assertEqual(conf_result, conf_old)
        manifest = deploylib.verify_image(result)
        self.assertEqual(manifest["release"], "0.2.0")
        with open(os.path.join(work, "update.journal")) as f:
            journal = json.load(f)
        self.assertEqual(journal["target_version"], "0.2.0")
        self.assertEqual(journal["stage"], "done")
        # Backups of replaced files exist outside the staging tree.
        self.assertTrue(os.path.isdir(os.path.join(work, "backup")))

    def test_apply_removes_missing_files(self):
        old_files = dict(default_files("0.1.0"))
        old_files["boot/extra.efi"] = b"extra"
        old = self.build("old", "0.1.0", old_files)
        new = self.build("new", "0.2.0", default_files("0.2.0"),
                         minimum="0.1.0")
        work = os.path.join(self.base, "work")
        rc = axupdate.main(["apply", old, new, "--work", work])
        self.assertEqual(rc, 0)
        result = os.path.join(work, "axiomeOS-0.2.0.aximage")
        with tarfile.open(result) as tar:
            names = set(m.name for m in tar.getmembers())
        self.assertNotIn("boot/extra.efi", names)
        with open(os.path.join(work, "update.journal")) as f:
            journal = json.load(f)
        actions = {e["path"]: e["action"] for e in journal["files"]}
        self.assertEqual(actions["boot/extra.efi"], "remove")

    def test_apply_rejects_old_release(self):
        old = self.build("old", "0.1.0", default_files("0.1.0"))
        new = self.build("new", "0.2.0", default_files("0.2.0"),
                         minimum="0.1.0")
        # Patch the update manifest so its minimum exceeds the installed
        # release, then re-tar the image with the patched manifest.
        bad = os.path.join(self.base, "bad.aximage")
        with tarfile.open(new) as tar:
            members = tar.getmembers()
            data = {m.name: tar.extractfile(m).read()
                    for m in members if m.isfile()}
        manifest = json.loads(data["manifest.json"])
        manifest["minimum_deploy_version"] = "9.9.9"
        data["manifest.json"] = json.dumps(manifest).encode()
        with tarfile.open(bad, "w") as tar:
            for m in members:
                if m.isdir():
                    tar.addfile(m)
                else:
                    payload = data[m.name]
                    m.size = len(payload)
                    tar.addfile(m, BytesIO(payload))
        rc = axupdate.main(["apply", old, bad])
        self.assertEqual(rc, 1)

    def test_recover(self):
        old = self.build("old", "0.1.0", default_files("0.1.0"))
        new = self.build("new", "0.2.0", default_files("0.2.0"),
                         minimum="0.1.0")
        work = os.path.join(self.base, "work")
        rc = axupdate.main(["apply", old, new, "--work", work])
        self.assertEqual(rc, 0)
        # Simulate an interrupted update: mark the applied files as
        # pending again and drop the new content from the old tree.
        with open(os.path.join(work, "update.journal")) as f:
            journal = json.load(f)
        for entry in journal["files"]:
            if entry["action"] in ("replace", "remove"):
                entry["status"] = "pending"
        journal["stage"] = "apply"
        with open(os.path.join(work, "update.journal"), "w") as f:
            json.dump(journal, f, indent=2)
        os.remove(os.path.join(work, "old", "boot", "kernel.elf"))
        rc = axupdate.main(["recover", "--work", work])
        self.assertEqual(rc, 0)
        # The backed-up previous version must be restored.
        with open(os.path.join(work, "old", "boot", "kernel.elf"), "rb") as f:
            self.assertEqual(f.read(), b"kernel-0.1.0")
        with open(os.path.join(work, "update.journal")) as f:
            journal = json.load(f)
        self.assertEqual(journal["stage"], "done")
        self.assertTrue(all(e["status"] == "done"
                            for e in journal["files"]))


if __name__ == "__main__":
    unittest.main()
