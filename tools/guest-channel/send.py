#!/usr/bin/env python3
"""Sends commands to a Frond started with --desktop-socket PATH, then keeps it running until Enter or Ctrl+C.

  ./send.py PATH "COMMAND ARGUMENT" ...      start this first, then Frond
With no commands it reads them from the terminal, one a line. "quit" ends Frond.

"trials CHECKPOINT COUNT FILE" starts each program in FILE from the checkpoint, COUNT times, and prints a line for each.
Lines in FILE, where window and input are for the runs below them and "off" ends them:
  window mode=sampled start=marker:20 stop=marker:21     options of profile-start
  input marker:20 /path/clicks.txt                       as input-at takes it
  run label=old \\Storage Card\\old.exe bench              as job-launch takes it, always with a label
"""
import csv
import os
import re
import socket
import sys


def fields(text):
    return dict(re.findall(r'(\w+)=("(?:[^"\\]|\\.)*"|\S*)', text))


def trials(ask, argument, say=print):
    """Runs them through ask(COMMAND, ARGUMENT) -> (ok, code, text). Returns a dict for each run."""
    checkpoint, count, path = argument.split(maxsplit=2)

    def need(command, argument=''):
        ok, code, text = ask(command, argument)
        if not ok:
            raise RuntimeError(f'{command}: {code} {text}')
        return text

    def last_window():
        ok, _, text = ask('profile-window', '')
        return next(csv.DictReader(text.splitlines())) if ok else None

    def dropped():
        ok, _, text = ask('job-results', str(2 ** 64 - 1))
        found = re.search(r' dropped=(\d+)', text) if ok else None
        return int(found[1]) if found else 0

    window = replay = None
    runs = []
    with open(path) as f:
        for line in f:
            kind, _, rest = line.strip().partition(' ')
            if kind == 'window':
                window = None if rest == 'off' else rest
            elif kind == 'input':
                replay = None if rest == 'off' else rest
            elif kind == 'run' and re.match(r'(.* )?label=', rest):
                runs.append((window, replay, rest))
            elif kind and not kind.startswith('#'):
                raise RuntimeError(f'{path}: {line.strip()}')
    done, before_trials = [], dropped()
    for number in range(1, int(count) + 1):
        for window, replay, job in runs:
            need('checkpoint-restore', checkpoint + ' hold')
            before = last_window()
            launched = fields(need('job-launch', job))
            if window:
                need('profile-start', f'label={launched["label"]} {window}')
            if replay:
                need('input-at', replay)
            need('guest-run')
            ended = fields(need('job-wait', launched['job']))
            if window:
                ask('profile-stop', '')
            after = last_window()
            if before and after and before['window'] == after['window']:
                after = None
            seen = {'label': launched['label'].strip('"'), 'run': number, 'job': launched['job'], 'state': ended['state'],
                    'code': ended.get('code', ''), 'job_cycles': ended.get('ran_cycles', '')}
            for name in 'window', 'start_cycle', 'cycles', 'instructions', 'wall_ns', 'guest_thread_cpu_ns':
                seen[name] = after[name] if after else ''
            if replay:
                seen['input_late'] = max((int(n) for n in re.findall(r'late_cycles=(\d+)', need('input-state'))), default='')
            say(' '.join(f'{key}={value}' for key, value in seen.items()))
            done.append(seen)
    for label in dict.fromkeys(each['label'] for each in done):
        guest = {tuple(each[k] for k in ('state', 'code', 'job_cycles', 'start_cycle', 'cycles', 'instructions'))
                 for each in done if each['label'] == label}
        say(f'{label}: ' + ('every run the same' if len(guest) == 1 else f'{len(guest)} different runs'))
    if gone := dropped() - before_trials:
        say(f'{gone} older results were dropped to make room. Save the ones you need with job-result.')
    return done


def main():
    path, commands = sys.argv[1], sys.argv[2:]
    if os.path.exists(path):
        os.unlink(path)
    listener = socket.socket(socket.AF_UNIX)
    listener.bind(path)
    os.chmod(path, 0o600)
    listener.listen(1)
    link = listener.accept()[0].makefile('rw', newline='\n')
    number = 0

    def ask(command, argument):
        nonlocal number
        number += 1
        link.write(f'{number}\t{command}\t{argument.encode().hex()}\n')
        link.flush()
        for line in link:
            if line.startswith(f'{number}\t'):
                _, status, code, message = line.rstrip('\n').split('\t')
                return status == 'ok', code, bytes.fromhex(message).decode(errors='replace')
        sys.exit('Frond has closed.')

    def send(text):
        command, _, argument = text.partition(' ')
        if command == 'trials':
            try:
                trials(ask, argument, lambda line: print(line, flush=True))
            except (OSError, RuntimeError, ValueError) as error:
                print('error', error, flush=True)
            return
        ok, code, message = ask(command, argument)
        print('ok' if ok else 'error', code, message, flush=True)

    for text in commands:
        send(text)
    for text in sys.stdin:
        if text.strip():
            send(text.strip())


if __name__ == '__main__':
    main()
