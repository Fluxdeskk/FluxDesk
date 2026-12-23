"""Collect upstream crate licenses from a locked Cargo checkout after cargo fetch --locked."""
import os
from pathlib import Path
import tomllib

root = Path(__file__).resolve().parents[1]
registry = Path(os.getenv('CARGO_HOME', Path.home()/'.cargo'))/'registry/src'
lock = tomllib.loads((root/'net/Cargo.lock').read_text(encoding='utf8'))
lines = ['FluxDesk internet transport dependencies', '',
         'This inventory covers the Rust lockfile for all target platforms.',
         'Some platform-specific and build-only dependencies are absent from a given binary.',
         'Sources and upstream license information follow. Identical notices are grouped.', '']
licenses = {}
for pkg in lock['package']:
    name, version = pkg['name'], pkg['version']
    label = name+' '+version
    # A changed copy of a crate is in third_party and has no source here.
    changed = root/'third_party'/name
    if 'source' not in pkg and not changed.is_dir():
        continue
    folder = changed if 'source' not in pkg else next(registry.glob(f'*/{name}-{version}'), None)
    if not folder:
        raise SystemExit(f'Missing {label}. Run cargo fetch --locked --manifest-path net/Cargo.toml')
    metadata = tomllib.loads((folder/'Cargo.toml').read_text(encoding='utf8'))['package']
    if folder == changed:
        label += ' (changed for FluxDesk, see third_party/'+name+'/FLUXDESK.md)'
    lines.append(f"{label}    {metadata.get('license', 'see upstream license')}    https://crates.io/crates/{name}/{version}")
    for file in sorted(folder.iterdir()):
        if file.is_file() and file.name.upper().startswith(('LICENSE','COPYING','NOTICE','COPYRIGHT','UNLICENSE')):
            text = file.read_text(encoding='utf8', errors='replace').strip()
            if text:
                licenses.setdefault(text, set()).add(label)
for value, names in licenses.items():
    lines.extend(['', '-'*70, ', '.join(sorted(names)), '', value])
(root/'packaging/licenses/Internet.txt').write_text('\n'.join(lines)+'\n', encoding='utf8')
print(f'{len(licenses)} distinct license and notice files collected.')
