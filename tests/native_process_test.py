"""Native process tests; each child uses the installed C++ files API."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

exe = sys.argv[1]
spawn_options = {'creationflags': subprocess.CREATE_NO_WINDOW} if os.name == 'nt' else {}

def verify_filesystem(root):
    expected = os.environ.get('GYLDAN_FILES_EXPECT_FILESYSTEM')
    if not expected:
        return
    if sys.platform.startswith('linux'):
        actual = subprocess.check_output(['findmnt', '-no', 'FSTYPE', '-T', str(root.resolve())], text=True).strip()
        assert actual.casefold() == expected.casefold(), (expected, actual, root)
        print(f'Native test filesystem: {actual}; temporary root: {root}', flush=True)
        return
    if os.name != 'nt':
        raise AssertionError('Filesystem expectation is not configured for this platform')
    import ctypes
    from ctypes import wintypes
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.GetVolumePathNameW.argtypes = [wintypes.LPCWSTR, wintypes.LPWSTR, wintypes.DWORD]
    kernel.GetVolumePathNameW.restype = wintypes.BOOL
    kernel.GetVolumeInformationW.argtypes = [wintypes.LPCWSTR, wintypes.LPWSTR, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(wintypes.DWORD), wintypes.LPWSTR, wintypes.DWORD]
    kernel.GetVolumeInformationW.restype = wintypes.BOOL
    volume, filesystem = ctypes.create_unicode_buffer(32768), ctypes.create_unicode_buffer(64)
    if not kernel.GetVolumePathNameW(str(root.resolve()), volume, len(volume)):
        raise ctypes.WinError(ctypes.get_last_error())
    if not kernel.GetVolumeInformationW(volume.value, None, 0, None, None, None, filesystem, len(filesystem)):
        raise ctypes.WinError(ctypes.get_last_error())
    assert filesystem.value.casefold() == expected.casefold(), (expected, filesystem.value, root)
    print(f'Native test filesystem: {filesystem.value}; temporary root: {root}', flush=True)

def child(action, root, *arguments):
    return subprocess.Popen([exe, action, str(root), *arguments], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, **spawn_options)

def held(action, root, *arguments):
    proc = child(action, root, *arguments)
    assert proc.stdout.readline().strip() == b'held', proc.communicate(timeout=10)
    return proc

def stop(proc):
    proc.stdin.close()
    proc.stdin = None
    out, err = proc.communicate(timeout=10)
    assert proc.returncode == 0, (out, err, proc.returncode)

with tempfile.TemporaryDirectory(prefix='gyldan-files-') as temp:
    root = Path(temp)
    verify_filesystem(root)
    writers = [child('append-log', root/'created'/'logs') for _ in range(4)]
    try:
        for writer in writers:
            assert writer.stdout.readline().strip() == b'ready'
        for writer in writers:
            writer.stdin.write(b'go\n')
            writer.stdin.flush()
        for writer in writers:
            out, err = writer.communicate(timeout=30)
            assert writer.returncode == 0, (out, err)
        lines = (root/'created'/'logs'/'concurrent.log').read_bytes().splitlines()
        assert len(lines) == 800
        seen = set()
        for line in lines:
            pid, ordinal, body = line.split(b':', 2)
            number = int(ordinal)
            assert body == bytes([ord('a') + number % 26]) * 8192
            assert (pid, number) not in seen
            seen.add((pid, number))
        assert len({pid for pid, number in seen}) == 4
    finally:
        for writer in writers:
            if writer.poll() is None:
                writer.kill()
                writer.communicate(timeout=10)
    first = held('lock', root)
    for action in ('lock', 'shared'):
        rival = child(action, root)
        rival.communicate(timeout=10)
        assert rival.returncode == 23, (action, rival.returncode)
    first.kill()
    first.communicate(timeout=10)
    for attempt in range(100):
        replacement = child('lock', root)
        line = replacement.stdout.readline().strip()
        if line == b'held':
            stop(replacement)
            break
        replacement.communicate(timeout=10)
        assert replacement.returncode == 23
        time.sleep(0.01)
    else:
        raise AssertionError('killed owner did not release lock')
    first, second = held('shared', root), held('shared', root)
    rival = child('lock', root)
    rival.communicate(timeout=10)
    assert rival.returncode == 23
    stop(first)
    stop(second)
    reader = held('read-shared', root, '1')
    try:
        stop(held('lock', root, '0'))
        rival = child('lock', root, '1')
        rival.communicate(timeout=10)
        assert rival.returncode == 23
    finally:
        stop(reader)
    stop(held('lock', root, '1'))
    (root/'shared').write_bytes(bytes(65536))
    for action in ('map-write', 'readonly', 'protect'):
        proc = child(action, root)
        try:
            out, err = proc.communicate(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.communicate(timeout=10)
            raise
        if action == 'map-write':
            assert proc.returncode == 0, (out, err)
            assert (root/'shared').read_bytes()[100] == 0x5a
        else:
            assert proc.returncode not in (0, 92, 95), (action, proc.returncode, out, err)
    for target in ('boot1', 'boot2'):
        subprocess.run([exe, 'boot', str(root/target)], check=True, timeout=10, **spawn_options)
    assert (root/'boot1').read_bytes() == (root/'boot2').read_bytes()
    assert (root/'boot1').stat().st_size > 0
print('Native cross-process locks, killed holders, mapping persistence/protection and boot identity passed')
