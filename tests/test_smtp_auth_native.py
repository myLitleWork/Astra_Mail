#!/usr/bin/env python3
"""Python 3.5+: production SMTP authentication against synthetic loopback peers.

Run after an ordinary WITH_SODIUM=ON CMake build:
    python3 tests/test_smtp_auth_native.py /path/to/build
Or compile only the production SMTP/transport sources, without CMake/libsodium:
    python3 tests/test_smtp_auth_native.py /path/to/output --standalone
No real HOME, mail accounts, servers or passwords are read.
"""
from __future__ import print_function
import base64
import glob
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time

SOURCE = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
BUILD = os.path.abspath(sys.argv[1])
STANDALONE = '--standalone' in sys.argv[2:]
if sys.argv[2:] not in ([], ['--standalone']):
    raise SystemExit('Usage: test_smtp_auth_native.py BUILD [--standalone]')
DRIVER = os.path.join(BUILD, 'smtp_auth_driver')
UI_DRIVER = os.path.join(BUILD, 'smtp_auth_ui_driver')
USER = b'synthetic-smtp-auth-user@example.invalid'
PASSWORD = '  synthetic "пароль" \\ tail  '.encode('utf-8')
checks = 0
ui_checks = 0


def check(value, label):
    global checks
    if not value:
        raise AssertionError(label)
    checks += 1
    print('PASS ' + label, flush=True)


def compile_driver():
    if not os.path.isdir(BUILD):
        os.makedirs(BUILD)
    if STANDALONE:
        subprocess.check_call([
            'g++', '-std=gnu++17', '-O0', '-g', '-I' + SOURCE, '-I' + SOURCE + '/src',
            SOURCE + '/tests/smtp_auth_driver.cpp', SOURCE + '/src/Utils/SmtpClient.cpp',
            SOURCE + '/src/Utils/MailTransport.cpp', '-pthread', '-no-pie', '-o', DRIVER])
        return
    libraries = sorted(glob.glob(os.path.join(BUILD, '*.a')) +
                       glob.glob(os.path.join(BUILD, 'src/*/*.a')))
    subprocess.check_call([
        'g++', '-std=gnu++17', '-O0', '-g', '-I' + SOURCE, '-I' + SOURCE + '/src',
        SOURCE + '/tests/smtp_auth_driver.cpp', '-Wl,--start-group'] + libraries + [
        '-Wl,--end-group', '-lsodium', '-lstdc++fs', '-ldl', '-pthread', '-no-pie', '-o', DRIVER])


def compile_ui_driver():
    libraries = sorted(glob.glob(os.path.join(BUILD, '*.a')) +
                       glob.glob(os.path.join(BUILD, 'src/*/*.a')))
    subprocess.check_call([
        'g++', '-std=gnu++17', '-O0', '-g', '-I' + SOURCE, '-I' + SOURCE + '/src',
        '-I' + SOURCE + '/secrets', SOURCE + '/tests/smtp_auth_ui_driver.cpp',
        '-Wl,--start-group'] + libraries + [
        '-Wl,--end-group', '-lsodium', '-lstdc++fs', '-ldl', '-pthread', '-no-pie', '-o', UI_DRIVER])


def no_secrets(output):
    reflected = [USER, PASSWORD, base64.b64encode(USER), base64.b64encode(PASSWORD),
                 base64.b64encode(b'\0' + USER + b'\0' + PASSWORD)]
    return all(value.decode('utf-8') not in output for value in reflected)


class Peer(object):
    """Independent AUTH verifier; deliberately reflects synthetic secrets on errors."""
    def __init__(self, ehlo=b'250-synthetic\r\n250 AUTH LOGIN\r\n', initial=None,
                 username_reply=None, credential_reply=None, fragment=False):
        self.ehlo = ehlo
        self.initial = initial or {}
        self.username_reply = username_reply
        self.credential_reply = credential_reply
        self.fragment = fragment
        self.commands, self.auth, self.credentials, self.errors = [], [], [], []
        self.done = threading.Event()
        self.stopping = threading.Event()
        self.auth_seen = threading.Event()
        self.listener = socket.socket()
        self.listener.bind(('127.0.0.1', 0))
        self.listener.listen(1)
        self.listener.settimeout(0.2)
        self.port = self.listener.getsockname()[1]
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def send(self, conn, data):
        if data == 'drop':
            return False
        if data == 'stall':
            self.stopping.wait(2)
            return False
        if self.fragment:
            for item in data:
                conn.sendall(bytes([item]))
        else:
            conn.sendall(data)
        return True

    def serve(self):
        conn = None
        try:
            while not self.stopping.is_set():
                try:
                    conn, _ = self.listener.accept()
                    break
                except socket.timeout:
                    continue
            if conn is None:
                return
            conn.settimeout(3)
            stream = conn.makefile('rb')
            self.send(conn, b'220 synthetic SMTP\r\n')
            pending = None
            login_user = None
            while not self.stopping.is_set():
                wire = stream.readline(131072)
                if not wire:
                    break
                if not wire.endswith(b'\r\n'):
                    self.errors.append('command missing CRLF')
                    break
                line = wire[:-2]
                self.commands.append(line)
                if pending:
                    try:
                        raw = base64.b64decode(line, validate=True)
                    except (ValueError, TypeError):
                        self.errors.append('invalid base64')
                        break
                    if pending == 'LOGIN user':
                        login_user = raw
                        pending = 'LOGIN password'
                        if not self.send(conn, self.username_reply or b'334 UGFzc3dvcmQ6\r\n'):
                            break
                        if self.username_reply:
                            pending = None
                    else:
                        if pending == 'PLAIN':
                            self.credentials.append(('PLAIN', raw))
                            valid = raw == b'\0' + USER + b'\0' + PASSWORD
                        else:
                            self.credentials.append(('LOGIN', (login_user, raw)))
                            valid = (login_user, raw) == (USER, PASSWORD)
                        pending = None
                        response = self.credential_reply or (b'235 accepted\r\n' if valid else b'535 invalid\r\n')
                        if not self.send(conn, response):
                            break
                elif line.startswith(b'EHLO '):
                    if not self.send(conn, self.ehlo):
                        break
                elif line.startswith(b'AUTH '):
                    parts = line.split(b' ')
                    mechanism = parts[1].decode('ascii', 'replace')
                    self.auth.append(mechanism)
                    self.auth_seen.set()
                    if len(parts) != 2:
                        self.errors.append('unexpected AUTH initial credential response')
                        break
                    response = self.initial.get(mechanism, b'334 \r\n')
                    if not self.send(conn, response):
                        break
                    if response.startswith(b'334 '):
                        pending = 'PLAIN' if mechanism == 'PLAIN' else 'LOGIN user'
                elif line == b'QUIT':
                    self.send(conn, b'221 bye\r\n')
                    break
                else:
                    self.errors.append('unexpected SMTP command')
                    break
            stream.close()
        except (OSError, socket.timeout):
            pass
        finally:
            if conn:
                conn.close()
            self.listener.close()
            self.done.set()

    def close(self):
        self.stopping.set()
        self.thread.join(4)


def invoke(peer, mode='normal', second=None):
    env = os.environ.copy()
    env.update(SMTP_AUTH_TEST_USER=USER.decode('ascii'),
               SMTP_AUTH_TEST_PASSWORD=PASSWORD.decode('utf-8'), LC_ALL='C.UTF-8')
    args = [DRIVER, mode, str(peer.port)]
    if second:
        args.append(str(second.port))
    process = subprocess.Popen(args, env=env, stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        if mode == 'cancel' and not peer.auth_seen.wait(3):
            process.kill()
            process.communicate()
            raise AssertionError('cancel fixture never reached AUTH')
        output = process.communicate(b'stop\n' if mode == 'cancel' else b'', timeout=7)[0].decode('utf-8', 'replace')
    except subprocess.TimeoutExpired:
        process.kill()
        process.communicate()
        raise AssertionError('SMTP auth driver did not exit')
    finally:
        peer.close()
        if second:
            second.close()
    if process.returncode:
        raise AssertionError('SMTP auth driver exit status ' + str(process.returncode))
    result = dict(line.split('=', 1) for line in output.splitlines() if '=' in line)
    # Avoid printing captured credentials, including when a regression is detected.
    result['NO_SECRETS'] = no_secrets(output)
    result['NO_PEER_ERRORS'] = not peer.errors and (not second or not second.errors)
    return result


def metadata(result, advertised, method, methods):
    observed = result.get('METHODS', '').split(',') if result.get('METHODS') else []
    return (result.get('ADVERTISED') == str(int(advertised)) and
            result.get('METHOD') == method and set(observed) == set(methods) and
            len(observed) == len(set(observed)) and result.get('CLOSE_PRESERVES_METADATA') == '1')


def check_ui(value, label):
    global ui_checks
    if not value:
        raise AssertionError(label)
    ui_checks += 1
    print('PASS UI ' + label, flush=True)


def run_ui_checks():
    # Reuse the existing strict IMAP fixture. It validates the same credentials
    # independently before checkServers() is allowed to reach the SMTP peer.
    import test_am07_native as strict
    compile_ui_driver()
    for accepted in [True, False]:
        imap = strict.IMAP(USER, PASSWORD)
        reflected = b'535 reflected ' + USER + b' ' + PASSWORD + b' ' + base64.b64encode(PASSWORD) + b'\r\n'
        peer = Peer(ehlo=b'250-synthetic\r\n250 AUTH PLAIN\r\n',
                    credential_reply=None if accepted else reflected)
        with tempfile.TemporaryDirectory(prefix='smtp-auth-ui-home-') as home:
            env = os.environ.copy()
            env.update(HOME=home, XDG_CONFIG_HOME=home + '/.config', LC_ALL='C.UTF-8',
                       SMTP_AUTH_TEST_USER=USER.decode('ascii'),
                       SMTP_AUTH_TEST_PASSWORD=PASSWORD.decode('utf-8'))
            process = subprocess.Popen([UI_DRIVER, str(peer.port), str(imap.port)],
                                       env=env, cwd=home, stdin=subprocess.PIPE,
                                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            try:
                output = process.communicate(b'\n\n', timeout=8)[0].decode('utf-8', 'replace')
            except subprocess.TimeoutExpired:
                process.kill()
                process.communicate()
                raise AssertionError('server-check UI driver did not exit')
            finally:
                peer.close()
            check_ui(process.returncode == 0 and imap.logins == [[USER, PASSWORD]] and
                     not imap.errors and peer.auth == ['PLAIN'] and len(peer.credentials) == 1 and
                     not peer.errors, ('success' if accepted else 'rejection') +
                     ' uses real IMAP then exactly one PLAIN SMTP authentication')
            check_ui('Совместимые механизмы в ответе сервера: PLAIN' in output and
                     'Выбран механизм: PLAIN' in output and no_secrets(output) and os.listdir(home) == [],
                     ('success' if accepted else 'rejection') +
                     ' shows offered/selected PLAIN, hides reflected credentials and leaves synthetic HOME untouched')
            if accepted:
                check_ui('UI_CHECK_OK=1' in output and 'IMAP и SMTP доступны.' in output,
                         'accepted PLAIN produces the real server-check success message')
            else:
                check_ui('UI_CHECK_OK=0' in output and 'SMTP недоступен:' in output and
                         'SMTP reply 535' in output and 'IMAP и SMTP доступны.' not in output,
                         'PLAIN 535 produces the real failure message without false success')
    print('SMTP_AUTH_UI_CHECKS={0}/{0}'.format(ui_checks), flush=True)


def main():
    compile_driver()
    for mechanism in ['LOGIN', 'PLAIN']:
        peer = Peer(ehlo=('250-synthetic\r\n250 AUTH ' + mechanism + '\r\n').encode('ascii'))
        result = invoke(peer)
        expected = (USER, PASSWORD) if mechanism == 'LOGIN' else b'\0' + USER + b'\0' + PASSWORD
        check(result.get('OK') == '1' and peer.auth == [mechanism] and
              peer.credentials == [(mechanism, expected)], mechanism + ' sends exact synthetic credentials')
        check(metadata(result, True, mechanism, [mechanism]) and result['NO_SECRETS'] and
              result['NO_PEER_ERRORS'], mechanism + ' exposes safe mechanism metadata and preserves it on close')

    for label, ehlo in [
            ('both methods', b'250-synthetic\r\n250 AUTH PLAIN LOGIN\r\n'),
            ('mixed case', b'250-synthetic\r\n250 aUtH pLaIn lOgIn\r\n'),
            ('duplicates and multiline', b'250-synthetic\r\n250-AUTH PLAIN LOGIN LOGIN\r\n250-AUTH LOGIN PLAIN\r\n250 SIZE 50000\r\n'),
            ('AUTH equals compatibility', b'250-synthetic\r\n250 AUTH=PLAIN LOGIN\r\n')]:
        peer = Peer(ehlo=ehlo, fragment=True)
        result = invoke(peer)
        check(result.get('OK') == '1' and peer.auth == ['LOGIN'] and
              metadata(result, True, 'LOGIN', ['LOGIN', 'PLAIN']) and result['NO_PEER_ERRORS'],
              label + ' selects LOGIN deterministically and deduplicates recognized methods')

    peer = Peer(ehlo=b'250-synthetic\r\n250 AUTH PLAIN\r\n', fragment=True)
    result = invoke(peer)
    check(result.get('OK') == '1' and peer.auth == ['PLAIN'] and result['NO_PEER_ERRORS'],
          'fragmented PLAIN challenge and replies complete normally')

    for label, ehlo in [
            ('unsupported AUTH', b'250-synthetic\r\n250 AUTH CRAM-MD5 NTLM\r\n'),
            ('empty AUTH', b'250-synthetic\r\n250 AUTH\r\n'),
            ('empty AUTH equals', b'250-synthetic\r\n250 AUTH=\r\n')]:
        peer = Peer(ehlo=ehlo)
        result = invoke(peer)
        check(result.get('OK') == '0' and not peer.auth and not peer.credentials and
              metadata(result, True, '', []) and result['NO_SECRETS'],
              label + ' fails without guessing or transmitting credentials')

    peer = Peer(ehlo=b'250-synthetic\r\n250 SIZE 10000\r\n')
    result = invoke(peer)
    check(result.get('OK') == '1' and peer.auth == ['LOGIN'] and
          metadata(result, False, 'LOGIN', []), 'absent AUTH preserves legacy LOGIN compatibility')

    for label, ehlo in [
            ('announced', b'250-synthetic\r\n250 AUTH LOGIN PLAIN\r\n'),
            ('legacy unannounced', b'250-synthetic\r\n250 SIZE 10000\r\n')]:
        peer = Peer(ehlo=ehlo, initial={'LOGIN': b'504 unsupported\r\n'})
        result = invoke(peer)
        check(result.get('OK') == '1' and peer.auth == ['LOGIN', 'PLAIN'] and
              peer.credentials == [('PLAIN', b'\0' + USER + b'\0' + PASSWORD)] and result['NO_PEER_ERRORS'],
              label + ' initial 504 falls back to PLAIN before any credential is sent')
        check(result.get('METHOD') == 'PLAIN' and result['NO_SECRETS'],
              label + ' successful fallback reports PLAIN without secrets')

    for code in [535, 454, 530, 502]:
        peer = Peer(ehlo=b'250-synthetic\r\n250 AUTH LOGIN PLAIN\r\n',
                    initial={'LOGIN': (str(code) + ' echoed ').encode('ascii') + USER + b' ' + PASSWORD +
                             b' ' + base64.b64encode(PASSWORD) + b'\r\n'})
        result = invoke(peer)
        check(result.get('OK') == '0' and peer.auth == ['LOGIN'] and not peer.credentials and
              result.get('SOCKET_OPEN') == '0' and str(code) in result.get('ERROR', '') and result['NO_SECRETS'],
              'initial ' + str(code) + ' stops without fallback or reflected credentials')

    for label, initial in [('connection drop', 'drop'), ('deadline', 'stall'),
                           ('malformed reply', b'not a reply\r\n'),
                           ('inconsistent multiline reply', b'334-first\r\n535 denied\r\n')]:
        peer = Peer(ehlo=b'250-synthetic\r\n250 AUTH LOGIN PLAIN\r\n', initial={'LOGIN': initial})
        result = invoke(peer)
        check(result.get('OK') == '0' and peer.auth == ['LOGIN'] and not peer.credentials and
              result.get('SOCKET_OPEN') == '0' and int(result.get('ELAPSED_MS', '9999')) < 1800,
              label + ' aborts without a second authentication attempt')

    for code in [504, 535]:
        peer = Peer(ehlo=b'250-synthetic\r\n250 AUTH LOGIN PLAIN\r\n',
                    username_reply=(str(code) + ' user rejected\r\n').encode('ascii'))
        result = invoke(peer)
        credential_commands = [line for line in peer.commands if line == base64.b64encode(USER)]
        check(result.get('OK') == '0' and peer.auth == ['LOGIN'] and len(credential_commands) == 1 and
              not peer.credentials and result['NO_SECRETS'],
              str(code) + ' after LOGIN username never changes mechanism')

    for mechanism in ['LOGIN', 'PLAIN']:
        reflected = b'535 rejected ' + USER + b' ' + PASSWORD + b' ' + base64.b64encode(PASSWORD) + b'\r\n'
        peer = Peer(ehlo=('250-synthetic\r\n250 AUTH ' + mechanism + '\r\n').encode('ascii'),
                    credential_reply=reflected)
        result = invoke(peer)
        check(result.get('OK') == '0' and peer.auth == [mechanism] and len(peer.credentials) == 1 and
              result['NO_SECRETS'], mechanism + ' credential rejection never repeats or logs server-echoed secrets')

    peer = Peer(ehlo=b'250-synthetic\r\n250 AUTH PLAIN\r\n', initial={'PLAIN': b'504 unsupported\r\n'})
    result = invoke(peer)
    check(result.get('OK') == '0' and peer.auth == ['PLAIN'] and not peer.credentials,
          'PLAIN-only advertised capability never falls back to unannounced LOGIN')

    peer = Peer(ehlo=b'250-synthetic\r\n250 AUTH LOGIN PLAIN\r\n', initial={'LOGIN': 'stall'})
    result = invoke(peer, mode='cancel')
    check(result.get('OK') == '0' and peer.auth == ['LOGIN'] and not peer.credentials and
          result.get('SOCKET_OPEN') == '0' and int(result.get('ELAPSED_MS', '9999')) < 1200,
          'shutdown cancels authentication wait promptly without trying another mechanism')

    peer = Peer(ehlo=b'250-synthetic\r\n250 AUTH LOGIN PLAIN\r\n')
    second = Peer(ehlo=b'250-synthetic\r\n250 AUTH NTLM\r\n')
    result = invoke(peer, mode='reuse', second=second)
    check(result.get('OK') == '1' and result.get('SECOND_OK') == '0' and
          result.get('SECOND_ADVERTISED') == '1' and result.get('SECOND_METHOD') == '' and
          result.get('SECOND_METHODS') == '' and not second.auth and result['NO_SECRETS'],
          'reopening a reused Session clears prior methods and selected mechanism')

    peer = Peer(ehlo=b'250-synthetic\r\n250 AUTH LOGIN\r\n')
    second = Peer(ehlo=b'250-synthetic\r\n250 SIZE 10000\r\n')
    result = invoke(peer, mode='reuse', second=second)
    check(result.get('SECOND_OK') == '1' and result.get('SECOND_ADVERTISED') == '0' and
          result.get('SECOND_METHODS') == '' and second.auth == ['LOGIN'],
          'reopening resets advertised AUTH flag when the next server omits AUTH')

    for label, ehlo in [('bad EHLO status', b'550 denied\r\n'),
                        ('malformed EHLO', b'not SMTP\r\n'),
                        ('inconsistent EHLO', b'250-synthetic\r\n550 denied\r\n')]:
        peer = Peer(ehlo=ehlo)
        result = invoke(peer)
        check(result.get('OK') == '0' and not peer.auth and not peer.credentials and result['NO_SECRETS'],
              label + ' never reaches authentication')

    peer = Peer(ehlo=b'250-synthetic\r\n250-AUTH LOGIN ' + USER + b' ' + base64.b64encode(PASSWORD) +
                b'\r\n250 X-synthetic\r\n')
    result = invoke(peer)
    check(result.get('OK') == '1' and metadata(result, True, 'LOGIN', ['LOGIN']) and result['NO_SECRETS'],
          'unrecognized EHLO tokens cannot appear as credential-bearing diagnostic metadata')

    for field in ['user', 'password']:
        peer = Peer()
        result = invoke(peer, mode='nul-' + field)
        check(result.get('OK') == '0' and not peer.commands and not peer.auth and not peer.credentials and
              metadata(result, False, '', []) and result['NO_SECRETS'] and
              'NUL' in result.get('ERROR', ''), 'NUL in ' + field + ' is rejected before connecting')
    print('SMTP_AUTH_CHECKS={0}/{0}'.format(checks), flush=True)
    if not STANDALONE:
        run_ui_checks()


if __name__ == '__main__':
    main()
