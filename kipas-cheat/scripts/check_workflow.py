#!/usr/bin/env python3
"""The workflow must stay one-tap: patched-ipa by default, IPA URL pre-filled, deliverable
reported. If this fails, every run costs the user extra manual steps."""
import sys

import yaml

d = yaml.safe_load(open('.github/workflows/phone.yml'))
inputs = d[True]['workflow_dispatch']['inputs']
problems = []

if inputs['mode']['default'] != 'patched-ipa':
    problems.append(f"mode default is {inputs['mode']['default']!r}, want patched-ipa")
if 'fc.kipascommunity.com' not in inputs['ipa_url']['default']:
    problems.append("ipa_url default is not the live game link")

steps = [s.get('name') for s in d['jobs']['go']['steps']]
for need in ('Download the IPA', 'Build the dylib', 'Patch the IPA', 'Report the deliverable'):
    if need not in steps:
        problems.append(f"missing step: {need}")

if problems:
    for p in problems:
        print('   ', p)
    sys.exit(1)
print('workflow defaults ok')
