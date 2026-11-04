## Do on your LOCAL machine
1. ssh-keygen -t ed25519 -C "your_email@example.com"
2. name your path e.g. `cloudlab_github`, and complete the creation process. The keys will be in `~/.ssh/cloudlab_github` and `~/.ssh/cloudlab_github.pub`.
3. go to https://github.com/settings/ssh/new and copy the public key i.e. `~/.ssh/cloudlab_github.pub` into the "Key" field.