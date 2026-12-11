"""Run with the central Linux candidate executable and a disposable user's idle machine."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def check(binary, base):
    data = base / "share"
    legacy = data / "mime"
    source = legacy / "drive_c"
    dest = data / "com.vexcited.mime"
    target = dest / "drive_c"
    source.mkdir(parents=True)
    dest.mkdir()
    (source / "original").write_bytes(b"drive contents")
    (legacy / "globs2").write_bytes(b"shared MIME database")
    original = source.stat()
    config = base / "config"
    config.mkdir()
    env = dict(os.environ, XDG_DATA_HOME=str(data), XDG_CONFIG_HOME=str(config),
               XDG_RUNTIME_DIR=str(base), MIME_DESKTOP_DATA=str(data), LC_ALL="C")
    # Keep sudo's invoker adoption from importing unrelated XDG paths.
    env.pop("SUDO_UID", None)
    env.pop("SUDO_GID", None)

    def run(*args, success=True):
        result = subprocess.run([binary, "relocate-drive", *args], env=env, capture_output=True, text=True)
        assert (result.returncode == 0) == success, (args, result.returncode, result.stderr)
        assert (legacy / "globs2").read_bytes() == b"shared MIME database"
        assert (source / "original").read_bytes() == b"drive contents"

    run("--restore")
    target.write_bytes(b"unrelated")
    run(success=False)
    assert target.read_bytes() == b"unrelated"
    target.unlink()
    target.symlink_to("unrelated")
    run(success=False)
    assert target.readlink() == Path("unrelated")
    target.unlink()

    (legacy / "shared").write_bytes(b"legacy")
    (dest / "shared").write_bytes(b"destination")
    escaping = source / "escaping"
    escaping.symlink_to("../shared")
    run(success=False)
    assert not source.is_symlink() and escaping.read_bytes() == b"legacy"
    escaping.unlink()
    (source / "subdir").mkdir()
    internal = source / "subdir" / "internal"
    internal.symlink_to("../original")
    run()
    run()
    assert source.is_symlink() and source.samefile(target)
    assert target.stat().st_ino == original.st_ino
    assert internal.read_bytes() == b"drive contents"
    escaping.symlink_to("../shared")
    run("--restore", success=False)
    assert source.is_symlink() and escaping.read_bytes() == b"destination"
    escaping.unlink()
    (source / "after-move").write_bytes(b"new data")
    journal = dest / f".mime-relocate-{original.st_dev:x}-{original.st_ino:x}"
    assert source.lstat().st_ino == journal.lstat().st_ino

    # A manually replaced link has identical text but a different inode.
    source.unlink()
    source.symlink_to(journal.readlink())
    run("--restore", success=False)
    source.unlink()
    os.link(journal, source, follow_symlinks=False)
    run("--restore")
    run("--restore")
    assert not source.is_symlink() and source.stat().st_ino == original.st_ino
    assert (source / "after-move").read_bytes() == b"new data"
    assert not os.path.lexists(target) and not os.path.lexists(journal)

    # Durable states immediately before exchange and during restore cleanup.
    for staged in (False, True):
        journal.symlink_to("../com.vexcited.mime/drive_c")
        if staged:
            os.link(journal, target, follow_symlinks=False)
        run("--restore")
        assert not os.path.lexists(target) and not os.path.lexists(journal)

    apps = data / "applications"
    apps.mkdir()
    canonical = apps / "mime.Sample.desktop"
    canonical.write_text("[Desktop Entry]\nName=Sample\nX-Mime-Managed=true\n")
    alias = apps / "com.vexcited.mime.Sample.desktop"
    alias.write_text("[Desktop Entry]\nType=Application\nName=Sample\nExec=true %u\n"
                     "MimeType=x-scheme-handler/mime-rollback-test;\n"
                     "NoDisplay=true\nX-Mime-AliasFor=mime.Sample.desktop\n")
    protocol = apps / "com.vexcited.mime-protocol-abc.desktop"
    protocol.write_text("[Desktop Entry]\nX-Mime-ProtocolAliasFor=mime-protocol-abc.desktop\n")
    link = apps / "com.vexcited.mime.Link.desktop"
    link.symlink_to(canonical)
    foreign = apps / "com.vexcited.mime.Other.desktop"
    foreign.write_text("[Desktop Entry]\nName=Other\n[Desktop Action test]\nX-Mime-AliasFor=mime.Other.desktop\n")
    def record_owner(path):
        st = path.stat()
        os.setxattr(path, "user.mime.alias", f"{path.name}:{st.st_dev:x}:{st.st_ino:x}".encode())

    record_owner(alias)
    record_owner(protocol)
    replacement = apps / "replacement"
    replacement.write_bytes(protocol.read_bytes())
    os.setxattr(replacement, "user.mime.alias", os.getxattr(protocol, "user.mime.alias"))
    replacement.replace(protocol)
    defaults = config / "mimeapps.list"
    scheme = "x-scheme-handler/mime-rollback-test"
    subprocess.run(["gio", "mime", scheme, alias.name], env=env, check=True)
    query = subprocess.check_output(["gio", "mime", scheme], env=env, text=True)
    assert query.splitlines()[0].endswith(alias.name)
    command = [binary, "remove-desktop-aliases"]
    assert subprocess.run(command, env=env).returncode != 0
    assert alias.exists() and protocol.exists()
    defaults.unlink()
    assert subprocess.run(command, env=env).returncode != 0
    assert not alias.exists() and protocol.exists()
    protocol.unlink()
    for _ in range(2):
        subprocess.run([binary, "remove-desktop-aliases"], env=env, check=True)
        assert not alias.exists() and not protocol.exists()
        assert canonical.exists() and link.is_symlink() and foreign.exists()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        check(Path(sys.argv[1]).resolve(strict=True), Path(directory))
