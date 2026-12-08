## Class: SessionDownloads

> Query active and tracked downloads belonging to a session.

Process: [Main](../glossary.md#main-process)<br />
_This class is not exported from the `'electron'` module. It is only available as a return value of other methods in the Electron API._

Instances of the `SessionDownloads` class are accessed by using the `downloads`
property of a `Session`.

### Instance Methods

#### `downloads.getAll()`

Returns [`DownloadItem[]`](download-item.md) - All download items tracked by the session's download manager.

#### `downloads.getByGuid(guid)`

* `guid` string - The GUID of the download item.

Returns [`DownloadItem | null`](download-item.md) - The matching download item, or `null` if not found.
