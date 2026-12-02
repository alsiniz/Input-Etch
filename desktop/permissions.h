#pragma once

#include <QtCore>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <memory>

// Keep the actual event inode pinned during authentication, rather than granting
// permissions to a recycled eventN path after a hotplug.
struct PermissionDevice {
    QString path, name;
    int fd = -1;
    struct stat identity{};
    PermissionDevice() = default;
    PermissionDevice(const PermissionDevice &) = delete;
    PermissionDevice &operator=(const PermissionDevice &) = delete;
    ~PermissionDevice() { if (fd >= 0) ::close(fd); }

    static std::shared_ptr<PermissionDevice> pin(const QJsonObject &device) {
        auto result = std::make_shared<PermissionDevice>();
        result->path = device.value("path").toString();
        result->name = device.value("name").toString();
        static const QRegularExpression eventNode(QStringLiteral("^/dev/input/event[0-9]+$"));
        if (!eventNode.match(result->path).hasMatch()) return {};
        result->fd = ::open(QFile::encodeName(result->path).constData(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (result->fd < 0 || ::fstat(result->fd, &result->identity) != 0
            || !S_ISCHR(result->identity.st_mode)
            || quint64(result->identity.st_rdev) != quint64(device.value("devnum").toInteger(-1))
            || !result->current()) return {};
        return result;
    }

    bool current() const {
        struct stat now{};
        return fd >= 0 && ::lstat(QFile::encodeName(path).constData(), &now) == 0
            && S_ISCHR(now.st_mode) && now.st_dev == identity.st_dev
            && now.st_ino == identity.st_ino && now.st_rdev == identity.st_rdev;
    }
    QString target() const {
        return QStringLiteral("/proc/%1/fd/%2").arg(QCoreApplication::applicationPid()).arg(fd);
    }
};

using PermissionAcl = QMap<QString, QString>;

inline PermissionAcl parsePermissionAcl(const QString &text) {
    PermissionAcl acl;
    static const QRegularExpression entry(QStringLiteral("^(user|group|mask|other):([0-9]*):([r-][w-][x-])$"));
    for (const auto &line : text.split('\n', Qt::SkipEmptyParts)) {
        const auto match = entry.match(line.trimmed());
        if (!match.hasMatch()) return {};
        const auto key = match.captured(1) + ":" + match.captured(2);
        if (acl.contains(key)) return {};
        acl.insert(key, match.captured(3));
    }
    if (!acl.contains("user:") || !acl.contains("group:") || !acl.contains("other:")) return {};
    return acl;
}

// Never replace an existing named-user entry or widen an existing ACL mask.
// For a base ACL only, explicitly construct a mask that preserves the owning
// group's existing effective permissions while enabling the new read-only entry.
inline QString permissionGrant(const PermissionAcl &acl, const QString &uid) {
    if (acl.isEmpty() || acl.contains("user:" + uid)) return {};
    const auto mask = acl.value("mask:");
    const auto entry = "u:" + uid + ":r--";
    if (!mask.isEmpty()) return mask.startsWith('r') ? entry : QString{};
    if (acl.size() != 3) return {};
    auto group = acl.value("group:");
    group[0] = QLatin1Char('r');
    return entry + ",m::" + group;
}

inline bool permissionCanRevoke(const PermissionAcl &acl, const QString &uid) {
    return acl.value("user:" + uid) == "r--";
}
