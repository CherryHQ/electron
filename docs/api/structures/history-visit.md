# HistoryVisit Object

* `visitId` string - Unique identifier of this visit record.
* `visitTime` number - Visit timestamp in milliseconds since the UNIX epoch.
* `transition` string - Chromium transition type (such as `link`, `typed`, `auto_bookmark`, `form_submit`, or `reload`).
* `referringVisitId` string (optional) - Identifier of the referring visit, if available.
