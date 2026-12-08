## Class: SessionPasswords

> Manage OS-encrypted saved credentials and password autofill for a session.

Process: [Main](../glossary.md#main-process)<br />
_This class is not exported from the `'electron'` module. It is only available as a return value of other methods in the Electron API._

Instances of the `SessionPasswords` class are accessed by using the
`passwords` property of a `Session`. Password autofill and save prompts remain
opt-in per session via `passwords.enable()` and encrypt secrets using the
host OS keyring (`OSCryptAsync`).

### Instance Methods

#### `passwords.enable()`

Enables native password form detection, autofill suggestion prompts, save prompts,
and `webContents.fillSavedCredential()` for all frames belonging to this session.

#### `passwords.listSummaries([filter])`

* `filter` Object (optional)
  * `origin` string (optional) - Exact origin (`https://example.com`) to filter results.

Returns [`Promise<CredentialSummary[]>`](structures/credential-summary.md) - Resolves with metadata summaries (without plaintext passwords).

#### `passwords.getSecret(id)`

* `id` string - Credential identifier.

Returns [`Promise<CredentialSecret | null>`](structures/credential-secret.md) - Resolves with the decrypted credential secret, or `null` if unavailable.

#### `passwords.save(entry)`

* `entry` Object
  * `origin` string - Site origin (`https://...`).
  * `username` string - Account username or email.
  * `password` string - Account password (encrypted before persistence).
  * `displayName` string (optional) - Optional label for UI display.

Returns [`Promise<CredentialSummary>`](structures/credential-summary.md) - Resolves with the saved credential summary.

#### `passwords.remove(id)`

* `id` string - Credential identifier to delete.

Returns `Promise<void>` - Resolves once removed.

#### `passwords.importEntries(entries)`

* `entries` Object[]
  * `origin` string - Site origin.
  * `username` string - Account username.
  * `password` string - Plaintext password to encrypt into this session's store.
  * `displayName` string (optional) - Optional label.

Returns `Promise<Object>` - Resolves with `{ imported: number, skipped: number }`.

#### `passwords.generatePassword([length])`

* `length` Integer (optional) - Desired length (clamped to 12..64, defaults to `20`).

Returns `string` - Generates a cryptographically random password containing uppercase, lowercase, digits, and symbols.
