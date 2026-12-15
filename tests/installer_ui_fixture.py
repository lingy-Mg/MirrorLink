"""Launch the real APK window with isolated config and a read-only fake ADB list.
Set <QA directory>/mode.txt to 0, 1 or 2 and click Refresh Devices.
No physical ADB server or device is used by this process.
"""
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import threading

app, core, apk, qa = [Path(x).resolve() for x in sys.argv[1:5]]
qa.mkdir(parents=True, exist_ok=True)
tools = qa / 'tools'
tools.mkdir(exist_ok=True)
shutil.copyfile(core, tools / 'adb.exe')
config = qa / 'MirrorLink'
config.mkdir(exist_ok=True)
(config / 'settings.ini').write_text(f'[app]\ntools={tools}\nsearch=0\nreconnect=0\n', encoding='utf-16')
mode = qa / 'mode.txt'
mode.write_text('2')
server = socket.socket()
server.bind(('127.0.0.1', 0))
server.listen()

def read(s, n):
    out = b''
    while len(out) < n:
        b = s.recv(n - len(out))
        if not b:
            raise EOFError()
        out += b
    return out

def serve():
    while True:
        try:
            s, _ = server.accept()
            with s:
                s.settimeout(5)
                request = read(s, int(read(s,4),16))
                if request != b'host:devices-l':
                    msg = b'Fixture accepts only read-only device listing'
                    s.sendall(b'FAIL'+f'{len(msg):04x}'.encode()+msg)
                    continue
                count = int(mode.read_text().strip())
                rows = [b'fixture device product:test model:Pixel_9 transport_id:1\n',
                        b'fixture2 device product:test model:Pixel_8 transport_id:2\n']
                data = b''.join(rows[:count])
                s.sendall(b'OKAY'+f'{len(data):04x}'.encode()+data)
        except (OSError, ValueError):
            return
        except Exception:
            continue

threading.Thread(target=serve,daemon=True).start()
env = dict(os.environ, LOCALAPPDATA=str(qa), MIRRORLINK_FAKE_ADB='1', ANDROID_ADB_SERVER_PORT=str(server.getsockname()[1]))
env.pop('ADB_SERVER_SOCKET',None)
env.pop('ANDROID_ADB_SERVER_ADDRESS', None)
process = subprocess.Popen([str(app),'--install-apk',str(apk)],env=env)
print(f'QA PID={process.pid} PORT={server.getsockname()[1]} MODE={mode}',flush=True)
try:
    process.wait(timeout=1200)
finally:
    server.close()
