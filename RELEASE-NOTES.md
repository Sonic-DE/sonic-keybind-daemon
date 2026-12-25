# Sonic Keybind Daemon Release Notes

The background service that makes your system-wide keyboard shortcuts work in SonicDE, whichever app you are in.

## Unreleased

- Keyboard shortcuts of the desktop shell, such as Meta+V for clipboard history and Alt+F1 for the launcher, work again after upgrading to 6.8.2.
- SonicDE keeps its keyboard shortcuts in its own settings file, so changing them no longer affects KDE Plasma installed on the same computer. Your shortcuts are copied over once, and the SonicDE entries that 6.8.2 added to KDE Plasma's shortcut settings are removed.
- The shortcut service no longer crashes when the desktop session ends.
- Behind the scenes: the shortcut service writes all of its messages to the SonicDE log and cleans up more carefully after itself.

## 6.8.2 (2026-11-10)

- Now presents itself with SonicDE names and identity throughout the desktop.
- Behind the scenes: the shortcut service now keeps a log, which records which program cleared a shortcut's keys.

## 6.8.0 (2026-10-20)

No SonicDE-specific changes in this release; it brings the package up to date with upstream.

## 6.7.5 (2026-09-12)

No SonicDE-specific changes in this release; it brings the package up to date with upstream.

## 6.7.4 (2026-07-14)

No SonicDE-specific changes in this release; it brings the package up to date with upstream.

## 6.7.3 (2026-07-14)

- Behind the scenes: improved code formatting and developer tooling.

## 6.7.2 (2026-06-23)

No SonicDE-specific changes in this release; it brings the package up to date with upstream.

## 6.7.1 (2026-06-23)

No SonicDE-specific changes in this release; it brings the package up to date with upstream.

## 6.7.0 (2026-06-11)

No SonicDE-specific changes in this release; it brings the package up to date with upstream.

## 6.6.5 (2026-05-12)

No SonicDE-specific changes in this release; it brings the package up to date with upstream.

## 6.6.4 (2026-04-07)

No SonicDE-specific changes in this release; it brings the package up to date with upstream.

## 6.6.3 (2026-03-17)

- The shortcut service no longer installs its own crash handler, so problems are easier to diagnose and restarts are left to the system.
