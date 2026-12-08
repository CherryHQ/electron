# DownloadPolicyDetails Object

* `guid` string - Unique identifier of the download item.
* `url` string - Target download URL.
* `urlChain` string[] - Redirect chain leading to `url`.
* `suggestedFilename` string - Server or URL-suggested filename.
* `mimeType` string - MIME type reported for the download.
* `totalBytes` Integer - Total expected byte size, or `0` if unknown.
* `webContentsId` Integer (optional) - ID of the originating `WebContents`, if available.
* `dangerType` string - Chromium danger classification for the download item.
* `insecureStatus` string - Insecure download status (`safe`, `block`, `warn`, `silent-block`, `validated`, or `unknown`).
