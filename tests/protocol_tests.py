"""Read-only local ADB server fixtures; no Android device required.
Usage: python protocol_tests.py path/to/CoreTests.exe
"""
import os, socket, struct, subprocess, sys, threading, time
exe=sys.argv[1]
passed=0
def receive(s,n):
    out=b''
    while len(out)<n:
        part=s.recv(n-len(out))
        if not part: raise EOFError()
        out+=part
    return out
def request(s): return receive(s,int(receive(s,4),16))
def frame(s,data): s.sendall(b'OKAY'+f'{len(data):04x}'.encode()+data)
def case(kind):
    global passed
    listener=socket.socket();listener.bind(('127.0.0.1',0));listener.listen();listener.settimeout(8)
    errors=[]
    def serve():
        try:
            with listener.accept()[0] as s:
                s.settimeout(5);assert request(s)==b'host-serial:fixture:features'
                frame(s,b'ls_v2' if kind!='legacy' else b'')
            with listener.accept()[0] as s:
                s.settimeout(5);assert request(s)==b'host:transport:fixture';s.sendall(b'OKAY')
                assert request(s)==b'sync:';s.sendall(b'OKAY')
                command,n=struct.unpack('<4sI',receive(s,8));assert receive(s,n)==b'/sdcard'
                assert command==(b'LIST' if kind=='legacy' else b'LIS2')
                if kind=='denied':
                    msg=b'Permission denied';s.sendall(struct.pack('<4sI',b'FAIL',len(msg))+msg);return
                if kind=='truncated':s.sendall(b'DNT2'+b'\0'*10);return
                name=b'../escape' if kind=='traversal' else '中文\nfile.bin'.encode()
                if kind=='legacy':data=struct.pack('<4sIIII',b'DENT',0o100644,123,1700000000,len(name))
                else:data=struct.pack('<4sIQQIIIIQqqqI',b'DNT2',0,1,1,0o100644,1,2000,2000,5*1024**3,0,1700000000,0,len(name))
                data+=name
                if kind in ('large','limit','overflow'):
                    packets=[]
                    for i in range({'large':10000,'limit':50000,'overflow':50001}[kind]):
                        name=f'file-{i:05d}.txt'.encode()
                        packets.append(struct.pack('<4sIQQIIIIQqqqI',b'DNT2',0,1,i,0o100644,1,2000,2000,i,0,1700000000,0,len(name))+name)
                    s.sendall(b''.join(packets)+b'DONE'+b'\0'*72);return
                if kind=='traversal':s.sendall(data);return
                # Split headers and UTF-8 bytes to exercise exact reads.
                for i in range(0,len(data),3):s.sendall(data[i:i+3])
                s.sendall(b'DONE'+b'\0'*72)
        except Exception as e:errors.append(e)
        finally:listener.close()
    thread=threading.Thread(target=serve);thread.start()
    env=dict(os.environ,ANDROID_ADB_SERVER_PORT=str(listener.getsockname()[1]));env.pop('ADB_SERVER_SOCKET',None)
    env.pop('ANDROID_ADB_SERVER_ADDRESS', None)
    start=time.perf_counter();result=subprocess.run([exe,'--directory','fixture','/sdcard'],env=env,capture_output=True,timeout=10)
    thread.join(9);assert not thread.is_alive();assert not errors,errors
    text=result.stdout.decode('utf-8').replace('\r\n','\n');error=result.stderr.decode('utf-8')
    if kind in ('denied','traversal','truncated','overflow'):assert result.returncode!=0,(kind,text,error)
    else:
        assert result.returncode==0,(kind,text,error)
        if kind in ('large','limit'):
            lines=text.splitlines()
            count=10000 if kind=='large' else 50000
            assert len(lines)==count and lines[0]=='0 FILE file-00000.txt'
            assert lines[-1]==f'{count-1} FILE file-{count-1:05d}.txt'
        else:assert ('123' if kind=='legacy' else '5368709120')+' FILE 中文\nfile.bin' in text
    passed+=1;print(f'PASS {kind}: {(time.perf_counter()-start)*1000:.1f} ms')
for kind in ('v2','legacy','denied','traversal','truncated','large','limit','overflow'):case(kind)
# A refused local connection must not wait through the full directory deadline.
closed=socket.socket();closed.bind(('127.0.0.1',0));port=closed.getsockname()[1];closed.close()
env=dict(os.environ,ANDROID_ADB_SERVER_PORT=str(port));env.pop('ADB_SERVER_SOCKET',None)
env.pop('ANDROID_ADB_SERVER_ADDRESS', None)
start=time.perf_counter();r=subprocess.run([exe,'--directory','fixture','/sdcard'],env=env,capture_output=True,timeout=5)
elapsed=time.perf_counter()-start
assert r.returncode!=0 and elapsed<1.5,(elapsed,r.stdout,r.stderr)
passed+=1;print(f'PASS refused local server: {elapsed*1000:.1f} ms')
print(f'ALL {passed} PROTOCOL FIXTURES PASSED')
