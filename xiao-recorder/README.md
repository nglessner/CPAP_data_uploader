# AirSense 11 Bluetooth recorder (XIAO ESP32-S3 Sense)

Records an AirSense 11's live data to a microSD card over Bluetooth, without
touching the machine's SD slot: flow and mask pressure at 25 Hz, twelve slower
channels, and the events the machine scores. It only reads. It never changes a
machine setting.

- It stays connected and starts recording when therapy starts.
- Wi-Fi is off while it records and comes back a minute after therapy ends.
- A power cut loses at most the last 10 seconds. If the card fails, up to five
  hours wait in memory while it keeps retrying the card.

Status: the AirSense 11 accepts one Bluetooth connection at a time, so this
cannot record alongside another recorder or a phone running myAir.

## Setup

You need a XIAO ESP32-S3 **Sense**, a FAT32 microSD card, PlatformIO, and an
existing pairing with the machine. This firmware cannot pair by itself. Pair
with cpap-relay and copy the two values from its `airsense11-pairing.json`.

```bash
cp include/secrets.h.example include/secrets.h    # then fill it in
pio run -t upload
```

If the port does not appear, hold **B** while plugging the board in.

After changing `secrets.h`, run `pio run -t clean` first. PlatformIO does not
notice that file and would upload the old settings.

Later updates can go over Wi-Fi, while no therapy is running:

```bash
AS11_OTA=<HTTP_TOKEN> pio run -e ota -t upload
```

## Changing Wi-Fi from a phone

Recording never needs Wi-Fi. To add a network, set `SETUP_PASSWORD` in
`secrets.h`, then:

- On a network it knows: open `http://as11-xiao.local/`, user `admin`, with the
  setup password.
- Anywhere else: about a minute after it finds no known network it opens its own,
  named `as11-xiao`. Join that with the setup password. If the page does not open
  by itself, go to `http://192.168.4.1/`. The page can take up to two minutes to
  answer. The recorder lets go of the AirSense until you leave that network, or for
  two minutes after you last used the page, so finish before starting therapy.

It keeps up to eight networks, across restarts and updates, and joins the
strongest one in range. It only sees 2.4 GHz networks that announce their name,
and cannot get past a sign-in page. For a phone hotspot, choose 2.4 GHz, save its
name and password here, then turn it on.

HTTP is not encrypted. On a shared network others could read the token, so use a
phone hotspot or your own travel router.

## Sending recordings to Sleep

Set `SLEEP_URL` and `SLEEP_TOKEN` in `secrets.h` and the recorder sends its card
files to a Sleep server by itself, once the AirSense has been connected with
therapy off for 15 minutes (`quiet` in `/status`). It asks the server how much of each
file it has and continues from there, so an upload that is cut short resumes, and
nothing is lost where the server is out of reach. A request without an answer is
tried again a few times; if that fails too, the next try is an hour later.

Wi-Fi is far too slow while the AirSense is connected, so the recorder lets go of
it to send. A night takes about two minutes. After four minutes at most it takes the
AirSense back, and sends the rest after another 15 minutes. Therapy that starts
meanwhile is recorded from when it reconnects.

The files also stay on the card. `push` in `/status` says how the last try went.

The server needs a certificate from a public authority. Nothing is sent
without one.

## Getting recordings by hand

```bash
python3 host/fetch.py DIR --token-file TOKEN_FILE
```

If it is slow, `POST /pause` first and `POST /resume` after: Wi-Fi is about a
hundred times faster without the AirSense connected.

This copies whatever is new into `DIR/raw` and builds `DIR/spool`, the layout
cpap-relay writes. Each minute file's modification time is the true time of its
last block, because the machine's own clock is often minutes off. Exit status
75 means the recorder was not reachable, which is normal during therapy. Status 1
needs attention: for example the card, which holds about 6 MB a night and is never
erased, is nearly full.

HTTP, all with `Authorization: Bearer <HTTP_TOKEN>`:

| Request | |
| --- | --- |
| `GET /`, `POST /wifi` | the phone page (setup password instead of the token) |
| `GET /status` | connection, therapy, card and memory state |
| `GET /files` | file names and sizes on the card |
| `GET /file?name=&from=` | a file's bytes from an offset |
| `POST /pause`, `POST /resume` | let go of the machine, or take it again; remembered across restarts |

The record format on the card is described in `src/store.h`.

## Tests

```bash
pio test -e native                            # framing, blocks and the dock
python3 -m unittest discover -s host          # the scripts in host/
```

`host/fake_as11.py` plays recorded minute files as a pretend AirSense 11 from a
Linux machine's Bluetooth. `pio run -e fake -t upload` builds the same firmware
paired with it.

## Rev B antenna dock (TCAN3413DR)

**All five links are bridged as built.** IO3 low keeps U3 asleep via
R17, R18 and Q2. JP2 (WAKE) connects IO3 to the gate. JP1 (TX)
connects IO6 to TXD. With IO3 high, listening without driving the
bus depends on firmware. Cutting JP1 optionally makes the board
physically receive-only. Cutting JP2 keeps U3 asleep. Standby RXD
can signal wake activity but cannot deliver frames.

Before plugging in the CAN lead on each board, check SEND_G to ground
at 10 kΩ unpowered. Check TP4 (STB) at least 2.6 V with IO3 low and
below 0.4 V with IO3 high. There is no link or TP4 readback. JP3 and
JP4 connect H and L. JP5 connects 120 Ω across them. Account for it when
sizing the bench termination.

| Target | Bench configuration | Behavior |
| --- | --- | --- |
| `dock` | CAN lead unplugged | IO3 low. No TWAI, no radio. |
| `dock_listen` | Verify STB before connecting an isolated dummy peer | IO3 high after disconnecting TWAI TX and driving IO6 high. Verify no dominant drive, including ACK, on a scope. |
| `dock_bench` | Approved, isolated 1 Mbit/s dummy bus only | Can automatically acknowledge and send fixed reads after qualification. Never use on the AirSense. |

The default PlatformIO target remains Bluetooth. Build and test without
hardware or an upload target.

```bash
pio run -e dock -e dock_listen -e dock_bench
python3 -B host/check_dock.py --all
pio test -e native
python3 -B -m unittest discover -s host
```

The ELF check compares linked symbols for each image. `test_dock` covers
the libraries: all seven request shapes, qualification, retries and the
power rules. `test_dock_sim` runs the dock's own sources, including the
card writer, against an invented AirSense, bus, card and Wi-Fi on virtual
time. It shows what the dock decides. Timing, races and electrical
isolation still need a scope and dummy peer. `SIM_CARD=<folder>
.pio/build/native/program` keeps the simulated card files.

- `src/dock/gate.cpp` installs listen-only TWAI with U3 asleep,
  disconnects peripheral TX from IO6 and verifies the high GPIO output
  before raising IO3. The S3 listen-only erratum can produce dominant
  error bits. On an unmodified board the GPIO route is the isolation
  during listening. Both awake builds monitor it and trip on a mismatch.
  They ignore standby RXD through a 100 µs settling delay. RX uses IO5
  and a 512-frame queue.
- Only `dock_bench` can switch to normal, after a valid AirSense frame or
  60 s of uninterrupted recessive idle on a previously verified fixture.
  Errors and stray edges while listening only start the wait again. It
  sleeps U3 again while changing modes. A normal controller can ACK
  before any request. No command can change these build choices.
- **Bus faults stop the dock until the next power-on:** bus-off, a held
  line, an own frame that failed or was not acknowledged, errors that
  reach the warning level, a controller fault, lost receive frames, a
  stalled task. **Protocol trouble does not:** a lost reply, an error
  reply or a quiet stream is asked for again, at once and then ever more
  slowly, up to once a minute.
- The dock reads `SerialNumber` with a fixed `Get`, because `GetVersion`
  does not carry it over CAN. It goes into the recording blocks, which the
  server needs, and nowhere else.
- `STAT` records on the card hold the dock's own state: why it stopped,
  reset cause, counters, supply. They are uploaded with the recordings.
  `host/card_report.py` shows them.
- **Fault reports are the one use of Wi-Fi outside standby.** A dock that
  stopped, a card that stays unusable for a minute and a supply that
  stayed low for a minute each send one status record under 1 KB at once.
  It goes to the same server as a small file of its own, numbered down
  from 9999. Nothing else is sent, and setup stays closed.
  - After a stop the CAN driver is off and U3 asleep before Wi-Fi starts.
  - No try within five minutes of power-up or a start of therapy, or
    without a minute of steady supply. A try lasts at most 30 s. There are
    three, 15 minutes apart. A supply dip, a CAN error or waiting messages
    end a try.
  - A reset in the middle of a try uses one up. After a brownout there are
    none.
  - Holding the button, or powering the dock away from an AirSense, is no
    fault. Trouble it survives waits for the next upload.
- IO4 is judged against the reading at boot and a floor for this board.
  Set `SUPPLY_FLOOR_MV` in `dock_secrets.h` from a measurement with Wi-Fi
  on. The default of 210 is a guess. A sag only turns Wi-Fi off.
- `lib/dock/dock_policy.h` holds the restart and radio rules. A trip
  lasts for this boot. Only a fresh whole-chip power-on indication is
  eligible for qualification. Holding SERVICE (IO44) for two seconds
  stops CAN for this boot. A button held at boot is ignored until
  released. The LED stays dark by itself. For ten seconds after a press it
  gives one short flash at a time when ready, or slow blinks to count: 2
  for a stopped dock, 3 for the card, 4 for Wi-Fi or uploads. Quick double
  flashes mean travel setup is available. A steady light means the setup
  page is open. Only a stop that could not be reported lights up by
  itself, from 12 to 20 hours after it, each day.
- Card CS is IO1. IO2 low powers the card. IO43 is the detect switch.
  Check polarity, rail timing and write recovery on the bench. The
  existing record format is reused, with no stored-night fetch.
- The protocol switches the single stream between standby power reports
  and therapy waveforms. Automatic Wi-Fi needs fresh Standby, all eight low-load
  readings and stable IO4 voltage. The proposed thresholds and 7 dBm
  transmit cap need measurement. Radio eligibility begins at 60 seconds
  and upload eligibility at 15 minutes. A start or uncertainty revokes
  permission, except for a fault report. Brief overlap is possible. Without a same-boot NTP fix,
  raw logs can lack a UTC anchor.

### Bench tools

Read `--help` first. Both need a free slcan adapter and an OK.

- `host/airsense_sim.py` stands in for an AirSense on a dummy bus, for
  soak tests and faults. It needs the adapter's stock firmware, which
  acknowledges everything: never put it on a bus with an AirSense.
- `host/can_night.py` measures lost replies and stalls over one night on
  a real AirSense. It sends requests all night.

### Wi-Fi setup on the isolated bench

Only `dock_bench` has a radio startup path. In the ignored
`include/dock_secrets.h`, define `SETUP_PASSWORD` as a unique, strong
8–63 byte string literal to enable the button. Without it setup stays
off. Optional `WIFI_SSID` and `WIFI_PASSWORD` supply an initial network.
`SLEEP_URL` and `SLEEP_TOKEN` are still build-time only.

**Normal startup** needs no button press. The active build records
automatically on the approved fixture. After 60 seconds of verified
low-load standby a short tap can open setup. A hold after peer activity
stops the dock for this boot. Setup cannot override a therapy start.

**Travel setup** is the one exception to waiting for standby reports.

1. Leave the machine lead disconnected for the whole setup. Power the
   dock alone from 24 V. Never combine tap power and USB.
2. After boot, hold SERVICE for two seconds. The radio stays off until
   that hold. The dock latches CAN off and runs a WPA2 access point
   only. A tap cancels it. Hold again to repeat setup.
3. When the LED stays on, join `as11-dock-setup` (or `<HOSTNAME>-setup`)
   using the setup password. Open `http://192.168.4.1/` on the phone.
4. Save a 2.4 GHz network. Power the dock off before changing the lead.
   Travel mode never joins a router or uploads. The next normal boot
   tries the newly saved credentials after the usual power checks.

There is no unplug sensor. A hold is a manual confirmation, never proof
that the peer is absent. Only a clean silent stop during initial discovery
or a single failed first probe after a quiet start can qualify. No received
frame or successful send is allowed. The first discovery frame can already
have gone out before the hold. Verify the no-ACK counters on the bench.
Saving, cancellation, a three-minute timeout or loss of radio permission
closes the page. A sag or writer failure disables travel for this boot.

**Five saved networks** fit in one NVS record. Re-saving a name updates
its password and moves it to the front. Forget an entry explicitly to free
a slot. Old single-network records remain readable. An optional compiled
network comes last unless a saved name matches it. The phone page never
returns passwords. Networks needing a web sign-in are unsupported.

The page cannot change CAN, the upload destination or firmware. No Bluetooth
pairing, OTA or serial command handler is included. Test shutdown timing
and CAN reception during a flash write on the fixture.

Unproven until a built board passes its bench checks: STB levels, CAN
isolation while listening, the no-ACK counters, radio shutdown time and
supply margin. No target here is meant for a real AirSense.
