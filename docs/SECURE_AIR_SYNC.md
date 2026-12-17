# Secure Air Sync v1

## Using the receiver

Open **Aura Installer → Receive → Open Secure Air Sync** on the 3DS. Enter the displayed IPv4 address and key in Lens. Keep the receiver screen open. Use B or the close button when finished. Sleep, suspend, exit and the 15-minute limit also interrupt the session. Reopening generates a new key.

Opening this screen grants a paired client access to the console SD card within the limits below. Treat the key as a password. Use a trusted Mac and private network. Keep the key out of screenshots, logs and support bundles. Anyone with the key can use these permissions while the receiver is open. The console does not prompt again for each operation. Review changes in Lens before applying them.

**[Push v2](PUSH_V2_SPEC_AND_THREAT_MODEL.md)** remains a separate transfer flow with its own six-digit code. That code cannot open Secure Air Sync. Profile sync, backup, shortcuts and homebrew use the encrypted link for wireless access. There is no FTP fallback. If Aura is unavailable, use a mounted card. A flashcart in Slot-1 does not expose a second SD volume to this receiver.

## Access and failure boundaries

- Aura saves its profile manifest and loaded activity before opening the receiver. It blocks other menu actions while serving requests and reloads the manifest when the receiver closes. Resolve incomplete profile operations before retrying.
- Profile sync can update the profile list, individual profile mirrors and selected DS saves with their identity and integrity files. It can read activity, ownership data and the first 352 bytes of matching DS ROM headers. Lens preserves local PINs and ownership when merging profile settings. Authorization covers the files, so only pair with a trusted client.
- Backups can read supported DS saves, Checkpoint folders, Aura archives and encrypted 3DS save files. The backup permissions grant no writes. The encrypted title data remains console-bound.
- Shortcuts use configuration reads and presence checks. Homebrew can list installed content and stage supported standalone application formats. Protected startup files, system firmware and installed title contents cannot be replaced. The specific restrictions are in `source/secure_air.cpp`, `include/aura3ds/backup_link.hpp` and `include/aura3ds/homebrew_link.hpp`.
- The receiver limits a file to 128 MiB and a directory response to 512 KiB. Lens may impose smaller per-operation limits. The SD archive must report at least 128 MiB free in addition to the staged file. Failure to determine capacity rejects the stage. An unknown console generation blocks opening the receiver.
- Lens backs up files it replaces, checks for changed data and verifies staged and published bytes. The receiver writes exclusively to a new `.lens-part` file, synchronizes it and only permits renames within the same logical target. On a disconnect between stashing the original as `.lens-bak` and publishing the replacement, the receiver attempts to restore the original.
- Power loss or an SD error can leave recovery files. These operations are per file. A batch or cross-device sync can finish partially. Preserve recovery copies and review both devices before retrying.

## Wire format

TCP port 5002 accepts one connection at a time. Multiple connections may authenticate during one foreground session. The server allows three seconds to authenticate and closes stalled transfers after 30 seconds. All integers use big-endian byte order.

The 3DS generates 16 random bytes with `sslcGenerateRandomData`. The 26 displayed characters use the alphabet `0123456789ABCDEFGHJKMNPQRSTVWXYZ`, with the most significant bits first and two zero padding bits at the end. Spaces and hyphens are separators. The key stays off the network.

1. Client and server each send the four ASCII bytes `ASL1` followed by a fresh 16-byte nonce, client first. These are the only unencrypted messages.
2. HKDF-SHA-256 derives one 32-byte key per direction. The input is the decoded pairing key. The salt is the concatenation of the complete client and server hellos, including both magic strings. The info labels are `ASL1 client` for traffic toward the 3DS and `ASL1 console` for traffic toward Lens.
3. Each record contains a four-byte plaintext length, 1–16,384 bytes of ciphertext and a 16-byte ChaCha20-Poly1305 tag. The four length bytes are authenticated as additional data. Each direction has an independent 64-bit sequence number starting at zero. The 12-byte nonce is four zero bytes followed by that sequence number. Reject invalid tags, invalid lengths and sequence exhaustion.
4. The first encrypted client record is one zero byte. The server replies with a zero byte followed by `ASL1`. Lens sends no path or profile data until it has verified this response.

Subsequent requests contain one opcode byte and a relative path. STAGE and RENAME append a zero separator and the argument below. Replies start with a status byte. Zero means success, one means failure and two means insufficient storage. Data records after a successful length response contain only file or listing bytes.

| Opcode | Request | Successful response |
| --- | --- | --- |
| 1 | LIST | u64 length followed by records of directory flag, u64 size, u16 name length and name bytes |
| 2 | GET | u64 length followed by file data |
| 3 | HEADER | u64 length followed by a 352-byte DS header |
| 4 | STAGE with u64 length | Ready status, then client data, then final status |
| 5 | RENAME with target path | Status |
| 6 | DISCARD temporary file | Status |
| 7 | FREE | u64 available bytes |
| 8 | EXISTS | One byte, 0 or 1 |
| 9 | MODEL | One byte, 1 for original family or 2 for New family |

Paths, directory entries, commands and file contents are encrypted. Endpoints, timing and record sizes are observable. There is no forward secrecy if the displayed key is compromised and traffic was recorded. An unauthenticated peer can still interfere with availability. This protocol needs independent review and physical-console validation before public release.

## Validation

From the Aura directory, run `sh tests/check_secure_air.sh`. The script uses a temporary synthetic SD directory, a loopback socket and OpenSSL 3 for the host build of the C++ receiver. Set `OPENSSL_PREFIX` if needed. The Rust client uses ring. The fixture checks rejected keys and paths, profile creation, owner and guest save isolation, backup reads and write rejection, homebrew replacements, console model, capacity and disconnect rollback. The Rust record tests cover tampering, replay and reflection.

The 3DS build uses mbed TLS. Host tests cannot validate physical SD persistence, wireless performance, sleep or HOME transitions, entropy service availability or the console's resource limits. Test those separately on original and New hardware with disposable copies of profiles and saves.
