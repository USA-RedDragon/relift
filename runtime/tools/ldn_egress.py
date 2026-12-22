import argparse
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
from pathlib import Path


DEST = socket.inet_aton('10.13.0.255')
SELECTED = socket.inet_aton('10.13.0.1')
EXPECTED = {(11452, 11452): bytes.fromhex('001445110000000000000000'), (7200, 7200): b'seek'}


def ip(*args):
    return subprocess.check_output(['ip', *args], text=True)


def check_egress(runner):
    for link, addr in [('ldnwrong', '10.13.0.2/24'), ('ldnselected', '10.13.0.1/24')]:
        peer = link + 'p'
        ip('link', 'add', link, 'type', 'veth', 'peer', 'name', peer)
        ip('link', 'set', link, 'up')
        ip('link', 'set', peer, 'up')
        ip('addr', 'add', addr, 'brd', '+', 'dev', link)
    route = json.loads(ip('-j', 'route', 'get', '10.13.0.255'))[0]
    if route['dev'] != 'ldnwrong':
        raise RuntimeError(f'unpinned route should use ldnwrong: {route}')
    print(f'unpinned route: {route["dev"]}', flush=True)

    env = dict(os.environ, RELIFT_LDN_EGRESS_TEST='1', RELIFT_NET_IF='ldnselected')
    with socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(3)) as capture:
        subprocess.run(['setpriv', '--bounding-set=-all', '--inh-caps=-all', '--ambient-caps=-all',
                        runner, 'ldn_broadcast_uses_selected_interface'], env=env, check=True, timeout=10)
        capture.setblocking(False)
        seen = {key: [] for key in EXPECTED}
        while True:
            try:
                frame, addr = capture.recvfrom(65535)
            except BlockingIOError:
                break
            if addr[2] != socket.PACKET_OUTGOING or frame[12:14] != b'\x08\x00':
                continue
            if frame[23] != socket.IPPROTO_UDP or frame[30:34] != DEST:
                continue
            udp = 14 + (frame[14] & 0xf) * 4
            ports = struct.unpack_from('!HH', frame, udp)
            if ports in EXPECTED:
                seen[ports].append((addr[0], frame[26:30], frame[udp + 8:]))

    for ports in EXPECTED:
        observed = [(link, socket.inet_ntoa(src), body.hex()) for link, src, body in seen[ports]]
        print(f'{ports}: {observed}', flush=True)
    for ports, payload in EXPECTED.items():
        if len(seen[ports]) != 1:
            raise RuntimeError(f'expected exactly one matching outgoing packet for {ports}')
        link, source, body = seen[ports][0]
        if link != 'ldnselected' or source != SELECTED:
            raise RuntimeError(f'{ports} left via {link} from {socket.inet_ntoa(source)}, not ldnselected')
        if body != payload:
            raise RuntimeError(f'{ports} payload: {body!r}')


def main():
    args = argparse.ArgumentParser()
    args.add_argument('runner', type=lambda p: str(Path(p).resolve(strict=True)))
    ns = args.parse_args()
    if sys.platform != 'linux' or not all(shutil.which(x) for x in ('unshare', 'ip', 'setpriv')):
        print('SKIP: Linux, unshare, ip and setpriv required')
        return 0
    probe = subprocess.run(['unshare', '-Urn', 'true'], capture_output=True, text=True)
    if probe.returncode:
        print(f'SKIP: {probe.stderr.strip() or "cannot create network namespace"}')
        return 0
    entry = 'import runpy, sys; runpy.run_path(sys.argv[1])["check_egress"](sys.argv[2])'
    return subprocess.run(['unshare', '-Urn', sys.executable, '-c', entry,
                           str(Path(__file__).resolve()), ns.runner]).returncode


if __name__ == '__main__':
    sys.exit(main())
