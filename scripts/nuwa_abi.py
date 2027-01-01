# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2027 pubglite55
"""Select recorded nuwa inputs by resolved OS profile, not by build number alone."""
import json
from pathlib import Path
import tomllib


SCRIPTS = Path(__file__).resolve().parent
D93_PIN = 'f9be85ea9e2e6d802e767067037b1504e15460aa0d0b777b932559f0be7c59fa'
D64_PIN = '56e7a9225d005eeccdde24de07a692b288e51b85de5e9525e2dcd2b8aa8af74d'
DONORS = {
    'ios-18.6.2-22G100-d93ap': ('22G100', 'iPhone17,1', 'd93ap', D93_PIN),
    'ios-18.6.2-22G100': ('22G100', 'iPhone14,3', 'd64ap', D64_PIN),
    'ios-27.0.1-24A446': ('24A446', 'iPhone17,2', 'd94ap', None),
}


def load_profile(build, path):
    if not path:
        raise ValueError(f'{build}: missing UNIXNU_OS_PROFILE')
    with Path(path).open('rb') as f:
        profile = tomllib.load(f)
    os_spec, ipsw = profile['os'], profile['ipsw']
    expected = DONORS.get(os_spec['name'])
    if (not expected or os_spec['arch'] != 'arm64e' or build != ipsw['build'] or
            (build, ipsw['product'], ipsw['device_class']) != expected[:3]):
        raise ValueError(f'{build}: inconsistent nuwa donor identity')
    if expected[3] and profile['kernel']['prelink']['kernelcache_sha256'] != expected[3]:
        raise ValueError(f'{build}: wrong kernelcache pin for {ipsw["device_class"]}')
    return profile


def fixture_path(profile, stem, scripts=SCRIPTS):
    build, _, device, pin = DONORS[profile['os']['name']]
    path = scripts / f'{stem}-{build}-{device}.json'
    # Only the historical USB/GPU inputs and 24A446 have unsuffixed names.
    if device != 'd93ap' and not path.is_file():
        path = scripts / f'{stem}-{build}.json'
    if pin:
        record = json.loads(path.read_bytes())
        if record.get('kernelcache_sha256') != pin or record.get('collection_slide') != '0x0':
            raise ValueError(f'{path.name}: wrong donor or collection slide')
    return path


def accelerator_plan(build, path, scripts=SCRIPTS):
    # These two donors share a build ID. Read the recorded input directly;
    # the upstream build/gpu-analysis/<build>.json cache cannot identify them.
    profile = load_profile(build, path)
    return fixture_path(profile, 'data/ioaccelerator-base-abi', scripts)
