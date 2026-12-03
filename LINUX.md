# Linux and Chromebook setup

The modem builds natively on Debian with PortAudio. A ChromeOS Linux
development environment exposes the Chromebook microphone and speakers to the
container as a virtual sound card. ChromeOS microphone access must be enabled
in the Linux development environment settings.

## Packages and build

```sh
sudo apt-get install portaudio19-dev alsa-utils pkg-config
make
./audiomodem self-test
```

Crostini SSH sessions may not inherit the desktop PipeWire environment. Set
the runtime directory explicitly before enumerating or opening audio:

```sh
export XDG_RUNTIME_DIR=/run/user/$(id -u)
wpctl status
./audiomodem list-devices
```

On the tested Debian 12 Chromebook, PortAudio reported `pipewire` and
`default` as 44.1 kHz duplex devices. Select `--input pipewire --output
pipewire` explicitly for repeatable remote tests.

## Listener

Create or print the stable rendezvous identity:

```sh
./audiomodem identity
```

Then attach the acoustic listener to the local SSH server. The tested physical
path validated 40-byte `room36` frames in both directions:

```sh
XDG_RUNTIME_DIR=/run/user/$(id -u) \
  ./audiomodem bridge-listen \
    --target 127.0.0.1:22 \
    --profile room36 \
    --tx-chunk-bytes 40 \
    --input pipewire \
    --output pipewire
```

The listener's SSH server must allow enough time for acoustic key exchange and
authentication. OpenSSH's ordinary login grace period is too short for the
current stop-and-wait modem. Use a deliberately long `LoginGraceTime`, or zero
for a loopback-only physical experiment. Keep password and root login disabled.

## Mac initiator example

Use a short, stable initiator identity so the bootstrap `HELLO` remains short.
This example uses the measured Wonderboom/Yeti route and the Chromebook's
40-byte physical boundary. Replace `CHROMEBOOK_ID` with the listener identity
and `ssh-user@chromebook-audio` with the SSH user and host label you use.

```sh
ssh \
  -o 'ProxyCommand=/absolute/path/audiomodem proxy-connect --identity mac-test --peer CHROMEBOOK_ID --tx-profile room36 --rx-profile room36 --tx-chunk-bytes 40 --input "Yeti Stereo Microphone" --output "WONDERBOOM 2"' \
  ssh-user@chromebook-audio
```

SSH host authentication and user authentication remain ordinary OpenSSH
operations above the acoustic transport. Do not weaken host-key checking merely
because the lower link is audio.
