#!/usr/bin/env python3
"""Actual export command + private synthetic IMAP; Python 3.5+, Linux build."""
from __future__ import print_function
import glob
import errno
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
    def __init__(self, body=None, items=None, abort_uid=None, reconnect=False, recovery_error=None):
        self.items = items if items is not None else [('ok', body)]
        self.body, self.commands, self.errors = body, [], []
        self.abort_uid, self.recovery_error = abort_uid, recovery_error
        self.connections = 2 if reconnect and recovery_error != 'connect' else 1
        self.sessions, self.aborted_sessions = [], []
        self.listener = socket.socket()
        self.listener.bind(('127.0.0.1', 0))
        self.listener.listen(2)
        self.listener.settimeout(10)
        self.port = self.listener.getsockname()[1]
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        try:
            for session in range(self.connections):
                conn, _ = self.listener.accept()
                self.sessions.append([])
                aborted, rejected = False, False
                try:
                    with conn:
                        conn.settimeout(10)
                        conn.sendall(b'* OK synthetic IMAP\r\n')
                        with conn.makefile('rb') as stream:
                            while True:
                                line = stream.readline()
                                if not line:
                                    if aborted:
                                        self.aborted_sessions.append(session)
                                    elif not rejected:
                                        raise AssertionError('unexpected EOF in session ' + str(session))
                                    break
                                if aborted or rejected:
                                    raise AssertionError('command on unusable session ' + str(session))
                                tag, _, command = line.strip().partition(b' ')
                                self.commands.append(command)
                                self.sessions[-1].append(command)
                                if (session == 1 and self.recovery_error in ('login', 'select') and
                                        command.startswith(self.recovery_error.upper().encode('ascii') + b' ')):
                                    conn.sendall(tag + b' NO synthetic-only echoed credential\r\n')
                                    rejected = True
                                    continue
                                if command.startswith(b'UID SEARCH'):
                                    uids = b' '.join(str(11 + i).encode('ascii') for i in range(len(self.items)))
                                    conn.sendall(b'* SEARCH ' + uids + b'\r\n')
                                elif command.startswith(b'UID FETCH'):
                                    parts = command.split()
                                    uid = int(parts[2]) if len(parts) > 2 else 11
                                    kind, payload = self.items[uid - 11]
                                    aborted = session == 0 and uid == self.abort_uid
                                    if aborted and self.recovery_error == 'connect':
                                        self.listener.close()
                                    if kind == 'no':
                                        conn.sendall(tag + b' NO synthetic-only echoed credential\r\n')
                                        continue
                                    if kind in ('oops', 'max-literal'):
                                        size = b'oops' if kind == 'oops' else b'18446744073709551615'
                                        conn.sendall(b'* 1 FETCH (BODY[] {' + size + b'}\r\n')
                                    else:
                                        conn.sendall(b'* 1 FETCH (BODY[] {' + str(len(payload)).encode('ascii') + b'}\r\n' + payload + b')\r\n')
                                elif command == b'LOGOUT':
                                    # imapClose sends LOGOUT without reading a reply.
                                    break
                                elif not command.startswith((b'LOGIN ', b'SELECT ', b'UID STORE ')):
                                    raise AssertionError('unexpected command ' + repr(command))
                                conn.sendall(tag + b' OK synthetic\r\n')
                except OSError as error:
                    # Only the deliberately abandoned first FETCH may reset
                    # its connection. Timeouts and later-session failures fail.
                    if aborted and session == 0 and error.errno in (errno.ECONNRESET, errno.EPIPE):
                        self.aborted_sessions.append(session)
                    else:
                        raise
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
        with open(os.path.join(root, 'subject_rules.conf'), 'w', encoding='utf-8') as stream:
            stream.write('EXPECTED|regex|^Folder Two$\nEXPECTED|wregex|^Реестр поставок$\n'
                         'ТЕСТ|wregex|^Тест$\nWIDE|wregex|.*\nПрочее|default|*\n')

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

        def run(home, output, body=None, kind=None, items=None, abort_uid=None,
                reconnect=False, recovery_error=None):
            env = dict(os.environ, HOME=home, LC_ALL='C.UTF-8')
            peer = Peer(body, items, abort_uid, reconnect, recovery_error) if body is not None or items is not None else None
            mode = kind or ('online' if peer else 'offline')
            data = subprocess.check_output([driver, mode, str(peer.port) if peer else '0', output],
                env=env, stderr=subprocess.STDOUT, timeout=15).decode('utf-8', 'replace')
            if peer:
                peer.thread.join(3)
                check(not peer.thread.is_alive() and not peer.errors,
                      'synthetic IMAP session completes cleanly: ' + repr(peer.errors))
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

        home, output = fixture('missing-separator')
        data, peer = run(home, output, b'Subject: Folder Two\r\nContent-Type: text/plain\r\nNo-separator')
        check('EXPORT_OK=0' in data and 'повреждено' in data, 'missing header separator stays unread')
        check(not any(command.startswith(b'UID STORE ') for command in peer.commands), 'damaged structure is not marked seen')

        home, output = fixture('bad-base64')
        data, peer = run(home, output, message(
            b'Content-Disposition: attachment; filename=2009.ATL', b'QUJD=REVG', b'BASE64'))
        check('EXPORT_OK=0' in data and 'повреждено' in data, 'truncated base64 stays unread')
        check(not any(command.startswith(b'UID STORE ') for command in peer.commands), 'truncated base64 is not marked seen')
        check(not os.path.isdir(os.path.join(output, 'ATL')), 'truncated base64 writes no partial file')

        empty_letter = (
            b'Subject: Folder Two\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n'
            b'--b\r\nContent-Type: application/octet-stream\r\n'
            b'Content-Disposition: attachment; filename="2009.ATL"\r\n'
            b'Content-Transfer-Encoding: 8BIT\r\n\r\nAB\r\n--b\r\n'
            b'Content-Type: application/octet-stream\r\n'
            b'Content-Disposition: attachment; filename="empty.ATL"\r\n'
            b'Content-Transfer-Encoding: BASE64\r\n\r\n   \r\n--b--\r\n')
        home, output = fixture('empty-base64')
        data, peer = run(home, output, empty_letter, kind='online-subject')
        saved = os.path.join(output, 'EXPECTED', 'uid_11', '2009.ATL')
        with open(saved, 'rb') as stream:
            saved_bytes = stream.read()
        check('EXPORT_OK=0' in data and 'Thunderbird' in data and saved_bytes == b'AB',
              'empty base64 keeps the other attachment and leaves the letter unread')
        check(not os.path.exists(os.path.join(output, 'EXPECTED', 'uid_11', 'empty.ATL')),
              'empty base64 part creates no file')
        check(not any(command.startswith(b'UID STORE ') for command in peer.commands),
              'empty base64 is not marked seen')
        data, peer = run(home, output, empty_letter, kind='online-subject')
        check(not os.path.exists(os.path.join(output, 'EXPECTED', 'uid_11', '2009-.ATL')),
              'retry of the same unread letter does not add a hyphen')

        twins = (
            b'Subject: Folder Two\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n'
            b'--b\r\nContent-Type: application/octet-stream\r\n'
            b'Content-Disposition: attachment; filename="2009.ATL"\r\n\r\nA\r\n--b\r\n'
            b'Content-Type: application/octet-stream\r\n'
            b'Content-Disposition: attachment; filename="2009.ATL"\r\n\r\nB\r\n--b--\r\n')
        home, output = fixture('subject-duplicates')
        data, peer = run(home, output, twins, kind='online-subject')
        with open(os.path.join(output, 'EXPECTED', 'uid_11', '2009.ATL'), 'rb') as stream:
            first = stream.read()
        with open(os.path.join(output, 'EXPECTED', 'uid_11', '2009-.ATL'), 'rb') as stream:
            second = stream.read()
        check('EXPORT_OK=1' in data and first == b'A' and second == b'B',
              'subject export keeps both same-named attachments')
        check(any(command.startswith(b'UID STORE ') for command in peer.commands),
              'complete subject export marks the letter seen')

        report_mail = (
            'From: Бухгалтерия <Office@example.org>\r\n'
            'To: Склад <warehouse@example.org>\r\n'
            'Cc: archive@example.org\r\nSubject: Реестр поставок\r\n'
            'Date: Sun, 6 Dec 2026 14:35:20 +0500\r\nMessage-ID: <sample-1@example.org>\r\n'
            'Content-Type: multipart/mixed; boundary=report\r\n\r\n'
            '--report\r\nContent-Type: multipart/alternative; boundary=body\r\n\r\n'
            '--body\r\nContent-Type: text/plain; charset=UTF-8\r\n\r\n'
            'Добрый день!\r\nВо вложениях реестр и примечание к нему.\r\n'
            '--body\r\nContent-Type: text/html\r\n\r\n<p>Alternative HTML</p>\r\n--body--\r\n'
            '--report\r\nContent-Type: application/octet-stream\r\n'
            'Content-Disposition: attachment; filename=reestr.csv\r\n'
            'Content-Transfer-Encoding: base64\r\n\r\naWQsbmFtZQo=\r\n'
            '--report\r\nContent-Type: text/plain\r\n'
            'Content-Disposition: attachment; filename=notes.txt\r\n\r\nNOTE\r\n--report--\r\n'
        ).encode('utf-8')
        report_name = 'Бухгалтерия_2026-12-06_14-35-20.txt'
        home, output = fixture('message-text')
        data, peer = run(home, output, report_mail, kind='online-subject')
        letter_dir = os.path.join(output, 'EXPECTED', 'uid_11')
        with open(os.path.join(letter_dir, report_name), encoding='utf-8') as stream:
            report = stream.read()
        check('EXPORT_OK=1' in data and set(os.listdir(letter_dir)) == {report_name, 'reestr.csv', 'notes.txt'},
              'subject export uses the contact nickname and saves the TXT alongside both attachments')
        expected_report = (
            'От кого: Бухгалтерия <Office@example.org>\nКому: Склад <warehouse@example.org>\n'
            'Копия: archive@example.org\nТема: Реестр поставок\n'
            'Дата и время отправки: Sun, 6 Dec 2026 14:35:20 +0500\n'
            'ID письма: <sample-1@example.org>\nВложения:\n- reestr.csv (8 байт)\n- notes.txt (4 байт)\n'
            '\nТекст сообщения\n\nДобрый день!\nВо вложениях реестр и примечание к нему.\n'
        )
        check(report == expected_report,
              'TXT contains the expected metadata, decoded attachment sizes and the plain body')
        check(any(command.startswith(b'UID STORE ') for command in peer.commands),
              'message with attachments and TXT is marked seen')

        home, output = fixture('message-text-offline')
        inbox_dir = os.path.join(home, '.local/share/AstraMail/inbox/EXPECTED/uid_11')
        os.makedirs(inbox_dir)
        with open(os.path.join(inbox_dir, report_name), 'wb') as stream:
            stream.write(report.encode('utf-8'))
        data, _ = run(home, output)
        with open(os.path.join(output, 'OTHER', report_name), encoding='utf-8') as stream:
            check('EXPORT_OK=1' in data and stream.read() == report,
                  'offline export carries a locally saved TXT to the output')

        home, output = fixture('message-text-write-failed')
        data, peer = run(home, output, report_mail, kind='online-subject-text-write-failed')
        check('EXPORT_OK=0' in data and not os.path.exists(os.path.join(output, 'EXPECTED', 'uid_11'))
              and not any(command.startswith(b'UID STORE ') for command in peer.commands),
              'failed subject export rolls back and keeps the message unread')

        html_mail = (
            b'From: "Display, Name" <someone@example.org>\r\nTo: team@example.org\r\n'
            b'Date: 6 Dec 2026 03:04 +0000\r\n'
            b'Content-Type: text/html; charset=windows-1251\r\n'
            b'Content-Transfer-Encoding: quoted-printable\r\n\r\n'
            b'<head><title>hidden</title></head><p>=CF=F0=E8=E2=E5=F2 &amp; &#x1F44B;</p>'
            b'<style>hidden</style><p>Second line</p>')
        home, output = fixture('message-html')
        data, peer = run(home, output, html_mail)
        text_name = 'someone@example.org_2026-12-06_03-04-00.txt'
        with open(os.path.join(output, 'OTHER', text_name), encoding='utf-8') as stream:
            report = stream.read()
        check('EXPORT_OK=1' in data and 'Вложения: нет' in report and
              'Привет & 👋\nSecond line' in report and 'hidden' not in report,
              'HTML-only message with no attachments exports readable UTF-8 under the full sender address')
        data, peer = run(home, output, html_mail)
        check('EXPORT_OK=1' in data and os.listdir(os.path.join(output, 'OTHER')) == [text_name],
              'retry by extension reuses the saved TXT')

        home, output = fixture('message-empty-text')
        empty_text = report_mail.replace(
            'Добрый день!\r\nВо вложениях реестр и примечание к нему.'.encode('utf-8'),
            ' \t\u00a0'.encode('utf-8')).replace(b'Alternative HTML', b'&nbsp;<br>')
        data, peer = run(home, output, empty_text, kind='online-subject')
        check('EXPORT_OK=1' in data and set(os.listdir(os.path.join(output, 'EXPECTED', 'uid_11'))) ==
              {'reestr.csv', 'notes.txt'}, 'whitespace in plain and HTML bodies creates no TXT')

        home, output = fixture('message-text-name-clash')
        clash = report_mail.replace(b'filename=notes.txt', b'filename="' + report_name.encode('utf-8') + b'"')
        for _ in range(2):
            data, peer = run(home, output, clash)
            check('EXPORT_OK=1' in data and set(os.listdir(os.path.join(output, 'OTHER'))) ==
                  {'reestr.csv', report_name, report_name[:-4] + '-.txt'},
                  'a same-named attachment and TXT coexist without duplicates on retry')

        folded = (b'Subject: Folder\r\n Two\r\nContent-Type: application/octet-stream\r\n'
                  b'Content-Disposition: attachment; filename=2009.ATL\r\n\r\nX')
        home, output = fixture('folded-subject')
        data, peer = run(home, output, folded, kind='online-subject')
        check('EXPORT_OK=1' in data and os.path.isfile(os.path.join(output, 'EXPECTED', 'uid_11', '2009.ATL')),
              'folded subject matches the same rule as one line')

        cp_subject = (b'Subject: =?windows-1251?Q?=D2=E5=F1=F2?=\r\n'
                      b'Content-Type: application/octet-stream\r\n'
                      b'Content-Disposition: attachment; filename=2009.ATL\r\n\r\nX')
        home, output = fixture('cp1251-subject')
        data, peer = run(home, output, cp_subject, kind='online-subject')
        check('EXPORT_OK=1' in data and os.path.isfile(os.path.join(output, 'ТЕСТ', 'uid_11', '2009.ATL')),
              'Windows-1251 subject matches the readable rule')
        check('Тема не распознана' not in data, 'readable Windows-1251 subject is not reported as unrecognized')

        bad_subject = (b'Subject: \xff\r\nContent-Type: application/octet-stream\r\n'
                       b'Content-Disposition: attachment; filename=2009.ATL\r\n\r\nX')
        home, output = fixture('bad-subject')
        data, peer = run(home, output, bad_subject, kind='online-subject')
        check('EXPORT_OK=1' in data and os.path.isfile(
            os.path.join(output, 'Тема не распознана', 'uid_11', '2009.ATL')),
              'unreadable subject is saved in its own folder')
        check('помечено прочитанным' in data and any(command.startswith(b'UID STORE ') for command in peer.commands),
              'saved unreadable subject is marked seen')

        good = message(b'Content-Disposition: attachment; filename=2009.ATL', b'Z')
        home, output = fixture('bad-literal')
        data, peer = run(home, output, items=[('oops', b''), ('ok', good)],
                         abort_uid=11, reconnect=True)
        stored = [command for command in peer.commands if command.startswith(b'UID STORE ')]
        check('EXPORT_OK=0' in data and 'некорректный размер' in data and len(stored) == 1 and b'12' in stored[0],
              'bad literal skips one letter and the next letter is saved')
        check(os.path.isfile(os.path.join(output, 'ATL', '2009.ATL')), 'letter after a bad literal is saved')

        home, output = fixture('oom')
        data, peer = run(home, output, good, kind='online-oom', abort_uid=11)
        check('EXPORT_OK=0' in data and 'Недостаточно памяти' in data, 'allocation failure skips the letter')
        check(not any(command.startswith(b'UID STORE ') for command in peer.commands),
              'allocation failure leaves the letter unread')

        wrong = message(b'Content-Disposition: attachment; filename=2009.ATL', b'WRONG')
        misleading_body = (b'Subject: innocent text\r\nContent-Type: text/plain\r\n\r\n'
                           b'Valid text can contain a protocol-looking line:\r\n'
                           b'* 9 FETCH (BODY[] {' + str(len(wrong)).encode('ascii') +
                           b'}\r\n' + wrong + b')\r\n')
        right = message(b'Content-Disposition: attachment; filename=2009.ATL', b'RIGHT')
        home, output = fixture('oom-stream-desync')
        data, peer = run(home, output, items=[('ok', misleading_body), ('ok', right)],
                         kind='online-oom-once', abort_uid=11, reconnect=True)
        with open(os.path.join(output, 'ATL', '2009.ATL'), 'rb') as stream:
            check('EXPORT_OK=0' in data and stream.read() == b'RIGHT',
                  'allocation failure cannot turn text inside UID 11 into the body of UID 12')
        stored = [command.split()[2] for command in peer.commands if command.startswith(b'UID STORE ')]
        fetched = [command.split()[2] for command in peer.commands if command.startswith(b'UID FETCH ')]
        check(stored == [b'12'] and fetched == [b'11', b'12'] and peer.aborted_sessions == [0],
              'only UID 12 is seen and the failed UID is not fetched again')
        check(len(peer.sessions) == 2 and peer.sessions[1][0].startswith(b'LOGIN ') and
              peer.sessions[1][1] == b'SELECT "INBOX"' and peer.sessions[1][2].startswith(b'UID FETCH 12 '),
              'next UID uses a newly authenticated session with the same selected mailbox')

        for name, first in [('max-literal', ('max-literal', b'')), ('zero-literal', ('ok', b''))]:
            home, output = fixture(name)
            data, peer = run(home, output, items=[first, ('ok', right)], abort_uid=11, reconnect=True)
            with open(os.path.join(output, 'ATL', '2009.ATL'), 'rb') as stream:
                check('EXPORT_OK=0' in data and stream.read() == b'RIGHT' and peer.aborted_sessions == [0],
                      'unusable literal size closes the old session and saves the next UID: ' + name)
            check([command.split()[2] for command in peer.commands if command.startswith(b'UID STORE ')] == [b'12'],
                  'invalid literal size leaves only the first letter unread: ' + name)

        home, output = fixture('fetch-no-then-success')
        data, peer = run(home, output, items=[('no', b''), ('ok', right)])
        with open(os.path.join(output, 'ATL', '2009.ATL'), 'rb') as stream:
            check('EXPORT_OK=0' in data and stream.read() == b'RIGHT' and len(peer.sessions) == 1,
                  'complete tagged NO permits the next UID on the same session')
        check([command.split()[2] for command in peer.commands if command.startswith(b'UID STORE ')] == [b'12'],
              'ordinary FETCH NO leaves the refused UID unread')

        for stage in ('connect', 'login', 'select'):
            home, output = fixture('recovery-failed-' + stage)
            data, peer = run(home, output, items=[('ok', misleading_body), ('ok', right)],
                             kind='online-oom-once', abort_uid=11, reconnect=True, recovery_error=stage)
            check('EXPORT_OK=0' in data and 'Входящая обработка остановлена' in data and
                  not os.path.exists(os.path.join(output, 'ATL')),
                  'failed session recovery ends inbound without exporting the next UID: ' + stage)
            check([command.split()[2] for command in peer.commands if command.startswith(b'UID FETCH ')] == [b'11'] and
                  not any(command.startswith(b'UID STORE ') for command in peer.commands),
                  'failed recovery neither retries the damaged UID nor marks a letter seen: ' + stage)

        home, output = fixture('offline-unreadable')
        original = os.path.join(home, '.local/share/AstraMail/inbox/synthetic/uid_11')
        os.makedirs(original)
        readable = os.path.join(original, 'good.ATL')
        blocked_file = os.path.join(original, 'unreadable.ATL')
        with open(readable, 'wb') as stream:
            stream.write(b'GOOD')
        with open(blocked_file, 'wb') as stream:
            stream.write(b'SECRET')
        os.chmod(blocked_file, 0)
        data, _ = run(home, output)
        check('EXPORT_OK=0' in data and 'прочитаны не все файлы' in data, 'unreadable local file is not a successful transfer')
        check(os.path.isfile(readable) and os.path.isfile(blocked_file), 'source folder keeps both files')
        check(not os.path.exists(os.path.join(output, 'ATL', 'good.ATL')), 'partial local set is not written')
        os.chmod(blocked_file, 0o644)
        print('ATTACHMENT_EXPORT_CHECKS={0}/{0}'.format(checks), flush=True)


if __name__ == '__main__':
    main()
