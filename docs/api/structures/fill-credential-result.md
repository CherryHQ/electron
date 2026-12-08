# FillCredentialResult Object

* `filled` boolean - `true` when C++ autofill populated a login form in the target frame.
* `reason` string (optional) - Failure reason when `filled` is `false`. Can be `origin_mismatch`, `insecure_context`, `no_login_form`, or `not_found`.
