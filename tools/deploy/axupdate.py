"""axupdate - verify images and apply in-place system updates.

Usage:
  axupdate verify IMAGE
  axupdate check IMAGE [IMAGE ...]
  axupdate apply OLD_IMAGE NEW_IMAGE [--work DIR]
  axupdate recover --work DIR
"""

import argparse
import json
import os
import shutil
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import deploylib

JOURNAL_NAME = "update.journal"

# Paths under the image `system/` tree that are user data or administrator
# configuration: they are preserved across updates (docs/deployment.md 6).
PRESERVE_TOPS = ("system/etc/", "system/home/", "system/var/", "system/tmp/")


def is_preserved(rel):
    return rel.startswith(PRESERVE_TOPS)


def classify(old_files, new_files):
    """Return the update entries (path, action, status, backup)."""
    entries = []
    for rel in sorted(set(old_files) | set(new_files)):
        if is_preserved(rel):
            action = "preserve"
        elif rel in new_files:
            action = "replace"
        else:
            action = "remove"
        entries.append({
            "path": rel,
            "action": action,
            "status": "pending",
            "backup": None,
        })
    return entries


def tree_files(tree):
    _dirs, files = deploylib.scan_tree(tree)
    return files


def write_journal(work, journal):
    path = os.path.join(work, JOURNAL_NAME)
    with open(path, "w") as f:
        json.dump(journal, f, indent=2, sort_keys=True)
        f.write("\n")
    return path


def cmd_verify(args):
    manifest = deploylib.verify_image(args.image)
    print("axupdate: %s is a valid image (release %s)"
          % (args.image, manifest["release"]))
    return 0


def cmd_check(args):
    for image in args.image:
        manifest = deploylib.verify_image(image)
        print("axupdate: %s: valid image, release %s"
              % (image, manifest["release"]))
    return 0


def extract_into(image, dest):
    if not os.path.isdir(dest):
        os.makedirs(dest)
    deploylib.extract_image(image, dest)
    return dest


def cmd_apply(args):
    old_manifest = deploylib.verify_image(args.old_image)
    new_manifest = deploylib.verify_image(args.new_image)

    # Compatibility checks (docs/deployment.md 5.3).
    if old_manifest["architecture"] != new_manifest["architecture"]:
        raise deploylib.ImageError("architecture mismatch: %s vs %s"
                                   % (old_manifest["architecture"],
                                      new_manifest["architecture"]))
    if not deploylib.version_at_least(old_manifest["release"],
                                      new_manifest["minimum_deploy_version"]):
        raise deploylib.ImageError(
            "update %s requires at least %s, installed release is %s"
            % (new_manifest["release"], new_manifest["minimum_deploy_version"],
               old_manifest["release"]))
    if not deploylib.version_at_least(new_manifest["release"],
                                      old_manifest["release"]):
        raise deploylib.ImageError(
            "update %s is older than the installed release %s"
            % (new_manifest["release"], old_manifest["release"]))

    work = args.work or tempfile.mkdtemp(prefix="axupdate-")
    old_tree = extract_into(args.old_image, os.path.join(work, "old"))
    new_tree = extract_into(args.new_image, os.path.join(work, "new"))

    old_files = tree_files(old_tree)
    new_files = tree_files(new_tree)
    entries = classify(old_files, new_files)

    # Version file is replaced by the update version.
    version_rel = deploylib.VERSION_NAME
    if version_rel not in [e["path"] for e in entries]:
        entries.append({"path": version_rel, "action": "replace",
                        "status": "pending", "backup": None})
    entries.sort(key=lambda e: e["path"])

    journal = {
        "previous_version": old_manifest["release"],
        "target_version": new_manifest["release"],
        "update_id": new_manifest["release"],
        "stage": "backup",
        "files": entries,
    }
    write_journal(work, journal)

    # Stage: backup critical boot components (files scheduled for replace).
    backup_dir = os.path.join(work, "backup")
    for entry in entries:
        if entry["action"] != "replace":
            continue
        rel = entry["path"]
        if rel in old_files:
            src = os.path.join(old_tree, rel)
            dst = os.path.join(backup_dir, rel)
            parent = os.path.dirname(dst)
            if parent:
                os.makedirs(parent, exist_ok=True)
            shutil.copy2(src, dst)
            entry["backup"] = dst
    for entry in entries:
        if entry["action"] == "replace":
            entry["status"] = "done"
    journal["stage"] = "apply"
    write_journal(work, journal)

    # Stage: apply file replacements / removals.
    for entry in entries:
        rel = entry["path"]
        dst = os.path.join(old_tree, rel)
        if entry["action"] == "replace":
            if rel in new_files:
                parent = os.path.dirname(dst)
                if parent:
                    os.makedirs(parent, exist_ok=True)
                shutil.copy2(os.path.join(new_tree, rel), dst)
        elif entry["action"] == "remove":
            if os.path.exists(dst):
                os.remove(dst)
    # Version file.
    shutil.copy2(os.path.join(new_tree, version_rel),
                 os.path.join(old_tree, version_rel))
    journal["stage"] = "verify"
    write_journal(work, journal)

    # Build and verify the resulting image from the updated tree.
    result = os.path.join(work, "axiomeOS-%s.aximage" % new_manifest["release"])
    deploylib.build_image(old_tree, result)
    deploylib.verify_image(result)
    for entry in entries:
        entry["status"] = "done"
    journal["stage"] = "done"
    write_journal(work, journal)

    print("axupdate: applied %s -> %s"
          % (old_manifest["release"], new_manifest["release"]))
    print("axupdate: result image written to %s" % result)
    print("axupdate: journal written to %s" % os.path.join(work, JOURNAL_NAME))
    return 0


def cmd_recover(args):
    work = args.work
    journal_path = os.path.join(work, JOURNAL_NAME)
    if not os.path.isfile(journal_path):
        print("axupdate: no journal found in %s" % work)
        return 1
    with open(journal_path) as f:
        journal = json.load(f)
    old_tree = os.path.join(work, "old")
    if not os.path.isdir(old_tree):
        print("axupdate: recovery needs the extracted old tree in %s" % old_tree)
        return 1

    for entry in journal["files"]:
        if entry["status"] == "done":
            continue
        dst = os.path.join(old_tree, entry["path"])
        if entry["action"] == "replace":
            if entry.get("backup") and os.path.isfile(entry["backup"]):
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copy2(entry["backup"], dst)
            elif os.path.exists(dst):
                os.remove(dst)
        elif entry["action"] == "remove":
            if os.path.exists(dst):
                os.remove(dst)
        entry["status"] = "done"
    journal["stage"] = "done"
    write_journal(work, journal)
    print("axupdate: recovery completed for %s" % work)
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(prog="axupdate")
    sub = ap.add_subparsers(dest="command", required=True)

    p = sub.add_parser("verify")
    p.add_argument("image")
    p.set_defaults(func=cmd_verify)

    p = sub.add_parser("check")
    p.add_argument("image", nargs="+")
    p.set_defaults(func=cmd_check)

    p = sub.add_parser("apply")
    p.add_argument("old_image")
    p.add_argument("new_image")
    p.add_argument("--work")
    p.set_defaults(func=cmd_apply)

    p = sub.add_parser("recover")
    p.add_argument("--work", required=True)
    p.set_defaults(func=cmd_recover)

    args = ap.parse_args(argv)
    try:
        return args.func(args)
    except deploylib.DeployError as exc:
        print("axupdate: error: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
