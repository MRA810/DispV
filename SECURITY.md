# Security

Please report security problems privately, with **Report a vulnerability** on the
[Security tab](https://github.com/MRA810/DispV/security), not in a public issue.
Only the latest release gets fixes.

## What DispV protects

- Everything between two paired devices is encrypted and authenticated (X25519,
  XChaCha20-Poly1305). New devices must be confirmed with a 6-digit code on both screens.
- A device's private key is in `dispv.ini` (`~/.config/DispV` on Linux). Do not share that file.
  To get a new key, quit DispV and delete the `identity=` line, then pair your devices again.

## What it does not

- Device names and public keys are announced, unencrypted, on the local network.
- The encryption has not been independently audited. Use DispV on networks you trust, and do not
  open its ports to the internet.
