#!/bin/sh
# Connects a Frond serial port to a host PPP endpoint for dial-up or ActiveSync.
# Usage: tools/palm-pppd.sh [--pppd] [--activesync|--activesync-usb] [--rapi-port PORT] [--log DIR] /dev/pts/N|tcp:PORT [speed]
# By default it runs slirp (Debian's slirp package): no root, the guest gets 10.0.2.15, slirp's
# DNS is 10.0.2.3 and slirp makes the guest's connections from the host. --log DIR keeps slirp's
# debug log (DIR/slirp_debug) and its stats there. --activesync is for a Windows Mobile device's
# serial ActiveSync. It answers CLIENT with CLIENTSERVER before PPP starts. On the h4350, use
# --activesync-usb with --rapi-port for Frond's USB serial port. --rapi-port uses Frond's PPP helper to
# expose the guest's RAPI 1 port 990 on host loopback. Its desktop connection goes to TCP 5679.
# --pppd runs pppd instead, which needs root
# (or the dip group and /dev/ppp) and IP forwarding with NAT on the host. tcp:PORT needs socat,
# slirp needs a C compiler for tools/slirp-select-fix.c.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mode=slirp
log=
activesync=
rapi_port=
while [ $# -gt 0 ]; do
    case $1 in
        --pppd) mode=pppd; shift ;;
        --log) log=${2:?--log needs a folder}; shift 2 ;;
        --activesync) activesync=serial; shift ;;
        --activesync-usb) activesync=usb; shift ;;
        --rapi-port) rapi_port=${2:?--rapi-port needs a port}; shift 2 ;;
        *) break ;;
    esac
done
endpoint=${1:?usage: palm-pppd.sh [--pppd] [--activesync|--activesync-usb] [--rapi-port PORT] [--log DIR] /dev/pts/N|tcp:PORT [speed]}
speed=${2:-57600}
if [ "$activesync" = usb ] && [ -z "$rapi_port" ]; then
    echo "--activesync-usb needs --rapi-port." >&2
    exit 2
fi
if [ -n "$rapi_port" ]; then
    case $rapi_port in
        *[!0-9]*|0|0*) echo "--rapi-port needs a port from 1 to 65535" >&2; exit 2 ;;
    esac
    if [ "${#rapi_port}" -gt 5 ] || [ "$rapi_port" -gt 65535 ]; then
        echo "--rapi-port needs a port from 1 to 65535" >&2
        exit 2
    fi
    if [ "$mode" != slirp ] || [ -z "$activesync" ]; then
        echo "--rapi-port needs --activesync or --activesync-usb without --pppd." >&2
        exit 2
    fi
    ppp_helper=$here/../out/frond-legacy-ppp
    if [ ! -x "$ppp_helper" ]; then
        echo "Build the RAPI PPP helper with make out/frond-legacy-ppp." >&2
        exit 2
    fi
fi
work=$(mktemp -d "${TMPDIR:-/tmp}/palm-ppp.XXXXXX")
bridge=
peer=
cleanup() {
    trap '' HUP INT TERM
    if [ -n "$peer" ]; then
        kill "$peer" 2>/dev/null || :
        wait "$peer" 2>/dev/null || :
    fi
    if [ -n "$bridge" ]; then
        kill "$bridge" 2>/dev/null || :
        wait "$bridge" 2>/dev/null || :
    fi
    rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

wait_for_peer() {
    status=0
    wait "$peer" || status=$?
    peer=
    return "$status"
}

# A tcp:PORT serial port becomes a local PTY for slirp or pppd.
case $endpoint in
    tcp:*)
        socat "TCP:127.0.0.1:${endpoint#tcp:}" "PTY,link=$work/tty,raw,echo=0,wait-slave" &
        bridge=$!
        n=0
        while [ ! -e "$work/tty" ] && [ $n -lt 50 ]; do sleep 0.1; n=$((n + 1)); done
        tty=$work/tty
        ;;
    *) tty=$endpoint ;;
esac
if [ ! -c "$tty" ]; then
    echo "Could not open a serial terminal at $tty." >&2
    exit 1
fi

# Windows CE's direct connection: the device sends CLIENT until the host answers CLIENTSERVER.
if [ -n "$activesync" ]; then
    # Keep the slave open across the greeting and PPP so socat can carry queued bytes.
    exec 3<>"$tty"
    python3 -I - <<'EOF' &
import os, tty
fd = 3
tty.setraw(fd)
seen = b''
while b'CLIENT' not in seen:
    data = os.read(fd, 64)
    if not data:
        raise SystemExit("ActiveSync cable closed before CLIENT.")
    seen = (seen + data)[-64:]
os.write(fd, b'CLIENTSERVER')
EOF
    peer=$!
    wait_for_peer
fi

if [ -n "$rapi_port" ]; then
    if [ -n "$log" ]; then
        mkdir -p "$log"
        exec 2>"$log/legacy-ppp.log"
    fi
    set -- "$rapi_port"
    [ "$activesync" != usb ] || set -- "$@" --usb
    "$ppp_helper" "$@" <&3 >&3 &
    peer=$!
elif [ "$mode" = slirp ]; then
    dir=${log:-$work}
    mkdir -p "$dir"
    cd "$dir"
    # slirp reads ~/.slirprc; an empty HOME keeps a user's own settings out.
    mkdir -p "$work/home"
    # Debian's 64-bit slirp exits on its first idle select(); the shim fixes the timeout.
    cc -shared -fPIC -O2 -o "$work/select-fix.so" "$here/slirp-select-fix.c" -ldl
    set -- -P "baudrate $speed" nozeros "log stats"
    [ -n "$log" ] && set -- "$@" "debug 7" -dppp
    if [ -n "$activesync" ]; then
        HOME=$work/home LD_PRELOAD=$work/select-fix.so slirp "$@" <&3 >&3 &
    else
        HOME=$work/home LD_PRELOAD=$work/select-fix.so slirp "$@" <>"$tty" >&0 &
    fi
    peer=$!
else
    dns=$(awk '/^nameserver/ { print $2; exit }' /etc/resolv.conf)
    case $dns in 127.*|"") dns=1.1.1.1 ;; esac
    PATH=$PATH:/usr/sbin
    pppd "$tty" "$speed" nodetach noauth local nocrtscts passive persist \
        10.68.0.1:10.68.0.2 ms-dns "$dns" proxyarp lcp-echo-interval 0 debug &
    peer=$!
fi
wait_for_peer
