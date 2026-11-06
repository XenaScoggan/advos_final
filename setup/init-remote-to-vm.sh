#!/bin/bash
# run this on remote machine

USERNAME=$1
if [ -z "$USERNAME" ]; then
  echo "Usage: $0 <username>"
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

# run-vm.sh specifies port 2222 for ssh into the VM
scp -P 2222 "$key" "$USERNAME@localhost:~/.ssh/vm_to_host"
scp -P 2222 ~/.ssh/github $USERNAME@localhost:~/.ssh/github
scp -P 2222 ~/.ssh/github.pub $USERNAME@localhost:~/.ssh/github.pub
scp -P 2222 "$(dirname "$0")/init-remote.sh" $USERNAME@localhost:~/init.sh