#!/usr/bin/env bash
# Linux regression tests using simulated hardware and nonblocking local pipes.
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
touch "$tmp"/{WinSock2.h,WS2tcpip.h,Windows.h,windows.h}
flags=(-std=c++17 -pthread -O1 -D_GLIBCXX_ASSERTIONS -I"$tmp" -I../VarexLib -I../TrainIdLib -I../ServerLib -I../Varex4343HED -I../Dependencies/plog/include)
compiler=${CXX:-/usr/bin/g++}
"$compiler" "${flags[@]}" -fsyntax-only -include fake.h ../Varex4343HED/main.cpp
"$compiler" "${flags[@]}" probe.cpp -o "$tmp/probe"
case "${1:-probe}" in
    probe) timeout 20 "$tmp/probe" ;;
    memory) timeout 120 "$tmp/probe" memory ;;
    leaks) timeout 120 valgrind --leak-check=full --error-exitcode=2 "$tmp/probe" ;;
    *) echo "Use probe, memory or leaks" >&2; exit 1 ;;
esac
"$compiler" "${flags[@]}" sockets.cpp -o "$tmp/sockets"
timeout 10 "$tmp/sockets"
