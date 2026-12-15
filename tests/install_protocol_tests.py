"""APK workflow fixtures using a fake adb executable and local sync server."""
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

exe = str(Path(sys.argv[1]).resolve())


def receive(s, size):
    data = b''
    while len(data) < size:
        chunk = s.recv(size - len(data))
        if not chunk:
            raise EOFError()
        data += chunk
    return data


def request(s):
    return receive(s, int(receive(s, 4), 16))


def case(kind):
    errors = []
    uploaded = []
    payload = b'fake APK fixture\0' * 10000
    with tempfile.TemporaryDirectory(prefix='mirrorlink-install-') as folder:
        root = Path(folder)
        shutil.copyfile(exe, root / 'adb.exe')
        apk = root / 'test.apk'
        apk.write_bytes(payload)
        trace = root / 'trace.txt'
        env = dict(os.environ, MIRRORLINK_FAKE_ADB='1', MIRRORLINK_FAKE_TRACE=str(trace))
        env.pop('ADB_SERVER_SOCKET', None)
        env.pop('ANDROID_ADB_SERVER_ADDRESS', None)
        if kind == 'install-failure':
            env['MIRRORLINK_FAKE_INSTALL_FAILURE'] = '1'
        if kind == 'wrong-user':
            # Keep even the feature probe away from any system ADB server.
            env['ADB_SERVER_SOCKET'] = 'tcp:fixture:1'
        else:
            listener = socket.socket()
            listener.bind(('127.0.0.1', 0))
            listener.listen()
            listener.settimeout(8)
            env['ANDROID_ADB_SERVER_PORT'] = str(listener.getsockname()[1])

            def serve():
                try:
                    with listener.accept()[0] as s:
                        s.settimeout(5)
                        assert request(s) == b'host-serial:fixture:features'
                        s.sendall(b'OKAY0000')
                    with listener.accept()[0] as s:
                        s.settimeout(5)
                        assert request(s) == b'host:transport:fixture'
                        s.sendall(b'OKAY')
                        assert request(s) == b'sync:'
                        s.sendall(b'OKAY')
                        command, size = struct.unpack('<4sI', receive(s, 8))
                        path = receive(s, size)
                        assert command == b'SEND' and path.startswith(b'/data/local/tmp/mirrorlink-install-')
                        assert path.endswith(b'.apk,33206')
                        uploaded.append(path[:-6].decode())
                        received = b''
                        while True:
                            command, size = struct.unpack('<4sI', receive(s, 8))
                            if command == b'DONE':
                                break
                            assert command == b'DATA' and size <= 65536
                            received += receive(s, size)
                        assert received == payload
                        if kind == 'upload-failure':
                            message = b'Permission denied'
                            s.sendall(struct.pack('<4sI', b'FAIL', len(message)) + message)
                        else:
                            s.sendall(struct.pack('<4sI', b'OKAY', 0))
                    for _ in range(1 if kind == 'upload-failure' else 2):
                        with listener.accept()[0] as s:
                            s.settimeout(5)
                            assert request(s) == b'host-serial:fixture:features'
                            s.sendall(b'OKAY0000')
                except Exception as e:
                    errors.append(str(e))
                finally:
                    listener.close()

            thread = threading.Thread(target=serve)
            thread.start()
        result = subprocess.run([exe, '--install-test', folder, str(apk),
                                 '11' if kind == 'wrong-user' else '10'], env=env,
                                capture_output=True, timeout=15)
        if kind != 'wrong-user':
            thread.join(8)
            assert not thread.is_alive() and not errors, errors
        text = result.stdout.decode('utf-8')
        commands = trace.read_text(encoding='utf-8')
        assert (result.returncode == 0) == (kind == 'success'), (kind, text, result.stderr)
        if kind == 'wrong-user':
            assert commands.strip() == 'am get-current-user'
        else:
            assert 'rm -f ' in commands and uploaded[0] in commands
            if kind == 'upload-failure':
                assert 'pm install' not in commands
            else:
                assert 'pm install --user 10 -r ' in commands
                assert 'Current user changed' in commands
                assert '正在安装 APK' in text and f'{len(payload)} {len(payload)}' in text
    print(f'PASS APK {kind}')


for mode in ('success', 'install-failure', 'upload-failure', 'wrong-user'):
    case(mode)
print('ALL 4 APK WORKFLOW FIXTURES PASSED')
