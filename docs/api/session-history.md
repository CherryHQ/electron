## Class: SessionHistory

> Manage native Chromium browsing history and `:visited` link state for a session.

Process: [Main](../glossary.md#main-process)<br />
_This class is not exported from the `'electron'` module. It is only available as a return value of other methods in the Electron API._

Instances of the `SessionHistory` class are accessed by using the `history`
property of a `Session`. History recording and SQLite persistence remain opt-in
per session and are disabled on non-persistent (in-memory) sessions.

### Instance Events

#### Event: 'visited'

Returns:

* `event` Event
* `item` [HistoryItem](structures/history-item.md) - The newly recorded or updated URL entry.

Emitted when a visit is recorded in this session's history database.

#### Event: 'visit-removed'

Returns:

* `event` Event
* `info` Object
  * `allHistory` boolean - `true` when all history entries were cleared.
  * `urls` string[] - List of URLs removed when `allHistory` is `false`.

Emitted when one or more entries are deleted from this session's history.

### Instance Methods

#### `history.enable([options])`

* `options` Object (optional)
  * `maxDays` Integer (optional) - Retention window hint in days.
  * `recordWebviews` boolean (optional) - Whether `<webview>` guests sharing this session are automatically recorded. Defaults to `true`.

Enables native Chromium history recording and `:visited` link tracking for this
persistent session. Calling this on an off-the-record session is a no-op.

#### `history.query([options])`

* `options` Object (optional)
  * `text` string (optional) - Substring or keyword filter across URL and title.
  * `startTime` number (optional) - Lower bound in milliseconds since the UNIX epoch.
  * `endTime` number (optional) - Upper bound in milliseconds since the UNIX epoch.
  * `maxResults` Integer (optional) - Maximum number of entries to return. Defaults to `100`.

Returns `Promise<HistoryItem[]>` - Resolves with matching [`HistoryItem`](structures/history-item.md) entries ordered by recency.

#### `history.autocomplete(prefix[, maxResults])`

* `prefix` string - Address-bar query prefix.
* `maxResults` Integer (optional) - Maximum suggestions to return. Defaults to `10`.

Returns `Promise<HistoryItem[]>` - Resolves with matching entries ranked by Chromium Frecency score.

#### `history.getVisits(url)`

* `url` string - URL to inspect.

Returns `Promise<HistoryVisit[]>` - Resolves with individual [`HistoryVisit`](structures/history-visit.md) records for `url`.

#### `history.addUrl(entry)`

* `entry` Object
  * `url` string - URL to add.
  * `title` string (optional) - Page title for the entry.
  * `visitTime` number (optional) - Visit timestamp in milliseconds since the UNIX epoch.
  * `transition` string (optional) - Can be `link`, `typed`, or `imported`. Defaults to `link`.

Returns `Promise<void>` - Resolves once the entry has been queued into history and `:visited` tracking.

#### `history.deleteUrl(url)`

* `url` string - URL to remove from history and `:visited` link state.

Returns `Promise<void>` - Resolves once deletion is queued.

#### `history.deleteRange(startTime, endTime)`

* `startTime` number - Range start in milliseconds since the UNIX epoch.
* `endTime` number - Range end in milliseconds since the UNIX epoch.

Returns `Promise<void>` - Resolves when all visits in `[startTime, endTime]` have been expired.

#### `history.deleteAll()`

Returns `Promise<void>` - Resolves when all history and `:visited` entries for this session have been cleared.
