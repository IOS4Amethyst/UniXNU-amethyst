#!/usr/bin/env python3
"""The user session file BootWatchdogPolicy.c writes for usermanagerd: compile the strings, then read the file as the daemon does."""
import pathlib, plistlib, re, subprocess, sys, tempfile

SOURCE = pathlib.Path(__file__).resolve().parent.parent / 'package/BootWatchdogPolicy.c'
# usermanagerd (24A446) copies these with CFDictionarySetValue and no NULL check when it loads an entry.
NEEDED = {'MKBUserSessionID': int, 'MKBUserSessionGroupID': int, 'MKBUserSessionLibinfoHomeDir': str, 'MKBUserSessionShortName': str}

text = SOURCE.read_text()
head = re.search(r'#define SKIP_PLIST_HEAD.*?\n#define SKIP_PLIST_TAIL[^\n]*\n', text, re.S)[0]
body = re.search(r'static const char user_session_body\[\]=.*?;\n', text, re.S)[0]
with tempfile.TemporaryDirectory() as d:
    d = pathlib.Path(d)
    (d / 't.c').write_text('#include <stdio.h>\n' + head + body + 'int main(void){fputs(user_session_body,stdout);return 0;}\n')
    subprocess.run(['cc', '-Wall', '-Werror', '-o', d / 't', d / 't.c'], check=True)
    outer = plistlib.loads(subprocess.run([d / 't'], check=True, capture_output=True).stdout)
assert outer['DEVICECONFIG'] == 0, 'must not say shared iPad'
assert outer['BOOTEDUSER'] == 501
entries = plistlib.loads(outer['BLOB'])
assert isinstance(entries, list) and len(entries) == outer['NUMENT'] == 1
entry = entries[0]
for key, kind in NEEDED.items():
    assert type(entry[key]) is kind, key
assert entry['MKBUserSessionID'] == 501 and entry['MKBUserSessionisPrimary'] is True and entry['MKBUserSessionForeground'] is True
assert not [k for k in entry if 'Volume' in k], 'no volume: the daemon must have nothing to unmount or delete'
assert re.search(r'#define USER_SESSION_UID 501\n', text)
order = [text.index(s) for s in ('if(native_aks_keybag_enabled()<=0)return;', 'commpage_update_multiuser_config(USER_SESSION_UID);', 'USER_SESSION_FILE,user_session_body,0,0)')]
assert order == sorted(order), 'passcode mode is checked first'
print('user session file: ok')
