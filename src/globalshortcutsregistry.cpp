/*
    SPDX-FileCopyrightText: 2008 Michael Jansen <kde@michael-jansen.biz>
    SPDX-FileCopyrightText: 2022 Ahmad Samir <a.samirh78@gmail.com>
    SPDX-FileCopyrightText: 2026 Nicolas Fella <nicolas.fella@gmx.de>
    SPDX-FileCopyrightText: 2026 Kristen McWilliam <kristen@kde.org>

    SPDX-License-Identifier: LGPL-2.0-or-later
*/

#include "globalshortcutsregistry.h"
#include "component.h"
#include "globalshortcut.h"
#include "globalshortcutcontext.h"
#include "kglobalaccel_interface.h"
#include "kglobalshortcutinfo_p.h"
#include "kserviceactioncomponent.h"
#include "sequencehelpers_p.h"
#include <config-kglobalaccel.h>

#include <KApplicationTrader>
#include <KDesktopFile>
#include <KFileUtils>
#include <KPluginMetaData>
#include <KSycoca>
#include <KWindowSystem>

#include <QDBusConnection>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QPluginLoader>
#include <QStandardPaths>
#include <Sonic/Logging/Logging>

#include <algorithm>

using namespace Qt::StringLiterals;

static bool checkPlatform(const QJsonObject &metadata, const QString &platformName)
{
    const QJsonArray platforms = metadata.value(QStringLiteral("MetaData")).toObject().value(QStringLiteral("platforms")).toArray();
    return std::any_of(platforms.begin(), platforms.end(), [&platformName](const QJsonValue &value) {
        return QString::compare(platformName, value.toString(), Qt::CaseInsensitive) == 0;
    });
}

static KGlobalAccelInterface *loadPlugin(GlobalShortcutsRegistry *parent)
{
    QString platformName = QString::fromLocal8Bit(qgetenv("KGLOBALACCELD_PLATFORM"));
    if (platformName.isEmpty()) {
        platformName = QGuiApplication::platformName();
    }

    const QList<QStaticPlugin> staticPlugins = QPluginLoader::staticPlugins();
    for (const QStaticPlugin &staticPlugin : staticPlugins) {
        const QJsonObject metadata = staticPlugin.metaData();
        if (metadata.value(QLatin1String("IID")) != QLatin1String(KGlobalAccelInterface_iid)) {
            continue;
        }
        if (checkPlatform(metadata, platformName)) {
            KGlobalAccelInterface *interface = qobject_cast<KGlobalAccelInterface *>(staticPlugin.instance());
            if (interface) {
                sonicDebug() << "Loaded a static plugin for platform" << platformName;
                interface->setRegistry(parent);
                return interface;
            }
        }
    }

    const QList<KPluginMetaData> candidates = KPluginMetaData::findPlugins(QStringLiteral("org.kde.kglobalacceld.platforms"));
    for (const KPluginMetaData &candidate : candidates) {
        QPluginLoader loader(candidate.fileName());
        if (checkPlatform(loader.metaData(), platformName)) {
            KGlobalAccelInterface *interface = qobject_cast<KGlobalAccelInterface *>(loader.instance());
            if (interface) {
                sonicDebug() << "Loaded plugin" << candidate.fileName() << "for platform" << platformName;
                interface->setRegistry(parent);
                return interface;
            }
        }
    }

    sonicWarning() << "Could not find any platform plugin";
    return nullptr;
}

static void importKdeFile(QStandardPaths::StandardLocation location, const QString& kdeName, const QString& sonicName)
{
    const QString dir = QStandardPaths::writableLocation(location);
    const QString sonicPath = dir + u'/' + sonicName;
    const QString kdePath = dir + u'/' + kdeName;
    if (QFileInfo::exists(sonicPath) || !QFileInfo::exists(kdePath)) {
        return;
    }
    if (!QDir().mkpath(dir) || !QFile::copy(kdePath, sonicPath)) {
        sonicWarning() << "Could not copy" << kdePath << "to" << sonicPath;
        return;
    }

    // The shell was plasmashell before; a sonicshell group already there is newer.
    KConfig config(sonicPath, KConfig::SimpleConfig);
    KConfigGroup old = config.group(u"plasmashell"_s);
    if (old.exists()) {
        if (!config.hasGroup(u"sonicshell"_s)) {
            KConfigGroup shell = config.group(u"sonicshell"_s);
            old.copyTo(&shell);
        }
        old.deleteGroup();
    }
    if (!config.sync()) {
        sonicWarning() << "Could not write" << sonicPath;
        return;
    }

    // SonicDE 6.8.2 wrote its shell's group into KDE's file; take it back out.
    KConfig kde(kdePath, KConfig::SimpleConfig);
    if (kde.hasGroup(u"sonicshell"_s)) {
        kde.deleteGroup(u"sonicshell"_s);
        if (!kde.sync()) {
            sonicWarning() << "Could not remove the sonicshell group from" << kdePath;
        }
    }
}

// SonicDE keeps its own shortcut files beside KDE's.
static QString sonicConfigName()
{
    importKdeFile(QStandardPaths::GenericConfigLocation, u"kglobalshortcutsrc"_s, u"sonicglobalshortcutsrc"_s);
    importKdeFile(QStandardPaths::GenericStateLocation, u"kglobalshortcutsstaterc"_s, u"sonicglobalshortcutsstaterc"_s);
    return u"sonicglobalshortcutsrc"_s;
}

void GlobalShortcutsRegistry::migrateKHotkeys()
{
    KConfig hotkeys(QStringLiteral("khotkeysrc"));

    int dataCount = hotkeys.group(QStringLiteral("Data")).readEntry("DataCount", 0);

    for (int i = 1; i <= dataCount; ++i) {
        const QString groupName = QStringLiteral("Data_") + QString::number(i);

        KConfigGroup dataGroup(&hotkeys, groupName);

        if (dataGroup.readEntry("Type") != QLatin1String("SIMPLE_ACTION_DATA")) {
            continue;
        }

        const QString name = dataGroup.readEntry("Name");

        QString exec;
        QString uuid;

        int actionsCount = KConfigGroup(&hotkeys, groupName + QLatin1String("Actions")).readEntry("ActionsCount", 0);

        for (int i = 0; i < actionsCount; ++i) {
            KConfigGroup actionGroup = KConfigGroup(&hotkeys, groupName + QLatin1String("Actions") + QString::number(i));
            const QString type = actionGroup.readEntry("Type");

            if (type == QLatin1String("COMMAND_URL")) {
                exec = actionGroup.readEntry("CommandURL");
            } else if (type == QLatin1String("DBUS")) {
                exec = QStringLiteral(QT_STRINGIFY(QDBUS) " %1 %2 %3")
                           .arg(actionGroup.readEntry("RemoteApp"), actionGroup.readEntry("RemoteObj"), actionGroup.readEntry("Call"));

                const QString args = actionGroup.readEntry("Arguments");

                if (!args.isEmpty()) {
                    exec += QLatin1Char(' ') + args;
                }
            }
        }

        if (exec.isEmpty()) {
            continue;
        }

        int triggerCount = KConfigGroup(&hotkeys, groupName + QLatin1String("Triggers")).readEntry("TriggersCount", 0);

        for (int i = 0; i < triggerCount; ++i) {
            KConfigGroup triggerGroup = KConfigGroup(&hotkeys, groupName + QLatin1String("Triggers") + QString::number(i));
            if (triggerGroup.readEntry("Type") != QLatin1String("SHORTCUT")) {
                continue;
            }

            uuid = triggerGroup.readEntry("Uuid");
        }

        const QString kglobalaccelEntry = _config.group(QStringLiteral("khotkeys")).readEntry(uuid);

        if (kglobalaccelEntry.isEmpty()) {
            continue;
        }

        const QString key = kglobalaccelEntry.split(QLatin1Char(',')).first();

        KDesktopFile file(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QLatin1String("/kglobalaccel/") + uuid
                          + QLatin1String(".desktop"));
        file.desktopGroup().writeEntry("Type", "Application");
        file.desktopGroup().writeEntry("Name", name);
        file.desktopGroup().writeEntry("Exec", exec);
        file.desktopGroup().writeEntry("X-KDE-GlobalAccel-CommandShortcut", true);
        file.desktopGroup().writeEntry("StartupNotify", false);

        _config.group(QStringLiteral("services")).group(uuid + QLatin1String(".desktop")).writeEntry("_launch", key);
        _config.group(QStringLiteral("khotkeys")).revertToDefault(uuid);
    }
}

/*
 * Migrate the Plasma 5 config for service actions to a new format that only stores the actual shortcut if not default.
 * All other information is read from the desktop file.
 */
void GlobalShortcutsRegistry::migrateConfig()
{
    const QStringList groups = _config.groupList();

    KConfigGroup services = _config.group(QStringLiteral("services"));

    for (const QString &componentName : groups) {
        if (!componentName.endsWith(QLatin1String(".desktop"))) {
            continue;
        }

        KConfigGroup component = _config.group(componentName);
        KConfigGroup newGroup = services.group(componentName);

        for (auto [key, value] : component.entryMap().asKeyValueRange()) {
            if (key == QLatin1String("_k_friendly_name")) {
                continue;
            }

            const QStringList triplet = value.split(QLatin1Char(','));
            if (triplet.size() != 3) {
                sonicWarning().noquote() << "Not migrating" << key << "in" << componentName << "because it contains an invalid value:" << value
                                         << "(expected a triplet: shortcut,default_shortcut,friendly_name)";
                continue;
            }

            const QString shortcut = triplet[0];
            const QString defaultShortcut = triplet[1];

            if (shortcut != defaultShortcut) {
                newGroup.writeEntry(key, shortcut);
            }
        }

        component.deleteGroup();
    }

    // Migrate dynamic shortcuts to service-based shortcuts
    const QStringList desktopPaths =
        QStandardPaths::locateAll(QStandardPaths::GenericDataLocation, QStringLiteral("kglobalaccel"), QStandardPaths::LocateDirectory);

    const QStringList desktopFiles = KFileUtils::findAllUniqueFiles(desktopPaths, {QStringLiteral("*.desktop")});

    for (const QString &fileName : desktopFiles) {
        KDesktopFile file(fileName);
        const QString componentName = QFileInfo(fileName).fileName();

        auto migrateTo = [this, componentName, fileName](KConfigGroup &group, const QString &actionName) {
            QString migrateFrom = group.readEntry<QString>(QStringLiteral("X-KDE-Migrate-Shortcut"), QString());

            if (migrateFrom.isEmpty()) {
                return;
            }

            const QStringList migrateFromParts = migrateFrom.split(QLatin1Char(','));
            if (migrateFromParts.size() != 2) {
                sonicWarning().noquote() << "Skipping X-KDE-Migrate-Shortcut in" << fileName << "because it contains an invalid value:" << migrateFrom
                                         << "(expected a value with the format: old_component,old_action_name)";
                return;
            }

            if (!_config.group(migrateFromParts[0]).hasKey(migrateFromParts[1])) {
                // Probably already migrated
                return;
            }

            const QStringList shortcutTriple = _config.group(migrateFromParts[0]).readEntry<QStringList>(migrateFromParts[1], QStringList());
            if (shortcutTriple.size() != 3) {
                sonicWarning().noquote() << "Not migrating" << actionName << "in" << fileName << u"because X-KDE-Migrate-Shortcut="_s + migrateFrom
                                         << "points to an invalid shortcut entry";
            } else {
                const QString oldShortcut = shortcutTriple[0];
                const QString oldDefaultShortcut = shortcutTriple[1];
                const QString newDefaultShortcut = group.readEntry<QString>("X-KDE-Shortcuts", QString());

                // Only write value if it is not the old or new default
                if (oldShortcut != oldDefaultShortcut && oldShortcut != newDefaultShortcut) {
                    _config.group(QStringLiteral("services")).group(componentName).writeEntry(actionName, oldShortcut);
                }
            }

            _config.group(migrateFromParts[0]).deleteEntry(migrateFromParts[1]);

            if (_config.group(migrateFromParts[0]).entryMap().size() == 1) {
                // only _k_friendly_name left, remove the group
                _config.deleteGroup(migrateFromParts[0]);
            }
        };

        KConfigGroup desktopGroup = file.desktopGroup();
        migrateTo(desktopGroup, QStringLiteral("_launch"));

        const QStringList actions = file.readActions();
        for (const QString &action : actions) {
            KConfigGroup actionGroup = file.actionGroup(action);
            migrateTo(actionGroup, action);
        }
    }

    _config.sync();
}

GlobalShortcutsRegistry::GlobalShortcutsRegistry()
    : GlobalShortcutsRegistry(std::unique_ptr<KGlobalAccelInterface>())
{
}

GlobalShortcutsRegistry::GlobalShortcutsRegistry(std::unique_ptr<KGlobalAccelInterface> interface)
    : QObject()
    , _manager(interface ? interface.get() : loadPlugin(this))
    , _config(sonicConfigName(), KConfig::SimpleConfig, QStandardPaths::GenericConfigLocation)
    , _state(u"sonicglobalshortcutsstaterc"_s, KConfig::SimpleConfig, QStandardPaths::GenericStateLocation)
{
    if (interface) {
        interface->setRegistry(this);
        interface.release();
    }

    migrateKHotkeys();
    migrateConfig();

    // ksycoca database can change while refreshServices() prunes orphan shortcuts. If that happens,
    // call refreshServices() as a followup in the next event loop cycle.
    connect(KSycoca::self(), &KSycoca::databaseChanged, this, &GlobalShortcutsRegistry::scheduleRefreshServices);

    m_refreshServicesTimer.setSingleShot(true);
    m_refreshServicesTimer.setInterval(0);
    connect(&m_refreshServicesTimer, &QTimer::timeout, this, &GlobalShortcutsRegistry::refreshServices);
}

GlobalShortcutsRegistry::~GlobalShortcutsRegistry()
{
    m_components.clear();

    if (_manager) {
        // Ungrab all keys. We don't go over GlobalShortcuts because
        // GlobalShortcutsRegistry::self() doesn't work anymore.
        const auto listKeys = _active_keys.keys();
        for (const QKeySequence &key : listKeys) {
            for (int i = 0; i < key.count(); i++) {
                _manager->grabKey(key[i].toCombined(), false);
            }
        }
    }
    _active_keys.clear();
    _keys_count.clear();
}

Component *GlobalShortcutsRegistry::registerComponent(ComponentPtr component)
{
    m_components.push_back(std::move(component));
    auto *comp = m_components.back().get();
    Q_ASSERT(!comp->dbusPath().path().isEmpty());
    QDBusConnection conn(QDBusConnection::sessionBus());
    conn.registerObject(comp->dbusPath().path(), comp, QDBusConnection::ExportScriptableContents);
    return comp;
}

void GlobalShortcutsRegistry::activateShortcuts()
{
    for (auto &component : m_components) {
        component->activateShortcuts();
    }
}

QList<QDBusObjectPath> GlobalShortcutsRegistry::componentsDbusPaths() const
{
    QList<QDBusObjectPath> dbusPaths;
    dbusPaths.reserve(m_components.size());
    std::transform(m_components.cbegin(), m_components.cend(), std::back_inserter(dbusPaths), [](const auto &comp) {
        return comp->dbusPath();
    });
    return dbusPaths;
}

QList<QStringList> GlobalShortcutsRegistry::allComponentNames() const
{
    QList<QStringList> ret;
    ret.reserve(m_components.size());
    std::transform(m_components.cbegin(), m_components.cend(), std::back_inserter(ret), [](const auto &component) {
        // A string for each enumerator in KGlobalAccel::actionIdFields
        return QStringList{component->uniqueName(), component->friendlyName(), {}, {}};
    });

    return ret;
}

void GlobalShortcutsRegistry::clear()
{
    m_components.clear();

    // The shortcuts should have deregistered themselves
    Q_ASSERT(_active_keys.isEmpty());
}

void GlobalShortcutsRegistry::deactivateShortcuts(bool temporarily)
{
    for (ComponentPtr &component : m_components) {
        component->deactivateShortcuts(temporarily);
    }
}

Component *GlobalShortcutsRegistry::getComponent(const QString &uniqueName)
{
    auto it = findByName(uniqueName);
    return it != m_components.cend() ? (*it).get() : nullptr;
}

Component *GlobalShortcutsRegistry::getOrCreateComponent(const QString &uniqueName, const QString &friendlyName)
{
    if (const auto it = findByName(uniqueName); it != m_components.cend()) {
        return (*it).get();
    }

    if (uniqueName.endsWith(QLatin1String(".desktop"))) {
        auto *actionComp = createServiceActionComponent(uniqueName);
        if (!actionComp) {
            return nullptr;
        }
        actionComp->activateGlobalShortcutContext(QStringLiteral("default"));
        actionComp->loadSettings(_config.group(QStringLiteral("services")).group(uniqueName),
                                 _state.group(QStringLiteral("services")).group(uniqueName));
        return actionComp;
    } else {
        return createComponent(uniqueName, friendlyName);
    }
}

QList<GlobalShortcut *> GlobalShortcutsRegistry::getShortcutsByKey(const QKeySequence &key, KGlobalAccel::MatchType type) const
{
    QList<GlobalShortcut *> rc;
    for (const ComponentPtr &component : m_components) {
        rc += component->getShortcutsByKey(key, type);
    }
    return rc;
}

GlobalShortcut *GlobalShortcutsRegistry::activeShortcutByKey(const QKeySequence &keySequence) const
{
    QVarLengthArray<GlobalShortcut *, 4> shortcuts;

    // On X11, kglobalacceld fails to grab some modifier keys, so _active_keys doesn't contain those
    // shortcuts. On Wayland, everything works as expected. Given that the X11 code is on its way out,
    // make this function go through all available shortcuts to match the previous behavior.
    if (KWindowSystem::isPlatformX11()) {
        for (const ComponentPtr &component : m_components) {
            const auto candidates = component->getShortcutsByKey(keySequence, KGlobalAccel::Equal);
            for (const auto candidate : candidates) {
                shortcuts.append(candidate);
            }
        }
    } else {
        const auto range = _active_keys.equal_range(keySequence);
        for (auto it = range.first; it != range.second; ++it) {
            shortcuts.append(*it);
        }
    }

    if (shortcuts.isEmpty()) {
        return nullptr;
    }

    if (shortcuts.size() == 1) {
        return shortcuts[0];
    }

    std::sort(shortcuts.begin(), shortcuts.end(), [](const auto &a, const auto &b) {
        return a->serial() < b->serial();
    });

    return shortcuts[0];
}

bool GlobalShortcutsRegistry::isShortcutAvailable(const QKeySequence &shortcut, const QString &componentName, const QString &contextName) const
{
    return std::all_of(m_components.cbegin(), m_components.cend(), [&shortcut, &componentName, &contextName](const ComponentPtr &component) {
        return component->isShortcutAvailable(shortcut, componentName, contextName);
    });
}

void GlobalShortcutsRegistry::releaseHeldKey(int key)
{
    const QList<GlobalShortcut*> released = m_heldShortcuts.values(key);
    if (released.isEmpty()) {
        return;
    }
    m_heldShortcuts.remove(key);

    for (GlobalShortcut* shortcut : released) {
        const bool stillHeld = std::find(m_heldShortcuts.cbegin(), m_heldShortcuts.cend(), shortcut) != m_heldShortcuts.cend();
        if (!stillHeld) {
            shortcut->context()->component()->emitGlobalShortcutEvent(*shortcut, ShortcutKeyState::Released);
        }
    }
}

void GlobalShortcutsRegistry::releaseHeldShortcut(GlobalShortcut* shortcut)
{
    const qsizetype removed = m_heldShortcuts.removeIf([shortcut](QMultiHash<int, GlobalShortcut*>::iterator it) {
        return it.value() == shortcut;
    });
    if (removed) {
        shortcut->context()->component()->emitGlobalShortcutEvent(*shortcut, ShortcutKeyState::Released);
    }
}

static void correctKeyEvent(int &keyQt)
{
    int keyMod = keyQt & Qt::KeyboardModifierMask;
    int keySym = keyQt & ~Qt::KeyboardModifierMask;
    switch (keySym) {
    case Qt::Key_Super_L:
    case Qt::Key_Super_R:
        keySym = Qt::Key_Meta;
        keyMod |= Qt::MetaModifier;
        break;
    case Qt::Key_SysReq:
        // Known limitation:
        //     When shortcut is Mod(s)+Alt+Print, only works when Alt is released before Mod(s),
        //     Does not work with multikey shortcuts.
        // When the user presses Mod(s)+Alt+Print, the SysReq event is fired only
        // when the Alt key is released. Before we get the Mod(s)+SysReq event, we
        // first get a Mod(s)+Alt event, breaking multikey shortcuts.
        keySym = Qt::Key_Print;
        keyMod |= Qt::AltModifier;
        break;
    case Qt::Key_Backtab:
        // Shift+Tab arrives as Backtab, but sequences are normalized to Shift+Tab. Do the same
        // here so key events can be compared to the keys of held shortcuts.
        keySym = Qt::Key_Tab;
        keyMod |= Qt::ShiftModifier;
        break;
    }
    keyQt = keySym | keyMod;
}

bool GlobalShortcutsRegistry::keyEvent(int keyQt, ShortcutKeyState state)
{
    correctKeyEvent(keyQt);
    const int key = keyQt & ~Qt::KeyboardModifierMask;
    const Qt::KeyboardModifiers modifiers = static_cast<Qt::KeyboardModifiers>(keyQt & Qt::KeyboardModifierMask);
    bool handled = false;

    if (state == ShortcutKeyState::Pressed && key) {
        // If this key is still pressed for a held shortcut, its release got lost
        releaseHeldKey(key);
    }

    switch (key) {
    case 0:
        // Invalid key code
        m_state = Normal;
        if (state != ShortcutKeyState::Released) {
            _active_sequence = QKeySequence();
        }
        break;
    case Qt::Key_Shift:
    case Qt::Key_Control:
    case Qt::Key_Alt:
    case Qt::Key_Super_L:
    case Qt::Key_Super_R:
    case Qt::Key_Meta:
        if (state == ShortcutKeyState::Released) {
            if (m_state == PressingModifierOnly) {
                m_state = ReleasingModifierOnly;
                processKey(m_currentModifiers, ShortcutKeyState::Pressed);
            }
            m_currentModifiers = modifiers & ~Utils::keyToModifier(key);
            if (m_state == ReleasingModifierOnly && !m_currentModifiers) {
                m_state = Normal;
            }
        } else {
            m_state = PressingModifierOnly;
            m_currentModifiers = Utils::keyToModifier(key) | modifiers;
            return false;
        }
        break;
    default:
        m_state = Normal;
        if (state != ShortcutKeyState::Released) {
            m_currentModifiers = modifiers;
            handled = processKey(keyQt, state);
        }
        break;
    }

    if (state == ShortcutKeyState::Released) {
        releaseHeldKey(key);
    }

    return handled;
}

bool GlobalShortcutsRegistry::isShortcutAllowed(const GlobalShortcut *shortcut) const
{
    if (!m_useAllowList) {
        return true;
    }

    return std::any_of(m_allowedShortcuts.cbegin(), m_allowedShortcuts.cend(), [shortcut](const ShortcutName &sc) {
        return sc.componentName == shortcut->context()->component()->uniqueName() && sc.shortcutName == shortcut->uniqueName();
    });
}

bool GlobalShortcutsRegistry::processKey(int keyQt, ShortcutKeyState state)
{
    int keys[maxSequenceLength] = {0, 0, 0, 0};
    int count = _active_sequence.count();
    if (count == maxSequenceLength) {
        // buffer is full, rotate it
        for (int i = 1; i < count; i++) {
            keys[i - 1] = _active_sequence[i].toCombined();
        }
        keys[maxSequenceLength - 1] = keyQt;
    } else {
        // just append the new key
        for (int i = 0; i < count; i++) {
            keys[i] = _active_sequence[i].toCombined();
        }
        keys[count] = keyQt;
    }

    _active_sequence = QKeySequence(keys[0], keys[1], keys[2], keys[3]);

    // The active sequence comes from the user, so it should be normalized.
    const QKeySequence normalizedSequence = Utils::normalizeSequence(_active_sequence);

    GlobalShortcut *shortcut = nullptr;
    for (int length = 1; length <= normalizedSequence.count(); length++) {
        // We have to check all possible matches from the end since we're rotating active sequence
        // instead of cleaning it when it's full
        int sequenceToCheck[maxSequenceLength] = {0, 0, 0, 0};
        for (int i = 0; i < length; i++) {
            sequenceToCheck[i] = normalizedSequence[normalizedSequence.count() - length + i].toCombined();
        }

        const QKeySequence rotatedSequence(sequenceToCheck[0], sequenceToCheck[1], sequenceToCheck[2], sequenceToCheck[3]);
        shortcut = activeShortcutByKey(rotatedSequence);

        if (shortcut) {
            break;
        }
    }

    sonicDebug() << "Processed key" << QKeySequence(keyQt).toString() << ", current sequence" << _active_sequence.toString() << "="
                 << (shortcut ? shortcut->uniqueName() : QStringLiteral("(no shortcut found)"));
    if (!shortcut) {
        // This can happen for example with the ALT-Print shortcut of kwin.
        // ALT+PRINT is SYSREQ on my keyboard. So we grab something we think
        // is ALT+PRINT but symXToKeyQt and modXToQt make ALT+SYSREQ of it
        // when pressed (correctly). We can't match that.
        sonicDebug() << "Got unknown key" << QKeySequence(keyQt).toString();

        // In production mode just do nothing.
        return false;
    } else if (!shortcut->isActive()) {
        sonicDebug() << "Got inactive key" << QKeySequence(keyQt).toString();

        // In production mode just do nothing.
        return false;
    }

    sonicDebug() << QKeySequence(keyQt).toString() << "=" << shortcut->uniqueName();

    // shortcut is found, reset active sequence
    _active_sequence = QKeySequence();

    QStringList data(shortcut->context()->component()->uniqueName());
    data.append(shortcut->uniqueName());
    data.append(shortcut->context()->component()->friendlyName());
    data.append(shortcut->friendlyName());

    if (!isShortcutAllowed(shortcut)) {
        return false;
    }

    // Invoke the action
    shortcut->context()->component()->emitGlobalShortcutEvent(*shortcut, state);

    // The sequence may still contain unrelated keys typed before the shortcut, so only
    // record the last key, which is the one that is being held down.
    const int heldKey = normalizedSequence[normalizedSequence.count() - 1].key();
    if (!m_heldShortcuts.contains(heldKey, shortcut)) {
        m_heldShortcuts.insert(heldKey, shortcut);
    }

    return true;
}

bool GlobalShortcutsRegistry::pointerPressed(Qt::MouseButtons pointerButtons)
{
    Q_UNUSED(pointerButtons)
    m_state = Normal;
    return false;
}

bool GlobalShortcutsRegistry::axisTriggered(int axis)
{
    Q_UNUSED(axis)
    m_state = Normal;
    return false;
}

Component *GlobalShortcutsRegistry::createComponent(const QString &uniqueName, const QString &friendlyName)
{
    auto it = findByName(uniqueName);
    if (it != m_components.cend()) {
        Q_ASSERT_X(false, //
                   "GlobalShortcutsRegistry::createComponent",
                   QLatin1String("A Component with the name: %1, already exists").arg(uniqueName).toUtf8().constData());
        return (*it).get();
    }

    auto *c = registerComponent(ComponentPtr(new Component(uniqueName, friendlyName, this), &unregisterComponent));
    return c;
}

void GlobalShortcutsRegistry::unregisterComponent(Component *component)
{
    // Another registry can have a component with the same path; leave that one registered.
    QDBusConnection connection = QDBusConnection::sessionBus();
    const QString path = component->dbusPath().path();
    if (connection.objectRegisteredAt(path) == component) {
        connection.unregisterObject(path);
    }
    delete component;
}

KServiceActionComponent *GlobalShortcutsRegistry::createServiceActionComponent(KService::Ptr service)
{
    auto it = findByName(service->storageId());
    if (it != m_components.cend()) {
        Q_ASSERT_X(false, //
                   "GlobalShortcutsRegistry::createServiceActionComponent",
                   QLatin1String("A KServiceActionComponent with the name: %1, already exists").arg(service->storageId()).toUtf8().constData());
        return static_cast<KServiceActionComponent *>((*it).get());
    }

    auto *c = registerComponent(ComponentPtr(new KServiceActionComponent(service, this), &unregisterComponent));
    return static_cast<KServiceActionComponent *>(c);
}

KServiceActionComponent *GlobalShortcutsRegistry::createServiceActionComponent(const QString &uniqueName)

{
    auto it = findByName(uniqueName);
    if (it != m_components.cend()) {
        Q_ASSERT_X(false, //
                   "GlobalShortcutsRegistry::createServiceActionComponent",
                   QLatin1String("A KServiceActionComponent with the name: %1, already exists").arg(uniqueName).toUtf8().constData());
        return static_cast<KServiceActionComponent *>((*it).get());
    }

    KService::Ptr service = KService::serviceByStorageId(uniqueName);

    if (!service) {
        const QString filePath = QStandardPaths::locate(QStandardPaths::GenericDataLocation, QLatin1String("kglobalaccel/") + uniqueName);
        if (filePath.isEmpty()) {
            return nullptr;
        }
        service = new KService(filePath);
    }

    auto *c = registerComponent(ComponentPtr(new KServiceActionComponent(service, this), &unregisterComponent));

    return static_cast<KServiceActionComponent *>(c);
}

void GlobalShortcutsRegistry::loadAllowListSettings()
{
    KConfig config(u"kglobalaccelrc"_s);
    m_useAllowList = config.group(u"General"_s).readEntry("useAllowList", false);
    m_allowedShortcuts.clear();

    const KConfigGroup allowedGroup = config.group(u"AllowedShortcuts"_s);
    const QStringList componentNames = allowedGroup.keyList();
    for (const QString &componentName : componentNames) {
        if (componentName.isEmpty()) {
            sonicWarning() << "Skipping allow list entry with empty component name";
            continue;
        }

        const QStringList shortcuts = allowedGroup.readEntry(componentName, QStringList());
        for (const QString &shortcutName : shortcuts) {
            if (shortcutName.isEmpty()) {
                sonicWarning() << "Skipping allow list entry with empty shortcut name for component" << componentName;
                continue;
            }

            m_allowedShortcuts << ShortcutName{componentName, shortcutName};
        }
    }
}

void GlobalShortcutsRegistry::loadSettings()
{
    if (!m_components.empty()) {
        sonicDebug() << "Registry settings already loaded. Skipped loading again.";
        return;
    }

    const KConfigGroup general = _state.group(QStringLiteral("$General"));
    m_serial = general.readEntry<uint64_t>("LastSerial", 0);

    auto groupList = _config.groupList();
    for (const QString &groupName : groupList) {
        if (groupName == QLatin1String("services")) {
            continue;
        }

        if (groupName.endsWith(QLatin1String(".desktop"))) {
            continue;
        }

        sonicDebug() << "Loading group " << groupName;

        Q_ASSERT(groupName.indexOf(QLatin1Char('\x1d')) == -1);

        // loadSettings isn't designed to be called in between. Only at the
        // beginning.
        Q_ASSERT(!getComponent(groupName));

        const KConfigGroup configGroup(&_config, groupName);
        const KConfigGroup stateGroup(&_state, groupName);

        const QString friendlyName = configGroup.readEntry("_k_friendly_name");

        Component *component = createComponent(groupName, friendlyName);

        // Now load the contexts
        const auto groupList = configGroup.groupList();
        for (const QString &context : groupList) {
            // Skip the friendly name group, this was previously used instead of _k_friendly_name
            if (context == QLatin1String("Friendly Name")) {
                continue;
            }
            // Skip any other sub-groups that are used to store extended action info
            if (Component::isReservedConfigGroupName(context)) {
                continue;
            }

            const KConfigGroup contextConfigGroup(&configGroup, context);
            const KConfigGroup contextStateGroup(&stateGroup, context);
            QString contextFriendlyName = contextConfigGroup.readEntry("_k_friendly_name");
            component->createGlobalShortcutContext(context, contextFriendlyName);
            component->activateGlobalShortcutContext(context);
            component->loadSettings(contextConfigGroup, contextStateGroup);
        }

        // Load the default context
        component->activateGlobalShortcutContext(QStringLiteral("default"));
        component->loadSettings(configGroup, stateGroup);
    }

    groupList = _config.group(QStringLiteral("services")).groupList();
    for (const QString &groupName : groupList) {
        sonicDebug() << "Loading group " << groupName;

        Q_ASSERT(groupName.indexOf(QLatin1Char('\x1d')) == -1);

        // loadSettings isn't designed to be called in between. Only at the
        // beginning.
        Q_ASSERT(!getComponent(groupName));

        const KConfigGroup configGroup = _config.group(QStringLiteral("services")).group(groupName);
        const KConfigGroup stateGroup = _state.group(QStringLiteral("services")).group(groupName);

        Component *component = createServiceActionComponent(groupName);

        if (!component) {
            sonicWarning() << "could not create a component for" << groupName;
            continue;
        }
        Q_ASSERT(!component->uniqueName().isEmpty());
        component->activateGlobalShortcutContext(QStringLiteral("default"));
        component->loadSettings(configGroup, stateGroup);
    }

    // Load the configured KServiceActions
    const QStringList desktopPaths =
        QStandardPaths::locateAll(QStandardPaths::GenericDataLocation, QStringLiteral("kglobalaccel"), QStandardPaths::LocateDirectory);

    const QStringList desktopFiles = KFileUtils::findAllUniqueFiles(desktopPaths, {QStringLiteral("*.desktop")});

    for (const QString &file : desktopFiles) {
        const QString fileName = QFileInfo(file).fileName();
        auto it = findByName(fileName);
        if (it != m_components.cend()) {
            continue;
        }

        KService::Ptr service(new KService(file));
        if (service->noDisplay()) {
            continue;
        }

        const KConfigGroup configGroup = _config.group(QStringLiteral("services")).group(fileName);
        const KConfigGroup stateGroup = _state.group(QStringLiteral("services")).group(fileName);

        auto *actionComp = createServiceActionComponent(service);
        actionComp->activateGlobalShortcutContext(QStringLiteral("default"));
        actionComp->loadSettings(configGroup, stateGroup);
    }

    detectAppsWithShortcuts();

    loadAllowListSettings();
}

void GlobalShortcutsRegistry::detectAppsWithShortcuts()
{
    auto appsWithShortcuts = KApplicationTrader::query([](const KService::Ptr &service) {
        if (!service->property<QString>(QStringLiteral("X-KDE-Shortcuts")).isEmpty()) {
            return true;
        }

        const auto actions = service->actions();
        return std::any_of(actions.cbegin(), actions.cend(), [](const KServiceAction &action) {
            return !action.property<QStringList>(QStringLiteral("X-KDE-Shortcuts")).isEmpty();
        });
    });

    for (auto service : appsWithShortcuts) {
        auto it = findByName(service->storageId());
        if (it != m_components.cend()) {
            // already there
            continue;
        }

        auto *component = createServiceActionComponent(service);
        component->activateGlobalShortcutContext(QStringLiteral("default"));

        const KConfigGroup configGroup = _config.group(QStringLiteral("services")).group(component->uniqueName());
        const KConfigGroup stateGroup = _state.group(QStringLiteral("services")).group(component->uniqueName());
        component->loadSettings(configGroup, stateGroup);
    }
}

void GlobalShortcutsRegistry::grabKeys()
{
    activateShortcuts();
}

bool GlobalShortcutsRegistry::registerKey(const QKeySequence &key, GlobalShortcut *shortcut)
{
    if (!_manager) {
        return false;
    }
    if (key.isEmpty()) {
        sonicDebug() << shortcut->uniqueName() << ": Attempt to register key 0.";
        return false;
    } else if (_active_keys.contains(key, shortcut)) {
        return true;
    }

    sonicDebug() << "Registering key" << QKeySequence(key).toString() << "for" << shortcut->context()->component()->uniqueName() << ":"
                 << shortcut->uniqueName();

    bool error = false;
    int i;
    for (i = 0; i < key.count(); i++) {
        const int combined = key[i].toCombined();

        auto it = _keys_count.find(combined);
        if (it != _keys_count.end()) {
            ++*it;
            continue;
        }

        if (!_manager->grabKey(combined, true)) {
            error = true;
            break;
        }

        ++_keys_count[combined];
    }

    if (error) {
        // Last key was not registered, rewind index by 1
        for (--i; i >= 0; i--) {
            const int combined = key[i].toCombined();
            auto it = _keys_count.find(combined);
            if (it == _keys_count.end()) {
                continue;
            }

            if (it.value() == 1) {
                _keys_count.erase(it);
                _manager->grabKey(combined, false);
            } else {
                --(it.value());
            }
        }
        return false;
    }

    _active_keys.insert(key, shortcut);

    return true;
}

void GlobalShortcutsRegistry::ungrabKeys()
{
    deactivateShortcuts();
}

bool GlobalShortcutsRegistry::unregisterKey(const QKeySequence &key, GlobalShortcut *shortcut)
{
    if (!_manager) {
        return false;
    }
    if (!_active_keys.contains(key, shortcut)) {
        // The shortcut doesn't own the key or the key isn't grabbed
        return false;
    }

    for (int i = 0; i < key.count(); i++) {
        auto iter = _keys_count.find(key[i].toCombined());
        if ((iter == _keys_count.end()) || (iter.value() <= 0)) {
            continue;
        }

        // Unregister if there's only one ref to given key
        // We should fail earlier when key is not registered
        if (iter.value() == 1) {
            sonicDebug() << "Unregistering key" << QKeySequence(key[i]).toString() << "for" << shortcut->context()->component()->uniqueName() << ":"
                         << shortcut->uniqueName();

            _manager->grabKey(key[i].toCombined(), false);
            _keys_count.erase(iter);
        } else {
            sonicDebug() << "Refused to unregister key" << QKeySequence(key[i]).toString() << ": used by another global shortcut";
            --(iter.value());
        }
    }

    releaseHeldShortcut(shortcut);

    _active_keys.remove(key, shortcut);
    return true;
}

void GlobalShortcutsRegistry::writeSettings()
{
    KConfigGroup general = _state.group(QStringLiteral("$General"));
    general.writeEntry("LastSerial", m_serial);

    auto it = std::remove_if(m_components.begin(), m_components.end(), [this](const ComponentPtr &component) {
        bool isService = component->uniqueName().endsWith(QLatin1String(".desktop"));

        KConfigGroup configGroup =
            isService ? _config.group(QStringLiteral("services")).group(component->uniqueName()) : _config.group(component->uniqueName());
        KConfigGroup stateGroup = isService ? _state.group(QStringLiteral("services")).group(component->uniqueName()) : _state.group(component->uniqueName());

        if (component->allShortcuts().isEmpty()) {
            configGroup.deleteGroup();
            stateGroup.deleteGroup();
            return true;
        } else {
            component->writeSettings(configGroup, stateGroup);
            return false;
        }
    });

    m_components.erase(it, m_components.end());
    _config.sync();
    _state.sync();
}

void GlobalShortcutsRegistry::scheduleRefreshServices()
{
    m_refreshServicesTimer.start();
}

void GlobalShortcutsRegistry::refreshServices()
{
    // Remove shortcuts for no longer existing apps
    auto it = std::remove_if(m_components.begin(), m_components.end(), [](const ComponentPtr &component) {
        bool isService = component->uniqueName().endsWith(QLatin1String(".desktop"));

        if (!isService) {
            return false;
        }

        if (KService::serviceByStorageId(component->uniqueName())) {
            // still there
            return false;
        }

        if (!QStandardPaths::locate(QStandardPaths::GenericDataLocation, QLatin1String("kglobalaccel/") + component->uniqueName()).isEmpty()) {
            // still there
            return false;
        }

        return true;
    });

    m_components.erase(it, m_components.end());

    // Look for new apps with shortcuts
    detectAppsWithShortcuts();
}

KGlobalAccelInterface *GlobalShortcutsRegistry::interface() const
{
    return _manager;
}

uint64_t GlobalShortcutsRegistry::nextSerial()
{
    return ++m_serial;
}

#include "moc_globalshortcutsregistry.cpp"
