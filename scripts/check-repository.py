"""Check source hygiene without modifying the index or requiring a Git checkout."""
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
errors = []
generated_roots = {'artifacts', 'build', 'dist', '发布版', '.work', 'out', 'releases', 'packages', '.vs'}
binary_extensions = {'.exe', '.dll', '.pdb', '.obj', '.pch', '.lib', '.exp', '.ilk', '.winmd', '.xbf', '.pri', '.zip', '.7z', '.rar', '.nupkg', '.apk', '.aab', '.msix', '.binlog', '.log', '.dmp', '.pfx', '.p12', '.pem', '.key', '.pyc'}


def forbidden(path):
    parts = Path(path).parts
    return (
        parts[0] in generated_roots or parts[0].startswith('dist-')
        or any(p in {'obj', 'bin', '__pycache__', 'Generated Files'} for p in parts[:-1])
        or Path(path).suffix.lower() in binary_extensions
        or Path(path).name in {'settings.ini', 'devices.dat', 'apk-target.dat', '.mirrorlink-deployment.json', '.mirrorlink-deploy.lock'}
        or Path(path).name.startswith('adbkey')
        or Path(path).name.startswith('.env') and Path(path).name != '.env.example'
        or len(parts) == 1 and Path(path).name.endswith('-results.txt')
    )


for entry in ROOT.iterdir():
    if entry.name != 'artifacts' and (entry.name in generated_roots or entry.name.startswith('dist-') or entry.is_file() and forbidden(entry.name)):
        errors.append(f'Generated/private file outside artifacts: {entry.name}')

git = subprocess.run(['git', '-C', str(ROOT), 'rev-parse', '--show-toplevel'], capture_output=True)
in_git = git.returncode == 0 and Path(git.stdout.decode().strip()).resolve() == ROOT
if in_git:
    tracked = subprocess.run(['git', '-C', str(ROOT), 'ls-files', '-z'], capture_output=True, check=True)
    for name in tracked.stdout.decode('utf-8').split('\0'):
        if name and forbidden(name):
            errors.append(f'Generated/private file tracked by Git: {name}')
    source_files = subprocess.run(['git', '-C', str(ROOT), 'ls-files', '-z', '--cached', '--others', '--exclude-standard'], capture_output=True, check=True).stdout.decode('utf-8').split('\0')
else:
    source_files = []
    for parent, directories, files in os.walk(ROOT):
        directories[:] = [d for d in directories if d not in generated_roots | {'.git'} and not d.startswith('dist-')]
        source_files.extend((Path(parent) / name).relative_to(ROOT).as_posix() for name in files)

for name in source_files:
    if not name:
        continue
    if forbidden(name):
        errors.append(f'Unexpected source file: {name}')
    path = ROOT / name
    if path.is_file() and path.stat().st_size > 5 * 1024 * 1024:
        errors.append(f'Source file exceeds 5 MiB: {name}')

config = json.loads((ROOT / 'packaging/release.json').read_text(encoding='utf-8-sig'))
for group in [config['binaries'], config['documents'], config['licenses'], config['scrcpy']['files']]:
    if len({s.lower() for s in group}) != len(group) or any(not re.fullmatch(r'[A-Za-z0-9_.-]+', s) or s in {'.', '..'} for s in group):
        errors.append('Invalid or duplicate package allowlist entries')
header = (ROOT / 'src/Version.h').read_text(encoding='utf-8-sig')
version = '.'.join(re.search(rf'^#define MIRRORLINK_VERSION_{part} (\d+)$', header, re.M)[1] for part in ('MAJOR', 'MINOR', 'PATCH'))
if not (ROOT / 'README.md').read_text(encoding='utf-8-sig').splitlines()[0].endswith(version):
    errors.append('README title and src/Version.h version differ')
if f'## {version} ' not in (ROOT / 'CHANGELOG.md').read_text(encoding='utf-8-sig'):
    errors.append('CHANGELOG is missing the current release')
if not (ROOT / 'src/MirrorLink.packages.lock.json').is_file():
    errors.append('Missing NuGet dependency lock file')
if errors:
    print('\n'.join(f'ERROR {e}' for e in errors))
    sys.exit(1)
print(f'PASS repository hygiene; version {version}; {len(source_files)} source paths; Git tracking checked: {in_git}')
