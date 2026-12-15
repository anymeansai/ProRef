#include "ActivationStore.h"

namespace proref::licensing
{
namespace
{
    constexpr const char* keyName = "key";
    constexpr const char* tokenName = "activationToken";
    constexpr const char* licenseName = "license";
    constexpr const char* signatureName = "signature";
}

ActivationStore::ActivationStore (juce::File fileToUse)
    : file (std::move (fileToUse)),
      processLock ("com.anymeans.proref.activation")
{
}

juce::File ActivationStore::defaultFile()
{
    // The same folder as ui::Preferences ("ProRef.settings"); see Preferences.cpp.
    juce::PropertiesFile::Options folder;
    folder.applicationName = "ProRef";
    folder.filenameSuffix = ".activation";
   #if JUCE_LINUX || JUCE_BSD
    folder.folderName = ".config/Anymeans";
   #else
    folder.folderName = "Anymeans";
   #endif
    folder.osxLibrarySubFolder = "Application Support";
    folder.commonToAllUsers = false;
    return folder.getDefaultFile();
}

juce::PropertiesFile::Options ActivationStore::options() const
{
    juce::PropertiesFile::Options o;
    o.applicationName = "ProRef";
    o.filenameSuffix = ".activation";
    o.osxLibrarySubFolder = "Application Support";
    o.ignoreCaseOfKeyNames = false;
    o.doNotSave = false;
    o.millisecondsBeforeSaving = -1;     // written explicitly, at once
    o.storageFormat = juce::PropertiesFile::storeAsXML;
    o.processLock = &processLock;
    return o;
}

StoredLicence ActivationStore::load() const
{
    const juce::ScopedLock sl (lock);
    const juce::InterProcessLock::ScopedLockType pl (processLock);

    if (! file.existsAsFile())
        return {};

    // Reads the file as it is now (under the same lock again: the lock is re-entrant).
    juce::PropertiesFile properties (file, options());

    if (! properties.isValidFile())
        return {};

    StoredLicence stored;
    stored.key = properties.getValue (keyName);
    stored.token = properties.getValue (tokenName);
    stored.license = properties.getValue (licenseName);
    stored.signature = properties.getValue (signatureName);
    return stored;
}

bool ActivationStore::write (const StoredLicence& licence) const
{
    const juce::ScopedLock sl (lock);
    const juce::InterProcessLock::ScopedLockType pl (processLock);

    juce::PropertiesFile properties (file, options());

    for (const auto& [name, value] : { std::pair (keyName, &licence.key), std::pair (tokenName, &licence.token),
                                       std::pair (licenseName, &licence.license), std::pair (signatureName, &licence.signature) })
    {
        if (value->isEmpty())
            properties.removeValue (name);
        else
            properties.setValue (name, *value);
    }

    // On failure (a read-only profile, say) nothing is left waiting to be written later.
    const auto saved = properties.save();
    properties.setNeedsToBeSaved (false);
    return saved;
}

bool ActivationStore::save (const StoredLicence& licence) const
{
    return write (licence);
}

bool ActivationStore::clear() const
{
    const juce::ScopedLock sl (lock);
    const juce::InterProcessLock::ScopedLockType pl (processLock);

    if (! file.exists())
        return true;

    return write ({});
}

ActivationStore::Stamp ActivationStore::getStamp() const
{
    Stamp stamp;
    stamp.exists = file.existsAsFile();

    if (stamp.exists)
    {
        stamp.modified = file.getLastModificationTime().toMilliseconds();
        stamp.size = file.getSize();
    }

    return stamp;
}

} // namespace proref::licensing
