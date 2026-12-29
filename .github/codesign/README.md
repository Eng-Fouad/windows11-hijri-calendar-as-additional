# Code signing (Certum SimplySign, in the release workflow)

The release signs the program and the DLL, puts them into the MSIs, then signs
the MSIs. The key stays in Certum's cloud: a Windows runner logs in with
SimplySign Desktop and a one-time code, signs with signtool (SHA-256,
timestamped by time.certum.pl), checks every signature, and logs out.

The scripts are from [TIANLI0/codesign](https://github.com/TIANLI0/codesign)
(MIT, see `LICENSE` in this folder), kept here so no outside action sees the
secrets.

## GitHub environment `codesign` (allow `v*` tags only)

- Secret `CERTUM_EMAIL`: the SimplySign account's email.
- Secret `CERTUM_OTPAUTH`: the whole `otpauth://totp/...` line of the SimplySign
  token's activation QR code. Together with the email it can sign as you: never
  put it anywhere else. If it leaks, register the token again and replace it.
- Variable `CERTUM_THUMBPRINT`: the certificate's SHA-1 thumbprint, so no other
  certificate is used. A renewed certificate has a new one.
