#pragma once

#include "UpdateProtocol.h"

#include <juce_data_structures/juce_data_structures.h>

#include <memory>
#include <optional>

namespace proref::update
{

/** What the update check keeps in the per-user settings file, beside the look and the window size.

    checkForUpdates      "1" or "0": the settings menu's "Check for updates" (on when missing)
    updateLastCheck      when the store was last asked, in milliseconds since 1970 (UTC)
    updateVersion, updateProduct, updateMessage, updateDownloadUrl
                         the release the store last told of (all empty when there is none);
                         the download is this platform's installer
    updateDismissed      the version whose notice was dismissed

    (An "updateNotesUrl" left by an earlier build is ignored: it is never read, opened or written.)

    Everything read back is checked again as if it had come from the store: a version that is not
    one, or a link that is not safe, is dropped.
*/
struct UpdateState
{
    bool enabled = true;
    std::optional<juce::int64> lastCheckMs;     // none: never asked (or unreadable)
    Release release;                            // version empty: none known
    juce::String dismissed;
};

/** Reads and writes those keys, and nothing else, in the settings file. Every read and every change
    starts from the file as it is now, so that another process's changes, and the look and window
    size stored beside them, are kept. Message thread only.
*/
class UpdateSettings final
{
public:
    /** The file, and the name of the lock every process takes around it (empty: none). */
    UpdateSettings (const juce::File&, const juce::String& lockName);
    ~UpdateSettings();

    UpdateState read();

    void setEnabled (bool);
    void setRelease (const Release&);       // an empty version: none
    void setDismissed (const juce::String& version);

    /** Under the lock, so that two processes cannot both claim it: if checking is on and no check
        has been made in the last intervalMs (or the last one is in the future: the clock has been put
        back), notes nowMs as the time of the last check and returns true.
    */
    bool claimCheckIfDue (juce::int64 nowMs, juce::int64 intervalMs);

    /** Whether a check made at lastCheckMs is due again at nowMs. */
    static bool isDue (std::optional<juce::int64> lastCheckMs, juce::int64 nowMs, juce::int64 intervalMs) noexcept;

private:
    bool reloadIfCurrent();
    void save();

    std::unique_ptr<juce::InterProcessLock> lock;
    std::unique_ptr<juce::PropertiesFile> file;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UpdateSettings)
};

} // namespace proref::update
