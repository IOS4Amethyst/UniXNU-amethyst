#!/usr/bin/env python3
"""The user session file BootWatchdogPolicy.c writes for usermanagerd: compile the strings, then read the file as the daemon does."""
import pathlib, plistlib, re, subprocess, sys, tempfile

SOURCE = pathlib.Path(__file__).resolve().parent.parent / 'package/BootWatchdogPolicy.c'
# usermanagerd (24A446) copies these with CFDictionarySetValue and no NULL check when it loads an entry.
NEEDED = {'MKBUserSessionID': int, 'MKBUserSessionGroupID': int, 'MKBUserSessionLibinfoHomeDir': str, 'MKBUserSessionShortName': str}

text = SOURCE.read_text()
head = re.search(r'#define SKIP_PLIST_HEAD.*?\n#define SKIP_PLIST_TAIL[^\n]*\n', text, re.S)[0]
body = re.search(r'static const char user_session_body\[\]=.*?;\n', text, re.S)[0] + re.search(r'static const char user_persona_body\[\]=.*?;\n', text, re.S)[0]
with tempfile.TemporaryDirectory() as d:
    d = pathlib.Path(d)
    (d / 't.c').write_text('#include <stdio.h>\n' + head + body + 'int main(int c,char**v){(void)v;fputs(c>1?user_persona_body:user_session_body,stdout);return 0;}\n')
    subprocess.run(['cc', '-Wall', '-Werror', '-o', d / 't', d / 't.c'], check=True)
    outer = plistlib.loads(subprocess.run([d / 't'], check=True, capture_output=True).stdout)
    persona = plistlib.loads(subprocess.run([d / 't', 'persona'], check=True, capture_output=True).stdout)
# +[UMDPersonaManifestEmbedded manifestFromData:]: version 1, a generation, and a dictionary of users that may be empty. Anything else: it aborts.
assert persona == {'UsePersonaManifestVersion': 1, 'UsePersonaGenerationID': 1, 'UserPersonaDictionary': {}}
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
order = [text.index(s) for s in ('if(native_aks_keybag_enabled()<=0)return;', 'commpage_update_multiuser_config(USER_SESSION_UID);', 'USER_SESSION_FILE,user_session_body,0,0)',
                                'USER_PERSONA_FILE,user_persona_body,0,0)', 'if(!error)amethyst_user_sessions=1;')]
assert order == sorted(order), 'passcode mode is checked first'

# The storage answer (native-d94-user-sessions.patch): "no" only for the daemon ("usermanagerd -t 15"), not for its boot tasks or other programs.
patch = (SOURCE.parent.parent / 'patches/xnu/native-d94-user-sessions.patch').read_text()
added = '\n'.join(l[1:] for l in patch.splitlines() if l.startswith('+') and not l.startswith('+++'))
wants = re.search(r'bool\namethyst_wants_sessions\(struct proc \*p\)\n\{.*?\n\}\n', added, re.S)[0]
clear = re.search(r'uint64_t status = osvariant_status;.*?\n\t\t\}\n', added, re.S)[0]
with tempfile.TemporaryDirectory() as d:
    d = pathlib.Path(d)
    (d / 't.c').write_text('''#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define OS_VARIANT_S_YES 3
struct proc {int p_argc; char p_comm[17];};
static volatile uint32_t amethyst_user_sessions;
''' + wants + 'static uint64_t answer(uint64_t osvariant_status){' + clear + '''return status;}
int main(void){
 struct proc daemon={3,"usermanagerd"},init={2,"usermanagerd"},other={3,"keybagd"},longer={3,"usermanagerd2"};
 assert(!amethyst_wants_sessions(&daemon));
 amethyst_user_sessions=1;
 assert(amethyst_wants_sessions(&daemon) && !amethyst_wants_sessions(&init) && !amethyst_wants_sessions(&other) && !amethyst_wants_sessions(&longer) && !amethyst_wants_sessions(0));
 assert(answer(0)==0 && answer(2ull<<14)==2ull<<14 && answer(~0ull)==~(1ull<<14));
 return 0;
}
''')
    subprocess.run(['cc', '-Wall', '-Werror', '-o', d / 't', d / 't.c'], check=True)
    subprocess.run([d / 't'], check=True)
print('user session file: ok')
