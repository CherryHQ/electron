# SecurityState Object

* `level` string - The visible security level of the page. Can be `none`, `secure`, `warning`, or `dangerous`.
* `schemeIsCryptographic` boolean - Whether the page uses a cryptographic scheme such as HTTPS.
* `certStatus` string[] - Array of certificate error status flags. Values can include `common-name-invalid`, `date-invalid`, `authority-invalid`, `revoked`, `weak-signature`, `weak-key`, `pinned-key-missing`, or `unknown`.
* `displayedMixedContent` boolean - Whether the page displayed passive mixed content.
* `ranMixedContent` boolean - Whether the page executed active mixed content.
* `maliciousContentStatus` string - Threat classification reported by navigation safety checks. Can be `none`, `malware`, `phishing`, `unwanted`, or `billing`.
* `certificate` [Certificate](certificate.md) (optional) - The leaf TLS certificate for cryptographic navigations.
