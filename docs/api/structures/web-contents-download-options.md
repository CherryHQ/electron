# WebContentsDownloadOptions Object

* `url` string - URL of the resource to download.
* `headers` Record\<string, string\> (optional) - Additional HTTP request headers.
* `savePath` string (optional) - Destination file path. When specified, bypasses the save dialog.
* `prompt` boolean (optional) - Whether to prompt for a save location when `savePath` is omitted and no policy handler overrides target selection. Defaults to `false`.
* `maxBytes` Integer (optional) - Maximum allowed received bytes before canceling the download automatically.
