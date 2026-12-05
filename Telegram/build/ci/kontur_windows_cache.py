"""Save the Ninja build tree in a draft release on the CI repository."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from urllib.parse import urlencode
from urllib.request import Request, urlopen

TAG = 'kontur-ci-win64-cache'
STAMP_FILE = 'kontur-source-stamps.json'
PART = re.compile(r'build-[0-9]+-[0-9]+\.7z\.[0-9]{3,}')
FORMAT = 1


def github(path, method='GET', value=None, stream=None, size=None):
    if not path.startswith('https://'):
        path = 'https://api.github.com' + path
    data = json.dumps(value).encode() if value is not None else stream
    request = Request(path, data, method=method)
    request.add_header('User-Agent', 'Kontur-Windows-CI')
    request.add_header('Accept', 'application/vnd.github+json')
    request.add_unredirected_header('Authorization', 'Bearer ' + os.environ['GH_TOKEN'])
    if value is not None:
        request.add_header('Content-Type', 'application/json')
    elif stream is not None:
        request.add_header('Content-Type', 'application/octet-stream')
        request.add_header('Content-Length', str(size))
    return urlopen(request, timeout=180)


def api(path, method='GET', value=None):
    with github(path, method, value) as response:
        data = response.read()
        return json.loads(data) if data else None


def release(root):
    page = 1
    while True:
        candidates = api(root + '/releases?' + urlencode({'per_page': 100, 'page': page}))
        for candidate in candidates:
            if candidate['tag_name'] == TAG and candidate['draft']:
                return api(root + '/releases/' + str(candidate['id']))
        if len(candidates) < 100:
            return None
        page += 1


def seven_zip():
    tool = shutil.which('7z') or shutil.which('7zz')
    if not tool and os.name == 'nt':
        installed = Path(os.environ['ProgramFiles']) / '7-Zip' / '7z.exe'
        if installed.is_file():
            tool = str(installed)
    if not tool:
        raise RuntimeError('7-Zip is unavailable')
    return tool


def file_hash(path):
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        while block := stream.read(1024 * 1024):
            digest.update(block)
    return digest.hexdigest()


def tracked_files(root):
    names = subprocess.check_output(['git', 'ls-files', '--recurse-submodules', '-z'], cwd=root)
    for name in set(names.decode().split('\0')) - {''}:
        path = root / name
        if path.is_file() and not path.is_symlink():
            yield name, path


def source_stamps(root):
    return {name: [file_hash(path), path.stat().st_mtime_ns] for name, path in tracked_files(root)}


def restore_stamps(root, stamps):
    reused = 0
    for name, path in tracked_files(root):
        previous = stamps.get(name)
        if previous is not None and file_hash(path) == previous[0]:
            os.utime(path, ns=(path.stat().st_atime_ns, previous[1]))
            reused += 1
    return reused


def compatibility(root, dependency_key):
    workflow = root / '.github/workflows/kontur-windows.yml'
    return {
        'format': FORMAT,
        'location': str(root),
        'image': os.environ['ImageVersion'],
        'dependencies': dependency_key,
        'pipeline': file_hash(workflow),
    }


def download_part(api_root, asset, target):
    path = api_root + '/releases/assets/' + str(asset['id'])
    request = Request('https://api.github.com' + path)
    request.add_header('User-Agent', 'Kontur-Windows-CI')
    request.add_header('Accept', 'application/octet-stream')
    request.add_unredirected_header('Authorization', 'Bearer ' + os.environ['GH_TOKEN'])
    with urlopen(request, timeout=180) as response, target.open('wb') as output:
        shutil.copyfileobj(response, output, length=1024 * 1024)
    if target.stat().st_size != asset['size'] or 'sha256:' + file_hash(target) != asset['digest']:
        raise RuntimeError('Build cache checksum mismatch')


def restore(root, metadata, api_root, run):
    draft = release(api_root)
    if not draft or not draft['body']:
        print('No saved Windows build tree yet.')
        return
    snapshot = json.loads(draft['body'])
    if snapshot['compatibility'] != metadata or snapshot['run'] >= run:
        print('Saved build tree uses a different Windows image or build configuration.')
        return
    parts = snapshot['parts']
    if not parts or any(not PART.fullmatch(name) for name in parts):
        raise RuntimeError('Invalid build cache manifest')
    if (root / 'out').exists():
        raise RuntimeError('Refusing to overwrite an existing build tree')

    assets = {asset['name']: asset for asset in draft['assets']}
    with tempfile.TemporaryDirectory(dir=root.parent, prefix='kontur-restore-') as name:
        temporary = Path(name)
        for part in parts:
            download_part(api_root, assets[part], temporary / part)
        unpacked = temporary / 'tree'
        subprocess.run(
            [seven_zip(), 'x', '-y', '-bso0', '-bsp0', str(temporary / parts[0]), '-o' + str(unpacked)],
            check=True,
        )
        out = unpacked / 'out'
        if not (out / 'CMakeCache.txt').is_file() or not (out / '.ninja_log').is_file():
            raise RuntimeError('Saved build tree lacks CMake or Ninja metadata')
        stamps = json.loads((unpacked / STAMP_FILE).read_text(encoding='utf-8'))
        reused = restore_stamps(root, stamps)
        out.rename(root / 'out')
        print(f'Restored Windows build {snapshot["run"]} with {reused} unchanged source files.')


def save(root, metadata, api_root, run):
    if not (root / 'windows-artifact/AyuGram.exe').is_file():
        raise RuntimeError('A successful Windows build is required before caching')
    attempt = int(os.environ['GITHUB_RUN_ATTEMPT'])
    base = f'build-{run}-{attempt}'
    stamp_path = root / STAMP_FILE
    if stamp_path.exists():
        raise RuntimeError('A source timestamp file already exists')
    with tempfile.TemporaryDirectory(dir=root.parent, prefix='kontur-save-') as name:
        temporary = Path(name)
        try:
            stamp_path.write_text(json.dumps(source_stamps(root), separators=(',', ':')), encoding='utf-8')
            subprocess.run(
                [seven_zip(), 'a', '-t7z', '-mx=1', '-ms=off', '-v512m', '-bso0', '-bsp0',
                 str(temporary / (base + '.7z')), 'out', STAMP_FILE,
                 '-xr!AyuGram.exe', '-xr!AyuGram.pdb', '-xr!Telegram.exe', '-xr!Telegram.pdb', '-xr!*.ilk'],
                cwd=root, check=True,
            )
        finally:
            stamp_path.unlink(missing_ok=True)
        draft = release(api_root)
        if draft is None:
            draft = api(api_root + '/releases', 'POST', {
                'tag_name': TAG, 'name': 'Kontur Windows CI cache', 'draft': True,
                'target_commitish': os.environ['GITHUB_SHA'],
            })
        release_path = api_root + '/releases/' + str(draft['id'])
        upload = draft['upload_url'].split('{', 1)[0]
        parts = sorted(temporary.glob(base + '.7z.*'))
        if not parts:
            raise RuntimeError('7-Zip did not create an archive')
        for part in parts:
            with part.open('rb') as stream:
                with github(upload + '?' + urlencode({'name': part.name}), 'POST',
                            stream=stream, size=part.stat().st_size) as response:
                    asset = json.load(response)
            if asset['size'] != part.stat().st_size or asset['digest'] != 'sha256:' + file_hash(part):
                raise RuntimeError('Uploaded build cache checksum mismatch')
        snapshot = {'compatibility': metadata, 'run': run, 'parts': [p.name for p in parts]}
        api(release_path, 'PATCH', {'body': json.dumps(snapshot)})
        for asset in draft['assets']:
            if PART.fullmatch(asset['name']) and asset['name'] not in snapshot['parts']:
                api(api_root + '/releases/assets/' + str(asset['id']), 'DELETE')
        print(f'Saved Windows build {run} as {len(parts)} verified archive parts.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['restore', 'save'])
    parser.add_argument('dependency_key')
    args = parser.parse_args()
    root = Path.cwd().resolve()
    metadata = compatibility(root, args.dependency_key)
    api_root = '/repos/' + os.environ['GITHUB_REPOSITORY']
    run = int(os.environ['GITHUB_RUN_ID'])
    (restore if args.action == 'restore' else save)(root, metadata, api_root, run)


if __name__ == '__main__':
    main()
