#!/usr/bin/env python3
"""Python 3.5+, production buildToStream with a link-time clock and faults.

Run: python3 tests/test_mime_date_native.py /path/to/test-build
Each locale/fault runs in a fresh process. Missing ru_RU.utf8 exits 77, not PASS.
Only synthetic mail and anonymous temporary files are used; no SMTP connection.
"""
from __future__ import print_function
import ctypes
import ctypes.util
import os
import subprocess
import sys

SOURCE = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
EXPECTED = b'Date: Sun, 22 Nov 2026 08:36:00 +0000\r\n'
FIXED_TIME = 1795336560
FAULTS = {
    'Cannot get current time for MIME Date': ['time-error'],
    'Cannot convert MIME Date to UTC': ['utc-error'],
    'Invalid UTC time for MIME Date': [
        'weekday-negative', 'weekday-overflow', 'month-negative', 'month-overflow',
        'day-zero', 'day-overflow', 'hour-negative', 'hour-overflow',
        'minute-negative', 'minute-overflow', 'second-negative', 'second-overflow',
        'year-negative', 'year-overflow'],
    'Cannot format MIME Date': ['format-error', 'format-empty', 'format-truncated'],
}


def main():
    if len(sys.argv) != 2:
        raise SystemExit('Usage: test_mime_date_native.py BUILD')
    build = os.path.abspath(sys.argv[1])
    if not os.path.isdir(build):
        os.makedirs(build)
    driver = os.path.join(build, 'mime_date_driver')
    subprocess.check_call([
        'g++', '-std=gnu++17', '-O0', '-g', '-Wall', '-Wextra', '-I' + SOURCE + '/src',
        SOURCE + '/tests/mime_date_driver.cpp', SOURCE + '/src/core/mime/MimeFileBuilder.cpp',
        SOURCE + '/src/Utils/SmtpClient.cpp', SOURCE + '/src/Utils/MailTransport.cpp',
        '-Wl,--wrap=time,--wrap=gmtime_r,--wrap=snprintf', '-pthread', '-no-pie', '-o', driver])
    checks = 0
    available = []
    for locale in ['C', 'ru_RU.utf8']:
        env = dict(os.environ, LC_ALL=locale, TZ='Pacific/Honolulu')
        proc = subprocess.Popen([driver, 'ok'], env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        data, error = proc.communicate(timeout=10)
        if proc.returncode == 77:
            print('SKIP locale unavailable: ' + locale, flush=True)
            continue
        if proc.returncode != 0:
            raise AssertionError(locale + ': ' + error.decode('utf-8', 'replace'))
        first = data.split(b'\r\n', 1)[0] + b'\r\n'
        print(locale + ': ' + repr(first.decode('utf-8')), flush=True)
        if first != EXPECTED:
            raise AssertionError(locale + ': Date must equal ' + repr(EXPECTED))
        if data.count(b'Date: ') != 1 or not data.endswith(b'------=_AstraMailBoundary_001--\r\n'):
            raise AssertionError('Incomplete MIME or duplicate Date')
        checks += 1
        available.append((locale, env, first))

    # Optional independent parser used by Thunderbird on the target Astra 1.6.
    nspr_path = ctypes.util.find_library('nspr4')
    if nspr_path:
        nspr = ctypes.CDLL(nspr_path)
        parse = nspr.PR_ParseTimeString
        parse.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(ctypes.c_int64)]
        parse.restype = ctypes.c_int
        for locale, _, first in available:
            parsed = ctypes.c_int64()
            if parse(first[6:-2], 1, ctypes.byref(parsed)) != 0 or parsed.value != FIXED_TIME * 1000000:
                raise AssertionError(locale + ': NSPR did not recover the fixed UTC time')
            checks += 1
            print('PASS NSPR round trip {}: {}'.format(locale, parsed.value), flush=True)
    else:
        print('SKIP NSPR library unavailable', flush=True)

    for locale, env, _ in available:
        for expected_error, modes in sorted(FAULTS.items()):
            for mode in modes:
                proc = subprocess.Popen([driver, mode], env=env,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                data, error = proc.communicate(timeout=10)
                if (proc.returncode != 1 or data or
                        error != ('ERROR: ' + expected_error + '\n').encode('ascii')):
                    raise AssertionError('{} {}: rc={} data={!r} error={!r}'.format(
                        locale, mode, proc.returncode, data, error))
                checks += 1
                print('PASS {} {}: false, err, empty stream'.format(locale, mode), flush=True)
    print('MIME_DATE_CHECKS={0}/{0}'.format(checks), flush=True)
    if len(available) != 2:
        raise SystemExit(77)


if __name__ == '__main__':
    main()
