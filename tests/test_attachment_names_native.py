#!/usr/bin/env python3
"""Synthetic MIME -> real parser/resolver/exporter, Windows and Astra Linux.

Usage: python3 tests/test_attachment_names_native.py [build-directory]
The optional directory only controls temporary build/test artifacts.
"""
from __future__ import print_function
import os
import subprocess
import sys
import tempfile

SOURCE = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))


def limit_base64_memory():
    import resource
    limit = 200 * 1024 * 1024
    resource.setrlimit(resource.RLIMIT_AS, (limit, limit))


def main():
    build = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else None
    with tempfile.TemporaryDirectory(prefix='attachment-names-', dir=build) as temp:
        driver = os.path.join(temp, 'attachment_names_driver' + ('.exe' if os.name == 'nt' else ''))
        command = ['g++', '-std=gnu++17', '-Wall', '-Wextra', '-I'+os.path.join(SOURCE, 'src')]
        command += [os.path.join(SOURCE, name) for name in [
            'tests/attachment_names_driver.cpp', 'src/Utils/EmlParser.cpp',
            'src/Utils/Base64.cpp', 'src/menu/AttachmentExporter.cpp',
            'src/Resolver/Resolvers/AttachmentGroupsResolver.cpp',
            'src/Resolver/Resolvers/SubjectFolderResolver.cpp']]
        command += ['-static'] if os.name == 'nt' else ['-lstdc++fs']
        subprocess.check_call(command + ['-o', driver])
        subprocess.check_call([driver, os.path.join(temp, 'synthetic')])
        # A separate process makes the budget independent of parser/exporter
        # allocations. Windows lacks RLIMIT_AS; it still checks the large data.
        memory_options = {'preexec_fn': limit_base64_memory} if sys.platform.startswith('linux') else {}
        subprocess.check_call([driver, '--base64-memory'], **memory_options)


if __name__ == '__main__':
    main()
