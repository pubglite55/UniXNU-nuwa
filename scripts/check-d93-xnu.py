#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Compatibility entry point: apply D93AP's whole bring-up subset and check both CPU modes."""
from xnu_pages import main


if __name__ == '__main__':
    main(('D93',))
