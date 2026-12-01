#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Builds the signed release manifest the one-click updater (src/qml/updater/Update-LogosBlockchain.ps1) reads.
# usage: build_update_manifest.py <release tag> <out dir> "<notes>" <name>=<lgx path>=<download url> ...
#        env SIGNING_KEY=<path to the RSA private key PEM> (required, kept OUTSIDE the repository)
# Writes <out>/logos-blockchain-update.json and <out>/logos-blockchain-update.sig
# (base64 RSA PKCS#1 v1.5 SHA-256 over the exact JSON bytes). Attach both to the UI release.
import sys, os, json, hashlib, subprocess, base64, tarfile, re
tag, out, notes = sys.argv[1:4]
key = os.environ.get('SIGNING_KEY') or sys.exit('set SIGNING_KEY to the private key path (never commit it)')
kinds = {'blockchain_module': 'modules', 'blockchain_ui': 'plugins'}
allowed = re.compile(r'^https://github\.com/yayguru/(logos-blockchain-ui|logos-blockchain-module)/releases/download/[A-Za-z0-9._/-]+$')
pkgs = []
for spec in sys.argv[4:]:
    name, path, url = spec.split('=', 2)
    if name not in kinds: sys.exit('unknown package ' + name)
    if not allowed.match(url): sys.exit('url not allowed: ' + url)
    b = open(path, 'rb').read()
    with tarfile.open(path, 'r:gz') as t:
        man = json.load(t.extractfile('manifest.json'))
    if man['name'] != name: sys.exit(f'{path}: package is {man["name"]}')
    if 'windows-x86_64' not in man.get('main', {}): sys.exit(f'{path}: no windows-x86_64 variant')
    pkgs.append({'name': name, 'version': man['version'], 'root': man['hashes']['root'],
                 'sha256': hashlib.sha256(b).hexdigest(), 'size': len(b), 'url': url})
m = {'app': 'LogosBlockchainBasecamp', 'release': tag, 'min_updater': 1, 'notes': notes, 'packages': pkgs}
mb = json.dumps(m, indent=1).encode()
os.makedirs(out, exist_ok=True)
open(os.path.join(out, 'logos-blockchain-update.json'), 'wb').write(mb)
sig = subprocess.check_output(['openssl', 'dgst', '-sha256', '-sign', key], input=mb)
open(os.path.join(out, 'logos-blockchain-update.sig'), 'w').write(base64.b64encode(sig).decode())
print('manifest ok', tag, ', '.join(f"{p['name']} {p['version']} root {p['root'][:12]}" for p in pkgs))
