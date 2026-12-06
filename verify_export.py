#!/usr/bin/env python3
"""Validate this source-only export, its pinned sources, and local paths."""
import hashlib
import argparse
from pathlib import Path

ROOT=Path(__file__).resolve().parent

def digest(path):
    h=hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1024*1024), b''):
            h.update(block)
    return h.hexdigest()

def check_sum_file(name):
    sums=ROOT/name
    for line in sums.read_text().splitlines():
        expected, rel=line.split('  ',1)
        target=ROOT/rel
        if not target.is_file() or digest(target)!=expected:
            raise SystemExit(f'FAIL: source hash mismatch or missing file: {rel}')

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--write-manifest',action='store_true')
    args=parser.parse_args()
    if args.write_manifest:
        manifest=ROOT/'SOURCE_TREE_SHA256SUMS'
        rows=[]
        for path in sorted(p for p in ROOT.rglob('*') if p.is_file() and p != manifest):
            rows.append(f'{digest(path)}  {path.relative_to(ROOT).as_posix()}\n')
        manifest.write_text(''.join(rows))
        print(f'WROTE {len(rows)} source-tree file hashes')
        return
    if not (ROOT/'COPYING').is_file():
        raise SystemExit('FAIL: Linux COPYING license missing')
    check_sum_file('provenance/H7.10.10_SOURCE_SHA256SUMS')
    check_sum_file('SOURCE_TREE_SHA256SUMS')
    for path in ROOT.rglob('*'):
        if path.is_symlink():
            try:
                path.resolve(strict=True).relative_to(ROOT)
            except (FileNotFoundError, ValueError):
                raise SystemExit(f'FAIL: symlink is dangling or escapes export: {path.relative_to(ROOT)}')
        if path.is_file() and path.suffix in {'.o','.ko','.img','.dtb','.dtbo','.pem','.key','.p12','.pfx'}:
            raise SystemExit(f'FAIL: excluded artifact/private file present: {path.relative_to(ROOT)}')
    script=(ROOT/'build-ac8227l.sh').read_text()
    for forbidden in ('/tmp/h71010-b53','/tmp/h7109-b52','/root/twrp','/home/leo/'):
        if forbidden in script:
            raise SystemExit(f'FAIL: nonportable build-script path present: {forbidden}')
    print('PASS: full-tree and H7.10.10 source hashes, COPYING, symlinks, exclusions, and portable build-script paths')

if __name__=='__main__': main()
