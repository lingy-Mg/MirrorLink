"""Bounded APK parser and shell extension regression fixtures (Python + Pillow)."""
import io
import struct as s
import subprocess
import sys
import zipfile
from pathlib import Path
from PIL import Image

exe = Path(sys.argv[1]).resolve()
root = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else Path(__file__).resolve().parents[1] / 'artifacts' / 'tests' / 'apk-fixtures'
root.mkdir(parents=True, exist_ok=True)

def chunk(kind, header, body, header_size=None):
    return s.pack('<HHI', kind, header_size or 8 + len(header), 8 + len(header) + len(body)) + header + body

def pool(strings, utf8=True):
    data, offsets = bytearray(), []
    for text in strings:
        offsets.append(len(data))
        if utf8:
            b = text.encode('utf-8')
            def length(n):
                return bytes([n]) if n < 128 else bytes([128 | (n >> 8), n & 255])
            data += length(len(text.encode('utf-16le')) // 2) + length(len(b)) + b + b'\0'
        else:
            b = text.encode('utf-16le')
            data += s.pack('<H', len(b) // 2) + b + b'\0\0'
    data += b'\0' * (-len(data) % 4)
    return chunk(1, s.pack('<IIIII', len(strings), 0, 256 if utf8 else 0, 28 + len(strings) * 4, 0), s.pack('<'+'I'*len(offsets), *offsets) + data)

def typed(value, strings):
    if isinstance(value, str):
        return s.pack('<HBBI', 8, 0, 3, strings.index(value))
    t, data = value
    if t == 4:
        data = s.unpack('<I', s.pack('<f', data))[0]
    return s.pack('<HBBI', 8, 0, t, data)

def axml(node, utf8=True):
    strings = []
    def visit(n):
        name, attrs, children = n
        for x in [name] + list(attrs) + [v for v in attrs.values() if isinstance(v, str)]:
            if x not in strings:
                strings.append(x)
        for child in children:
            visit(child)
    visit(node)
    def emit(n):
        name, attrs, children = n
        ext = s.pack('<IIHHHHHH', 0xffffffff, strings.index(name), 20, 20, len(attrs), 0, 0, 0)
        attr = b''.join(s.pack('<III', 0xffffffff, strings.index(k), 0xffffffff) + typed(v, strings) for k, v in attrs.items())
        start = chunk(0x102, s.pack('<II', 1, 0xffffffff), ext + attr)
        end = chunk(0x103, s.pack('<II', 1, 0xffffffff), s.pack('<II', 0xffffffff, strings.index(name)))
        return start + b''.join(emit(c) for c in children) + end
    return chunk(3, b'', pool(strings, utf8) + emit(node))

def table(resources, mode='dense', utf8=True):
    strings = list(dict.fromkeys(v for _, v in resources.items() if isinstance(v, str)))
    types = []
    for rid, value in resources.items():
        config = bytearray(64)
        s.pack_into('<I', config, 0, 64)
        s.pack_into('<H', config, 14, 480)
        header = s.pack('<BBHII', (rid >> 16) & 255, {'sparse':1, 'offset16':2}.get(mode, 0), 0, 1, 88) + config
        offset = b'\0' * 4
        v = typed(value, strings)
        if mode == 'compact':
            entry = s.pack('<HHI', 0, 8 | (v[3] << 8), s.unpack_from('<I', v, 4)[0])
        else:
            entry = s.pack('<HHI', 8, 0, 0) + v
        types.append(chunk(0x201, header, offset + entry))
    package = chunk(0x200, s.pack('<I', 0x7f) + 'fixture'.encode('utf-16le').ljust(256, b'\0') + s.pack('<IIIII', 0, 0, 0, 0, 0), b''.join(types))
    return chunk(2, s.pack('<I', 1), pool(strings, utf8) + package)

ICON, LABEL, BACK, FRONT = 0x7f010000, 0x7f020000, 0x7f030000, 0x7f040000
def apk(name, members=None, resources=None, mode='dense', icon=(1, ICON), utf8=True):
    file = root / (name+'.apk')
    manifest = ('manifest', {'package':'com.mirrorlink.fixture', 'versionName':'1.3-test'}, [
        ('application', {'label':(1, LABEL), 'icon':icon}, [])])
    res = {LABEL:'图标测试', **(resources or {})}
    with zipfile.ZipFile(file, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('AndroidManifest.xml', axml(manifest, utf8))
        z.writestr('resources.arsc', table(res, mode, utf8))
        for path, data in (members or {}).items():
            z.writestr(path, data)
    return file

passed = 0
def run(file, icon=True, valid=True, pixel=None):
    global passed
    out = file.with_suffix('.png')
    p = subprocess.run([str(exe), '--apk', str(file), str(out)], capture_output=True, timeout=15)
    text = p.stdout.decode('utf-8')
    assert p.returncode == (0 if valid else 1), (file.name, p.returncode, text, p.stderr)
    assert f'valid={int(valid)} icon={int(icon)}' in text, (file.name, text)
    if icon:
        im = Image.open(out).convert('RGBA')
        assert im.size == (128, 128)
        assert im.getbbox(), file.name
        if pixel:
            pixel(im)
    if valid:
        assert '图标测试' in text, text
    print('PASS', file.name)
    passed += 1

buf = io.BytesIO()
Image.new('RGBA', (96, 96), (32, 160, 80, 255)).save(buf, format='PNG')
png = buf.getvalue()
def green(im):
    r,g,b,a = im.getpixel((64,64))
    assert g > r*2 and g > b and a > 240, (r,g,b,a)

for mode in ('dense', 'sparse', 'offset16', 'compact'):
    run(apk('png-'+mode, {'res/icon.png':png}, {ICON:'res/icon.png'}, mode=mode), pixel=green)
run(apk('utf16-中文 空格', {'res/icon.png':png}, {ICON:'res/icon.png'}, utf8=False), pixel=green)
for fmt in ('WEBP', 'JPEG'):
    buf = io.BytesIO(); Image.new('RGB',(64,64),(32,160,80)).save(buf,format=fmt)
    run(apk(fmt.lower(), {'res/icon.'+fmt:buf.getvalue()}, {ICON:'res/icon.'+fmt}),pixel=green)

vector = ('vector', {'viewportWidth':(4,24.), 'viewportHeight':(4,24.)}, [
    ('group', {'rotation':(4,0.)}, [('path', {'fillColor':(28,0xff20a050), 'pathData':'M0,0 L24,0 L24,24 L0,24 Z'}, [])])])
run(apk('vector', {'res/icon.xml':axml(vector)}, {ICON:'res/icon.xml'}),pixel=green)
gradient = ('vector', {'viewportWidth':(4,24.), 'viewportHeight':(4,24.)}, [
    ('path', {'pathData':'M0,0h24v24h-24z'}, [('attr', {'name':'android:fillColor'}, [
        ('gradient', {'startX':(4,0.),'startY':(4,0.),'endX':(4,24.),'endY':(4,0.),'startColor':(28,0xffff0000),'endColor':(28,0xff0000ff)}, [])])])])
run(apk('gradient', {'res/icon.xml':axml(gradient)}, {ICON:'res/icon.xml'}),pixel=lambda im: (im.getpixel((8,64))[0]>180 and im.getpixel((120,64))[2]>180) or (_ for _ in []).throw(AssertionError('gradient')))
adaptive = ('adaptive-icon', {}, [('background',{'drawable':(1,BACK)},[]), ('foreground',{'drawable':(1,FRONT)},[])])
run(apk('adaptive', {'res/icon.xml':axml(adaptive), 'res/front.xml':axml(vector)}, {ICON:'res/icon.xml', BACK:(28,0xff2050ff), FRONT:'res/front.xml'}),pixel=lambda im: (im.getpixel((0,0))[3]==0 and im.getpixel((64,64))[3]>240) or (_ for _ in []).throw(AssertionError('adaptive mask')))
layer = ('layer-list', {}, [('item',{'drawable':(1,BACK)},[]), ('item',{'drawable':(1,FRONT)},[])])
run(apk('layer-list', {'res/icon.xml':axml(layer), 'res/front.xml':axml(vector)}, {ICON:'res/icon.xml', BACK:(28,0xff2050ff), FRONT:'res/front.xml'}),pixel=green)

# An adaptive foreground with a bitmap and a smaller, overlapping vector badge.
def fraction(percent):
    return (6, (round(percent / 100 * (1 << 23)) << 8) | 0x30)

def corners(start, end):
    return {'insetLeft':fraction(start), 'insetTop':fraction(start),
            'insetRight':fraction(end), 'insetBottom':fraction(end)}

MAIN, BADGE = 0x7f050000, 0x7f060000
badge = ('vector', {'viewportWidth':(4,14.), 'viewportHeight':(4,14.)}, [
    ('path', {'fillColor':(28,0xffff0000), 'pathData':'M0,0H14V14H0Z'}, [])])
foreground = ('layer-list', {}, [
    ('item', {}, [('inset', corners(21, 30), [('bitmap', {'src':(1,MAIN)}, [])])]),
    ('item', {}, [('inset', {**corners(61, 26), 'drawable':(1,BADGE)}, [])])])

def check_badge(im):
    green(im)
    assert im.getpixel((96,96)) == (255,0,0,255)
    assert im.getpixel((96,72)) == (32,160,80,255)
    assert im.getpixel((114,64)) == (32,80,255,255)
    assert im.getpixel((0,0))[3] == 0

run(apk('adaptive-insets', {'res/icon.xml':axml(adaptive), 'res/front.xml':axml(foreground),
                            'res/main.png':png, 'res/badge.xml':axml(badge)},
        {ICON:'res/icon.xml', BACK:(28,0xff2050ff), FRONT:'res/front.xml',
         MAIN:'res/main.png', BADGE:'res/badge.xml'}), pixel=check_badge)

# A 6dp item margin and a nested 6dp inset each occupy 16px on a 128px legacy icon.
MARGIN = 0x7f070000
inset_layer = ('layer-list', {}, [
    ('item', {'left':(1,MARGIN)}, [
        ('inset', {'inset':(1,MARGIN), 'insetRight':fraction(25), 'drawable':(1,FRONT)}, [])])])

def check_margins(im):
    green(im)
    assert im.getbbox() == (32,16,100,112), im.getbbox()

run(apk('layer-margins', {'res/icon.xml':axml(inset_layer)},
        {ICON:'res/icon.xml', MARGIN:(5,(6 << 8) | 1), FRONT:(28,0xff20a050)}), pixel=check_margins)

run(apk('cycle', {}, {ICON:(1,ICON)}),icon=False)
run(apk('missing', {}, {}),icon=False)
run(apk('unknown-drawable', {'res/icon.xml':axml(('unknown',{},[]))}, {ICON:'res/icon.xml'}),icon=False)
run(apk('bad-reference', {'res/icon.xml':b'garbage'}, {ICON:'res/icon.xml'}),icon=False)
bad = root/'truncated.apk'; bad.write_bytes(b'PK\x03\x04invalid'); run(bad,icon=False,valid=False)
bad = root/'bad-manifest.apk'
with zipfile.ZipFile(bad,'w') as z: z.writestr('AndroidManifest.xml',b'broken')
run(bad,icon=False,valid=False)
bad = root/'bad-crc.apk'
source = apk('stored-source', {'res/icon.png':png}, {ICON:'res/icon.png'})
data = bytearray(source.read_bytes()); data[60] ^= 0xff; bad.write_bytes(data); run(bad,icon=False,valid=False)

if len(sys.argv) > 3:
    dll = str(Path(sys.argv[3]).resolve())
    for name in ('png-dense','vector','adaptive','adaptive-insets','webp'):
        subprocess.run([str(exe),'--shell-icon',dll,str(root/(name+'.apk'))],check=True,timeout=20)
        print('PASS shell IExtractIcon',name); passed += 1
        subprocess.run([str(exe),'--shell-thumbnail',dll,str(root/(name+'.apk'))],check=True,timeout=20)
        print('PASS stream thumbnail',name); passed += 1
print(f'ALL {passed} APK CHECKS PASSED')
