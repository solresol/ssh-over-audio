# Windows build and audio setup

The tested Windows build uses the native MSYS2 UCRT64 compiler and PortAudio:

```sh
pacman -S --needed make mingw-w64-ucrt-x86_64-gcc \
  mingw-w64-ucrt-x86_64-pkgconf mingw-w64-ucrt-x86_64-portaudio
export PATH=/ucrt64/bin:/usr/bin:$PATH
make clean all
make test
```

For a directly runnable directory, place these UCRT64 runtime libraries beside
`audiomodem.exe`:

```sh
cp /ucrt64/bin/libportaudio.dll /ucrt64/bin/libstdc++-6.dll \
  /ucrt64/bin/libgcc_s_seh-1.dll /ucrt64/bin/libwinpthread-1.dll .
```

`list-devices` prints both the PortAudio host API and the device name. Windows
often exposes the same physical interface through MME, DirectSound, WASAPI,
and WDM-KS. Select a particular host API with `API/device substring`; do not
assume that the first same-named endpoint can be opened by an SSH session.

On the tested MSI machine, the usable duplex route is:

```sh
./audiomodem.exe bridge-listen \
  --input 'Windows WDM-KS/Microphone (ATR2x-USB)' \
  --output 'Windows WDM-KS/Speakers (ATR2x-USB)' \
  --target 127.0.0.1:22
```

Windows proxy mode forces stdin and stdout to binary mode before handing them
to the acoustic transport, preventing newline and control-character
translation from corrupting the OpenSSH byte stream.
