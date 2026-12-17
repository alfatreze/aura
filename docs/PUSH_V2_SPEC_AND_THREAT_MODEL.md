# Aura Push Protocol v2 — Wire Specification & Threat Model

See [Secure Air Sync v1](SECURE_AIR_SYNC.md) for the encrypted receiver on port 5002. The six-digit Push v2 code applies only to the transfer flow described here.

> **Status:** Shipped in `aura` (`v0.1` + `v0.2` hardening) and `aura-lens` (`aura-lens-ops` + CLI + Desktop UI). Replaces and permanently retires Push v1.

---

## 1. Security Invariants

1. **Off by default:** `AuraLensPushServer` never binds TCP/UDP sockets on boot. Sockets only open when the user explicitly opens the **Receive** sheet on the 3DS, and tear down immediately when the sheet closes (`AuraLensPushServer::Stop()`).
2. **Paired authentication:** Opening the Receive sheet requires `sslc` hardware CSPRNG (`sslcInit` + `sslcGenerateRandomData`; fails closed if unavailable) to generate a fresh **6-digit numeric pairing code** shown only on the 3DS screen. The pairing code is **never** broadcast in UDP discovery replies.
3. **Human-in-the-loop Tap-to-Accept & Separate CIA Confirm:** Even with a valid `HMAC-SHA256`, the 3DS pauses at `AwaitingApproval`, displays the sanitized filename, parsed `Title ID` (if `.cia`), and exact byte size, and waits for the user to tap **Accept** (sending `ACCEPT:<64-hex HMAC>\n`) or **Reject** (`ERR:Declined by user\n`). Completed `.cia` payloads are NOT auto-installed — they enter a separate **Confirm CIA Install** modal displaying the inspected TMD Title ID, version, effective origin (for QR), SHA-256, and keep/delete toggle.
4. **Receiver-owned destructive actions:** Only the 3DS **Receive** and **Confirm CIA Install** toggles decide whether a `.cia` is deleted after a successful AM commit. The Mac sender cannot trigger remote deletion or auto-install.
5. **Non-destructive SD I/O:** Payloads stream into exclusively created `<dest>.part` files (`O_CREAT | O_EXCL | O_WRONLY`), emit `VERIFYING\n` heartbeats during closed-file `SHA-256` rehash, verify exact length + `SHA-256` digest, refuse to overwrite existing destinations (`SafeCommitPartFile` with `ENOENT` vs I/O error separation), check `FSUSER_GetArchiveResource` headroom (`+16 MiB` receive / `+32 MiB` CIA install, fail-closed on telemetry error), and enforce the FAT32 maximum `4 GiB − 1` (`0xFFFFFFFF` bytes).

---

## 2. Transport & Discovery

| Channel | Port | Protocol | Lifecycle |
| --- | --- | --- | --- |
| LAN Discovery | UDP `5001` (`kPushUdpDiscoveryPort`) | Stateless probe/reply | Bound only while Receive sheet is open |
| File Push | TCP `5000` (`kPushTcpPort`) | Authenticated framed stream | Single client at a time (`listen(fd, 1)`), non-blocking |

### UDP Discovery Frame (`5001`)
- **Client Probe (exact ASCII bytes):** `AURA_DISCOVER_V2` (`16` bytes)
- **3DS Reply (pipe-delimited ASCII):**
  ```text
  AURA2|<local_ip>|<tcp_port>|<hardware_model_label>
  ```
  Example: `AURA2|192.168.1.42|5000|New 3DS`
  - **Privacy:** Never exposes the 6-digit pairing code or SD file listings.

---

## 3. TCP Push v2 Binary Frame (`5000`)

### Step 1 — 96-Byte Fixed Header (`kPushV2HeaderSize = 96`, Big-Endian)

| Offset | Size | Field | Description / Constraint |
| --- | --- | --- | --- |
| `0x00` | 4 B | `magic` | Exact ASCII `"AURA"` |
| `0x04` | 1 B | `version` | Must equal `2` (`kPushProtocolVersion`) |
| `0x05` | 1 B | `kind` | `1` = `.cia`, `2` = `.nds`, `3` = `.json` theme, `4` = `.bmp` cover, `5` = effect `.json`, `6` = effect sprite (`.png`/`.bmp`) |
| `0x06` | 2 B | `nameLen` | Big-endian `u16`, `1 <= nameLen <= 128` |
| `0x08` | 8 B | `payloadSize` | Big-endian `u64`, `1 <= payloadSize <= 0xFFFFFFFF` (`4 GiB − 1`) |
| `0x10` | 8 B | `titleId` | Big-endian `u64` (`0` if non-CIA or unspecified; extracted from CIA TMD by sender) |
| `0x18` | 8 B | `nonce` | Random 8-byte per-transfer nonce |
| `0x20` | 32 B | `payloadSha256` | Raw `SHA-256` digest of the payload bytes |
| `0x40` | 32 B | `headerHmac` | `HMAC-SHA256(key = UTF8(pairingCode_6digits), msg = header[0x00..0x3F] || safeFilename)` |

### Step 2 — Sanitized Filename (`nameLen` bytes, `1..128`)
Both sender (`validate_push_filename`) and receiver (`SanitizePushFilename`) reject:
- Empty names, `> 128` bytes, leading `.`, trailing `.` or space, any `..` substring.
- Non-printable ASCII (`< 32` or `>= 127`) and `/ \ : * ? " < > |`.
- FAT/Windows reserved stems (`CON`, `PRN`, `AUX`, `NUL`, `COM1`–`COM9`, `LPT1`–`LPT9`).

Destination routing (`ResolvePushDestination`):
- `Cia` → `sdmc:/cias/<safeName>`
- `NdsRom` → `sdmc:/roms/nds/<safeName>`
- `ThemeJson` → `sdmc:/_aura/themes/<stem>/theme.json`
- `CoverBmp` → `sdmc:/_aura/covers/nds/<safeName>`
- `EffectSprite` / `EffectJson` → staged per generation in `sdmc:/_aura/effects/.staging/<effectId>/g<N>/`, validated with `SHA-256` sprite manifests and `<=64×64` image header bounds, then atomically swapped into `sdmc:/_aura/effects/<effectId>/` when `EffectJson` commits (`CommitStagedEffectBundleGen`).

### Step 3 — Handshake, Streaming & Commit
1. Sender transmits `header (96 B) || safeFilename (nameLen B)`.
2. Receiver validates version (`== 2`), filename syntax, constant-time `headerHmac` check, non-existence of destination path (`ENOENT` vs I/O error), and `FSUSER_GetArchiveResource` SD free space (`payloadSize + 16 MiB`, fail-closed on query error).
   - On failure, receiver closes socket with `ERR:<reason>\n`.
3. Receiver pauses at `AwaitingApproval` without creating `.part` yet.
4. User taps **Accept** on the 3DS Receive sheet → receiver exclusively creates `<dest>.part` (`O_CREAT | O_EXCL | O_WRONLY`) and sends `ACCEPT:<64-hex HMAC-SHA256(key=pairingCode, msg="AURA_ACCEPT_V2" || nonce[8] || payloadSha256[32])>\n`.
   - If user taps **Decline** (or closes Receive sheet) → receiver unlinks only a `.part` file it created and sends `ERR:Declined by user\n`.
5. Sender verifies the `ACCEPT:` MAC, then streams exact `payloadSize` bytes; receiver updates running `SHA-256` on every chunk.
6. At `bytesWritten == payloadSize`, receiver syncs & closes `.part`, periodically sends `VERIFYING\n` while recomputing closed-file `SHA-256`, verifies constant-time `SHA-256 == payloadSha256`, atomically commits via `SafeCommitPartFile` (or `CommitStagedEffectBundleGen` for FX), unlinks owned `.part` on error, and sends `OK:<64-hex HMAC-SHA256(key=pairingCode, msg="AURA_ACK_V2" || nonce[8] || diskSha256[32])>\n` (or `ERR:<reason>\n`).
7. If `kind == Cia`, Aura opens a separate **Confirm CIA Install** modal (never auto-installing). Upon explicit user confirmation, `CiaInstallWorker` stream-hashes the `.cia` during `AM_StartCiaInstall`/`FSFILE_Write` (battery-gated, sleep-locked, worker core, persistent v2 tx ledger) and cancels before commit on any mismatch.

---

## 4. QR + HTTPS Download Hardening

- Only `https://` URLs with an explicit 64-hex `SHA-256` pin are accepted (`ParseQrPayload`). Unpinned `http://` or `https://` URLs are rejected.
- `libcurl` verifies TLS certificates against bundled `romfs:/cacert.pem` (`CURLOPT_SSL_VERIFYPEER = 1`, `CURLOPT_SSL_VERIFYHOST = 2`).
- User must explicitly confirm the scanned URL, filename, and hash prefix before any network I/O begins.
- Downloads stream via `.part`, enforce `<= 0xFFFFFFFF` bytes, check `SHA-256`, and refuse silent overwrites.

---

## 5. Threat Model Summary

| Threat | Vector | Push v2 / QR Mitigation |
| --- | --- | --- |
| Rogue LAN sender pushes malicious CIA | Background TCP connect on public Wi-Fi | Receiver socket is OFF unless Receive sheet is open; 6-digit HMAC-SHA256 blocks unauthenticated headers; Tap-to-Accept requires physical 3DS confirmation. |
| Header / Title ID spoofing | Attacker alters destination kind, size, or Title ID | All 64 prefix bytes (including `kind`, `payloadSize`, `titleId`, `nonce`, `payloadSha256`) and `safeName` are covered by `HMAC-SHA256` and verified constant-time. |
| MITM tampering during payload stream | On-path LAN or TLS interception | `SHA-256` pinned inside HMAC-signed Push v2 header (verified chunk-by-chunk before commit); QR uses strict TLS CA verification + QR SHA-256 pin. |
| Path traversal / FAT corruption | `../../boot.firm`, `CON.cia`, `._*`, >4 GiB file | Strict ASCII whitelist, `..`/separator/reserved-stem rejection, `4 GiB − 1` cap, SD free-space check, `.part` cleanup on abort, refuse overwrite. |
| Silent data or licence loss | Overwriting user saves/CIAs or remote deletion | `SafeCommitPartFile` refuses overwriting existing paths; post-install `.cia` delete is strictly local to the 3DS receiver UI. |
