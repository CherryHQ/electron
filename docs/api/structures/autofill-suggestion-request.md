# AutofillSuggestionRequest Object

* `requestId` string - Unique suggestion popup request identifier.
* `frameId` Integer - Routing ID of the frame containing the focused input.
* `processId` Integer - Process ID of the renderer process containing the frame.
* `origin` string - Normalized site origin of the frame.
* `bounds` [Rectangle](rectangle.md) - Root-transformed viewport bounds of the input field.
* `kind` string - Input classification. Can be `password` or `username`.
* `items` Object[] - Available non-secret suggestion entries:
  * `id` string - Ephemeral suggestion item identifier.
  * `label` string - Display username or primary label.
  * `sublabel` string (optional) - Secondary host label.
  * `credentialId` string (optional) - Saved credential identifier.
* `select` Function - Selects an item ID so native C++ autofill populates the credentials directly into Blink.
  * `itemId` string
* `dismiss` Function - Dismisses the active suggestion request.
