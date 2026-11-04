#!/bin/bash
# run this on your local machine

# usage: ./setup/init-local.sh john@ms0626.utah.cloudlab.us
USER_AND_HOST=$1

if [ -z "$USER_AND_HOST" ]; then
  echo "Usage: $0 <user@host>"
  exit 1
fi

scp -i ~/.ssh/cloudlab ~/.ssh/cloudlab_github ${USER_AND_HOST}:~/.ssh/github
scp -i ~/.ssh/cloudlab ~/.ssh/cloudlab_github.pub ${USER_AND_HOST}:~/.ssh/github.pub
scp -i ~/.ssh/cloudlab ~/Code/epfl/cloudlab-lab-prep/setup/init-remote.sh ${USER_AND_HOST}:~/init.sh
