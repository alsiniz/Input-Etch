# Changelog

## 1.2.0

### Added
- Request and revoke input-device permissions in the Capture tab using native Polkit authentication and host ACL utilities.
- Redirect Start to the Capture tab when selected devices lack read access; refresh device status after permission requests.
- Run permission requests asynchronously without elevating the application, adding new runtime dependencies to the AppImage, or requiring a permanent privileged service.

### Security and compatibility
- Limit read-only grants to selected input devices; pin device inodes during authorization and preserve existing ACL restrictions.
- Account-wide ACLs can also be used by other processes running under the same user account. Revoke grants made in the current application run before quitting when no longer needed; ACLs can survive application exit.
- Host `pkexec`, `getfacl`, `setfacl`, and a desktop Polkit authentication agent are required for the GUI flow.
- Added ACL planning tests and a native desktop validation checklist. The headless CI matrix does not exercise the real Polkit authentication dialog.

## 1.1.0

See the [previous release](https://github.com/alsiniz/Input-Etch/releases/tag/v1.1.0).
