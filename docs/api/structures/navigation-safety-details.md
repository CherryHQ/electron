# NavigationSafetyDetails Object

* `url` string - The target URL being navigated to.
* `redirectChain` string[] - The redirect URL chain leading to `url`.
* `webContentsId` Integer - The ID of the `WebContents` performing the navigation.
* `isMainFrame` boolean - Whether the navigation targets the primary main frame.
* `initiatorOrigin` string (optional) - Serialized origin that initiated the navigation, if available.
