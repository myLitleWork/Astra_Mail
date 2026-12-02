#!/usr/bin/env python3
"""Synthetic collision and rollback checks using the real exporter.

Usage: python3 tests/test_attachment_collisions_native.py [build-directory]
The optional directory only controls temporary build/test artifacts.
"""
from __future__ import print_function
import os
import subprocess
import sys
import tempfile

SOURCE = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))


def main():
    build = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else None
    with tempfile.TemporaryDirectory(prefix='attachment-collisions-', dir=build) as temp:
        driver = os.path.join(temp, 'attachment_collisions_driver' + ('.exe' if os.name == 'nt' else ''))
        command = ['g++', '-std=gnu++17', '-Wall', '-Wextra', '-I'+os.path.join(SOURCE, 'src')]
        command += [os.path.join(SOURCE, name) for name in [
            'tests/attachment_collisions_driver.cpp', 'src/menu/AttachmentExporter.cpp',
            'src/Resolver/Resolvers/AttachmentGroupsResolver.cpp']]
        command += ['-static'] if os.name == 'nt' else ['-lstdc++fs']
        subprocess.check_call(command + ['-o', driver])
        subprocess.check_call([driver, os.path.join(temp, 'synthetic')])


if __name__ == '__main__':
    main()
