#!/usr/bin/env python3
"""What the iPhone's launcher chooses reaches the port as environment variables, set after the app was loaded.
A global that reads one of them while the app loads never sees it (0.23: smooth motion was always off on the phone).
Usage: python3 tests/launcher_env.py"""
import pathlib, re, sys
src = pathlib.Path(__file__).resolve().parent.parent / 'src'
late = set(re.findall(r'setenv\("(\w+)"', (src / 'host/ios_app.mm').read_text()))
late |= {n[9:].lower() for n in late if n.startswith('MAFIA2RE_')}  # SettingInt("fps_limit")
bad = [f'{f}:{n}: {l.strip()}' for f in sorted(src.rglob('*')) if f.suffix in ('.cpp', '.mm', '.c', '.h')
       for n, l in enumerate(f.read_text(errors='replace').splitlines(), 1)
       if re.match(r'\w', l) and '=' in l.split('getenv')[0].split('Setting')[0] and late & set(re.findall(r'(?:getenv|Setting\w*)\("(\w+)"', l))]
print('\n'.join(bad) or f'launcher_env: ok, {len(late)} names')
sys.exit(bool(bad))
