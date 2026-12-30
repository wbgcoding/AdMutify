# Changelog

All notable changes to this project are documented here. The format follows Keep a Changelog; versions follow semantic versioning.

## [Unreleased]

### Changed
- Buttons, choice boxes, sliders, check boxes and the on/off switch change softly under the mouse and when clicked: check marks draw themselves, the arrow of an open box turns, and changed texts roll or fade over. Everything changes at once when Windows animations are off.
- Extra rows, such as the ones for your own music, roll open and shut, and the window grows and shrinks along with them.
- All soft changes run at the refresh rate of the screen, so they stay even on fast monitors too.
- When both the installed and the portable version start with Windows, the second one no longer opens the settings window at sign-in.
- An installer started with `/PORTABLE=1` asks for the folder even if AdMutify is already installed.

### Fixed
- Opened with the keyboard, the tray menu has the right size even if the mouse pointer is on a monitor with another scaling.
- The tray icon stays sharp when the scaling of the screen changes while AdMutify runs.
- Two changes made from the tray menu while a save error is showing are both kept.
- Pressing a slider's thumb at its edge holds it; before, the value jumped by a step.
- The arrow keys no longer move the focus from the switches onto the version number.
- Choosing another music file starts in the right folder when the current one lies directly on a drive.
- The ad count survives a damaged first line in its file.
- The portable version leaves nothing behind in Task Manager's startup list when it replaces an older entry.
- The left and right arrow keys open a choice box's menu instead of switching the language or the video reaction at once.
- Your own music plays every track of a round once; before, a track could be skipped at the start of the next round.
- Spotify no longer stays muted after a restart if the file with its saved volumes could not be read at first.
- The portable version saves its settings when it lies directly on a drive such as `E:\`.
- Screen readers name the on/off switch and the sliders.
- Exiting from the tray menu also closes the note about a folder without music.
- A crash report shown later carries the log lines of the run that crashed.
- The focus frame around the on/off switch is round at its ends, without small spikes.
- The ad counter no longer shows the new number for a moment before it rolls in.
- When extra rows have rolled open or shut, the buttons and rows below no longer flash at the end.
- Labels, check boxes and choices no longer flicker when they change or when the language is switched.
- The hint for "Without tray icon" also shows while the option is greyed out.
- An installer that needs AdMutify closed no longer leaves Spotify paused.
- An installer for all users notices AdMutify running in another user's session, also when that user is no administrator.
- An update without questions keeps the tray icon hidden if you chose that, and a portable installation next to a newer installed version is no longer refused.
- The uninstaller names both folders it would delete: settings and logs.
- No faint line of a card's old border stays behind when rows appear or disappear.
- Spotify gets its volume back at the next start even if AdMutify crashes in the short moment between muting and lowering.
- Unmuting Spotify by hand in the moment AdMutify switches from muting to lowering no longer leaves it quieter than before.
- Song and ad details from Windows come back by themselves after the Windows media service was restarted.
- A podcast you started again yourself is no longer paused if AdMutify crashes.
- Older log files are kept while another program holds the current one open.
- If the setup or the uninstaller stops because AdMutify runs in another user's session, nothing is changed; the setup starts the copy it had closed again.

## [1.4.0] - 2026-12-23

### Changed
- "Without tray icon" now sits below "Start with Windows" and can only be chosen while that is on, because it only applies there.
- The same thing has the same name everywhere: window, tray menu, messages, `settings.ini` comments and installer were unified in all ten languages.
- Your own music stays quiet during an ad while a video is playing in another app, as long as a reaction to videos is chosen.
- The on/off switch in the settings window glides: its thumb stretches on the way and settles at the other end (not when Windows animations are off).

### Fixed
- The settings window shows a start with Windows that was switched on or off in Task Manager as soon as you return to it.
- The tray icon also appears when Windows is still too busy to accept it right after sign-in.
- Spotify is unmuted more reliably when it restarted during an ad, or when AdMutify could not read its saved volumes at start.
- Changing a setting no longer lets the mouse through to the window behind for a moment, where a click could land or a scroll bar popped up.
- An ad is muted even if you turned Spotify back up during a video just before it; your volume comes back after the ad.
- Pausing Spotify while a video plays no longer counts as an ad.
- Switching between muting and lowering no longer lets the full volume through for a moment.
- The boxes below the ad choices no longer jump when you switch between muting and lowering.
- A box no longer flashes blue for a moment when you pick another entry.
- Music folders inside OneDrive are searched including their subfolders.
- Two quick clicks on the on/off switch count as two, and the keyboard keeps working where you left off after Alt+Tab.
- Cancelling the uninstall of a copy installed only for you starts AdMutify again if it was running, and a portable installation no longer goes into the folder of an installed copy.
- A silent setup that cannot go on ends by itself instead of waiting on an invisible message.

## [1.3.0] - 2026-12-06

### Added
- AdMutify notices a Spotify Premium account and stops muting ads while it lasts, so nothing is muted by mistake; the reaction to videos keeps working. The status shows "Premium: no ads", and the settings window shows a short note in place of the ad choices, with a "Show settings" button to change them anyway. When the account is back on Spotify Free, ads are muted again. AdMutify still keeps listening: if two different ads play although Premium was shown, it treats the account as Free and mutes them.
- `settings.ini` is sorted into sections by topic and explains every setting with a short comment that names its standard value, so all of them can also be changed by hand.
- If the Spotify plan is detected wrongly, `spotify_plan_override=free` (or `premium`) in `settings.ini` sets it by hand; `auto` goes back to detection.
- After installing, "Start AdMutify" opens the settings window once, so you can see that it runs.

### Changed
- The tray menu no longer shows the ad count; the settings window still does. The status line at the top of the menu is now as easy to read as the other entries instead of faint grey.
- The settings window title is just "AdMutify".

### Fixed
- At 200% scaling on a 1080p screen the settings window fits the screen with all choices shown; before, its bottom edge was cut off.
- Holding Enter on a button in the settings window clicks it only once, so a held Enter no longer confirms "Reset settings" by itself.

## [1.2.4] - 2026-12-05

### Fixed
- Spotify no longer stays muted after an ad when something else unmuted and muted it again while the ad played.
- Closing AdMutify while the crash report from the last run is open at start no longer starts it anyway in the background.
- The ad counter keeps its total when another program holds its file at start; the ads counted meanwhile are added.

## [1.2.3] - 2026-11-25

### Fixed
- A quiet scene in a video no longer brings Spotify back: the video reaction now ends after 12 seconds of silence instead of 3.
- Starting AdMutify a second time brings its settings window to the front instead of only flashing the taskbar.
- The language list is sorted alphabetically after System and English.
- When a song of your own ad music ends during the fade-out after an ad, no further song is opened in the background.
- A volume change that arrives while AdMutify mutes or lowers Spotify is less often mistaken for your own change, so the old volume comes back after the ad more reliably.
- The crash report copies the log of the crashed run, also after two crashes in a row.

## [1.2.2] - 2026-11-22

### Changed
- New icon: a white speaker on a violet tile. While an ad is muted the tray icon turns coral with an X beside the speaker, while AdMutify is off it turns grey. The tray icon fills its space for a larger symbol.
- The reset button asks "Reset settings?" while it waits for the second click.
- The ad counter in the settings window rolls up like an odometer when an ad is muted, and large numbers get thousands separators in the window's language (1.000 in German).
- The tray menu shows the ad counter on its own line above the status, shortened to 12K or 1,2M once it gets large.
- "During videos in other apps" is now just "During videos"; its tooltip names the other apps. The settings window can be narrower, and choice boxes keep room for their longest entry.
- The version line at the bottom of the settings window has no separator dot.
- The icon in the title bar is sharp at every scaling, and the sound wave sits a little further from the speaker.

### Fixed
- An ad titled only "Spotify" or "Spotify Free" that starts after a long pause is muted reliably, instead of sometimes being missed when its first moment was still silent.
- When Spotify was closed abruptly and then started straight into the system tray, ads are detected again without a restart of AdMutify.
- When the settings file was locked at start, a change made during that time is no longer undone by the next change once the file can be read again. This now also holds for a value set back to its default and for "Reset settings", and the open settings window shows the values in use afterwards.
- After AdMutify was closed before it could show a crash report, the report no longer holds Spotify muted at the next start: the volume is restored first, and the report says whether that worked.
- Closing AdMutify (or updating it) while the music file or folder picker is open closes the picker first instead of risking a crash.
- Choosing a very large folder without music no longer freezes AdMutify while it looks for a music file.
- The music picker opens in the folder of a chosen file that has since been deleted, instead of in the Music folder.
- If the crash helper could not start, a crash still restores Spotify's volume right away instead of only at the next start.
- Moving the settings window to a monitor with different scaling resizes it once to the right size, instead of a broken layout with an unreachable Close button.
- An ad is counted only once its mute reaches Spotify.
- A portable copy installed silently while AdMutify was running starts with its own settings next to the exe instead of the installed copy's settings.

## [1.2.1] - 2026-11-14

### Changed
- New icon: a grey speaker with a green X. While an ad is muted the tray icon turns green, while AdMutify is off it turns grey.
- Buttons, the on/off switch, check boxes, radio buttons and sliders follow the Windows accent colour, with white text on dark mode instead of black on light blue.
- Log files and crash reports are now kept for 30 days instead of 7, so older problems can still be looked into. The log may grow to 1 MB in total.

### Fixed
- Ads whose title ends with a space were muted only after about 1.5 seconds, so their first words were audible.
- Ads shown with a bare dash as title are muted as soon as the title appears, without waiting for the Windows media display.
- A Spotify that was closed while the PC slept is noticed after waking up, so "Pause Spotify" no longer fails on every video.
- When Spotify shows the next song for a split second in the middle of an ad break, the ad stays muted instead of a short burst of sound.
- When the settings file cannot be read or written, one change shows one error message instead of two.
- "Copy details" in the crash dialog keeps the last 50 log lines even after a troubleshooting trace, instead of losing them to trace lines.
- The whole round slider knob can be grabbed and dragged, not only its middle.

## [1.2.0] - 2026-10-29

### Added
- The settings window shows at the top how many ads were muted so far, whether an ad is being muted right now, and an on/off switch.
- The tray menu can hide the icon. Opening AdMutify again brings it back and opens the settings.
- Own music during ads, as the third choice next to muting and lowering: play one file, or a folder shuffled or in name order, at a volume you choose. The music fades in when the ad starts, fades out when it ends and continues at the same spot during the next ad.
- Music during ads plays OGG, OGA, OPUS, WEBM, MKA and MP2 files besides MP3, M4A, AAC, WMA, WAV and FLAC. OGG, OGA, OPUS and MKA need the Web Media Extensions that come with Windows (missing on N editions).
- Reset settings asks with a second click on the button instead of a dialog.
- Setup turns on "Start with Windows" by default on a first install for your own account; the box can be cleared on the same page.
- The volume slider for "Lower volume" only shows while that choice is selected; the video and language boxes are a bit taller.
- The settings window starts with the choices for ads and videos, then the language; the start options moved to the bottom.
- Troubleshooting: the hidden line `trace=1` in `settings.ini` turns on the trace like the `--trace` switch.

### Fixed
- An ad that was playing when Spotify was closed no longer keeps AdMutify in the muted state.
- Turning AdMutify off and on during an ad no longer counts that ad again.
- Ads whose title looks like a song are muted too.
- Spots titled just "Spotify" or a brand name are muted at once instead of after a few seconds.
- Choosing own music no longer opens a folder picker by itself; the source row below picks the file or folder.
- Podcast episodes are no longer muted as ads: their titles often lack " - ", so the Windows media info (the show as album) now tells them apart from spots.
- Spotify no longer stays quiet after an ad when it opens a new audio session during the ad, and a failed restore is retried within seconds instead of at the next ad.
- A failed mute during an ad is retried instead of showing "muted" while the ad plays.
- Old recovery records no longer undo a volume you set yourself later; locked recovery files are handled.
- Signing out while Spotify is being paused no longer leaves it paused.
- After a crash the report and dump are written even when restoring the volume hangs.
- The tray icon shows reliably when AdMutify is started twice in a row; unplugging an audio device updates at once.
- Setup: cancelling keeps AdMutify running, a silent update starts it again, an all-users setup notices AdMutify running for another user, and uninstalling only removes the autostart entry of the installed copy.
- Settings: concurrent saves are not lost, the window follows a changed Windows text size, and a settings file from a newer version is reported.
- A silent update closes a running AdMutify and starts it again instead of stopping; a silent portable setup needs its own folder and never turns an installed copy portable.
- The settings window fits the screen at high scaling or large text, and arrow keys, typed letters or the mouse wheel on a choice box no longer switch the choice by themselves.
- A large or sleeping network music folder no longer delays the restore after an ad.
- Turning off "Start with Windows" also clears Task Manager's entry; a recovery file from a newer version is kept.
- Translation details in German, Turkish, Japanese and Polish.

## [1.1.0] - 2026-10-10

### Added
- Mutes the Spotify desktop app while an ad plays and restores your previous volume as soon as the music is back. Spotify's own promotions for its premium plan are muted too.
- Optional mode that only lowers Spotify to a percentage you choose instead of muting it.
- Optional setting for videos: lower, mute or pause Spotify while a browser or video player in another app plays sound for a few seconds. Pausing resumes the music when the video ends. Lowering has its own level, independent of the ad level. Off by default; short sounds, games and calls are ignored.
- Tray menu with a status line (for example "Ad: muted"), an on/off switch and the settings.
- Start with Windows, optionally without a tray icon. Opening AdMutify again brings the icon back. The setting follows the switch in Task Manager's startup apps.
- Ten languages: English, German, Spanish, Brazilian Portuguese, Italian, Dutch, Polish, Turkish, Japanese and Simplified Chinese, in the app and in the installer.
- Settings window and tray menu in the Windows 11 style with rounded corners, light and dark mode.
- Installer for the current user or all users, with an option to skip the Start menu folder. Installing a newer version simply updates the existing one.
- Portable version as a single `AdMutify.exe` that keeps its settings next to the program.

### Fixed
- Spotify is unmuted again even when it was closed, or AdMutify was ended or crashed, in the middle of an ad.
- Spotify is also found when it starts hidden in the tray after AdMutify.
- If the volume could not be restored after a crash, the crash notice says so and points to the Windows volume mixer.
- Old log files and crash reports (older than 7 days) are cleaned up automatically.
