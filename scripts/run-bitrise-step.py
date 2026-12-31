#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Extract and execute a script@1 step from the repository bitrise.yml.

Only the requested script body is synchronized. Bitrise Cloud owns the step
graph, titles, run_if and cache/deploy settings. Keep required gates inside an
existing Cloud-dispatched title unless both workflow definitions are updated.
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def extract_step_script(yml_text: str, workflow: str, title: str) -> str:
    lines = yml_text.splitlines()
    in_workflow = False
    wf_indent = None
    in_target_step = False
    content_indent = None
    collected = []

    i = 0
    while i < len(lines):
        raw = lines[i]
        stripped = raw.strip()
        indent = len(raw) - len(raw.lstrip(' '))

        if not in_workflow:
            if stripped == f'{workflow}:':
                in_workflow = True
                wf_indent = indent
            i += 1
            continue

        if stripped and indent <= wf_indent and not stripped.startswith('#'):
            break

        if not in_target_step:
            if stripped == f'title: {title}' or stripped == f'title: "{title}"':
                in_target_step = True
            i += 1
            continue

        if content_indent is None:
            if stripped.startswith('- content: |'):
                i += 1
                while i < len(lines):
                    body_line = lines[i]
                    if body_line.strip() == '':
                        collected.append('')
                        i += 1
                        continue
                    body_indent = len(body_line) - len(body_line.lstrip(' '))
                    if content_indent is None:
                        if body_indent <= indent:
                            break
                        content_indent = body_indent
                    if body_indent < content_indent:
                        break
                    collected.append(body_line[content_indent:])
                    i += 1
                break
            if stripped.startswith('- ') and indent <= wf_indent + 6:
                raise SystemExit(f'run-bitrise-step: step {title!r} has no inline content block')
            i += 1
            continue

    while collected and collected[-1] == '':
        collected.pop()
    if not collected:
        raise SystemExit(f'run-bitrise-step: step {title!r} not found in workflow {workflow!r}')
    return '\n'.join(collected) + '\n'


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('title', help='Exact title of the script@1 step in bitrise.yml')
    parser.add_argument('--workflow', default='build_nuwa', help='Workflow name (default: build_nuwa)')
    parser.add_argument(
        '--file',
        type=Path,
        default=Path(__file__).resolve().parents[1] / 'bitrise.yml',
        help='Path to repository bitrise.yml',
    )
    parser.add_argument('--dump', action='store_true', help='Print extracted script instead of running it')
    args = parser.parse_args()

    script = extract_step_script(args.file.read_text(encoding='utf-8'), args.workflow, args.title)
    if args.dump:
        sys.stdout.write(script)
        return 0

    with tempfile.NamedTemporaryFile('w', suffix='.sh', delete=False, encoding='utf-8', newline='\n') as tf:
        tf.write(script)
        script_path = tf.name
    try:
        proc = subprocess.run(['/usr/bin/env', 'bash', script_path], env=os.environ)
        return proc.returncode
    finally:
        try:
            os.unlink(script_path)
        except OSError:
            pass


if __name__ == '__main__':
    raise SystemExit(main())
