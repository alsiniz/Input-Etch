#include "../desktop/permissions.h"
#include <cassert>

int main() {
    const QString uid = "1234";
    auto base = parsePermissionAcl("user::rw-\ngroup::rw-\nother::---\n");
    assert(permissionGrant(base, uid) == "u:1234:r--,m::rw-");
    auto groupWithoutRead = parsePermissionAcl("user::rw-\ngroup::-w-\nother::---\n");
    assert(permissionGrant(groupWithoutRead, uid) == "u:1234:r--,m::rw-");
    auto masked = parsePermissionAcl("user::rw-\nuser:4321:rw-\ngroup::rw-\nmask::r--\nother::---\n");
    assert(permissionGrant(masked, uid) == "u:1234:r--");
    masked["mask:"] = "-w-";
    assert(permissionGrant(masked, uid).isEmpty());
    masked["mask:"] = "rw-";
    masked["user:1234"] = "---";
    assert(permissionGrant(masked, uid).isEmpty());
    assert(!permissionCanRevoke(masked, uid));
    masked["user:1234"] = "r--";
    assert(permissionCanRevoke(masked, uid));
    assert(permissionGrant(masked, uid).isEmpty());
    assert(parsePermissionAcl("unexpected\n").isEmpty());
    assert(parsePermissionAcl("user::rw-\nuser::rw-\ngroup::rw-\nother::---\n").isEmpty());
    assert(permissionGrant({}, uid).isEmpty());
    assert(!PermissionDevice::pin(QJsonObject{{"path", "/etc/passwd"}}));
    assert(!PermissionDevice::pin(QJsonObject{{"path", "/dev/input/event999999999"}}));
}
