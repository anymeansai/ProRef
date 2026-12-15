#pragma once

#include "Licence.h"

#include <juce_data_structures/juce_data_structures.h>

namespace proref::licensing
{

/** The stored licence: a juce::PropertiesFile in the per-user settings folder, beside the
    interface's preferences, and never in the plug-in's state (which travels inside DAW projects).

    Every read and write goes through an InterProcessLock, because several hosts may run the
    plug-in at once, and every write replaces the file in one step (JUCE writes a temporary file
    and renames it). Nothing is kept open between calls, so what is read is always the file as it
    is now. Any thread.
*/
class ActivationStore final
{
public:
    /** Stores in the given file. */
    explicit ActivationStore (juce::File file);

    /** The plug-in's own file: "ProRef.activation" in the folder that holds "ProRef.settings"
        (~/Library/Application Support/Anymeans on a Mac).
    */
    static juce::File defaultFile();

    const juce::File& getFile() const noexcept      { return file; }

    /** What is stored now. Empty fields if there is nothing (or the file cannot be read). */
    StoredLicence load() const;

    /** Stores all four values. False if the file could not be written. */
    bool save (const StoredLicence&) const;

    /** Deletes all four values. False if the file could not be written. */
    bool clear() const;

    /** Changes whenever the file is written, created or deleted: for noticing, cheaply, that
        another process has activated or deactivated.
    */
    struct Stamp
    {
        bool exists = false;
        juce::int64 modified = 0, size = 0;

        bool operator== (const Stamp& o) const noexcept   { return exists == o.exists && modified == o.modified && size == o.size; }
        bool operator!= (const Stamp& o) const noexcept   { return ! operator== (o); }
    };

    Stamp getStamp() const;

private:
    juce::PropertiesFile::Options options() const;
    bool write (const StoredLicence&) const;

    juce::File file;
    mutable juce::CriticalSection lock;            // the process lock is not exclusive between threads
    mutable juce::InterProcessLock processLock;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ActivationStore)
};

} // namespace proref::licensing
