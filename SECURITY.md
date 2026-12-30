<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
<!-- Copyright (c) 2026 pubglite55 -->

# Security policy

## Reporting a vulnerability

Please use GitHub's **Private vulnerability reporting** on the repository Security tab. Do not open a public issue for a vulnerability and do not include credentials, tokens, installation seeds, private binaries, or personal device identifiers in a report.

Include:

- affected commit, tag, or workflow run;
- affected OS profile and component;
- sanitized reproduction steps;
- impact and any required local conditions;
- a minimal sanitized log or proof of concept.

## Scope

This policy covers repository source, GitHub Actions workflows, release/archive handling, build scripts, device-tree and board configuration, and generated packaging metadata. It does not make a claim that an image is suitable for production hardware or that a host/CI pass establishes device functionality.

## Response

Reports are triaged in the private GitHub channel. A fix or mitigation will document the affected revision, validation evidence, and any remaining unverified device behavior before public disclosure.
