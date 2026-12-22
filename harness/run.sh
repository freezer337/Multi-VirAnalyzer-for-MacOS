#!/bin/bash
# usage: run.sh script.txt [Debug|Release]
set -e
cd /work
VAR=${2:-Debug}
mkdir -p fakelib
gcc -shared -fPIC -O1 -o fakelib/libusb-1.0.so.0 fakeusb.c -lpthread
cp /sdk/SharedLibrary/VdsoLib.h .
g++ -O1 -std=c++17 -o driver driver.cpp -I. -L/sdk/SharedLibrary/Linux/X64/$VAR -l:libvdso.so.1.0 -Wl,-rpath-link,/work/fakelib -Lfakelib -lpthread
pkill -f devsim.py 2>/dev/null || true
rm -f /tmp/devsim.sock
python3 devsim.py &
SIM=$!
sleep 0.5
export LD_LIBRARY_PATH=/work/fakelib:/sdk/SharedLibrary/Linux/X64/$VAR
timeout ${TIMEOUT:-40} stdbuf -o0 -e0 ./driver "$1" 2>&1 | iconv -f GB18030 -t UTF-8 -c > /work/driver.log || true
kill $SIM 2>/dev/null || true
