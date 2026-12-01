#!/usr/bin/env python3
"""Actual export command + private synthetic IMAP; Python 3.5+, Linux build."""
from __future__ import print_function
import glob
import os
import socket
import subprocess
import sys
import tempfile
import threading

SOURCE = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
BUILD = os.path.abspath(sys.argv[1])
checks = 0


def check(ok, label):
    global checks
    if not ok:
        raise AssertionError(label)
    checks += 1
    print('PASS', label, flush=True)


class Peer(object):
    def __init__(self, body):
        self.body, self.commands, self.errors = body, [], []
        self.listener = socket.socket()
        self.listener.bind(('127.0.0.1', 0))
        self.listener.listen(1)
        self.listener.settimeout(10)
        self.port = self.listener.getsockname()[1]
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        try:
            conn, _ = self.listener.accept()
            with conn:
                conn.settimeout(10)
                conn.sendall(b'* OK synthetic IMAP\r\n')
                with conn.makefile('rb') as stream:
                    while True:
                        line = stream.readline()
                        if not line:
                            break
                        tag, _, command = line.strip().partition(b' ')
                        self.commands.append(command)
                        if command.startswith(b'UID SEARCH'):
                            conn.sendall(b'* SEARCH 11\r\n')
                        elif command.startswith(b'UID FETCH'):
                            conn.sendall(b'* 1 FETCH (BODY[] {' + str(len(self.body)).encode('ascii') + b'}\r\n' + self.body + b')\r\n')
                        elif command == b'LOGOUT':
                            conn.sendall(b'* BYE\r\n' + tag + b' OK logout\r\n')
                            break
                        elif not command.startswith((b'LOGIN ', b'SELECT ', b'UID STORE ')):
                            raise AssertionError('unexpected command ' + repr(command))
                        conn.sendall(tag + b' OK synthetic\r\n')
        except Exception as error:
            self.errors.append(str(error))
        finally:
            self.listener.close()


def main():
    libs = sorted(glob.glob(os.path.join(BUILD, '*.a')) + glob.glob(os.path.join(BUILD, 'src/*/*.a')))
    with tempfile.TemporaryDirectory(prefix='attachment-export-', dir=BUILD) as root:
        driver = os.path.join(root, 'attachment_export_driver')
        subprocess.check_call(['g++', '-std=gnu++17', '-I'+SOURCE, '-I'+os.path.join(SOURCE, 'src'),
            os.path.join(SOURCE, 'tests/attachment_export_driver.cpp'), '-Wl,--start-group'] + libs +
            ['-Wl,--end-group', '-lsodium', '-lstdc++fs', '-ldl', '-pthread', '-no-pie', '-o', driver])
        with open(os.path.join(root, 'attachment_groups.conf'), 'w') as stream:
            stream.write('ATL : .atl\nOTHER : *\n')

        def fixture(name, blocked=False):
            home = os.path.join(root, name)
            os.makedirs(home)
            output = os.path.join(home, 'export')
            if blocked:
                with open(output, 'wb') as stream:
                    stream.write(b'existing file')
            else:
                os.mkdir(output)
            return home, output

        def run(home, output, body=None):
            env = dict(os.environ, HOME=home, LC_ALL='C.UTF-8')
            peer = Peer(body) if body is not None else None
            data = subprocess.check_output([driver, 'online' if peer else 'offline', str(peer.port) if peer else '0', output],
                env=env, stderr=subprocess.STDOUT, timeout=15).decode('utf-8', 'replace')
            if peer:
                peer.thread.join(3)
                check(not peer.thread.is_alive() and not peer.errors, 'synthetic IMAP session completes cleanly')
            return data, peer

        def message(disposition, payload=b'X\r\n\r\n', encoding=b'8BIT'):
            return (b'Subject: synthetic\r\nContent-Type: multipart/mixed; boundary=outer\r\n\r\n'
                b'--outer\r\nContent-Type: multipart/mixed; boundary=inner\r\n\r\n'
                b'--inner\r\nContent-Type: application/octet-stream\r\n' + disposition +
                b'\r\nContent-Transfer-Encoding: ' + encoding + b'\r\n\r\n' + payload +
                b'\r\n--inner--\r\n\r\n--outer--\r\n')

        for i, disposition in enumerate([
            b'Content-Disposition: attachment;\r\n filename="2009.ATL"',
            b'content-disposition: ATTACHMENT;\r\n FILENAME*=UTF-8\'\'2009.ATL',
            b'Content-Disposition: attachment; filename="=?UTF-8?B?MjAwOS5BVEw=?="']):
            home, output = fixture('online-'+str(i))
            data, peer = run(home, output, message(disposition))
            check('EXPORT_OK=1' in data, 'real export command succeeds for alternate MIME name representation')
            with open(os.path.join(output, 'ATL', '2009.ATL'), 'rb') as stream:
                check(stream.read() == b'X\r\n\r\n', 'real command preserves exact payload bytes and routes by decoded extension')
            check(any(c.startswith(b'UID STORE ') for c in peer.commands), 'success marks message seen after saving attachment')

        home, output = fixture('unnamed')
        data, peer = run(home, output, message(b'Content-Disposition: attachment'))
        check('EXPORT_OK=1' in data and os.path.isfile(os.path.join(output, 'OTHER', 'attachment.bin')),
              'truly unnamed MIME attachment is retained under fallback filename')

        for name, body, blocked in [
            ('write-failed', message(b'Content-Disposition: attachment; filename=2009.ATL'), True),
            ('parse-failed', message(b'Content-Disposition: attachment; filename=2009.ATL').split(b'\r\n--outer--')[0], False),
            ('decode-failed', message(b'Content-Disposition: attachment; filename=2009.ATL', encoding=b'unknown'), False)]:
            home, output = fixture(name, blocked)
            data, peer = run(home, output, body)
            check('EXPORT_OK=0' in data, 'real command reports failure for '+name)
            check(not any(c.startswith(b'UID STORE ') for c in peer.commands), 'failed export leaves message unread for '+name)

        home, output = fixture('offline-failed', True)
        original = os.path.join(home, '.local/share/AstraMail/inbox/synthetic/uid_11')
        os.makedirs(original)
        path = os.path.join(original, '2009.ATL')
        with open(path, 'wb') as stream:
            stream.write(b'synthetic original')
        data, _ = run(home, output)
        check('EXPORT_OK=0' in data and os.path.isfile(path), 'failed offline transfer retains source message folder')
        with open(path, 'rb') as stream:
            check(stream.read() == b'synthetic original', 'failed offline transfer preserves original bytes')
        print('ATTACHMENT_EXPORT_CHECKS={0}/{0}'.format(checks), flush=True)


if __name__ == '__main__':
    main()
