# ssh-over-audio

Tunnelling SSH over non-TCP transport layers, with a focus on spread spectrum transmission

The current physical-test build uses OpenSSH `ProxyCommand` directly. On the
tested Mac-to-Windows room link it supports explicit asymmetric profiles. The
2026-08-15 placement uses 18 ms `fast` symbols from the MacBook loudspeakers to
Windows and 36 ms `room36` symbols from Windows to the Yeti. It has exchanged
banners and sustained binary KEX traffic with retransmission over physical
audio; stop-and-wait framing remains the throughput bottleneck.

- [Design goals](DESIGN_GOALS.md)
- [Acoustic link protocol and SSH ProxyCommand](PROTOCOL.md)
- [Test infrastructure and experiment log](TEST_INFRASTRUCTURE.md)
- [Reproducible acoustic experiments](experiments/README.md)
- [2026-08-15 MacBook/Windows physical calibration](experiments/2026-08-15-macbook-windows-calibration.md)
- [2026-08-18 built-in-speaker calibration](experiments/2026-08-18-macbook-speaker-calibration.md)
- [Deterministic channel simulator](SIMULATOR.md)
- [Windows build and audio setup](WINDOWS.md)
- [Linux and Chromebook audio setup](LINUX.md)
