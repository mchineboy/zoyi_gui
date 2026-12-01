#!/usr/bin/env python3
"""Exercise the compiled C++ RigolClient against a real localhost SCPI socket."""
import base64
import json
import math
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import time

PNG = base64.b64decode('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=')


def serve(listener, mode, commands, errors):
    try:
        conn, _ = listener.accept()
        with conn:
            conn.settimeout(10)
            file = conn.makefile('rb')
            channel, state, cycle = 1, 'RUN', 0
            if mode == 'fixture-source-change': channel = 3
            if mode == 'fixture-initial-math': channel = 0
            while wire := file.readline():
                parts = []
                program = wire.decode('ascii').strip().upper()
                for cmd in program.split(';'):
                    commands.append(cmd)
                    reply = None
                    if cmd == '*IDN?':
                        reply = b'OTHER,VENDOR,123,1.0' if mode == 'badidentity' else b'RIGOL TECHNOLOGIES,DS1104Z,TEST,00.04.04.SP3'
                    elif cmd == ':TIM:MAIN:SCAL?': reply = b'1e-3'
                    elif cmd == ':TIM:MAIN:OFFS?': reply = b'0'
                    elif cmd == ':TIM:MODE?': reply = b'MAIN'
                    elif cmd == ':TRIG:STAT?': reply = state.encode()
                    elif cmd == ':TRIG:MODE?': reply = b'EDGE'
                    elif cmd == ':TRIG:SWE?': reply = b'AUTO'
                    elif cmd == ':TRIG:EDGE:SOUR?': reply = b'CHAN1'
                    elif cmd == ':TRIG:EDGE:SLOP?': reply = b'POS'
                    elif cmd == ':TRIG:EDGE:LEV?': reply = b'0'
                    elif cmd.startswith(':CHAN') and cmd.endswith('?'):
                        if cmd == ':CHAN1:DISP?':
                            cycle += 1
                            if mode == 'fixture-source-change' and cycle >= 2: channel = 2
                        field = cmd.split(':')[-1]
                        reply = {'DISP?': b'1', 'SCAL?': b'1', 'OFFS?': b'.1', 'PROB?': b'10', 'COUP?': b'DC'}[field]
                        if mode == 'fixture-enable' and cycle == 1 and cmd == ':CHAN4:DISP?': reply = b'0'
                        if mode == 'fixture-single' and field == 'DISP?' and cmd != ':CHAN1:DISP?': reply = b'0'
                    elif cmd.startswith(':WAV:SOUR CHAN'):
                        channel = int(cmd[-1])
                    elif cmd == ':WAV:SOUR?':
                        reply = f'CHAN{channel}'.encode() if channel else b'MATH'
                        if ':WAV:PRE?' in program and (mode == 'badsource' or (mode == 'badlastsource' and channel == 4)):
                            reply = b'CHAN4' if channel != 4 else b'CHAN1'
                    elif cmd == ':WAV:PRE?':
                        dynamic = mode == 'fixture-dynamic' and cycle >= 2
                        reply = f'0,0,1200,1,{2e-5 if dynamic else 1e-5},{-.012 if dynamic else -.006},2,{(.02 if dynamic else .01) * channel},{20 if dynamic else 10},127'.encode()
                        if mode == 'badpreamble': reply = b'0,0,1200,1,1e-5,-.006,2,-.01,10,127'
                    elif cmd in (':WAV:DATA?', ':DISP:DATA? ON,OFF,PNG'):
                        if mode == 'timeout':
                            conn.sendall(b';'.join(parts) + b';#9000001200')
                            time.sleep(4.5)
                            return
                        if mode == 'badblock':
                            conn.sendall(b';'.join(parts) + b';#0')
                            return
                        raw = PNG if cmd.startswith(':DISP') else bytes([10, 13, 35, 59] + [int(128 + 45 * math.sin(i / 40)) for i in range(1196)])
                        header = f'#9{len(raw):09d}'.encode()
                        if mode == 'badtruncated':
                            conn.sendall(b';'.join(parts) + b';' + header + raw[:3])
                            return
                        reply = header + raw
                    elif cmd == ':STOP': state = 'STOP'
                    elif cmd == ':RUN': state = 'RUN'
                    elif cmd == ':SYST:ERR?': reply = b'0,"No error"'
                    elif cmd in (':WAV:MODE NORM', ':WAV:FORM BYTE', ':WAV:STAR 1', ':WAV:STOP 1200'):
                        pass
                    else:
                        raise AssertionError(f'unexpected command: {cmd}')
                    if reply is not None: parts.append(reply)
                if parts:
                    if mode == 'badbatch' and len(parts) > 1: parts.append(b'EXTRA')
                    # Standard SCPI program response: ASCII fields separated
                    # by semicolons; a definite-length block may be last.
                    delimiter = b'\n' if mode == 'fixture-lines' else b';'
                    response = delimiter.join(parts)
                    if mode != 'fixture-no-lf': response += b'\n'
                    elif not parts[-1].startswith(b'#'): response += b'\n'
                    # Split across ASCII delimiters, IEEE header, and payload.
                    for i in range(0, len(response), 41):
                        conn.sendall(response[i:i+41])
                        time.sleep(.001)
    except (BrokenPipeError, ConnectionResetError):
        pass
    except Exception as exc:
        errors.append(repr(exc))
    finally:
        listener.close()


def main():
    binary = Path(sys.argv[1]).resolve()
    for mode in ('fixture', 'fixture-no-lf', 'fixture-lines', 'fixture-dynamic', 'fixture-enable', 'fixture-single', 'fixture-source-change', 'fixture-initial-math', 'badidentity', 'badbatch', 'badsource', 'badlastsource', 'badblock', 'badtruncated', 'badpreamble', 'timeout'):
        listener = socket.socket()
        listener.bind(('127.0.0.1', 0))
        listener.listen(1)
        commands, errors = [], []
        thread = threading.Thread(target=serve, args=(listener, mode, commands, errors), daemon=True)
        thread.start()
        result = subprocess.run([str(binary), '127.0.0.1', str(listener.getsockname()[1]), mode], capture_output=True, text=True, timeout=25)
        thread.join(timeout=6)
        print(mode + ': ' + result.stdout.strip(), flush=True)
        if result.stderr: print(result.stderr.strip(), flush=True)
        assert result.returncode == 0, (mode, result.returncode)
        assert not errors, errors
        assert not any('SYST:PAR' in c or '*RST' in c or 'WAV:FRAM' in c for c in commands)
        if mode == 'badidentity': assert commands == ['*IDN?'], commands
        if mode == 'fixture-dynamic':
            assert commands.count(':CHAN1:PROB?') == 1, 'calibration test accidentally refreshed cached controls'
            assert ':STOP' not in commands and ':RUN' not in commands
        elif mode.startswith('fixture'):
            assert ':STOP' in commands and ':RUN' in commands
            if mode == 'fixture-single':
                assert not any(c.startswith(':WAV:SOUR CHAN') for c in commands), 'single channel was unnecessarily reselected'
            else:
                assert all(f':WAV:SOUR CHAN{c}' in commands for c in range(1, 5))
        if mode == 'fixture':
            starts=[i for i,c in enumerate(commands) if c == ':CHAN1:DISP?']+[len(commands)]
            switches=[sum(c.startswith(':WAV:SOUR CHAN') for c in commands[a:b]) for a,b in zip(starts,starts[1:])]
            assert switches == [3,3,3], ('expected three source selections per four-channel frame', switches)
    print('All sixteen real-socket driver scenarios passed.')
    if len(sys.argv) > 2:
        listener = socket.socket()
        listener.bind(('127.0.0.1', 0))
        listener.listen(1)
        commands, errors = [], []
        thread = threading.Thread(target=serve, args=(listener, 'fixture', commands, errors), daemon=True)
        thread.start()
        import os
        env = dict(os.environ, QT_QPA_PLATFORM='offscreen')
        image = str(Path('build/linux/rigol-four-channel-ui.png').resolve())
        result = subprocess.run([str(Path(sys.argv[2]).resolve()), '127.0.0.1', str(listener.getsockname()[1]), image], env=env, capture_output=True, text=True, timeout=20)
        thread.join(timeout=6)
        print(result.stdout.strip(), flush=True)
        if result.stderr: print(result.stderr.strip(), flush=True)
        assert result.returncode == 0, result.returncode
        assert not errors, errors
        assert ':STOP' in commands and ':RUN' in commands


if __name__ == '__main__':
    main()
