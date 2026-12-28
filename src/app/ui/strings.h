#pragma once
// Every user-visible string of the OpenMic window in one table (plan Task 24), so the copy is
// reviewed in one place. {name} and {n} are filled in by fill().
#include <string>
#include <string_view>

namespace om::ui::str {

// The version shown in About. Release work sets it (with the Apps & Features entry).
inline constexpr wchar_t kVersion[] = L"1.1.2";

// fill(L"Add OpenMic to {name}?", L"{name}", L"Line")
inline std::wstring fill(std::wstring_view text, std::wstring_view key, std::wstring_view value) {
    std::wstring out(text);
    for (size_t at = out.find(key); at != std::wstring::npos; at = out.find(key, at + value.size()))
        out.replace(at, key.size(), value);
    return out;
}

// The top row, the meters and the print.
inline constexpr wchar_t kAppName[] = L"OpenMic";
inline constexpr wchar_t kMaker[] = L"Galactrex";
inline constexpr wchar_t kByline[] = L"by Galactrex";
inline constexpr wchar_t kMicLabel[] = L"Mic";
inline constexpr wchar_t kVoiceLabel[] = L"Voice";
inline constexpr wchar_t kEdited[] = L"edited";
inline constexpr wchar_t kByAuto[] = L"auto";                 // in its place while the settings are as Auto set them
inline constexpr wchar_t kAuto[] = L"Auto";
inline constexpr wchar_t kCompare[] = L"Compare";
inline constexpr wchar_t kSaveVoiceRow[] = L"Save as a new voice";
inline constexpr wchar_t kMeterIn[] = L"In";
inline constexpr wchar_t kMeterOut[] = L"Out";
inline constexpr wchar_t kRumbleAxis[] = L"Rumble cut ";
inline constexpr wchar_t kNotHearing[] = L"Say something to see your voice here";
inline constexpr wchar_t kNotAdded[] = L"Add OpenMic to this mic from the Mic menu";
inline constexpr wchar_t kNotSupportedHere[] = L"This mic is not supported yet. Pick another one";
inline constexpr wchar_t kNoFilter[] = L"OpenMic isn’t running on this mic. Restart the PC";
inline constexpr wchar_t kMicBlocked[] = L"Windows blocked this mic. Allow it under Privacy";

// The chain row: titles, units and the small line under each value.
inline constexpr wchar_t kStageTitles[6][16] = {L"Rumble cut", L"Gate", L"De-esser", L"Compressor", L"Limiter", L"Output"};
inline constexpr wchar_t kUnitHz[] = L"Hz";
inline constexpr wchar_t kUnitKHz[] = L"kHz";
inline constexpr wchar_t kUnitDb[] = L"dB";
inline constexpr wchar_t kUnitDbfs[] = L"dBFS";
inline constexpr wchar_t kSlope[] = L"{n} dB/oct";
inline constexpr wchar_t kOpen[] = L"Open";                    // the gate lets the voice through
inline constexpr wchar_t kNotNeeded[] = L"Not needed";       // nothing to take down lately
inline constexpr wchar_t kUpToDb[] = L"Up to {n} dB";        // the deepest of the last seconds
inline constexpr wchar_t kNowDb[] = L"Now {n} dB";
inline constexpr wchar_t kPeak[] = L"Peak {n} dBFS";
inline constexpr wchar_t kWaiting[] = L"Waiting for sound";
inline constexpr wchar_t kNoSignal[] = L"No signal yet";
// The mic is open but nothing louder than the floor comes through.
inline constexpr wchar_t kIdle[] = L"Idle";
inline constexpr wchar_t kSilent[] = L"Silent";

// Auto: read a sentence out loud, then before and after.
inline constexpr wchar_t kAutoLine[] =
    L"She sells fresh fish by the seaside, and six people asked for more. Pay Bob the rest, then lock up behind you.";
inline constexpr wchar_t kAutoFoot[] =
    L"Read it out loud in your normal voice. People in a call hear your mic without OpenMic until you finish.";
inline constexpr wchar_t kAutoWorking[] = L"Working out your settings.";
inline constexpr wchar_t kAutoStop[] = L"Stop";
inline constexpr wchar_t kAutoBefore[] = L"Before";
inline constexpr wchar_t kAutoAfter[] = L"After";
inline constexpr wchar_t kAutoUndo[] = L"Undo";
inline constexpr wchar_t kAutoKeep[] = L"Keep it";
inline constexpr wchar_t kAutoAgain[] = L"Try again";
// Before: a tone and a level, "Muddy and 8 dB too low."
inline constexpr wchar_t kAutoMuddy[] = L"Muddy";
inline constexpr wchar_t kAutoDull[] = L"Dull";
inline constexpr wchar_t kAutoSharp[] = L"Sharp on the S";
inline constexpr wchar_t kAutoLow[] = L"{n} dB too low";
inline constexpr wchar_t kAutoLoud[] = L"{n} dB too loud";
inline constexpr wchar_t kAutoLevelFine[] = L", but at a good level.";
inline constexpr wchar_t kAutoToneFine[] = L", but with a good tone.";
inline constexpr wchar_t kAutoWasFine[] = L"This was already close.";
// After: what changed, as one sentence.
inline constexpr wchar_t kAutoClearer[] = L"clearer";
inline constexpr wchar_t kAutoSofter[] = L"softer on the S";
inline constexpr wchar_t kAutoLouder[] = L"louder";
inline constexpr wchar_t kAutoLessRoom[] = L"less of the room between words";
inline constexpr wchar_t kAutoEven[] = L"More even from word to word.";
inline constexpr wchar_t kAutoNoisyNote[] = L"The room is loud. Moving closer to the mic helps most.";
inline constexpr wchar_t kAutoQuietNote[] = L"Your mic is still low. Turn it up in Windows, then try Auto again.";
inline constexpr wchar_t kAutoNoVoiceTitle[] = L"OpenMic didn’t hear enough of you.";
inline constexpr wchar_t kAutoNoVoiceBody[] =
    L"Check that this is the mic you talk into and that it isn’t muted, then read the whole sentence. Nothing changed.";
inline constexpr wchar_t kAutoLowTitle[] = L"Your mic is turned down too far.";
inline constexpr wchar_t kAutoLowBody[] =
    L"Your voice is lost in the hiss. Turn the mic up in Windows sound settings or on your interface. Nothing changed.";
inline constexpr wchar_t kAutoClipTitle[] = L"Your mic is turned up too far.";
inline constexpr wchar_t kAutoClipBody[] =
    L"The loud parts are cut off before OpenMic gets them. Turn the mic down in Windows sound settings or on your "
    L"interface. Nothing changed.";
inline constexpr wchar_t kAutoNoMicTitle[] = L"OpenMic can’t listen to this mic.";
inline constexpr wchar_t kAutoNoMicBody[] =
    L"Check that it is plugged in, and that Windows lets desktop apps use your microphone under Privacy. Nothing changed.";

// The mic menu.
inline constexpr wchar_t kMicNotSupported[] = L"Not supported yet";
inline constexpr wchar_t kMicAdd[] = L"Add";
inline constexpr wchar_t kMicRemoveRow[] = L"Take OpenMic off this mic";
inline constexpr wchar_t kNoMic[] = L"No microphone found";

// The app menu.
inline constexpr wchar_t kAppTray[] = L"Show in the tray";
inline constexpr wchar_t kAppStartup[] = L"Start with Windows";
inline constexpr wchar_t kAppUpdates[] = L"Look for updates";
inline constexpr wchar_t kAppUpdateTo[] = L"Update to {n}";
inline constexpr wchar_t kAppAbout[] = L"About OpenMic";
inline constexpr wchar_t kAppQuit[] = L"Quit OpenMic";
inline constexpr wchar_t kTrayOpen[] = L"Open OpenMic";
inline constexpr wchar_t kTrayPower[] = L"OpenMic on";
inline constexpr wchar_t kAppUninstall[] = L"Uninstall OpenMic";
inline constexpr wchar_t kAppMenuName[] = L"More";
inline constexpr wchar_t kStartupFailed[] = L"Windows didn’t save the setting (error {n}). Try again.";

// Names Narrator reads (UI Automation). {name} is the mic, voice or band.
inline constexpr wchar_t kAccMic[] = L"Mic, {name}";
inline constexpr wchar_t kAccVoice[] = L"Voice, {name}";
inline constexpr wchar_t kAccVoiceEdited[] = L"Voice, {name}, edited";
inline constexpr wchar_t kAccVoiceAuto[] = L"Voice, {name}, set by Auto";
inline constexpr wchar_t kAccAuto[] = L"Auto: read a sentence and OpenMic sets itself";
inline constexpr wchar_t kAccPlayBefore[] = L"Play your voice before Auto";
inline constexpr wchar_t kAccPlayAfter[] = L"Play your voice after Auto";
inline constexpr wchar_t kAccCompare[] = L"Compare: hear your mic without OpenMic";
inline constexpr wchar_t kAccPower[] = L"OpenMic on this mic";
inline constexpr wchar_t kAccMore[] = L"More options";
inline constexpr wchar_t kAccBand[] = L"{name} band at {freq}, gain in dB";
inline constexpr wchar_t kAccStages[6][32] = {L"Rumble cut in Hz",      L"Gate threshold in dB", L"De-esser frequency in Hz",
                                               L"Compressor ratio",       L"Limiter ceiling in dBFS", L"Output gain in dB"};
inline constexpr wchar_t kAccVoiceName[] = L"Voice name";

// Sheets.
inline constexpr wchar_t kCancel[] = L"Cancel";
inline constexpr wchar_t kClose[] = L"Close";
inline constexpr wchar_t kPermission[] = L"Windows asks for permission next.";

inline constexpr wchar_t kInstallTitle[] = L"Install OpenMic first?";
inline constexpr wchar_t kInstallBody[] =
    L"OpenMic installs once for this PC, then goes on the mics you choose. Uninstalling it leaves nothing behind.";
inline constexpr wchar_t kInstallUpdates[] =
    L"While it is open, OpenMic asks GitHub for a new version once a day. You can switch that off in the menu.";
inline constexpr wchar_t kInstallButton[] = L"Install OpenMic";
inline constexpr wchar_t kInstallingTitle[] = L"Installing OpenMic";
inline constexpr wchar_t kProblemInstallTitle[] = L"OpenMic couldn’t be installed";
inline constexpr wchar_t kInstallUndone[] = L"Windows refused part of the install, and everything was put back as it was.";
inline constexpr wchar_t kInstallDirty[] = L"Windows refused part of the install, and some of it couldn’t be put back. Run the install again.";
inline constexpr wchar_t kInstallFolder[] =
    L"A Galactrex folder on this PC has permissions OpenMic can’t trust, so nothing changed.";
inline constexpr wchar_t kInstallAppOpen[] = L"The installed OpenMic is still open. Close it, then try again.";
inline constexpr wchar_t kInstallOther[] = L"Something went wrong (code {n}). Nothing was installed.";

inline constexpr wchar_t kUpdateButton[] = L"Update";
inline constexpr wchar_t kUpdateTitle[] = L"Update OpenMic to {n}?";
inline constexpr wchar_t kUpdateDrops[] =
    L"This one updates the sound filter too, so calls and recordings drop for about 2 seconds.";
inline constexpr wchar_t kUpdateBody[] =
    L"OpenMic closes and opens again by itself. Your mics and voices stay as they are.";
inline constexpr wchar_t kUpdatingTitle[] = L"Updating OpenMic";
inline constexpr wchar_t kUpdateFailedTitle[] = L"OpenMic couldn’t be updated";
inline constexpr wchar_t kUpdateNoDownload[] = L"The download didn’t finish. Check your connection and try again.";
inline constexpr wchar_t kUpdateNotOurs[] = L"The download isn’t the file Galactrex signed, so OpenMic threw it away.";
inline constexpr wchar_t kUpdateNoDisk[] = L"The new version couldn’t be saved or started. Check that the drive isn’t full.";
inline constexpr wchar_t kUpdateOther[] = L"Something went wrong (code {n}). You still have the version you had.";

inline constexpr wchar_t kAddTitle[] = L"Add OpenMic to this mic?";
inline constexpr wchar_t kAddBody[] =
    L"Calls and recordings on {name} drop for about 2 seconds while Windows Audio restarts.";
inline constexpr wchar_t kAddButton[] = L"Add OpenMic";

inline constexpr wchar_t kRemoveTitle[] = L"Take OpenMic off this mic?";
inline constexpr wchar_t kRemoveBody[] =
    L"{name} goes back to how it sounded before. Calls on it drop for about 2 seconds.";
inline constexpr wchar_t kRemoveButton[] = L"Take it off";

inline constexpr wchar_t kUnsupportedTitle[] = L"This mic is not supported yet";
inline constexpr wchar_t kUnsupportedBody[] =
    L"The driver of {name} runs its own sound filters in a form OpenMic can’t share yet. Adding OpenMic "
    L"could switch them off, so OpenMic leaves this mic alone.";

inline constexpr wchar_t kAddingTitle[] = L"Adding OpenMic";
inline constexpr wchar_t kRemovingTitle[] = L"Taking OpenMic off";
inline constexpr wchar_t kWorkingBody[] = L"{name} is ready in a moment, once Windows Audio has restarted.";

inline constexpr wchar_t kProblemAddTitle[] = L"OpenMic couldn’t be added";
inline constexpr wchar_t kProblemRemoveTitle[] = L"OpenMic couldn’t be taken off";
inline constexpr wchar_t kProblemStart[] = L"Windows didn’t start the change (error {n}). Nothing on the mic changed.";
inline constexpr wchar_t kProblemGone[] = L"The mic isn’t connected anymore. Nothing changed.";
inline constexpr wchar_t kProblemUndone[] = L"Windows refused the change, and everything was put back as it was.";
inline constexpr wchar_t kProblemDirty[] =
    L"Windows refused the change, and part of it couldn’t be put back. Try again, or reinstall the mic’s driver.";
inline constexpr wchar_t kProblemAudioDown[] =
    L"Windows Audio didn’t start again. Restart your PC to get sound back.";
inline constexpr wchar_t kProblemFolder[] =
    L"OpenMic’s settings folder has the wrong permissions, so nothing changed. Reinstall OpenMic to repair it.";
inline constexpr wchar_t kProblemOther[] = L"Something went wrong (code {n}). Nothing on the mic changed.";

inline constexpr wchar_t kSaveTitle[] = L"Save as a new voice";
inline constexpr wchar_t kSaveBody[] = L"These settings become a voice you can pick on any mic.";
inline constexpr wchar_t kSaveButton[] = L"Save voice";
inline constexpr wchar_t kSaveEmpty[] = L"Give the voice a name.";
inline constexpr wchar_t kSaveTaken[] = L"A voice with this name already exists.";
inline constexpr wchar_t kSaveBad[] = L"A name can’t use \\ / : * ? \" < > | or end with a dot or space.";
inline constexpr wchar_t kSaveReserved[] = L"Windows keeps that name for itself. Pick another.";
inline constexpr wchar_t kSaveFailed[] = L"The voice couldn’t be saved. Check that the drive isn’t full.";

inline constexpr wchar_t kReapplyTitleOne[] = L"Add OpenMic back to this mic?";
inline constexpr wchar_t kReapplyTitleMany[] = L"Add OpenMic back to {n} mics?";
inline constexpr wchar_t kReapplyBody[] =
    L"A driver or Windows update reset {name}. Add OpenMic back to keep your voice in every app.";
inline constexpr wchar_t kReapplyButton[] = L"Add it back";
inline constexpr wchar_t kNotNow[] = L"Not now";

inline constexpr wchar_t kAboutTitle[] = L"OpenMic";
inline constexpr wchar_t kAboutVersion[] = L"Version {n}";
inline constexpr wchar_t kAboutRights[] = L"\u00a9 2026 Galactrex, owner of the OpenMic name and logo.";
inline constexpr wchar_t kAboutGpl[] =
    L"Free software under GPL-3.0, with no warranty. Copies and forks show \u201cBased on OpenMic by Galactrex\u201d.";
inline constexpr wchar_t kAboutFont[] = L"Set in Commissioner, SIL Open Font License 1.1.";

inline constexpr wchar_t kUninstallTitle[] = L"Uninstall OpenMic?";
inline constexpr wchar_t kUninstallBody[] =
    L"Every mic goes back to how it sounded before, and your saved voices are removed. Calls drop for about "
    L"2 seconds. Nothing is left behind.";
inline constexpr wchar_t kUninstallButton[] = L"Uninstall";
inline constexpr wchar_t kUninstallFailed[] = L"The uninstaller didn’t start (error {n}). Nothing was removed.";

}  // namespace om::ui::str
