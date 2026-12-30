<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

## Change summary

<!-- State what changed and why. Keep one target/profile per pull request when possible. -->

## Target profile

- [ ] iOS 18.6.2 / `22G100` / `a-track-ios18`
- [ ] iOS 27.0.1 / `24A446`
- [ ] Shared tooling or documentation only

## Evidence

- Source revision / base:
- Host checks:
- CI run:
- Device tested on (model, OS, artifact):
- Explicitly unverified:

## Validation checklist

- [ ] I used the matching OS profile, XNU baseline, fixtures, policies, and patch series.
- [ ] `python scripts/pre-push-check.py --skip-porting-record` passed, or the exact failure is recorded above.
- [ ] `porting.toml` and relevant documentation were updated for a new porting area.
- [ ] Artifact hashes and CI run IDs are recorded when a build was produced.
- [ ] No token, private key, device credential, seed, private binary, or local build output is included.
- [ ] This change does not claim device functionality from host or CI evidence alone.
