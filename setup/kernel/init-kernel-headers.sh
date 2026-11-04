#!/bin/bash

sudo apt-get update
apt-cache search linux-headers-`uname -r`

sudo apt-get install linux-headers-`uname -r`