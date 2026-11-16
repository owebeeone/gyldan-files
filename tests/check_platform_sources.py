"""Audit inactive native sources too: no conditional compilation."""
from pathlib import Path
import re
import sys
root = Path(sys.argv[1])
paths = sorted(path for path in (root/'platform').rglob('*') if path.suffix in {'.cpp', '.h', '.inc'})
for path in paths:
    if re.search(r'^\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b', path.read_text(encoding='utf-8'), re.M):
        raise SystemExit(f'Conditional compilation in {path}')
print(f'Checked {len(paths)} native files including inactive platforms')
