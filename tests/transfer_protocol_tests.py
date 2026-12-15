"""Native ADB sync transfer fixtures. Never connects to an Android device."""
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

exe = sys.argv[1]
passed = 0


def receive(s, n):
    data = b''
    while len(data) < n:
        part = s.recv(n - len(data))
        if not part:
            raise EOFError()
        data += part
    return data


def request(s):
    return receive(s, int(receive(s, 4), 16))


def packet(s, kind, data):
    s.sendall(struct.pack('<4sI', kind, len(data)) + data)


def case(mode, payload):
    global passed
    push = 'push' in mode
    cancelled = 'cancel' in mode
    denied = 'denied' in mode
    malformed = 'malformed' in mode
    errors = []
    listener = socket.socket()
    listener.bind(('127.0.0.1', 0))
    listener.listen()
    listener.settimeout(8)
    port = listener.getsockname()[1]

    def serve():
        try:
            with listener.accept()[0] as s:
                s.settimeout(5)
                assert request(s) == b'host:transport:fixture'
                s.sendall(b'OKAY')
                assert request(s) == b'sync:'
                s.sendall(b'OKAY')
                kind, n = struct.unpack('<4sI', receive(s, 8))
                path = receive(s, n)
                assert kind == (b'SEND' if push else b'RECV')
                assert path == '/sdcard/中文.bin'.encode() + (b',33206' if push else b'')
                if push:
                    received = b''
                    while True:
                        kind, n = struct.unpack('<4sI', receive(s, 8))
                        if kind == b'DONE':
                            break
                        assert kind == b'DATA' and n <= 65536
                        received += receive(s, n)
                    assert received == payload
                    if denied:
                        packet(s, b'FAIL', b'Permission denied')
                    else:
                        s.sendall(struct.pack('<4sI', b'OKAY', 0))
                elif denied:
                    packet(s, b'FAIL', b'Permission denied')
                elif malformed:
                    s.sendall(struct.pack('<4sI', b'DATA', 65537))
                else:
                    for offset in range(0, len(payload), 16000):
                        packet(s, b'DATA', payload[offset:offset + 16000])
                    s.sendall(struct.pack('<4sI', b'DONE', 0))
        except (EOFError, ConnectionResetError, BrokenPipeError):
            if not cancelled:
                errors.append('unexpected connection close')
        except Exception as e:
            errors.append(str(e))
        finally:
            listener.close()

    thread = threading.Thread(target=serve)
    thread.start()
    with tempfile.TemporaryDirectory(prefix='mirrorlink-transfer-') as folder:
        local = Path(folder) / '中文.bin'
        if push:
            local.write_bytes(payload)
        env = dict(os.environ, ANDROID_ADB_SERVER_PORT=str(port))
        env.pop('ADB_SERVER_SOCKET', None)
        env.pop('ANDROID_ADB_SERVER_ADDRESS', None)
        result = subprocess.run([exe, '--transfer', 'fixture', str(local), '/sdcard/中文.bin',
                                 mode, str(len(payload))], env=env, capture_output=True, timeout=10)
        thread.join(8)
        assert not thread.is_alive() and not errors, (mode, errors)
        assert (result.returncode == 0) == (not cancelled and not denied and not malformed), (
            mode, result.stdout, result.stderr)
        progress = [tuple(map(int, line.split()[1:])) for line in result.stdout.decode().splitlines()
                    if line.startswith('PROGRESS ')]
        assert progress and progress[0] == (0, len(payload)), progress
        if not cancelled and not denied and not malformed:
            assert progress[-1] == (len(payload), len(payload)), progress
            if not push:
                assert local.read_bytes() == payload
        if cancelled:
            assert progress[-1][0] < len(payload)
    passed += 1
    print(f'PASS {mode}, {len(payload)} bytes')


data = bytes(range(256)) * 2048
for kind in ('push', 'pull', 'cancel-push', 'cancel-pull', 'denied-push', 'denied-pull',
             'malformed-pull'):
    case(kind, data)
case('push', b'')
case('pull', b'')
print(f'ALL {passed} TRANSFER FIXTURES PASSED')
