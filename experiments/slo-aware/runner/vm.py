"""Guest CPU and NIC setup that has to happen before a run.

SMT is turned off so the even CPU ids are the physical cores. The receive
path then either spreads one queue with RPS, or gives a multi-queue NIC one
IRQ per memcached CPU and an XPS mask that trains the host tap onto every
queue.
"""

import subprocess
from pathlib import Path


def online_cpus():
    cpus = []
    for part in Path("/sys/devices/system/cpu/online").read_text().strip().split(","):
        if "-" in part:
            start, end = part.split("-", 1)
            cpus.extend(range(int(start), int(end) + 1))
        elif part:
            cpus.append(int(part))
    return cpus


def disable_smt():
    subprocess.run(
        ["sudo", "tee", "/sys/devices/system/cpu/smt/control"],
        input=b"off\n",
        stdout=subprocess.DEVNULL,
        check=True,
    )


def virtio_nics():
    """NICs backed by virtio. Absent when this run is on the host, not a guest."""
    found = []
    for path in sorted(Path("/sys/class/net").iterdir()):
        device = path / "device"
        if not device.exists():
            continue
        try:
            target = device.resolve()
        except OSError:
            continue
        if any(part.startswith("virtio") for part in target.parts):
            found.append(path.name)
    return found


def setup_receive(rps_cpus, pin_cpus):
    """One RX queue uses RPS. Several queues get one IRQ each, and RPS stays off."""
    multi = None
    multi_max = 1
    for iface in _nics():
        maximum = _combined_max(iface)
        if maximum > multi_max:
            multi, multi_max = iface, maximum
    if multi is None:
        for iface in _nics():
            _enable_rps(iface, rps_cpus)
        return
    want = min(len(pin_cpus), multi_max)
    subprocess.run(
        ["sudo", "ethtool", "-L", multi, "combined", str(want)],
        check=True,
    )
    for path in sorted(Path(f"/sys/class/net/{multi}/queues").glob("rx-*")):
        _write_sysfs(path / "rps_cpus", "0\n")
    _pin_queue_irqs(multi, pin_cpus)


def _write_sysfs(path, text):
    subprocess.run(
        ["sudo", "tee", str(path)],
        input=text.encode(),
        stdout=subprocess.DEVNULL,
        check=True,
    )


def _nics():
    names = []
    for path in sorted(Path("/sys/class/net").iterdir()):
        if path.name != "lo" and (path / "queues").is_dir():
            names.append(path.name)
    if not names:
        raise SystemExit("no receive queues")
    return names


def _combined_max(iface):
    found = subprocess.run(
        ["ethtool", "-l", iface],
        capture_output=True,
        text=True,
        check=False,
    )
    if found.returncode != 0:
        return 1
    maximum = False
    for line in found.stdout.splitlines():
        if line.startswith("Pre-set maximums"):
            maximum = True
        elif line.startswith("Current"):
            maximum = False
        elif maximum and line.strip().startswith("Combined:"):
            try:
                return int(line.split(":", 1)[1].strip())
            except ValueError:
                return 1
    return 1


def _enable_rps(iface, cpus):
    mask = 0
    for cpu in cpus:
        mask |= 1 << cpu
    text = f"{mask:x}\n"
    queues = sorted(Path(f"/sys/class/net/{iface}/queues").glob("rx-*"))
    for path in queues:
        _write_sysfs(path / "rps_cpus", text)
    print(f"📡 RPS {text.strip()} on {iface} ({len(queues)} queue)")


def _msi_irqs(iface):
    """MSI numbers live on the PCI device, above the virtio device sysfs links to."""
    node = Path(f"/sys/class/net/{iface}").resolve()
    for parent in node.parents:
        found = parent / "msi_irqs"
        if found.is_dir():
            return found
    raise SystemExit(f"no MSI IRQs for {iface}")


def _pin_queue_irqs(iface, cpus):
    wanted = {int(path.name) for path in _msi_irqs(iface).iterdir()}
    by_index = {}
    for line in Path("/proc/interrupts").read_text().splitlines():
        parts = line.split()
        if not parts or not parts[0].rstrip(":").isdigit():
            continue
        irq = int(parts[0].rstrip(":"))
        if irq not in wanted:
            continue
        label = parts[-1]
        if "-input." not in label and "-output." not in label:
            continue
        index = int(label.rsplit(".", 1)[1])
        by_index.setdefault(index, []).append(irq)
    if not by_index:
        raise SystemExit(f"no virtio queue IRQs for {iface}")
    if max(by_index) >= len(cpus):
        raise SystemExit(f"{iface} has queue {max(by_index)} but only {len(cpus)} CPUs to pin")
    pinned = []
    for index, irqs in sorted(by_index.items()):
        cpu = cpus[index]
        for irq in irqs:
            _write_sysfs(f"/proc/irq/{irq}/smp_affinity_list", f"{cpu}\n")
        pinned.append(f"{index}->{cpu}")
    print(f"📡 {iface} queue IRQs {', '.join(pinned)}")
    _set_xps(iface, cpus, len(by_index))


def _set_xps(iface, cpus, queues):
    """Spread memcached's CPUs across the TX queues.

    The host tap sends the next request on the queue the reply came back on.
    Boot XPS puts CPUs 0, 2 and 4 on tx-0 and tx-3 on the monitor CPUs, so
    one guest queue stays empty and both schedulers share the other two.
    """
    masks = [0] * queues
    for index, cpu in enumerate(cpus):
        masks[index % queues] |= 1 << cpu
    for index, mask in enumerate(masks):
        _write_sysfs(
            f"/sys/class/net/{iface}/queues/tx-{index}/xps_cpus",
            f"{mask:x}\n",
        )
    print(
        f"📡 {iface} XPS "
        + ", ".join(f"{index}:{mask:x}" for index, mask in enumerate(masks))
    )
