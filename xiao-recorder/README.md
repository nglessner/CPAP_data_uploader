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
pio test -e native                            # framing and block assembly
python3 -m unittest discover -s host          # fetch.py
```

`host/fake_as11.py` plays recorded minute files as a pretend AirSense 11 from a
Linux machine's Bluetooth. `pio run -e fake -t upload` builds the same firmware
paired with it.
