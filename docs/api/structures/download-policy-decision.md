# DownloadPolicyDecision Object

* `action` string - Policy outcome. Can be `allow`, `prompt`, or `cancel`.
* `savePath` string (optional) - Absolute destination path when `action` is `allow`.
* `defaultPath` string (optional) - Initial path suggested to the save dialog when `action` is `prompt`.
* `maxBytes` Integer (optional) - Maximum permitted download byte size when `action` is `allow` or `prompt`.
* `reason` string (optional) - Diagnostic cancellation reason when `action` is `cancel`.
