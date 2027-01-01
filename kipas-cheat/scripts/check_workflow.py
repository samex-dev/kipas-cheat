#!/usr/bin/env python3
"""The workflow must stay one-tap: patched-ipa by default, IPA URL pre-filled, deliverable
reported. If this fails, every run costs the user extra manual steps."""
import sys

import yaml


class Strict(yaml.SafeLoader):
    """GitHub rejects duplicate keys; PyYAML silently keeps the last one. Catch it here."""


def _no_duplicates(loader, node, deep=False):
    mapping = {}
    for key_node, value_node in node.value:
        key = loader.construct_object(key_node, deep=deep)
        if key in mapping:
            raise ValueError(f"duplicate key in workflow: {key} (line {key_node.start_mark.line + 1})")
        mapping[key] = loader.construct_object(value_node, deep=deep)
    return mapping


Strict.add_constructor(yaml.resolver.BaseResolver.DEFAULT_MAPPING_TAG, _no_duplicates)

try:
    d = yaml.load(open('.github/workflows/phone.yml'), Loader=Strict)
except ValueError as exc:
    print('   ', exc)
    sys.exit(1)
inputs = d[True]['workflow_dispatch']['inputs']
problems = []

if inputs['mode']['default'] != 'patched-ipa':
    problems.append(f"mode default is {inputs['mode']['default']!r}, want patched-ipa")
raw = open('.github/workflows/phone.yml').read()
if 'labels[:1]' in raw or 'labels[0]' in raw:
    problems.append("a mode trims the runner list — JACK wants every runner, always")
targets = inputs['targets']['default'].split(',')
if len(targets) < 4:
    problems.append(f"targets default only has {targets}, want all four macOS labels")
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
