#!/bin/bash
# run this on remote machine

USERNAME=$1
PASSWORD=$2
if [ -z "$USERNAME" ] || [ -z "$PASSWORD" ]; then
  echo "Usage: $0 <username> <password>"
  exit 1
fi

# the key that VM uses to ssh back to host at 10.0.2.2.
key=~/.ssh/vm_to_host
if [[ ! -f "$key" ]]; then
	ssh-keygen -t ed25519 -f "$key" -N "" -C "vm-to-host"
fi
touch ~/.ssh/authorized_keys
grep -qxF "$(cat "$key.pub")" ~/.ssh/authorized_keys || cat "$key.pub" >> ~/.ssh/authorized_keys
chmod 600 ~/.ssh/authorized_keys

# run-vm.sh forwards host port 2222 to sshd in the VM.
export SSHPASS="$PASSWORD"
ssh_opts=(-o StrictHostKeyChecking=accept-new -P 2222)
sshpass -e scp "${ssh_opts[@]}" "$key" "$USERNAME@localhost:~/.ssh/vm_to_host"
sshpass -e scp "${ssh_opts[@]}" ~/.ssh/github "$USERNAME@localhost:~/.ssh/github"
sshpass -e scp "${ssh_opts[@]}" ~/.ssh/github.pub "$USERNAME@localhost:~/.ssh/github.pub"
sshpass -e scp "${ssh_opts[@]}" "$(dirname "$0")/init-remote.sh" "$USERNAME@localhost:~/init.sh"

# 4-queue tap address. The user NIC stays on DHCP; this file matches the tap MAC.
queues="$(dirname "$0")/vm/99-queues.yaml"
sshpass -e scp "${ssh_opts[@]}" "$queues" "$USERNAME@localhost:/tmp/99-queues.yaml"
printf '%s\n' "$PASSWORD" | sshpass -e ssh -o StrictHostKeyChecking=accept-new -p 2222 "$USERNAME@localhost" \
	"sudo -S bash -c 'cp /tmp/99-queues.yaml /etc/netplan/99-queues.yaml && chmod 600 /etc/netplan/99-queues.yaml && netplan apply'"