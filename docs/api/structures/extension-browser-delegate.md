# ExtensionBrowserDelegate Object

* `onActionUpdated` Function (optional) - Called when an extension action's state changes.
  * `extensionId` string
  * `tabId` integer | null
  * `state` [ExtensionActionState](extension-action-state.md)
* `createTab` Function (optional) - Called by `chrome.tabs.create`. Returns `Promise<number>` or `number` resolving to the created tab's `webContents.id`.
  * `details` Object
    * `url` string (optional)
    * `windowId` integer (optional)
    * `active` boolean
* `closeTab` Function (optional) - Called by `chrome.tabs.remove`. Returns `Promise<boolean>` or `boolean`.
  * `tabId` integer
* `activateTab` Function (optional) - Called when `chrome.tabs.update({ active: true })` activates a tab. Returns `Promise<boolean>` or `boolean`.
  * `tabId` integer
