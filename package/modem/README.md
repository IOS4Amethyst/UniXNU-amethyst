# The modem on amethyst (SM7635)

How the modem starts, how data gets through, how to add something on top, and what must stay read only.
State: 2026-12-31. iOS 27.0.1 (24A446), D94 kernel.

| Part | State |
| --- | --- |
| Modem starts, IPC router, file services | works on the phone |
| SIM card, LTE registration, signal strength | works on the phone |
| Data path (IPA) and a data session from the kernel | works on the phone: DNS and ping over LTE, about 30 ms |
| Data for iOS and its apps (`en8`) | written and tested on the PC, **not yet run on the phone** |
| CommCenter bridge (`bridge/`) | written and tested on the PC, **not yet run on the phone**; honest only: no activation, no eSIM |
| Signal bars, SMS, calls, VoLTE, 5G, IPv6 | not there |

Everything is off unless its switch is set.

## 1. What must stay read only

`modemst1`, `modemst2`, `fsg` and `fsc` hold the IMEI and the radio calibration. Bad data there breaks the signal **in Android too**.

- The modem gets a copy in RAM (`ModemEfs`). It is read twice and compared. Without a complete copy the modem is not started.
- The modem's file service (`ModemRmtfs`) answers from that copy. It holds no storage handle, so the modem's writes stay in RAM and are
  gone after a restart.
- The storage driver refuses every write to these four partitions and to `persist`. The `guard=` value counts refused writes in its upper
  part.
- `package/modem` may use four storage functions, all of them reads: `native_ufs_nv_find`, `native_ufs_nv_read`, `native_ufs_part_find`,
  `native_ufs_part_read`. `scripts/check-amethyst-modem-host.py` stops on any other one in `package/modem/*.*`; it does not look into
  `cell/` and `ipa/`, which have no storage calls at all. Keep it so.
- Firmware is read from the phone's own `modem_a` partition (else `modem_b`), also read only. Nothing from it belongs in git.

Before the first start on your phone, copy the four partitions and `persist` to a private place. After every test, compare them.
Android changes `modemst1` and `modemst2` itself, and recovery changes a few bytes of `persist`, so take a new reference after either.

Do not add: a write to the card or to a stored modem profile, an answer to a SIM PIN, a log line with an identity (IMEI, IMSI, ICCID,
number, application id) or an address.

## 2. Switches

All are u32 values in the device tree's `/chosen`. Set them with `scripts/adt-chosen-u32.py in.adt out.adt name=value ...`.

| Switch | Meaning |
| --- | --- |
| `amethyst-modem=N` | start steps 1 to N, then stop. 14 = everything |
| `amethyst-wifi-window=1` | needed too: moves Wi-Fi's memory out of the modem's |
| `amethyst-modem-loadstate=1` | sends the power controller's "load_state" message for the modem; every start so far had it |
| `amethyst-modem-radio=1` | **transmits.** Turns the radio on once the modem is stable |
| `amethyst-cell=1` | asks for SIM, registration and signal, row `[cell]` |
| `amethyst-ipa=N` | data path steps 1 to N. 9 = everything |
| `amethyst-data=1` | one short test session (8 DNS questions, 8 pings), row `[data]` |
| `amethyst-cellnet=N` | instead of `amethyst-data`: data for iOS, at most N MB per boot, row `[net]` |
| `amethyst-baseband=1` | the CommCenter bridge: publishes Apple's baseband classes (`bridge/`), row `[bb]` |

Data for iOS needs `amethyst-modem=14 amethyst-wifi-window=1 amethyst-modem-loadstate=1 amethyst-modem-radio=1 amethyst-ipa=9
amethyst-cellnet=N`.

On a new phone, go up in this order and look at the log after each: modem 4 (nothing secure yet), 8 (firmware loaded, not started),
14 (running, radio off), `cell`, `ipa` 1 to 9, then the radio, then data.

## 3. How it starts

`amethyst_modem_start()` is called once, after the Wi-Fi processor's start (`package/touch/AmethystTouchSnapshot.cpp`). It has its own
thread. The steps are `enum ModemStage` in `ModemCore.h`; `[modem] st=` shows the last one, negative = the one that failed.

| Step | What happens |
| --- | --- |
| 1 | checks for memory conflicts |
| 2 | `image/modem.mdt` read from the firmware partition and checked |
| 3 | the RAM copy of the four partitions |
| 4 | shared memory items for the modem and the IPA |
| 5 | the file service's buffer shared with the modem (secure call) |
| 6 | power rails |
| 7, 8 | firmware metadata, then the firmware itself |
| 9, 10 | secure start; the modem reports ready (about 1.2 s) |
| 11, 12 | GLINK, then the IPC router (QRTR) |
| 13 | the modem's first file request answered |
| 14 | 40 s without a crash: stable |

The radio stays in low power until step 14, and also after it without `amethyst-modem-radio=1`.

## 4. How data gets through

```
app -> iOS network stack -> en8 (AmethystCellNet) -> IPA (AmethystIpa) -> modem -> LTE
                            session set up by CellData over QMI
```

**The IPA** is the hardware between memory and modem. Its steps are in `ipa/AmethystIpa.h`: look, clock, firmware (`ipa_fws` from the
firmware partition), SMMU, rings, command channel, tables, handshake with the modem, data channels. It searches for its free SMMU
stream slot under `SmmuTableLock`, as **every** driver must: without it two drivers can take the same slot, and touch or sound dies.

**The session** (`cell/CellData.c`) sends these QMI messages, in this order. `cell_data_allowed()` is the complete list.

| Service | Message | For |
| --- | --- | --- |
| UIM (11) | 0x2f | card state |
| UIM (11) | 0x38 | activates the card, only if the modem left it at "detected"; that happens on some boots |
| NAS (3) | 0x24 | waits until registered at home with packet service |
| DPM (0x2f) | 0x20 | opens the data port |
| WDA (0x1a) | 0x20 | data format of the running modem |
| WDS (1) | 0xa2, 0xaf, 0x4d | mux 1, first SIM, IPv4 |
| WDS (1) | 0x20, 0x2d | connects, then reads address, DNS and MTU |
| WDS (1) | 0x21 | hangs up |

It uses the first SIM slot. The access points are `kApn` in `CellData.c`, tried in order: **change them for your carrier.**

**`en8`** (`cell/CellNet.c`, `cell/AmethystCellNet.cpp`) looks like a wired Ethernet port to iOS. iOS gives a new port DHCP by itself
once its setting `ConfigureNewInterfaces` is on (normally only on a first boot; `BootWatchdogPolicy.c` writes the setting before iOS starts). So
the driver answers DHCP and ARP with the session's real address and DNS servers and passes the rest on as bare IPv4. No CommCenter is
involved, so there are no signal bars.

- Connects after 20 s without Wi-Fi. Hangs up when Wi-Fi is back or the limit is reached.
- After a failure it waits 30, 60, 120, 240, then 480 s. If the card wants a PIN it stops for this boot.
- Marked expensive and constrained, so iOS treats it as Low Data Mode.
- iOS stores an "Ethernet" network service on the data partition. That is normal and harmless.

## 5. Adding something on top (for example a CommCenter bridge)

**Messages: `AmethystModem.h`.**

1. Fill an `AmethystModemClient` with your callbacks and call `amethyst_modem_register()`. It returns your first local port; you have 64.
   Any time is fine: a late client is told about the link and all known services at once.
2. `service` tells you node and port of each QMI service.
3. Send with `amethyst_modem_send(your port, node, port, body, length)`. Answers come to `data`.
4. `amethyst_modem_publish()` announces a service of your own.

Rules:

- Callbacks run on the modem's thread with its lock held. Copy and return. Don't sleep, and don't take a lock you hold around a send.
- There are 4 client places (`AMETHYST_MODEM_CLIENTS`), and SIM questions, session and IPA use one each. **One is free.**
- A client can't turn the radio on: DMS 0x2e for anything but low power returns -1. Only the driver's own switch does that.
- When the link goes down, all services are gone. The modem does not come back in the same boot.

**Packets: `ipa/AmethystIpa.h`.**

- `amethyst_ipa_send(mux, ip, bytes)`: bare IPv4 or IPv6, at most 1500 bytes. -16 means all eight slots are in use: wait 1 ms and try again.
- `amethyst_ipa_receiver()`: there is only **one** receiver for all sessions. It gets the mux number, so a second user needs a small
  splitter in front.
- Mux 1 belongs to `CellData`. 2 to 4 are free, for example for the IMS session VoLTE needs. Bind yours with WDS 0xa2 on endpoint type 4,
  interface 1. Only mux 1 has been used on the phone.
- Don't run `amethyst-cellnet` or `amethyst-data` beside a bridge that manages the same SIM's data session itself.

This driver offers transport only. It has nothing that answers Apple's activation or baseband checks, and none is planned here.

## 5b. The CommCenter bridge (`bridge/`)

`/chosen amethyst-baseband = 1` (u32). It needs `amethyst-modem=14` and `amethyst-wifi-window=1` and nothing else; without the switch
nothing is registered and no thread starts. It takes the free client place (the 4th) and its 64 ports.

What it does, as `AmethystBaseband.cpp`'s header says: it publishes Apple's PCIe baseband classes (`AppleBaseband`,
`AppleBasebandPCIControl`, `AppleBasebandPCIInterface` for the 18 channels of `libPCITransport`'s table, the PDP manager and
`AppleIPAppender`) as IOKit services, and answers the user-client methods on them: the QMUX channels 4 and 5 carry QMI to the modem
through the same client, the CTL service is answered here (GetClientId, ReleaseClientId, Sync, GetVersionInfo), pbl and sahara run
the two loader stages, and once a WDS client is handed out the bridge sets the data port up itself (DPM Open Port, then WDA Set
Data Format).

What it deliberately does not have, and says so in the headers: the baseband activation indication, the SAHARA registers that read as
"unfused", VINYL (the eSIM service), and any change to CommCenter. A loaded CommCenter will stop at its firmware or activation
check; `[bb]` and the `AMETHYST bb:` lines show how far it got. Apple's private QMI services (AUDIO to SFT) answer
QMI_ERR_NOT_SUPPORTED, which is what this modem would answer anyway.

Ports in every result from `bb_qmux.h` are `port_base + slot`: the bridge's base is what `amethyst_modem_register()` returned.
The QMUX framing is Apple's (libqmi's QRTR backend does the same): a 6-byte header, then the QMI SDU; the CTL header differs (8-bit
transaction, 16-bit id). `bb_data.h` holds the data port sequence and the endpoint fix; `bb_pdp.h` only watches WDS (mux, family,
active, settings) and never answers; `bb_control.h` is the PCIControl user client's calls; `bb_sahara.h` the loader state machine;
`bb_channels.h` the channel table and the method vectors.

The host checks are `scripts/check-amethyst-bridge-host.py` (the portable headers, `tests/bridge_host.c`) and
`scripts/check-amethyst-bridge-flow-host.py` (the kernel side against a stand-in for the modem driver and the kernel,
`tests/bridge_flow.cpp`).

## 6. Reading the log

| Row | Good |
| --- | --- |
| `[modem]` | `st=14 err=0`, `dms=1` radio off or `dms=0` on, `guard=5` (nothing refused) |
| `[cell]` | `sim=30701/30701` both cards ready, `101` = detected only; `reg=1` registered, `rat=8` LTE, `lte=` signal in dBm |
| `[ipa]` | `st=9 err=0`; `rx=` packets / damaged / empty |
| `[ipa bad]` | headers of the first six damaged frames |
| `[data]` | `st=2 dns=8/8 ping=8/8` for the test. Negative states: -2 PIN, -3 link, -4 silent, -5 refused, -6 no network, -7 card, -8 dropped, -9 settings |
| `[net]` | `link=1 if=2`, `dhcp=asked/granted/refused` with granted above 0, `out` and `in` rising, `kb` = used so far; `up` sessions, `fail` failures |
| `[bb]` | `on=1 st=1`, `pub=22` (all services published), `svcs` 5 or more, `sa=` sahara state, `port=` 1 to 3 the data port setup's stage; negative `st`: -1 no memory, -2 class registration refused, -3 no resource service, -4 no modem in time |

The `[cell]` rows ask ten times and then stop. No row holds an address or an identity; other parts of a boot log do (network names),
so don't publish whole logs.

## 7. Tests on the PC

```sh
python3 -P scripts/check-amethyst-modem-host.py PATH/TO/patched/drivers/ShengUfs
python3 -P scripts/check-amethyst-cell-host.py
python3 -P scripts/check-amethyst-ipa-host.py
python3 -P scripts/check-amethyst-bridge-host.py
python3 -P scripts/check-amethyst-bridge-flow-host.py
```

The decisions are in plain C files without kernel calls (`ModemCore`, `CellData`, `CellNet`, `IpaCore`), so they run on the PC. Each suite
also breaks the code on purpose and checks that a test notices. Add a case there first, then build a kernel.

`scripts/build-gop-legacy-display-27.py` compiles the files into the kernel. A new file has to be added there.

## 8. Known gaps

- A few packets are lost: 4 of 16 in the first test, 1 of 16 in the second. The first ping was lost both times. The cause is not known.
- About one empty 4-byte frame arrives per ping. They are counted and dropped; their origin is not known.
- No data while roaming: it connects only when the modem says the network is the home one. `[data] reg=10` = roaming, `11` = the modem
  didn't say. This check is newer than the last phone test. It is made before connecting, not again during a session.
- IPv4 only, first SIM slot only.
- No 5G signal was reported in the tests; only LTE has been used.
- The modem never sleeps on purpose; power use with the radio on has not been measured.
- No restart after a modem crash. Restart the phone.

## 9. Licences

Our files are BSD-2-Clause-Patent. Where the ported parts come from is in `ipa/upstream/ORIGIN.md` and at the top of each file. Some
files under `ipa/upstream/` are MIT or plain BSD-2-Clause; keep their headers. Linux was read for register facts only: don't paste GPL
code in here.
