#!/bin/bash
# run this on remote machine

USERNAME=$1
if [ -z "$USERNAME" ]; then
  echo "Usage: $0 <username>"
  exit 1
fi

# run-vm.sh specifies port 2222 for ssh into the VM
scp -P 2222 ~/.ssh/github $USERNAME@localhost:~/.ssh/github
scp -P 2222 ~/.ssh/github.pub $USERNAME@localhost:~/.ssh/github.pub
scp -P 2222 "$(dirname "$0")/init-remote.sh" $USERNAME@localhost:~/init.sh