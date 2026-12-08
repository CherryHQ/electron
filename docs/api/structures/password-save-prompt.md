# PasswordSavePrompt Object

* `promptId` string - Unique save prompt identifier.
* `origin` string - Normalized site origin of the submitted login form.
* `username` string - Submitted username or email.
* `isUpdate` boolean - `true` when updating an existing saved password for this origin and username.
* `accept` Function - Encrypts and persists the submitted password without exposing the plaintext secret to JavaScript.
* `reject` Function - Dismisses the prompt without saving.
* `neverForSite` Function - Marks this origin as blocked for future save prompts.
