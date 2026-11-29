import subprocess
import time
from pathlib import Path

ROOT = Path("/sys/fs/cgroup")
LC = ROOT / "lc"  # memcached
BE = ROOT / "be"  # Gapbs

# send current shell to the appropriate cgroup and replace with the actual process with $@
_ENTER = 'echo $$ > "$0/cgroup.procs" && exec "$@"'


def privileged(command, cgroup=None):
    if cgroup is None:
        return ["sudo", *command]
    # run as root a shell command through _ENTER defined above, using the cgroup and command given
    # 0 -> str(cgroup), *command is command given to exec with params
    return ["sudo", "sh", "-c", _ENTER, str(cgroup), *command]


class Cgroups:
    def __init__(self):
        self._created = False

    def create(self):
        if not (ROOT / "cgroup.controllers").exists():
            raise SystemExit(f"{ROOT} is not a cgroup v2 mount")
        # remove any old groups left behind from a crash
        self._remove()
        for path in (LC, BE):
            subprocess.run(
                [
                    "sudo",
                    "mkdir",
                    str(path),
                ],
                check=True,
            )
        self._created = True
        return LC, BE

    def _remove(self):
        for path in (LC, BE):
            if not path.is_dir():
                continue
            # cgroup.kill kills every member; rmdir needs it empty.
            subprocess.run(
                ["sudo", "sh", "-c", 'echo 1 > "$0/cgroup.kill"', str(path)],
                check=False,
                stderr=subprocess.DEVNULL,
            )
            for _ in range(50):
                done = subprocess.run(
                    ["sudo", "rmdir", str(path)],
                    check=False,
                    stderr=subprocess.DEVNULL,
                )
                if done.returncode == 0:
                    break
                time.sleep(0.1)

    def destroy(self):
        """Remove the groups made by create(). Safe to call when create() never ran."""
        if self._created:
            self._remove()
            self._created = False
