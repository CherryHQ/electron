# CredentialSummary Object

* `id` string - Unique credential identifier.
* `origin` string - Normalized site origin (`https://example.com`).
* `username` string - Stored account username or email.
* `displayName` string (optional) - Optional display label for the credential.
* `createdAt` number - Unix epoch timestamp in milliseconds when created.
* `lastUsedAt` number (optional) - Unix epoch timestamp in milliseconds when last used or updated.
* `blockedByUser` boolean - `true` when the user opted out of saving passwords for this origin.
